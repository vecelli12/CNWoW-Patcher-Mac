#include "../core/mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <signal.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach-o/loader.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

#if defined(__SANITIZE_ADDRESS__)
#define CNWOW_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CNWOW_HAS_ASAN 1
#endif
#endif

static int scan_test_regions(
    int target,
    const uint64_t *centers,
    int ncenters,
    uint64_t radius,
    cnwow_retail_scan_t *out_stats
) {
#if defined(CNWOW_HAS_ASAN)
    /* Under ASan, getpid() maps terabytes of VM_MEMORY_SANITIZER shadow regions; bound self-scans
     * to the synthetic mmap buffers so ASan+UBSan checks 100% of NEON/3-tier/dedup logic without
     * faulting multi-TB sanitizer shadow memory on macOS 15 CI VMs. */
    return cnwow_patch_retail_locale_near(getpid(), target, centers, ncenters, radius, out_stats);
#else
    (void)centers;
    (void)ncenters;
    (void)radius;
    return cnwow_patch_retail_locale(getpid(), target, out_stats);
#endif
}

static size_t get_rss_kb(void) {
    struct mach_task_basic_info info;
    mach_msg_type_number_t cnt = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &cnt) == KERN_SUCCESS) {
        return (size_t)(info.resident_size / 1024);
    }
    return 0;
}

static void write_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void write_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t read_u32(const uint8_t *p) { uint32_t v = 0; memcpy(&v, p, 4); return v; }

static __attribute__((noinline)) void setup_raw_cde(uint8_t *p, uint32_t cur_val) {
    write_u32(p + 0,  6u);
    write_u32(p + 4,  cur_val);
    write_u32(p + 8,  9u);
    write_u32(p + 12, 1u);
    write_u32(p + 16, 16u);
    write_u32(p + 20, 1u);
}

static __attribute__((noinline)) void fill_empty_buckets(uint8_t *p, int cap) {
    for (int s = 0; s < cap; s++) {
        write_u32(p + s * 8 + 0, 0xFFFFFFFEu);
        write_u32(p + s * 8 + 4, 0u);
    }
}

static __attribute__((noinline)) void setup_b1_table(uint8_t *p, int slot, uint32_t val) {
    fill_empty_buckets(p, 8);
    write_u32(p + slot * 8 + 0, 6);
    write_u32(p + slot * 8 + 4, val);
}

static __attribute__((noinline)) void setup_b2_table(uint8_t *p, bool valid) {
    fill_empty_buckets(p, 8);
    write_u32(p + 32, 16); write_u32(p + 36, 1);
    write_u32(p + 40, valid ? 9u : 99u); write_u32(p + 44, 1);
}

static __attribute__((noinline)) void setup_b3_table(uint8_t *p) {
    fill_empty_buckets(p, 8);
    write_u32(p + 0,  8); write_u32(p + 4,  4);
    write_u32(p + 8,  2); write_u32(p + 12, 1);
    write_u32(p + 16, 3); write_u32(p + 20, 2);
    write_u32(p + 24, 6); write_u32(p + 28, 5);
    write_u32(p + 32, 4); write_u32(p + 36, 3);
    write_u32(p + 40, 5); write_u32(p + 44, 4);
}

/* ---- Synthetic ARM64 calibration fixture helpers (for controlled end-to-end tests) ---- */
static uint32_t enc_adrp(int rd, uint64_t pc_rva, uint64_t target_rva) {
    int64_t delta_pages = ((int64_t)(target_rva & ~0xFFFULL) - (int64_t)(pc_rva & ~0xFFFULL)) >> 12;
    uint32_t imm = (uint32_t)delta_pages & 0x1fffffu;
    uint32_t immlo = imm & 0x3u;
    uint32_t immhi = (imm >> 2) & 0x7ffffu;
    return 0x90000000u | (immlo << 29) | (immhi << 5) | ((uint32_t)rd & 0x1fu);
}

static uint32_t enc_add_imm(int rd, int rn, uint32_t imm12) {
    return 0x91000000u | ((imm12 & 0xfffu) << 10) | (((uint32_t)rn & 0x1fu) << 5) | ((uint32_t)rd & 0x1fu);
}

static uint32_t enc_bl(uint64_t pc_rva, uint64_t target_rva) {
    int64_t rel_insns = ((int64_t)target_rva - (int64_t)pc_rva) >> 2;
    return 0x94000000u | ((uint32_t)rel_insns & 0x03ffffffu);
}

static uint32_t enc_b(uint64_t pc_rva, uint64_t target_rva) {
    int64_t rel_insns = ((int64_t)target_rva - (int64_t)pc_rva) >> 2;
    return 0x14000000u | ((uint32_t)rel_insns & 0x03ffffffu);
}

typedef struct {
    uint64_t base;
    cnwow_binary_info_t bin;
    uint8_t *text_mem;
    uint8_t *data_mem;
    bool require_aligned_fallback;
    bool alignment_violated;
    uint32_t aligned_page_reads;
    uint64_t fail_addr_lo;
    uint64_t fail_addr_hi;
    size_t fail_min_len;
    size_t fail_max_len;
    bool fail_exact_read;
    size_t fail_exact_len;
    int fault_hits;
    uint64_t ok_watch_addr;
    size_t ok_watch_len;
    int ok_watch_hits;
} mock_cal_vm_t;

static void mock_cal_put_insn(mock_cal_vm_t *vm, uint64_t rva, uint32_t insn) {
    if (rva < vm->bin.text_sect_rva || rva + 4 > vm->bin.text_sect_rva + vm->bin.text_sect_size) return;
    write_u32(vm->text_mem + (rva - vm->bin.text_sect_rva), insn);
}

static void mock_cal_emit_site(
    mock_cal_vm_t *vm,
    uint64_t site_rva,
    uint64_t guard_rva,
    uint32_t obj_delta,
    uint64_t ctor_rva
) {
    /* [0..1]: ADRP X8, guard_page; ADD X8, X8, #guard_poff
     * [2]:    ADD X0, X8, #obj_delta (optional if obj_delta > 0)
     * [3..4]: ADRP X1, override_str_page; ADD X1, X1, #override_str_poff (ref_rva = site_rva + 12)
     * [5]:    BL ctor_rva */
    mock_cal_put_insn(vm, site_rva + 0,  enc_adrp(8, site_rva + 0, guard_rva));
    mock_cal_put_insn(vm, site_rva + 4,  enc_add_imm(8, 8, (uint32_t)(guard_rva & 0xFFFULL)));
    if (obj_delta > 0) {
        mock_cal_put_insn(vm, site_rva + 8, enc_add_imm(0, 8, obj_delta));
    } else {
        mock_cal_put_insn(vm, site_rva + 8, 0xd503201fu); /* NOP */
    }
    mock_cal_put_insn(vm, site_rva + 12, enc_adrp(1, site_rva + 12, vm->bin.override_str_rva));
    mock_cal_put_insn(vm, site_rva + 16, enc_add_imm(1, 1, (uint32_t)(vm->bin.override_str_rva & 0xFFFULL)));
    mock_cal_put_insn(vm, site_rva + 20, enc_bl(site_rva + 20, ctor_rva));
}

static void mock_cal_emit_simple_ctor(mock_cal_vm_t *vm, uint64_t ctor_rva) {
    mock_cal_put_insn(vm, ctor_rva + 0, 0x39032002u); /* STRB W2, [X0, #0xC8] */
    mock_cal_put_insn(vm, ctor_rva + 4, 0xd65f03c0u); /* RET */
}

static void mock_cal_emit_base_ctor_chain(
    mock_cal_vm_t *vm,
    uint64_t ctor_rva,
    uint64_t callee_rva,
    uint64_t cold_rva
) {
    /* ctor: MOV X19, X2; MOV X20, X0; BL callee; STRB W19, [X0, #0xC8]; RET */
    mock_cal_put_insn(vm, ctor_rva + 0,  0xaa0203f3u);
    mock_cal_put_insn(vm, ctor_rva + 4,  0xaa0003f4u);
    mock_cal_put_insn(vm, ctor_rva + 8,  enc_bl(ctor_rva + 8, callee_rva));
    mock_cal_put_insn(vm, ctor_rva + 12, 0x39032013u);
    mock_cal_put_insn(vm, ctor_rva + 16, 0xd65f03c0u);

    /* callee: real Apple Clang -fstack-protector epilogue guard -> B.NE -> BL cold_rva */
    const uint64_t GUARD_GOT = 0x98010ULL; /* page=0x98000, got_off=0x10 (imm12=2) */
    mock_cal_put_insn(vm, callee_rva + 0,  0xd10083ffu); /* SUB SP, SP, #32 */
    mock_cal_put_insn(vm, callee_rva + 4,  0xaa0003f4u); /* MOV X20, X0 */
    mock_cal_put_insn(vm, callee_rva + 8,  enc_adrp(8, callee_rva + 8, GUARD_GOT));
    mock_cal_put_insn(vm, callee_rva + 12, 0xf9400908u); /* LDR X8, [X8, #0x10] */
    mock_cal_put_insn(vm, callee_rva + 16, 0xf9400108u); /* LDR X8, [X8, #0] */
    mock_cal_put_insn(vm, callee_rva + 20, 0xf90007e8u); /* STR X8, [SP, #8] */
    mock_cal_put_insn(vm, callee_rva + 24, 0xd2800000u); /* MOV X0, #0 (forces Case B) */
    mock_cal_put_insn(vm, callee_rva + 28, enc_adrp(9, callee_rva + 28, GUARD_GOT));
    mock_cal_put_insn(vm, callee_rva + 32, 0xf9400929u); /* LDR X9, [X9, #0x10] */
    mock_cal_put_insn(vm, callee_rva + 36, 0xf9400129u); /* LDR X9, [X9, #0] */
    mock_cal_put_insn(vm, callee_rva + 40, 0xf94007e8u); /* LDR X8, [SP, #8] */
    mock_cal_put_insn(vm, callee_rva + 44, 0xeb08013fu); /* CMP X9, X8 */
    mock_cal_put_insn(vm, callee_rva + 48, 0x54000081u); /* B.NE +4 (idx 12 -> idx 16 = ret_idx + 1) */
    mock_cal_put_insn(vm, callee_rva + 52, 0xaa1403e0u); /* MOV X0, X20 */
    mock_cal_put_insn(vm, callee_rva + 56, 0x910083ffu); /* ADD SP, SP, #32 */
    mock_cal_put_insn(vm, callee_rva + 60, 0xd65f03c0u); /* RET (ret_idx = 15) */
    mock_cal_put_insn(vm, callee_rva + 64, enc_bl(callee_rva + 64, cold_rva)); /* BL cold */

    /* cold noreturn trap */
    mock_cal_put_insn(vm, cold_rva + 0, 0xd4200020u); /* BRK #1 */
}

static bool mock_cal_vm_read(void *ctx, uint64_t addr, void *buf, size_t len) {
    mock_cal_vm_t *vm = (mock_cal_vm_t *)ctx;
    if (!vm || !buf || len == 0 || UINT64_MAX - addr < len) return false;
    uint64_t end = addr + len;

    if (vm->fail_exact_read) {
        if (addr == vm->fail_addr_lo && len == vm->fail_exact_len) {
            vm->fault_hits++;
            return false;
        }
    } else {
        if (vm->fail_min_len > 0 && len >= vm->fail_min_len &&
            (vm->fail_addr_hi == 0 || (addr < vm->fail_addr_hi && end > vm->fail_addr_lo))) {
            vm->fault_hits++;
            return false;
        }
        if (vm->fail_addr_hi > vm->fail_addr_lo &&
            addr < vm->fail_addr_hi && end > vm->fail_addr_lo) {
            bool len_match = (vm->fail_min_len == 0 || len >= vm->fail_min_len) &&
                             (vm->fail_max_len == 0 || len <= vm->fail_max_len);
            if (len_match) {
                vm->fault_hits++;
                return false;
            }
        }
    }

    if (vm->require_aligned_fallback && len <= 0x4000 && len > 0x400) {
        if ((addr & ~0x3FFFULL) != ((end - 1) & ~0x3FFFULL)) {
            vm->alignment_violated = true;
            return false;
        }
        vm->aligned_page_reads++;
    }

    uint64_t text_lo = vm->base + vm->bin.text_sect_rva;
    uint64_t text_hi = text_lo + vm->bin.text_sect_size;
    if (addr >= text_lo && end <= text_hi) {
        memcpy(buf, vm->text_mem + (addr - text_lo), len);
        if (vm->ok_watch_len > 0 && addr == vm->ok_watch_addr && len == vm->ok_watch_len) {
            vm->ok_watch_hits++;
        }
        return true;
    }
    uint64_t data_lo = vm->base + vm->bin.data_rva_start;
    uint64_t data_hi = vm->base + vm->bin.data_rva_end;
    if (addr >= data_lo && end <= data_hi) {
        memcpy(buf, vm->data_mem + (addr - data_lo), len);
        if (vm->ok_watch_len > 0 && addr == vm->ok_watch_addr && len == vm->ok_watch_len) {
            vm->ok_watch_hits++;
        }
        return true;
    }
    return false;
}

static __attribute__((noinline)) void setup_desc_array(
    uint8_t *d, uint64_t p0, uint64_t p1, uint64_t p2, uint32_t pad0
) {
    write_u32(d + 0x00, 0x3f400000u); write_u32(d + 0x04, pad0);
    write_u64(d + 0x08, 8); write_u64(d + 0x10, p0); write_u64(d + 0x18, 1); write_u64(d + 0x20, 0);
    write_u32(d + 0x28, 0x3f400000u); write_u32(d + 0x2C, 0);
    write_u64(d + 0x30, 8); write_u64(d + 0x38, p1); write_u64(d + 0x40, 2); write_u64(d + 0x48, 0);
    write_u32(d + 0x50, 0x3f400000u); write_u32(d + 0x54, 0);
    write_u64(d + 0x58, 8); write_u64(d + 0x60, p2); write_u64(d + 0x68, 6);
}

/* Simulated WoW __DATA globals for Phase 1 + Phase 2 live mach_vm_remap pin & CVar guard tests */
typedef struct {
    uint8_t pad0[0x10];
    _Atomic uint32_t fval; /* +0x10: float value (0.0f or 1.0f = 0x3F800000) */
    _Atomic uint32_t val;  /* +0x14: int32 value (0 or 1) */
    uint8_t pad1[0x08];    /* +0x18..+0x1F */
    uint64_t name_ptr;     /* +0x20: optional out-of-line const char * */
    uint8_t pad2[0x60];    /* +0x28..+0x87 */
    char name[32];         /* +0x88: optional inline ASCII CVar name */
} fake_cvar_t;

static fake_cvar_t g_fake_cvar;
static _Atomic uint64_t g_fake_cvar_slot = 0;
static _Atomic uint8_t  g_fake_default_byte = 0;

typedef struct {
    bool called;
    double called_ms;
    double start_ms;
    bool ok;
    int32_t cvar_val;
    uint64_t saw_nonzero;
} phase1_test_ctx_t;

static void test_on_phase1(const cnwow_pin_report_t *rep, void *vctx) {
    phase1_test_ctx_t *ctx = (phase1_test_ctx_t *)vctx;
    ctx->called = true;
    ctx->called_ms = now_ms() - ctx->start_ms;
    ctx->ok = rep->ok;
    ctx->cvar_val = rep->cvar_val_after;
    ctx->saw_nonzero = rep->saw_nonzero_cnt;
}

static void *wow_sim_thread(void *arg) {
    (void)arg;
    /* Simulate startup write at t=80ms */
    usleep(80000);
    atomic_store_explicit(&g_fake_cvar.fval, 0x3F800000u, memory_order_release);
    atomic_store_explicit(&g_fake_cvar.val, 1, memory_order_release);
    atomic_store_explicit(&g_fake_default_byte, 1, memory_order_release);
    atomic_store_explicit(&g_fake_cvar_slot, (uint64_t)(uintptr_t)&g_fake_cvar, memory_order_release);

    /* Simulate login re-registration at t=800ms (after Phase 1 already completed!) */
    usleep(720000);
    atomic_store_explicit(&g_fake_cvar.fval, 0x3F800000u, memory_order_release);
    atomic_store_explicit(&g_fake_cvar.val, 1, memory_order_release);
    atomic_store_explicit(&g_fake_default_byte, 1, memory_order_release);
    return NULL;
}

typedef struct {
    uint64_t cptr;
    uint32_t fval_init;
    uint32_t val_init;
    volatile sig_atomic_t *running_flag;
    uint32_t stop_after_ms;
} cvar_guard_sim_t;

static void *cvar_guard_sim_thread(void *arg) {
    cvar_guard_sim_t *cfg = (cvar_guard_sim_t *)arg;
    usleep(40000);
    fake_cvar_t *obj = (fake_cvar_t *)(uintptr_t)cfg->cptr;
    atomic_store_explicit(&obj->fval, cfg->fval_init, memory_order_release);
    atomic_store_explicit(&obj->val, cfg->val_init, memory_order_release);
    atomic_store_explicit(&g_fake_default_byte, 1, memory_order_release);
    atomic_store_explicit(&g_fake_cvar_slot, cfg->cptr, memory_order_release);
    if (cfg->stop_after_ms > 0 && cfg->running_flag) {
        usleep(cfg->stop_after_ms * 1000u);
        __atomic_store_n(cfg->running_flag, 0, __ATOMIC_RELAXED);
    }
    return NULL;
}

typedef struct {
    const char *data;
    size_t len;
    size_t off;
    int err_after_eof;
} mock_io_stream_t;

static int mock_io_read(void *cookie, char *buf, int n) {
    mock_io_stream_t *m = (mock_io_stream_t *)cookie;
    if (m->off < m->len) {
        size_t rem = m->len - m->off;
        size_t take = ((size_t)n < rem) ? (size_t)n : rem;
        memcpy(buf, m->data + m->off, take);
        m->off += take;
        return (int)take;
    }
    if (m->err_after_eof != 0) {
        errno = m->err_after_eof;
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    (void)argc;
    setvbuf(stdout, NULL, _IOLBF, 0);
    int fails = 0;

    /* ---- Test 1: cnwow_inspect_binary_ex fast + malformed Mach-O rejection + local WoW binaries ---- */
    {
        cnwow_binary_info_t self_fast;
        char err[256] = {0};
        if (!cnwow_inspect_binary_ex(argv[0], false, &self_fast, err, sizeof(err)) || !self_fast.valid) {
            printf("  FAIL Test 1 self Mach-O inspect: %s\n", err);
            fails++;
        } else {
            printf("[Test 1.self] UUID=%s __DATA=[0x%llX..0x%llX)\n",
                   self_fast.uuid_str,
                   (unsigned long long)self_fast.data_rva_start,
                   (unsigned long long)self_fast.data_rva_end);
            /* Invalid task/base must fail cleanly */
            cnwow_binary_info_t bad_mem;
            if (cnwow_inspect_binary_from_task(mach_task_self(), 0, NULL, false, &bad_mem, err, sizeof(err))) {
                printf("  FAIL Test 1.mem base=0 unexpectedly succeeded\n");
                fails++;
            }

            /* Truncated / missing-UUID Mach-O MUST fail closed (#16) */
            {
                char bad_macho[160];
                snprintf(bad_macho, sizeof(bad_macho), "/tmp/cnwow-bad-macho-%d", (int)getpid());
                FILE *bf = fopen(bad_macho, "wb");
                if (bf) {
                    struct {
                        struct mach_header_64 mh;
                        struct segment_command_64 text_seg;
                        struct section_64 text_sect;
                        struct segment_command_64 data_seg;
                        struct load_command bad_lc;
                    } fake;
                    memset(&fake, 0, sizeof(fake));
                    fake.mh.magic = MH_MAGIC_64;
                    fake.mh.cputype = CPU_TYPE_ARM64;
                    fake.mh.ncmds = 3;
                    fake.mh.sizeofcmds = sizeof(fake.text_seg) + sizeof(fake.text_sect) +
                                         sizeof(fake.data_seg) + sizeof(fake.bad_lc);
                    fake.text_seg.cmd = LC_SEGMENT_64;
                    fake.text_seg.cmdsize = sizeof(fake.text_seg) + sizeof(fake.text_sect);
                    strcpy(fake.text_seg.segname, "__TEXT");
                    fake.text_seg.vmaddr = 0x100000000ULL;
                    fake.text_seg.vmsize = 0x4000ULL;
                    fake.text_seg.nsects = 1;
                    strcpy(fake.text_sect.sectname, "__text");
                    fake.text_sect.addr = 0x100000400ULL;
                    fake.text_sect.size = 0x100ULL;
                    fake.data_seg.cmd = LC_SEGMENT_64;
                    fake.data_seg.cmdsize = sizeof(fake.data_seg);
                    strcpy(fake.data_seg.segname, "__DATA");
                    fake.data_seg.vmaddr = 0x100004000ULL;
                    fake.data_seg.vmsize = 0x4000ULL;
                    fake.bad_lc.cmd = 0x99;
                    fake.bad_lc.cmdsize = 0x1000; /* overflows sizeofcmds */
                    fwrite(&fake, 1, sizeof(fake), bf);
                    fclose(bf);
                    cnwow_binary_info_t bad_info;
                    if (cnwow_inspect_binary_ex(bad_macho, false, &bad_info, err, sizeof(err))) {
                        printf("  FAIL Test 1.bad truncated load command unexpectedly succeeded\n");
                        fails++;
                    }
                    /* Valid cmdsizes but missing LC_UUID must also fail */
                    fake.mh.ncmds = 2;
                    fake.mh.sizeofcmds = sizeof(fake.text_seg) + sizeof(fake.text_sect) + sizeof(fake.data_seg);
                    bf = fopen(bad_macho, "wb");
                    if (bf) {
                        fwrite(&fake, 1, sizeof(fake.mh) + fake.mh.sizeofcmds, bf);
                        fclose(bf);
                        if (cnwow_inspect_binary_ex(bad_macho, false, &bad_info, err, sizeof(err))) {
                            printf("  FAIL Test 1.bad missing LC_UUID unexpectedly succeeded\n");
                            fails++;
                        }
                    }
                    /* Unaligned 64-bit load command (cmdsize=12 before LC_SEGMENT_64) MUST fail cleanly without UBSan misalignment */
                    {
                        uint8_t ubuf[256];
                        memset(ubuf, 0, sizeof(ubuf));
                        struct mach_header_64 umh;
                        memset(&umh, 0, sizeof(umh));
                        umh.magic = MH_MAGIC_64;
                        umh.cputype = CPU_TYPE_ARM64;
                        umh.ncmds = 2;
                        struct load_command ulc = { .cmd = 0x99, .cmdsize = 12 };
                        struct segment_command_64 useg;
                        memset(&useg, 0, sizeof(useg));
                        useg.cmd = LC_SEGMENT_64;
                        useg.cmdsize = sizeof(useg);
                        strcpy(useg.segname, "__TEXT");
                        useg.vmaddr = 0x100000000ULL;
                        useg.vmsize = 0x4000ULL;
                        umh.sizeofcmds = ulc.cmdsize + useg.cmdsize;
                        memcpy(ubuf, &umh, sizeof(umh));
                        memcpy(ubuf + sizeof(umh), &ulc, sizeof(ulc));
                        memcpy(ubuf + sizeof(umh) + 12, &useg, sizeof(useg));
                        bf = fopen(bad_macho, "wb");
                        if (bf) {
                            fwrite(ubuf, 1, sizeof(umh) + umh.sizeofcmds, bf);
                            fclose(bf);
                            if (cnwow_inspect_binary_ex(bad_macho, false, &bad_info, err, sizeof(err))) {
                                printf("  FAIL Test 1.bad unaligned cmdsize=12 unexpectedly succeeded\n");
                                fails++;
                            }
                        }
                    }
                    unlink(bad_macho);
                }
            }
        }

        const char *bins[2] = {
            "/Applications/World of Warcraft/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft",
            "/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft"
        };
        for (int i = 0; i < 2; i++) {
            if (access(bins[i], R_OK) != 0) {
                printf("[Test 1.%d] skipped (local WoW binary not installed)\n", i);
                continue;
            }
            cnwow_binary_info_t fast_info, full_info;
            double t0 = now_ms();
            bool ok_fast = cnwow_inspect_binary_ex(bins[i], false, &fast_info, err, sizeof(err));
            double t1 = now_ms();
            bool ok_full = cnwow_inspect_binary_ex(bins[i], true, &full_info, err, sizeof(err));
            double t2 = now_ms();
            printf("[Test 1.%d] fast=%.2fms (ok=%d, has_str=%d) | full=%.2fms (ok=%d, has_str=%d, str_rva=0x%llX) | UUID=%s\n",
                   i, t1 - t0, ok_fast, fast_info.has_override_str,
                   t2 - t1, ok_full, full_info.has_override_str,
                   (unsigned long long)full_info.override_str_rva, fast_info.uuid_str);
            if (!ok_fast || !ok_full || fast_info.has_override_str || !full_info.has_override_str ||
                fast_info.data_rva_start != full_info.data_rva_start ||
                fast_info.data_rva_end != full_info.data_rva_end) {
                printf("  FAIL Test 1.%d\n", i);
                fails++;
            }
        }
    }

    /* ---- Test 2: cnwow_read_wtf_value (BOM, mixed case, duplicate keys, unquoted, missing) ---- */
    {
        char tmpdir[128], wtfdir[160], wtffile[192], fake_exec[256];
        snprintf(tmpdir, sizeof(tmpdir), "/tmp/cnwow-wtf-test-%d", (int)getpid());
        snprintf(wtfdir, sizeof(wtfdir), "%s/WTF", tmpdir);
        snprintf(wtffile, sizeof(wtffile), "%s/Config.wtf", wtfdir);
        snprintf(fake_exec, sizeof(fake_exec), "%s/World of Warcraft.app/Contents/MacOS/World of Warcraft", tmpdir);

        mkdir(tmpdir, 0755);
        mkdir(wtfdir, 0755);
        FILE *fp = fopen(wtffile, "wb");
        const char *sample = "\xEF\xBB\xBFSET portal \"CN\"\r\n  set   PORTAL   \"US\" \r\nSET textLocale enUS\n";
        if (!fp) {
            fails++;
        } else {
            fwrite(sample, 1, strlen(sample), fp);
            fclose(fp);
            char portal[64] = {0}, loc[64] = {0}, missing[32] = {0};
            bool ps = cnwow_read_wtf_value(fake_exec, "portal", portal, sizeof(portal));
            bool ls = cnwow_read_wtf_value(fake_exec, "textLocale", loc, sizeof(loc));
            bool ms = cnwow_read_wtf_value(fake_exec, "nonExistentKey", missing, sizeof(missing));
            printf("[Test 2 Config.wtf] portal=%s(%d) textLocale=%s(%d) missing=%d\n", portal, ps, loc, ls, ms);
            if (!ps || strcmp(portal, "US") != 0 || !ls || strcmp(loc, "enUS") != 0 || ms) fails++;

            /* Invalid last occurrence (empty string or missing closing quote) MUST invalidate earlier CN */
            fp = fopen(wtffile, "wb");
            const char *empty_last = "SET portal \"CN\"\nSET portal \"\"\n";
            fwrite(empty_last, 1, strlen(empty_last), fp);
            fclose(fp);
            if (cnwow_read_wtf_value(fake_exec, "portal", portal, sizeof(portal)) || portal[0] != '\0') {
                printf("  FAIL Test 2 empty last portal did not clear earlier CN\n");
                fails++;
            }

            fp = fopen(wtffile, "wb");
            const char *unclosed = "SET portal \"CN\"\nSET portal \"US\n";
            fwrite(unclosed, 1, strlen(unclosed), fp);
            fclose(fp);
            if (cnwow_read_wtf_value_ex(fake_exec, "portal", portal, sizeof(portal)) != CNWOW_WTF_NOT_FOUND ||
                portal[0] != '\0') {
                printf("  FAIL Test 2 unterminated quoted portal did not fail closed\n");
                fails++;
            }

            /* Overlong >511-byte unrelated line MUST drain to '\n' so its tail cannot spoof SET portal */
            fp = fopen(wtffile, "wb");
            if (fp) {
                fprintf(fp, "SET portal \"CN\"\nSET longNote \"");
                for (int k = 0; k < 1024; k++) fputc('x', fp);
                fprintf(fp, "SET portal \"US\"\"\n# ");
                for (int k = 0; k < 600; k++) fputc('y', fp);
                fprintf(fp, "SET portal \"EU\"\nSET textLocale \"zhCN\"\n");
                fclose(fp);
                char lp[32] = {0}, ll[32] = {0};
                if (cnwow_read_wtf_value_ex(fake_exec, "portal", lp, sizeof(lp)) != CNWOW_WTF_OK ||
                    strcmp(lp, "CN") != 0 ||
                    cnwow_read_wtf_value_ex(fake_exec, "textLocale", ll, sizeof(ll)) != CNWOW_WTF_OK ||
                    strcmp(ll, "zhCN") != 0) {
                    printf("  FAIL Test 2 overlong unrelated line corrupted portal='%s' locale='%s'\n", lp, ll);
                    fails++;
                }
            }

            /* Valid long SET portal lines (>600 leading spaces & >600 inter-token spaces) MUST override earlier value */
            fp = fopen(wtffile, "wb");
            if (fp) {
                fprintf(fp, "SET portal \"CN\"\n");
                for (int k = 0; k < 600; k++) fputc(' ', fp);
                fprintf(fp, "SET");
                for (int k = 0; k < 600; k++) fputc('\t', fp);
                fprintf(fp, "portal");
                for (int k = 0; k < 600; k++) fputc(' ', fp);
                fprintf(fp, "\"US\"\n");
                fclose(fp);
                char lp[32] = {0};
                if (cnwow_read_wtf_value_ex(fake_exec, "portal", lp, sizeof(lp)) != CNWOW_WTF_OK ||
                    strcmp(lp, "US") != 0) {
                    printf("  FAIL Test 2 valid long SET portal line returned '%s' (expected 'US')\n", lp);
                    fails++;
                }
            }

            /* Valid long SET portal "CN" line (>600 leading spaces) MUST still parse cleanly */
            fp = fopen(wtffile, "wb");
            if (fp) {
                for (int k = 0; k < 600; k++) fputc(' ', fp);
                fprintf(fp, "SET portal \"CN\"");
                fclose(fp);
                char lp[32] = {0};
                if (cnwow_read_wtf_value_ex(fake_exec, "portal", lp, sizeof(lp)) != CNWOW_WTF_OK ||
                    strcmp(lp, "CN") != 0) {
                    printf("  FAIL Test 2 valid long CN line without trailing NL returned '%s'\n", lp);
                    fails++;
                }
            }

            /* Last SET portal declaration unparseable/overlong/unterminated/trailing-tokens MUST invalidate earlier CN (fail-closed) */
            for (int mode = 0; mode < 8; mode++) {
                fp = fopen(wtffile, "wb");
                if (fp) {
                    fprintf(fp, "SET portal \"CN\"\n");
                    if (mode == 0) {
                        for (int k = 0; k < 600; k++) fputc(' ', fp);
                        fprintf(fp, "SET portal \"UNTERMINATED\n");
                    } else if (mode == 1) {
                        fprintf(fp, "SET portal \"");
                        for (int k = 0; k < 200; k++) fputc('A', fp);
                        fprintf(fp, "\"\n");
                    } else if (mode == 2) {
                        fprintf(fp, "SET portal ");
                        for (int k = 0; k < 200; k++) fputc('B', fp);
                        fprintf(fp, "\n");
                    } else if (mode == 3) {
                        for (int k = 0; k < 600; k++) fputc(' ', fp);
                        fprintf(fp, "SET portal\n");
                    } else if (mode == 4) {
                        /* R7 P3 #15: extra quoted value on same SET line */
                        fprintf(fp, "SET portal \"CN\" \"US\"\n");
                    } else if (mode == 5) {
                        /* R7 P3 #15: extra unquoted value after quoted value */
                        fprintf(fp, "SET portal \"CN\" US\n");
                    } else if (mode == 6) {
                        /* R7 P3 #15: extra unquoted value after unquoted value */
                        fprintf(fp, "SET portal CN US\n");
                    } else {
                        /* R7 P3 #15: trailing non-whitespace immediately after closing quote */
                        fprintf(fp, "SET portal \"CN\"junk\n");
                    }
                    fclose(fp);
                    char lp[32] = {0};
                    cnwow_wtf_status_t bst = cnwow_read_wtf_value_ex(fake_exec, "portal", lp, sizeof(lp));
                    if (bst != CNWOW_WTF_NOT_FOUND || lp[0] != '\0') {
                        printf("  FAIL Test 2 unparseable last portal mode=%d leaked st=%d val='%s'\n",
                               mode, (int)bst, lp);
                        fails++;
                    }
                }
            }

            /* Valid trailing horizontal whitespace / CRLF MUST still succeed (R7 P3 #15) */
            {
                const char *valid_trails[] = {
                    "SET portal \"CN\"   \t \r\n",
                    "SET portal CN   \t\n",
                };
                for (int k = 0; k < 2; k++) {
                    fp = fopen(wtffile, "wb");
                    if (fp) {
                        fwrite(valid_trails[k], 1, strlen(valid_trails[k]), fp);
                        fclose(fp);
                        char lp[32] = {0};
                        if (cnwow_read_wtf_value_ex(fake_exec, "portal", lp, sizeof(lp)) != CNWOW_WTF_OK ||
                            strcmp(lp, "CN") != 0) {
                            printf("  FAIL Test 2 valid trailing whitespace case %d failed ('%s')\n", k, lp);
                            fails++;
                        }
                    }
                }
            }

            /* Caller output buffer too small for value MUST fail closed instead of truncating "CN_FAKE" -> "CN" */
            fp = fopen(wtffile, "wb");
            if (fp) {
                fprintf(fp, "SET portal \"CN_FAKE\"\n");
                fclose(fp);
                char tiny[3] = {0};
                if (cnwow_read_wtf_value_ex(fake_exec, "portal", tiny, sizeof(tiny)) != CNWOW_WTF_NOT_FOUND ||
                    tiny[0] != '\0') {
                    printf("  FAIL Test 2 small buffer truncated value to '%s'\n", tiny);
                    fails++;
                }
            }

            /* Mid-read stream I/O error (EIO / EPERM) after valid earlier entry MUST fail closed
             * (use an unrelated trailing line so syntax alone would NOT clear the earlier value!) */
            {
                const char *neutral_prefix = "SET sampleKey \"GOOD\"\nSET unrelatedKey \"partial";
                mock_io_stream_t m_eio = { neutral_prefix, strlen(neutral_prefix), 0, EIO };
                FILE *efp = funopen(&m_eio, mock_io_read, NULL, NULL, NULL);
                char val[32] = "SENTINEL";
                cnwow_wtf_status_t est = efp ? cnwow_read_wtf_value_fp(efp, "sampleKey", val, sizeof(val)) : CNWOW_WTF_OK;
                if (efp) fclose(efp);
                if (est != CNWOW_WTF_NOT_FOUND || val[0] != '\0') {
                    printf("  FAIL Test 2 mid-read EIO (neutral key) leaked st=%d val='%s'\n", (int)est, val);
                    fails++;
                }

                const char *portal_prefix = "SET portal \"CN\"\nSET unrelatedKey \"partial";
                mock_io_stream_t m_portal_eio = { portal_prefix, strlen(portal_prefix), 0, EIO };
                efp = funopen(&m_portal_eio, mock_io_read, NULL, NULL, NULL);
                strcpy(val, "SENTINEL");
                est = efp ? cnwow_read_wtf_value_fp(efp, "portal", val, sizeof(val)) : CNWOW_WTF_OK;
                if (efp) fclose(efp);
                if (est != CNWOW_WTF_NOT_FOUND || val[0] != '\0') {
                    printf("  FAIL Test 2 mid-read EIO (portal) leaked st=%d val='%s'\n", (int)est, val);
                    fails++;
                }

                /* Also test EIO right after newline (at byte 0 of line 2) */
                const char *after_nl = "SET portal \"CN\"\n";
                mock_io_stream_t m_after_nl = { after_nl, strlen(after_nl), 0, EIO };
                efp = funopen(&m_after_nl, mock_io_read, NULL, NULL, NULL);
                strcpy(val, "SENTINEL");
                est = efp ? cnwow_read_wtf_value_fp(efp, "portal", val, sizeof(val)) : CNWOW_WTF_OK;
                if (efp) fclose(efp);
                if (est != CNWOW_WTF_NOT_FOUND || val[0] != '\0') {
                    printf("  FAIL Test 2 EIO at line-2 start leaked st=%d val='%s'\n", (int)est, val);
                    fails++;
                }

                mock_io_stream_t m_portal_eperm = { portal_prefix, strlen(portal_prefix), 0, EPERM };
                efp = funopen(&m_portal_eperm, mock_io_read, NULL, NULL, NULL);
                strcpy(val, "SENTINEL");
                est = efp ? cnwow_read_wtf_value_fp(efp, "portal", val, sizeof(val)) : CNWOW_WTF_OK;
                if (efp) fclose(efp);
                if (est != CNWOW_WTF_PERM_DENIED || val[0] != '\0') {
                    printf("  FAIL Test 2 mid-read EPERM expected PERM_DENIED(2) & empty, got st=%d val='%s'\n", (int)est, val);
                    fails++;
                }

                const char *clean_ok = "SET sampleKey \"GOOD\"\nSET unrelatedKey \"ok\"\n";
                mock_io_stream_t m_ok = { clean_ok, strlen(clean_ok), 0, 0 };
                efp = funopen(&m_ok, mock_io_read, NULL, NULL, NULL);
                val[0] = '\0';
                est = efp ? cnwow_read_wtf_value_fp(efp, "sampleKey", val, sizeof(val)) : CNWOW_WTF_NOT_FOUND;
                if (efp) fclose(efp);
                if (est != CNWOW_WTF_OK || strcmp(val, "GOOD") != 0) {
                    printf("  FAIL Test 2 clean stream EOF failed st=%d val='%s'\n", (int)est, val);
                    fails++;
                }
            }

            /* Permission denied (EACCES/EPERM) MUST return CNWOW_WTF_PERM_DENIED instead of NOT_FOUND */
            if (geteuid() != 0) {
                chmod(wtffile, 0000);
                cnwow_wtf_status_t pst = cnwow_read_wtf_value_ex(fake_exec, "portal", portal, sizeof(portal));
                chmod(wtffile, 0644);
                if (pst != CNWOW_WTF_PERM_DENIED) {
                    printf("  FAIL Test 2 chmod 0000 expected PERM_DENIED(2), got %d\n", (int)pst);
                    fails++;
                }
            }
        }
        unlink(wtffile);
        /* Missing file MUST return CNWOW_WTF_NOT_FOUND */
        {
            char dummy[16] = {0};
            if (cnwow_read_wtf_value_ex(fake_exec, "portal", dummy, sizeof(dummy)) != CNWOW_WTF_NOT_FOUND) {
                printf("  FAIL Test 2 missing Config.wtf expected NOT_FOUND\n");
                fails++;
            }
        }
        rmdir(wtfdir);
        rmdir(tmpdir);

        /* Ancestor directory literally named "World of Warcraft.app" MUST use the LAST marker for both flavor & Config.wtf (#20) */
        {
            char rootd[160], decoy_app[200], retail_d[240], rwtf_d[260], rwtf_f[280], nested_exec[360];
            snprintf(rootd, sizeof(rootd), "/tmp/cnwow-nest-%d", (int)getpid());
            snprintf(decoy_app, sizeof(decoy_app), "%s/World of Warcraft.app", rootd);
            snprintf(retail_d, sizeof(retail_d), "%s/_retail_", decoy_app);
            snprintf(rwtf_d, sizeof(rwtf_d), "%s/WTF", retail_d);
            snprintf(rwtf_f, sizeof(rwtf_f), "%s/Config.wtf", rwtf_d);
            snprintf(nested_exec, sizeof(nested_exec), "%s/World of Warcraft.app/Contents/MacOS/World of Warcraft", retail_d);
            mkdir(rootd, 0755);
            mkdir(decoy_app, 0755);
            mkdir(retail_d, 0755);
            mkdir(rwtf_d, 0755);
            FILE *nf = fopen(rwtf_f, "wb");
            if (nf) {
                const char *cn = "SET portal \"CN\"\n";
                fwrite(cn, 1, strlen(cn), nf);
                fclose(nf);
            }
            char np[32] = {0};
            if (cnwow_flavor_from_path(nested_exec) != CNWOW_FLAVOR_RETAIL ||
                cnwow_read_wtf_value_ex(nested_exec, "portal", np, sizeof(np)) != CNWOW_WTF_OK ||
                strcmp(np, "CN") != 0) {
                printf("  FAIL Test 2 nested World of Warcraft.app path mismatch (portal=%s)\n", np);
                fails++;
            }
            unlink(rwtf_f);
            rmdir(rwtf_d);
            rmdir(retail_d);
            rmdir(decoy_app);
            rmdir(rootd);
        }

        /* Direct parent flavor classification (ancestor _retail_ must NOT spoof _classic_; APFS case-insensitive) */
        if (cnwow_flavor_from_path("/Volumes/_retail_/WoW/_classic_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_CLASSIC ||
            cnwow_flavor_from_path("/Volumes/_classic_/WoW/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_FOREVER ||
            cnwow_flavor_from_path("/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_RETAIL ||
            cnwow_flavor_from_path("/Volumes/SSD/WoW/_RETAIL_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_RETAIL ||
            cnwow_flavor_from_path("/Volumes/SSD/WoW/_Forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_FOREVER ||
            cnwow_flavor_from_path("/Volumes/SSD/WoW/_CLASSIC_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_CLASSIC) {
            printf("  FAIL Test 2 direct-parent / case-insensitive flavor check failed\n");
            fails++;
        }
    }

    /* ---- Test 3: cnwow_scan_processes reused buffer + non-negative return ---- */
    {
        cnwow_proc_t procs[16];
        bool bnet = false;
        int n0 = cnwow_scan_processes(procs, 16, &bnet);
        if (n0 < 0) {
            printf("  FAIL Test 3 initial scan returned %d\n", n0);
            fails++;
        }
        bool bnet_me = false, bnet_other = true;
        int n_me = cnwow_scan_processes_for_uid(procs, 16, &bnet_me, true, geteuid());
        if (n_me < 0) {
            printf("  FAIL Test 3 uid-filtered scan (self) returned %d\n", n_me);
            fails++;
        } else {
            for (int i = 0; i < n_me; i++) {
                if (procs[i].uid != geteuid()) {
                    printf("  FAIL Test 3 uid mismatch: got %u expected %u\n", (unsigned)procs[i].uid, (unsigned)geteuid());
                    fails++;
                }
            }
        }
        int n_other = cnwow_scan_processes_for_uid(procs, 16, &bnet_other, true, (uid_t)65534);
        if (n_other != 0 || bnet_other) {
            printf("  FAIL Test 3 uid-filtered scan (65534) returned n=%d bnet=%d\n", n_other, bnet_other);
            fails++;
        }
        struct rusage r0, r1;
        getrusage(RUSAGE_SELF, &r0);
        const int N = 100;
        for (int i = 0; i < N; i++) {
            if (cnwow_scan_processes(procs, 16, &bnet) < 0) fails++;
        }
        getrusage(RUSAGE_SELF, &r1);
        double cpu_ms = ((r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) + (r1.ru_stime.tv_sec - r0.ru_stime.tv_sec)) * 1000.0
                      + ((r1.ru_utime.tv_usec - r0.ru_utime.tv_usec) + (r1.ru_stime.tv_usec - r0.ru_stime.tv_usec)) / 1000.0;
        printf("[Test 3 Scan] %d scans = %.1fms CPU (%.3fms/call) | bnet=%d\n", N, cpu_ms, cpu_ms / N, bnet);
    }

    /* ---- Test 4: Retail DB2 Locale scanner (raw vs parsed separation + 4MB boundary + NEON 16B alignments) ---- */
    {
        const size_t REG_SZ = 4 * 1024 * 1024 + 65536;
        uint8_t *region = (uint8_t *)mmap(NULL, REG_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (region == MAP_FAILED) { perror("mmap"); return 1; }
        memset(region, 0xAA, REG_SZ);

        size_t off_p2 = (2 * 1024 * 1024) - 4;
        setup_raw_cde(region + off_p2, 6u);

        uint64_t reg_center = (uint64_t)(uintptr_t)(region + REG_SZ / 2);
        uint64_t reg_radius = (uint64_t)(REG_SZ / 2 + 4096);
        cnwow_retail_scan_t st;
        scan_test_regions(11, &reg_center, 1, reg_radius, &st);
        printf("[Test 4a Raw Only]     patched=%d raw_p=%d parsed_p=%d raw=%d parsed=%d wf=%d\n",
               st.patched, st.raw_patched, st.parsed_patched, st.raw_matched, st.parsed_matched, st.write_failed);
        if (st.patched != 0 || st.raw_patched != 0 || st.parsed_patched != 0 ||
            st.raw_matched != 1 || st.parsed_matched != 0 ||
            st.write_failed != 0 || read_u32(region + off_p2 + 4) != 6) {
            printf("  FAIL Test 4a!\n");
            fails++;
        }

        write_u32(region + off_p2 + 4, 6);

        /* Legacy <=12.1.5 5-byte pattern MUST be ignored (removed as too loose on 12.1.7+ heaps) */
        size_t off_legacy = 0x1000;
        region[off_legacy + 0] = 0x64;
        region[off_legacy + 1] = 0x62;
        region[off_legacy + 2] = 0x96;
        region[off_legacy + 3] = (uint8_t)(0x40 + 6 * 2);
        region[off_legacy + 4] = 0x01;

        /* Out-of-range (cur > 11) raw & parsed decoys MUST be rejected (neither counted nor modified) */
        size_t off_bad_raw = 0x1400;
        setup_raw_cde(region + off_bad_raw, 12u);

        size_t off_bad_parsed = 0x1800;
        write_u32(region + off_bad_parsed - 0x40, 6);
        write_u32(region + off_bad_parsed - 0x3C, 5);
        write_u32(region + off_bad_parsed + 0, 6);
        write_u32(region + off_bad_parsed + 4, 0x12345678u);
        write_u32(region + off_bad_parsed + 8, 0xFFFFFFFEu);
        write_u32(region + off_bad_parsed + 0x40, 8);
        write_u32(region + off_bad_parsed + 0x44, 4);

        /* Two valid 12.1.7+ parsed runtime copies: one normal, one crossing the 4MB slice boundary */
        size_t off_p3_a = 0x2000;
        write_u32(region + off_p3_a - 0x40, 6);
        write_u32(region + off_p3_a - 0x3C, 5);
        write_u32(region + off_p3_a + 0, 6);
        write_u32(region + off_p3_a + 4, 6);
        write_u32(region + off_p3_a + 8, 0xFFFFFFFEu);
        write_u32(region + off_p3_a + 0x40, 8);
        write_u32(region + off_p3_a + 0x44, 4);

        size_t boundary4 = 4 * 1024 * 1024;
        size_t off_pair65 = boundary4 - 0x40;
        size_t off_p3_b   = boundary4 + 0x20;
        size_t off_pair84 = boundary4 + 0x60;
        write_u32(region + off_pair65 + 0, 6);
        write_u32(region + off_pair65 + 4, 5);
        write_u32(region + off_p3_b + 0, 6);
        write_u32(region + off_p3_b + 4, 6);
        write_u32(region + off_p3_b + 8, 0xFFFFFFFEu);
        write_u32(region + off_pair84 + 0, 8);
        write_u32(region + off_pair84 + 4, 4);

        scan_test_regions(6, &reg_center, 1, reg_radius, &st);
        printf("[Test 4b Already Tgt]  patched=%d raw=%d parsed=%d pwf=%d\n",
               st.patched, st.raw_matched, st.parsed_matched, st.parsed_write_failed);
        if (st.patched != 0 || st.raw_matched != 1 || st.parsed_matched != 2 || st.parsed_write_failed != 0) {
            printf("  FAIL Test 4b!\n");
            fails++;
        }

        /* Also verify lower enum bound (cur=0 is valid 0..11) */
        write_u32(region + off_p3_a + 4, 0);

        size_t rss_before = get_rss_kb();
        scan_test_regions(11, &reg_center, 1, reg_radius, &st);
        size_t rss_after = get_rss_kb();
        printf("[Test 4c Retail 12.0]  patched=%d raw_p=%d parsed_p=%d raw=%d parsed=%d | RSS %zuKB -> %zuKB\n",
               st.patched, st.raw_patched, st.parsed_patched, st.raw_matched, st.parsed_matched, rss_before, rss_after);
        if (st.patched != 2 || st.raw_patched != 0 || st.parsed_patched != 2 ||
            st.raw_matched != 1 || st.parsed_matched != 2 ||
            st.parsed_write_failed != 0 ||
            read_u32(region + off_p2 + 4) != 6 ||
            read_u32(region + off_p3_a + 4) != 11 ||
            read_u32(region + off_p3_b + 4) != 11 ||
            region[off_legacy + 3] != (uint8_t)(0x40 + 6 * 2) ||
            read_u32(region + off_bad_raw + 4) != 12u ||
            read_u32(region + off_bad_parsed + 4) != 0x12345678u) {
            printf("  FAIL Test 4c!\n");
            fails++;
        }

        /* Confirm pass when all valid entries already at 11 (upper enum bound 11 <= 11) */
        scan_test_regions(11, &reg_center, 1, reg_radius, &st);
        if (st.patched != 0 || st.raw_patched != 0 || st.parsed_patched != 0 ||
            st.raw_matched != 1 || st.parsed_matched != 2 || st.write_failed != 0) {
            printf("  FAIL Test 4c confirm pass (patched=%d raw=%d parsed=%d wf=%d)!\n",
                   st.patched, st.raw_matched, st.parsed_matched, st.write_failed);
            fails++;
        }
        munmap(region, REG_SZ);

        /* 4d: NEON 16-byte alignment sweep (offsets 0..15) across 64MB */
        const size_t BIG_SZ = 64 * 1024 * 1024;
        uint8_t *big = (uint8_t *)mmap(NULL, BIG_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (big != MAP_FAILED) {
            memset(big, 0x11, BIG_SZ);
            for (int align = 0; align < 16; align++) {
                size_t base_off = (size_t)(align + 1) * 4096 + (size_t)align;
                setup_raw_cde(big + base_off, 6u);
            }
            uint64_t big_center = (uint64_t)(uintptr_t)(big + BIG_SZ / 2);
            uint64_t big_radius = (uint64_t)(BIG_SZ / 2 + 4096);
            double t0 = now_ms();
            scan_test_regions(11, &big_center, 1, big_radius, &st);
            double dt = now_ms() - t0;
            printf("[Test 4d NEON 64MB]    patched=%d raw=%d (exp 0/16) in %.1fms\n",
                   st.patched, st.raw_matched, dt);
            if (st.patched != 0 || st.raw_matched != 16) {
                printf("  FAIL Test 4d!\n");
                fails++;
            }
            munmap(big, BIG_SZ);
        }

        /* 4e: Focused near-t2 window scan (raw_addrs capture, merged overlapping windows,
         * clipped lower-edge BACK_OVL, and exclusion of entries outside radius) */
        const size_t NEAR_SZ = 32 * 1024 * 1024;
        uint8_t *near_reg = (uint8_t *)mmap(NULL, NEAR_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (near_reg == MAP_FAILED) { perror("mmap near_reg"); return 1; }
        memset(near_reg, 0x22, NEAR_SZ);

        const size_t t2_a = 8 * 1024 * 1024;
        const size_t t2_b = 9 * 1024 * 1024;
        setup_raw_cde(near_reg + t2_a, 6u);
        setup_raw_cde(near_reg + t2_b, 6u);

        uint64_t near_center = (uint64_t)(uintptr_t)(near_reg + NEAR_SZ / 2);
        uint64_t near_radius = (uint64_t)(NEAR_SZ / 2 + 4096);
        scan_test_regions(11, &near_center, 1, near_radius, &st);
        uint64_t exp_a = (uint64_t)(uintptr_t)(near_reg + t2_a + 4);
        uint64_t exp_b = (uint64_t)(uintptr_t)(near_reg + t2_b + 4);
        bool saw_a = false, saw_b = false;
        for (int k = 0; k < st.raw_addr_count; k++) {
            if (st.raw_addrs[k] == exp_a) saw_a = true;
            if (st.raw_addrs[k] == exp_b) saw_b = true;
        }
        if (st.raw_matched != 2 || st.raw_addr_count != 2 || !saw_a || !saw_b) {
            printf("  FAIL Test 4e raw_addrs capture (raw=%d n=%d saw_a=%d saw_b=%d)!\n",
                   st.raw_matched, st.raw_addr_count, saw_a, saw_b);
            fails++;
        }

        /* Spawn 3 runtime parsed entries after t2:
         *  - t3_mid at 8.5MB (inside BOTH overlapping +/-2MB windows -> must be counted ONCE!)
         *  - t3_edge at 6MB + 0x10 (PAIR_65 sits before the 6MB lower clip boundary -> tests BACK_OVL)
         *  - t3_far at 24MB (outside merged [6MB..11MB] window -> must NOT be touched by near scan) */
        const size_t t3_mid  = 8 * 1024 * 1024 + 512 * 1024;
        const size_t t3_edge = 6 * 1024 * 1024 + 0x10;
        const size_t t3_far  = 24 * 1024 * 1024;
        const size_t t3_offs[3] = { t3_mid, t3_edge, t3_far };
        for (int idx = 0; idx < 3; idx++) {
            size_t o = t3_offs[idx];
            write_u32(near_reg + o - 0x40, 6);
            write_u32(near_reg + o - 0x3C, 5);
            write_u32(near_reg + o + 0, 6);
            write_u32(near_reg + o + 4, 6);
            write_u32(near_reg + o + 8, 0xFFFFFFFEu);
            write_u32(near_reg + o + 0x40, 8);
            write_u32(near_reg + o + 0x44, 4);
        }

        double nt0 = now_ms();
        cnwow_retail_scan_t nst;
        cnwow_patch_retail_locale_near(getpid(), 11, st.raw_addrs, st.raw_addr_count,
                                       2ULL * 1024ULL * 1024ULL, &nst);
        double ndt = now_ms() - nt0;
        printf("[Test 4e Near-t2 5MB]  patched=%d raw=%d parsed=%d in %.1fms\n",
               nst.patched, nst.raw_matched, nst.parsed_matched, ndt);
        if (nst.patched != 2 || nst.raw_matched != 2 || nst.parsed_matched != 2 ||
            read_u32(near_reg + t3_mid + 4) != 11 ||
            read_u32(near_reg + t3_edge + 4) != 11 ||
            read_u32(near_reg + t3_far + 4) != 6) {
            printf("  FAIL Test 4e near scan (patched=%d raw=%d parsed=%d mid=%u edge=%u far=%u)!\n",
                   nst.patched, nst.raw_matched, nst.parsed_matched,
                   read_u32(near_reg + t3_mid + 4),
                   read_u32(near_reg + t3_edge + 4),
                   read_u32(near_reg + t3_far + 4));
            fails++;
        }
        munmap(near_reg, NEAR_SZ);

        /* 4f: Replay of live PID 6365 fragmented layout (B3 at +1184B > 0x100, B2 at +80B)
         * PLUS decoy standalone B1 without sibling clusters (must NEVER be touched!) */
        const size_t FRAG_SZ = 1 * 1024 * 1024;
        uint8_t *frag = (uint8_t *)mmap(NULL, FRAG_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (frag == MAP_FAILED) { perror("mmap frag"); return 1; }
        memset(frag, 0x33, FRAG_SZ);

        /* Decoy standalone B1 at 0x4000 (isolated, no B2/B3 anywhere within 16KB) */
        uint8_t *decoy_b1 = frag + 0x4000;
        setup_b1_table(decoy_b1, 3, 6);

        /* Real B1 at 0x40000, B2 at +80B, B3 at +1184B (0x4A0, count=6, cap=8) */
        uint8_t *real_b1 = frag + 0x40000;
        uint8_t *real_b2 = real_b1 + 80;
        uint8_t *real_b3 = real_b1 + 1184;
        setup_b1_table(real_b1, 3, 6);
        setup_b2_table(real_b2, true);
        setup_b3_table(real_b3);

        uint64_t frag_center = (uint64_t)(uintptr_t)(frag + FRAG_SZ / 2);
        uint64_t frag_radius = (uint64_t)(FRAG_SZ / 2 + 4096);
        scan_test_regions(11, &frag_center, 1, frag_radius, &st);
        printf("[Test 4f Frag +1184B]  patched=%d parsed=%d real=%u decoy=%u\n",
               st.patched, st.parsed_matched, read_u32(real_b1 + 28), read_u32(decoy_b1 + 28));
        if (st.patched != 1 || st.parsed_matched != 1 ||
            read_u32(real_b1 + 28) != 11 || read_u32(decoy_b1 + 28) != 6) {
            printf("  FAIL Test 4f (B2+B3)!\n");
            fails++;
        }

        /* Wipe B2 completely: B3 alone at +1184B must STILL match B1 */
        memset(real_b2, 0x33, 64);
        write_u32(real_b1 + 28, 6);
        scan_test_regions(11, &frag_center, 1, frag_radius, &st);
        if (st.patched != 1 || st.parsed_matched != 1 ||
            read_u32(real_b1 + 28) != 11 || read_u32(decoy_b1 + 28) != 6) {
            printf("  FAIL Test 4f (B3-only at +1184B)!\n");
            fails++;
        }
        munmap(frag, FRAG_SZ);

        /* 4g: Heap-distance-independent Locale.db2 descriptor array across 4 separate mmap regions,
         * plus corrupted descriptor rejection AND exact deduplication when both data & descriptor match */
        const size_t SEP_SZ = 64 * 1024;
        uint8_t *r_b1   = (uint8_t *)mmap(NULL, SEP_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        uint8_t *r_b2   = (uint8_t *)mmap(NULL, SEP_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        uint8_t *r_b3   = (uint8_t *)mmap(NULL, SEP_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        uint8_t *r_desc = (uint8_t *)mmap(NULL, SEP_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (r_b1 == MAP_FAILED || r_b2 == MAP_FAILED || r_b3 == MAP_FAILED || r_desc == MAP_FAILED) {
            perror("mmap sep");
            return 1;
        }
        memset(r_b1, 0x44, SEP_SZ);
        memset(r_b2, 0x44, SEP_SZ);
        memset(r_b3, 0x44, SEP_SZ);
        memset(r_desc, 0x44, SEP_SZ);

        uint8_t *sb1     = r_b1 + 0x1000;
        uint8_t *sb1_bad = r_b1 + 0x8000;
        uint8_t *sb2     = r_b2 + 0x2000;
        uint8_t *sb2_bad = r_b2 + 0x8000;
        uint8_t *sb3     = r_b3 + 0x3000;

        /* Test slot 7 (end of 8-slot table) to ensure non-slot-3 positions work too */
        setup_b1_table(sb1, 7, 6);
        setup_b1_table(sb1_bad, 3, 6);
        setup_b2_table(sb2, true);
        setup_b2_table(sb2_bad, false);
        setup_b3_table(sb3);

        /* Valid descriptor array (with non-zero float struct padding to verify 32-bit float check) */
        uint8_t *d_ok  = r_desc + 0x1008;
        uint8_t *d_bad = r_desc + 0x2008;
        setup_desc_array(d_ok,  (uint64_t)(uintptr_t)sb1,     (uint64_t)(uintptr_t)sb2,     (uint64_t)(uintptr_t)sb3, 0xCAFEBABEu);
        setup_desc_array(d_bad, (uint64_t)(uintptr_t)sb1_bad, (uint64_t)(uintptr_t)sb2_bad, (uint64_t)(uintptr_t)sb3, 0);

        uint64_t sep_centers[2] = {
            (uint64_t)(uintptr_t)(r_b1 + SEP_SZ / 2),
            (uint64_t)(uintptr_t)(r_desc + SEP_SZ / 2)
        };
        uint64_t sep_radius = (uint64_t)(SEP_SZ / 2 + 4096);
        scan_test_regions(11, sep_centers, 2, sep_radius, &st);
        printf("[Test 4g Desc CrossVM] patched=%d parsed=%d sb1=%u bad=%u\n",
               st.patched, st.parsed_matched, read_u32(sb1 + 60), read_u32(sb1_bad + 28));
        if (st.patched != 1 || st.parsed_matched != 1 ||
            read_u32(sb1 + 60) != 11 || read_u32(sb1_bad + 28) != 6) {
            printf("  FAIL Test 4g cross-VM descriptor match!\n");
            fails++;
        }

        /* Place B2 right next to sb1 as well, reset sb1=6: BOTH Matcher 2 AND Matcher 3 hit sb1,
         * MUST deduplicate to patched=1, parsed=1 (never double-counted!) */
        memcpy(sb1 + 80, sb2, 64);
        write_u32(sb1 + 60, 6);
        scan_test_regions(11, sep_centers, 2, sep_radius, &st);
        printf("[Test 4g Dedup]        patched=%d parsed=%d sb1=%u\n",
               st.patched, st.parsed_matched, read_u32(sb1 + 60));
        if (st.patched != 1 || st.parsed_matched != 1 || read_u32(sb1 + 60) != 11) {
            printf("  FAIL Test 4g deduplication!\n");
            fails++;
        }

        munmap(r_b1, SEP_SZ);
        munmap(r_b2, SEP_SZ);
        munmap(r_b3, SEP_SZ);
        munmap(r_desc, SEP_SZ);
    }

    /* ---- Test 5: Live Phase 1 (startup) + Phase 2 (login re-registration guard) via mach_vm_remap ---- */
    {
        cnwow_binary_info_t self_bin;
        char err[256] = {0};
        if (!cnwow_inspect_binary_ex(argv[0], false, &self_bin, err, sizeof(err))) {
            printf("  FAIL Test 5 inspect self (%s): %s\n", argv[0], err);
            fails++;
        } else {
            uint64_t self_base = 0;
            char m[32] = {0};
            if (!cnwow_get_main_base(mach_task_self(), &self_base, m, sizeof(m))) {
                printf("  FAIL Test 5 get_main_base\n");
                fails++;
            } else {
                uint64_t def_rva = (uint64_t)(uintptr_t)&g_fake_default_byte - self_base;
                uint64_t slot_rva = (uint64_t)(uintptr_t)&g_fake_cvar_slot - self_base;

                /* 5a: Valid inline "overrideArchive" CVar with (1.0f, 1) -> Phase 1 + Phase 2 both zero +0x14 */
                memset(&g_fake_cvar, 0, sizeof(g_fake_cvar));
                memcpy(g_fake_cvar.name, "overrideArchive", 16);
                atomic_store(&g_fake_default_byte, 0);
                atomic_store(&g_fake_cvar_slot, 0);
                atomic_store(&g_fake_cvar.fval, 0);
                atomic_store(&g_fake_cvar.val, 0);

                pthread_t sim;
                pthread_create(&sim, NULL, wow_sim_thread, NULL);

                volatile sig_atomic_t running = 1;
                phase1_test_ctx_t pctx;
                memset(&pctx, 0, sizeof(pctx));
                pctx.start_ms = now_ms();

                cnwow_pin_report_t rep;
                bool ok = cnwow_pin_uncensor_ex(
                    getpid(), &self_bin, def_rva, slot_rva,
                    3000, 1400, &running, test_on_phase1, &pctx, &rep
                );
                pthread_join(sim, NULL);

                uint8_t final_def = atomic_load(&g_fake_default_byte);
                uint32_t final_cvar = atomic_load(&g_fake_cvar.val);
                printf("[Test 5a Phase1+2]     ok=%d remap=%d | P1=%.0fms (saw=%llu, cvar=%d) | P2 late=%llu | def=%u cvar=%u\n",
                       ok, rep.used_remap, pctx.called_ms,
                       (unsigned long long)pctx.saw_nonzero, pctx.cvar_val,
                       (unsigned long long)rep.late_intercepts, final_def, final_cvar);
                if (!ok || !rep.used_remap || !pctx.called || pctx.called_ms > 1200.0 ||
                    pctx.saw_nonzero < 1 || pctx.cvar_val != 0 ||
                    rep.late_intercepts < 1 || final_def != 0 || final_cvar != 0) {
                    printf("  FAIL Test 5a!\n");
                    fails++;
                }

                /* 5b: Pointer-based name ("overrideArchive" via const char *) + (0.0f, 1) -> verified & zeroed */
                {
                    const char *kOvName = "overrideArchive";
                    memset(&g_fake_cvar, 0, sizeof(g_fake_cvar));
                    g_fake_cvar.name_ptr = (uint64_t)(uintptr_t)kOvName;
                    atomic_store(&g_fake_default_byte, 0);
                    atomic_store(&g_fake_cvar_slot, 0);
                    running = 1;
                    cvar_guard_sim_t cfg = {
                        .cptr = (uint64_t)(uintptr_t)&g_fake_cvar,
                        .fval_init = 0x00000000u,
                        .val_init = 1u,
                        .running_flag = NULL,
                        .stop_after_ms = 0
                    };
                    pthread_create(&sim, NULL, cvar_guard_sim_thread, &cfg);
                    bool ok_b = cnwow_pin_uncensor_ex(
                        getpid(), &self_bin, def_rva, slot_rva,
                        3000, 0, &running, NULL, NULL, &rep
                    );
                    pthread_join(sim, NULL);
                    uint32_t v_b = atomic_load(&g_fake_cvar.val);
                    printf("[Test 5b PtrName]      ok=%d cvar_after=%d final_val=%u\n", ok_b, rep.cvar_val_after, v_b);
                    if (!ok_b || rep.cvar_val_after != 0 || v_b != 0u) {
                        printf("  FAIL Test 5b!\n");
                        fails++;
                    }
                }

                /* 5c: Negative — wrong object ("otherCVar") MUST NOT overwrite +0x14 */
                {
                    memset(&g_fake_cvar, 0, sizeof(g_fake_cvar));
                    memcpy(g_fake_cvar.name, "otherCVar", 10);
                    atomic_store(&g_fake_default_byte, 0);
                    atomic_store(&g_fake_cvar_slot, 0);
                    running = 1;
                    cvar_guard_sim_t cfg = {
                        .cptr = (uint64_t)(uintptr_t)&g_fake_cvar,
                        .fval_init = 0x3F800000u,
                        .val_init = 1u,
                        .running_flag = &running,
                        .stop_after_ms = 200
                    };
                    pthread_create(&sim, NULL, cvar_guard_sim_thread, &cfg);
                    bool ok_c = cnwow_pin_uncensor_ex(
                        getpid(), &self_bin, def_rva, slot_rva,
                        3000, 0, &running, NULL, NULL, &rep
                    );
                    pthread_join(sim, NULL);
                    uint32_t v_c = atomic_load(&g_fake_cvar.val);
                    uint8_t d_c = atomic_load(&g_fake_default_byte);
                    printf("[Test 5c WrongObj]     ok=%d cvar_after=%d val=%u (exp 1) def=%u\n",
                           ok_c, rep.cvar_val_after, v_c, d_c);
                    if (!ok_c || rep.cvar_val_after != -1 || v_c != 1u || d_c != 0u) {
                        printf("  FAIL Test 5c!\n");
                        fails++;
                    }
                }

                /* 5d: Negative — Mach-O 64-bit pointer 0x00000001_07fe9250 at +0x10..+0x17 MUST NOT be corrupted */
                {
                    memset(&g_fake_cvar, 0, sizeof(g_fake_cvar));
                    memcpy(g_fake_cvar.name, "overrideArchive", 16);
                    atomic_store(&g_fake_default_byte, 0);
                    atomic_store(&g_fake_cvar_slot, 0);
                    running = 1;
                    cvar_guard_sim_t cfg = {
                        .cptr = (uint64_t)(uintptr_t)&g_fake_cvar,
                        .fval_init = 0x07FE9250u,
                        .val_init = 0x00000001u,
                        .running_flag = NULL,
                        .stop_after_ms = 0
                    };
                    pthread_create(&sim, NULL, cvar_guard_sim_thread, &cfg);
                    bool ok_d = cnwow_pin_uncensor_ex(
                        getpid(), &self_bin, def_rva, slot_rva,
                        3000, 0, &running, NULL, NULL, &rep
                    );
                    pthread_join(sim, NULL);
                    uint32_t lo_d = atomic_load(&g_fake_cvar.fval);
                    uint32_t hi_d = atomic_load(&g_fake_cvar.val);
                    printf("[Test 5d PtrAt+0x10]   ok=%d cvar_after=%d lo=0x%X hi=0x%X (exp untouched)\n",
                           ok_d, rep.cvar_val_after, lo_d, hi_d);
                    if (!ok_d || rep.cvar_val_after != -1 || lo_d != 0x07FE9250u || hi_d != 1u) {
                        printf("  FAIL Test 5d!\n");
                        fails++;
                    }
                }

                /* 5e: Negative — non-boolean int 0x12345678 at +0x14 MUST NOT be overwritten */
                {
                    memset(&g_fake_cvar, 0, sizeof(g_fake_cvar));
                    memcpy(g_fake_cvar.name, "overrideArchive", 16);
                    atomic_store(&g_fake_default_byte, 0);
                    atomic_store(&g_fake_cvar_slot, 0);
                    running = 1;
                    cvar_guard_sim_t cfg = {
                        .cptr = (uint64_t)(uintptr_t)&g_fake_cvar,
                        .fval_init = 0x00000000u,
                        .val_init = 0x12345678u,
                        .running_flag = NULL,
                        .stop_after_ms = 0
                    };
                    pthread_create(&sim, NULL, cvar_guard_sim_thread, &cfg);
                    bool ok_e = cnwow_pin_uncensor_ex(
                        getpid(), &self_bin, def_rva, slot_rva,
                        3000, 0, &running, NULL, NULL, &rep
                    );
                    pthread_join(sim, NULL);
                    uint32_t v_e = atomic_load(&g_fake_cvar.val);
                    printf("[Test 5e NonBoolVal]   ok=%d cvar_after=%d val=0x%X (exp 0x12345678)\n",
                           ok_e, rep.cvar_val_after, v_e);
                    if (!ok_e || rep.cvar_val_after != -1 || v_e != 0x12345678u) {
                        printf("  FAIL Test 5e!\n");
                        fails++;
                    }
                }

                /* 5f: Page-boundary guard page — CVar placed 256B before PROT_NONE page MUST still verify & zero */
                {
                    size_t psz = (size_t)getpagesize();
                    uint8_t *pages = (uint8_t *)mmap(NULL, psz * 2, PROT_READ | PROT_WRITE,
                                                     MAP_PRIVATE | MAP_ANON, -1, 0);
                    if (pages == MAP_FAILED) {
                        perror("mmap 5f");
                        fails++;
                    } else {
                        mprotect(pages + psz, psz, PROT_NONE);
                        fake_cvar_t *edge_cvar = (fake_cvar_t *)(pages + psz - 256);
                        memset(edge_cvar, 0, sizeof(*edge_cvar));
                        memcpy(edge_cvar->name, "overrideArchive", 16);
                        atomic_store(&g_fake_default_byte, 0);
                        atomic_store(&g_fake_cvar_slot, 0);
                        running = 1;
                        cvar_guard_sim_t cfg = {
                            .cptr = (uint64_t)(uintptr_t)edge_cvar,
                            .fval_init = 0x3F800000u,
                            .val_init = 1u,
                            .running_flag = NULL,
                            .stop_after_ms = 0
                        };
                        pthread_create(&sim, NULL, cvar_guard_sim_thread, &cfg);
                        bool ok_f = cnwow_pin_uncensor_ex(
                            getpid(), &self_bin, def_rva, slot_rva,
                            3000, 0, &running, NULL, NULL, &rep
                        );
                        pthread_join(sim, NULL);
                        uint32_t v_f = atomic_load(&edge_cvar->val);
                        printf("[Test 5f PageEdge]     ok=%d cvar_after=%d val=%u (exp 0)\n",
                               ok_f, rep.cvar_val_after, v_f);
                        if (!ok_f || rep.cvar_val_after != 0 || v_f != 0u) {
                            printf("  FAIL Test 5f!\n");
                            fails++;
                        }
                        munmap(pages, psz * 2);
                    }

                    /* 5g (R6 P1 #2 & P2 #5): Running Mach-O UUID mismatch & stale start_time_us MUST abort BEFORE any write! */
                    {
                        cnwow_binary_info_t wrong_uuid_bin = self_bin;
                        snprintf(wrong_uuid_bin.uuid_str, sizeof(wrong_uuid_bin.uuid_str),
                                 "00112233-4455-6677-8899-AABBCCDDEEFF");
                        atomic_store(&g_fake_default_byte, 1);
                        atomic_store(&g_fake_cvar_slot, 0);
                        running = 1;
                        bool ok_mismatch = cnwow_pin_uncensor_ex(
                            getpid(), &wrong_uuid_bin, def_rva, slot_rva,
                            400, 0, &running, NULL, NULL, &rep
                        );
                        if (ok_mismatch || rep.writes_ok != 0 || atomic_load(&g_fake_default_byte) != 1 ||
                            rep.identity_fail != CNWOW_ID_FAIL_MISMATCH) {
                            printf("  FAIL Test 5g UUID mismatch must not write (ok=%d writes=%llu byte=%u id_fail=%d)!\n",
                                   ok_mismatch, (unsigned long long)rep.writes_ok,
                                   (unsigned)atomic_load(&g_fake_default_byte), (int)rep.identity_fail);
                            fails++;
                        }

                        cnwow_binary_info_t wrong_full = self_bin;
                        wrong_full.has_override_str = true;
                        wrong_full.override_str_rva = wrong_full.text_sect_rva;
                        snprintf(wrong_full.uuid_str, sizeof(wrong_full.uuid_str),
                                 "00112233-4455-6677-8899-AABBCCDDEEFF");
                        cnwow_calibration_t cal_mm;
                        if (cnwow_auto_calibrate(mach_task_self(), self_base, &wrong_full, &cal_mm) ||
                            cal_mm.found || !cal_mm.terminal_error ||
                            cal_mm.identity_fail != CNWOW_ID_FAIL_MISMATCH) {
                            printf("  FAIL Test 5g auto_calibrate must reject mismatched running UUID!\n");
                            fails++;
                        }

                        /* Stale start_time_us on valid UUID MUST also abort before writing */
                        bool ok_stale = cnwow_pin_uncensor_inst_ex(
                            getpid(), 1ULL, &self_bin, def_rva, slot_rva,
                            400, 0, &running, NULL, NULL, &rep
                        );
                        if (ok_stale || rep.writes_ok != 0 || atomic_load(&g_fake_default_byte) != 1 ||
                            rep.identity_fail != CNWOW_ID_FAIL_MISMATCH) {
                            printf("  FAIL Test 5g stale start_time_us must not write!\n");
                            fails++;
                        }

                        /* Finding 02b: task_for_pid failure on a LIVE same-instance non-attachable process
                         * (forked Apple-signed /bin/sleep child as non-root) MUST classify as
                         * CNWOW_ID_FAIL_UNREADABLE (matching uncached path), whereas wrong start_time_us
                         * classifies as CNWOW_ID_FAIL_MISMATCH. Explicitly logs ran/skipped. */
                        const char *live_02b_status = "skipped";
                        if (geteuid() != 0) {
                            pid_t spid = fork();
                            if (spid == 0) {
                                execl("/bin/sleep", "sleep", "5", (char *)NULL);
                                _exit(127);
                            }
                            if (spid > 0) {
                                uint64_t sstart = 0;
                                char spath[PROC_PIDPATHINFO_MAXSIZE] = {0};
                                for (int wi = 0; wi < 100; wi++) {
                                    struct proc_bsdinfo binfo;
                                    if (proc_pidpath(spid, spath, sizeof(spath)) > 0 &&
                                        strstr(spath, "/sleep") != NULL &&
                                        proc_pidinfo(spid, PROC_PIDTBSDINFO, 0, &binfo, (int)sizeof(binfo)) == (int)sizeof(binfo)) {
                                        sstart = (uint64_t)binfo.pbi_start_tvsec * 1000000ULL + (uint64_t)binfo.pbi_start_tvusec;
                                        break;
                                    }
                                    usleep(10000);
                                }
                                if (sstart != 0 && cnwow_verify_proc_start_us(spid, sstart)) {
                                    cnwow_pin_report_t rep_s;
                                    bool ok_s = cnwow_pin_uncensor_inst_ex(
                                        spid, sstart, &self_bin, def_rva, slot_rva,
                                        400, 0, &running, NULL, NULL, &rep_s
                                    );
                                    live_02b_status = "ran";
                                    if (ok_s || rep_s.last_kr == KERN_SUCCESS ||
                                        rep_s.identity_fail != CNWOW_ID_FAIL_UNREADABLE) {
                                        printf("  FAIL Test 5g 02b live task_for_pid fail must report UNREADABLE (ok=%d kr=%d id_fail=%d)!\n",
                                               ok_s, (int)rep_s.last_kr, (int)rep_s.identity_fail);
                                        fails++;
                                    }
                                }
                                kill(spid, SIGKILL);
                                (void)waitpid(spid, NULL, 0);
                            }
                        }

                        cnwow_retail_scan_t rstats_stale;
                        int rp_stale = cnwow_patch_retail_locale_ex(getpid(), 1ULL, 11, &rstats_stale);
                        uint64_t dummy_center = self_base;
                        int rpn_stale = cnwow_patch_retail_locale_near_ex(getpid(), 1ULL, 11, &dummy_center, 1, 0x10000ULL, &rstats_stale);
                        if (rp_stale != 0 || rpn_stale != 0 || rstats_stale.patched != 0) {
                            printf("  FAIL Test 5g stale start_time_us retail patch must not scan/write!\n");
                            fails++;
                        }
                        printf("[Test 5g Identity+Start] uuid_mismatch_writes=%llu stale_writes=%llu (exp 0) 02b_live_attach=%s\n",
                               (unsigned long long)rep.writes_ok, (unsigned long long)rstats_stale.patched, live_02b_status);
                    }

                    /* 5h (R7 P2 #7): Pointer-slot width, alignment & overflow validation shared across atomic & VM readback */
                    {
                        cnwow_binary_info_t bchk;
                        memset(&bchk, 0, sizeof(bchk));
                        bchk.valid = true;
                        bchk.data_rva_start = 0x10000ULL;
                        bchk.data_rva_end   = 0x20000ULL;

                        if (cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, 0ULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, 0x10004ULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000004ULL, &bchk, 0x10008ULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, 0x1FFFCULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, UINT64_MAX - 4ULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(UINT64_MAX - 0x1000ULL, &bchk, 0x10000ULL) != 0ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, 0x10008ULL) != 0x100010008ULL ||
                            cnwow_resolve_cvar_slot_addr(0x100000000ULL, &bchk, 0x1FFF8ULL) != 0x10001FFF8ULL) {
                            printf("  FAIL Test 5h cnwow_resolve_cvar_slot_addr bounds/alignment/overflow!\n");
                            fails++;
                        }

                        /* Live pin with misaligned cvar_ptr_rva MUST ignore slot for BOTH atomic loop & final readback */
                        atomic_store(&g_fake_default_byte, 1);
                        atomic_store(&g_fake_cvar_slot, 0);
                        running = 1;
                        bool ok_mis = cnwow_pin_uncensor_ex(
                            getpid(), &self_bin, def_rva, slot_rva + 4ULL,
                            150, 0, &running, NULL, NULL, &rep
                        );
                        if (!ok_mis || rep.cvar_val_after != -1 || atomic_load(&g_fake_default_byte) != 0) {
                            printf("  FAIL Test 5h misaligned cvar_ptr_rva live guard (ok=%d cvar_after=%d)!\n",
                                   ok_mis, rep.cvar_val_after);
                            fails++;
                        }
                        printf("[Test 5h SlotAlign]    ok=%d cvar_after=%d (exp -1)\n", ok_mis, rep.cvar_val_after);
                    }
                }
            }
        }
    }

    /* ---- Test 6: ARM64 CVarBool ctor + interprocedural Base::Base object-identity proof ---- */
    {
        uint32_t t6a[] = { 0x39032002u, 0xd65f03c0u };
        uint32_t r6a = cnwow_ctor_find_default_field(t6a, 2);

        uint32_t t6b[] = { 0xaa0003f4u, 0x2a0203f3u, 0x94000010u, 0x3901029fu, 0x39032293u, 0xd65f03c0u };
        uint32_t r6b = cnwow_ctor_find_default_field(t6b, 6);

        uint32_t t6c[] = { 0x3900c01fu, 0x39032004u, 0xd65f03c0u };
        uint32_t r6c = cnwow_ctor_find_default_field(t6c, 3);

        uint32_t t6d[] = { 0xd503201fu, 0xd65f03c0u, 0x39032002u };
        uint32_t r6d = cnwow_ctor_find_default_field(t6d, 3);

        uint32_t t6e[] = { 0xaa0003f4u, 0x2a0203f3u, 0xb9400033u, 0x39020293u, 0xd65f03c0u };
        uint32_t r6e = cnwow_ctor_find_default_field(t6e, 5);

        /* Clobbered base register X0 or clobbered arg register (incl. LDADD/CAS/unknown) MUST return 0 */
        uint32_t t6f_movx0[]     = { 0xaa0803e0u, 0x39032002u, 0xd65f03c0u }; /* MOV X0, X8; STRB W2, [X0, #0xC8] */
        uint32_t t6f_addx0[]     = { 0x91004000u, 0x39032002u, 0xd65f03c0u }; /* ADD X0, X0, #0x10; STRB W2, [X0, #0xC8] */
        uint32_t t6f_ldrx0[]     = { 0xf9400020u, 0x39032002u, 0xd65f03c0u }; /* LDR X0, [X1]; STRB W2, [X0, #0xC8] */
        uint32_t t6f_ldpx0[]     = { 0xa9400500u, 0x39032002u, 0xd65f03c0u }; /* LDP X0, X1, [X8]; STRB W2, [X0, #0xC8] */
        uint32_t t6f_bl[]        = { 0x94000010u, 0x39032002u, 0xd65f03c0u }; /* BL +0x40; STRB W2, [X0, #0xC8] */
        uint32_t t6f_movzw4[]    = { 0x52800024u, 0x39032004u, 0xd65f03c0u }; /* MOVZ W4, #1; STRB W4, [X0, #0xC8] */
        uint32_t t6f_movzw2[]    = { 0x52800022u, 0x39032002u, 0xd65f03c0u }; /* MOVZ W2, #1; STRB W2, [X0, #0xC8] */
        uint32_t t6f_bl_clobx0[] = { 0xaa0203f3u, 0xaa0803e0u, 0x94000010u, 0x39032013u, 0xd65f03c0u };
        uint32_t t6f_bl2[]       = { 0xaa0203f3u, 0x94000010u, 0x94000020u, 0x39032013u, 0xd65f03c0u };
        uint32_t t6f_blr[]       = { 0xaa0203f3u, 0xd63f0100u, 0x39032013u, 0xd65f03c0u };
        uint32_t t6f_ldadd_x0[]  = { 0xf8280120u, 0x39032002u, 0xd65f03c0u }; /* LDADD X8, X0, [X9]; STRB W2, [X0, #0xC8] */
        uint32_t t6f_udf_x0[]    = { 0x00000000u, 0x39032002u, 0xd65f03c0u }; /* UDF #0 (unknown -> fail closed) */
        uint32_t r6f_bad =
            cnwow_ctor_find_default_field(t6f_movx0, 3) |
            cnwow_ctor_find_default_field(t6f_addx0, 3) |
            cnwow_ctor_find_default_field(t6f_ldrx0, 3) |
            cnwow_ctor_find_default_field(t6f_ldpx0, 3) |
            cnwow_ctor_find_default_field(t6f_bl, 3) |
            cnwow_ctor_find_default_field(t6f_movzw4, 3) |
            cnwow_ctor_find_default_field(t6f_movzw2, 3) |
            cnwow_ctor_find_default_field(t6f_bl_clobx0, 5) |
            cnwow_ctor_find_default_field(t6f_bl2, 5) |
            cnwow_ctor_find_default_field(t6f_blr, 4) |
            cnwow_ctor_find_default_field(t6f_ldadd_x0, 3) |
            cnwow_ctor_find_default_field(t6f_udf_x0, 3);

        /* Valid bool normalization (AND W8, W2, #1 and UXTB W8, W2) preserves provenance */
        uint32_t t6g_and[]  = { 0x12000048u, 0x39032008u, 0xd65f03c0u };
        uint32_t t6g_uxtb[] = { 0x53001c48u, 0x39032008u, 0xd65f03c0u };
        uint32_t r6g_and  = cnwow_ctor_find_default_field(t6g_and, 3);
        uint32_t r6g_uxtb = cnwow_ctor_find_default_field(t6g_uxtb, 3);

        /* Live Retail 12.1.7.71319 (UUID 511EEEFB) CVarBool::CVarBool @0xBBFA8 + Base::Base @0xB6874 */
        static const uint32_t k_retail_ctor[] = {
            0xd100c3ffu, 0xa9014ff4u, 0xa9027bfdu, 0x910083fdu,
            0xaa0603e8u, 0xaa0303e6u, 0xaa0203f3u, 0xaa0003f4u,
            0xf90003e7u, 0xd2800003u, 0xaa0803e7u, 0x97ffea28u,
            0x39032013u, 0xd001c388u, 0x910f0108u, 0xf9000008u,
            0x97ffff4bu, 0xaa0003e1u, 0xaa1403e0u, 0x97ffe9e9u,
            0xaa1403e0u, 0xa9427bfdu, 0xa9414ff4u, 0x9100c3ffu,
            0xd65f03c0u
        };
        static const uint32_t k_retail_base[] = {
            0xd10203ffu, 0xa90367fau, 0xa9045ff8u, 0xa90557f6u, 0xa9064ff4u, 0xa9077bfdu, 0x9101c3fdu, 0xaa0703f6u,
            0xaa0603f8u, 0xaa0503f7u, 0xaa0303f4u, 0xaa0203f5u, 0xaa0003f3u, 0xd001c2c8u, 0xf941f508u, 0xf9400108u,
            0xf90017e8u, 0xa900fc1fu, 0xd001c3a8u, 0x91360108u, 0x3203009au, 0xf9000008u, 0xb40002a1u, 0xd28464a8u,
            0xf2b08448u, 0xf2d39c88u, 0xf2f97e48u, 0x3940002bu, 0x3400024bu, 0x52800029u, 0xd280366au, 0xf2c0200au,
            0x13001d6bu, 0x5101056cu, 0x1100816du, 0x7100699fu, 0x1a8b31abu, 0xca0b0108u, 0x9b0a7d08u, 0x3869682bu,
            0x91000529u, 0x35fffeebu, 0x14000004u, 0xd2800008u, 0x90019181u, 0x911d6021u, 0xa9018668u, 0xaa0103e0u,
            0x94c88f85u, 0xaa1303e8u, 0x38058d1fu, 0xaa1303f9u, 0xf8040f28u, 0xa93ee320u, 0x293f5f3au, 0xb001a628u,
            0x3dc2e900u, 0x3c808320u, 0xb4000236u, 0xf9400bb7u, 0xd0fffe08u, 0x9139a108u, 0xd0fffe09u, 0x9139d129u,
            0xa9072668u, 0x52800300u, 0x52800101u, 0x52800122u, 0xd2800003u, 0x128000a4u, 0x52800005u, 0x94b2b7e4u,
            0xa9005c16u, 0xf9004260u, 0x14000004u, 0xb0fffca8u, 0x912ff108u, 0xa907227fu, 0x7901227fu, 0x2a1503e8u,
            0xf90003e8u, 0x900191a1u, 0x913d8021u, 0xaa1903e0u, 0x97fde5eeu, 0xaa1303e8u, 0x380b8d1fu, 0xa93e211fu,
            0x9001a609u, 0x3dc1ed20u, 0x3c9f0100u, 0xb40004d4u, 0xb9400688u, 0x29472a69u, 0x2a080128u, 0x32020108u,
            0xb9003a68u, 0x7100155fu, 0x54000061u, 0xb9400a88u, 0xb9003e68u, 0x91004289u, 0xf9400a8au, 0xf900066au,
            0xaa0a03e8u, 0xc8a8fd33u, 0xeb0a011fu, 0x54000100u, 0xaa0803e9u, 0xf9000668u, 0x9100428au, 0xc8a9fd53u,
            0xeb08013fu, 0xaa0903e8u, 0x54ffff61u, 0x39400288u, 0x340001a8u, 0xb0fffca8u, 0x912ff108u, 0xa900a3ffu,
            0x910023f4u, 0x910023e1u, 0xaa1303e0u, 0x97fffe6du, 0xf9400be8u, 0x91004280u, 0xd2800001u, 0x52800002u,
            0xd63f0100u, 0xf94017e8u, 0xd001c2c9u, 0xf941f529u, 0xf9400129u, 0xeb08013fu, 0x54000121u, 0xaa1303e0u,
            0xa9477bfdu, 0xa9464ff4u, 0xa94557f6u, 0xa9445ff8u, 0xa94367fau, 0x910203ffu, 0xd65f03c0u,
            0x94c88000u /* cold BL ___stack_chk_fail at ret_idx + 1 */
        };

        /* Live Forever 1.60.1.71346 (UUID 5289A0CD) CVarBool::CVarBool @0xBB208 + Base::Base @0xB5AE4 */
        static const uint32_t k_forever_ctor[] = {
            0xd100c3ffu, 0xa9014ff4u, 0xa9027bfdu, 0x910083fdu,
            0xaa0603e8u, 0xaa0303e6u, 0xaa0203f3u, 0xaa0003f4u,
            0xf90003e7u, 0xd2800003u, 0xaa0803e7u, 0x97ffea2cu,
            0x39032013u, 0xd001c1c8u, 0x91094108u, 0xf9000008u,
            0x97ffff4bu, 0xaa0003e1u, 0xaa1403e0u, 0x97ffe9edu,
            0xaa1403e0u, 0xa9427bfdu, 0xa9414ff4u, 0x9100c3ffu,
            0xd65f03c0u
        };
        static const uint32_t k_forever_base[] = {
            0xd10203ffu, 0xa90367fau, 0xa9045ff8u, 0xa90557f6u, 0xa9064ff4u, 0xa9077bfdu, 0x9101c3fdu, 0xaa0703f6u,
            0xaa0603f8u, 0xaa0503f7u, 0xaa0303f4u, 0xaa0203f5u, 0xaa0003f3u, 0xf001c108u, 0xf941f508u, 0xf9400108u,
            0xf90017e8u, 0xa900fc1fu, 0xf001c1e8u, 0x9130c108u, 0x3203009au, 0xf9000008u, 0xb40002a1u, 0xd28464a8u,
            0xf2b08448u, 0xf2d39c88u, 0xf2f97e48u, 0x3940002bu, 0x3400024bu, 0x52800029u, 0xd280366au, 0xf2c0200au,
            0x13001d6bu, 0x5101056cu, 0x1100816du, 0x7100699fu, 0x1a8b31abu, 0xca0b0108u, 0x9b0a7d08u, 0x3869682bu,
            0x91000529u, 0x35fffeebu, 0x14000004u, 0xd2800008u, 0xb0018fa1u, 0x91235421u, 0xa9018668u, 0xaa0103e0u,
            0x94c7a31fu, 0xaa1303e8u, 0x38058d1fu, 0xaa1303f9u, 0xf8040f28u, 0xa93ee320u, 0x293f5f3au, 0xf001a468u,
            0x3dc11100u, 0x3c808320u, 0xb4000236u, 0xf9400bb7u, 0xf0fffe08u, 0x911b0108u, 0xf0fffe09u, 0x911b3129u,
            0xa9072668u, 0x52800300u, 0x52800101u, 0x52800122u, 0xd2800003u, 0x128000a4u, 0x52800005u, 0x94b0ab8eu,
            0xa9005c16u, 0xf9004260u, 0x14000004u, 0xf0fffca8u, 0x91215108u, 0xa907227fu, 0x7901227fu, 0x2a1503e8u,
            0xf90003e8u, 0xb0018fc1u, 0x913ae821u, 0xaa1903e0u, 0x97fdea75u, 0xaa1303e8u, 0x380b8d1fu, 0xa93e211fu,
            0xd001a449u, 0x3dc01520u, 0x3c9f0100u, 0xb40004d4u, 0xb9400688u, 0x29472a69u, 0x2a080128u, 0x32020108u,
            0xb9003a68u, 0x7100155fu, 0x54000061u, 0xb9400a88u, 0xb9003e68u, 0x91004289u, 0xf9400a8au, 0xf900066au,
            0xaa0a03e8u, 0xc8a8fd33u, 0xeb0a011fu, 0x54000100u, 0xaa0803e9u, 0xf9000668u, 0x9100428au, 0xc8a9fd53u,
            0xeb08013fu, 0xaa0903e8u, 0x54ffff61u, 0x39400288u, 0x340001a8u, 0xf0fffca8u, 0x91215108u, 0xa900a3ffu,
            0x910023f4u, 0x910023e1u, 0xaa1303e0u, 0x97fffe6du, 0xf9400be8u, 0x91004280u, 0xd2800001u, 0x52800002u,
            0xd63f0100u, 0xf94017e8u, 0xf001c109u, 0xf941f529u, 0xf9400129u, 0xeb08013fu, 0x54000121u, 0xaa1303e0u,
            0xa9477bfdu, 0xa9464ff4u, 0xa94557f6u, 0xa9445ff8u, 0xa94367fau, 0x910203ffu, 0xd65f03c0u,
            0x94c7a000u /* cold BL ___stack_chk_fail at ret_idx + 1 */
        };

        /* Real WoW Retail custom ___stack_chk_fail @0x4000..0x4024: straight-line setup + BL + BRK #1 */
        static const uint32_t k_wow_noreturn_trap[] = {
            0xa9bf7bfdu, 0x910003fdu, 0xd0019703u, 0x911cfc63u,
            0x528010c0u, 0x72b0a200u, 0xd2800001u, 0x52800002u,
            0x94b5672cu, 0xd4200020u /* BRK #1 */
        };
        int n_trap      = (int)(sizeof(k_wow_noreturn_trap) / sizeof(k_wow_noreturn_trap[0]));
        int n_ret_ctor  = (int)(sizeof(k_retail_ctor) / sizeof(k_retail_ctor[0]));
        int n_ret_base  = (int)(sizeof(k_retail_base) / sizeof(k_retail_base[0]));
        int n_for_ctor  = (int)(sizeof(k_forever_ctor) / sizeof(k_forever_ctor[0]));
        int n_for_base  = (int)(sizeof(k_forever_base) / sizeof(k_forever_base[0]));

        /* Without callee proof OR without noreturn proof for cold BL target, post-BL X0 MUST fail closed (0/false)! */
        uint32_t r6h_no_callee = cnwow_ctor_find_default_field(k_retail_ctor, n_ret_ctor);
        uint64_t cold_rva_ret = 0, cold_rva_for = 0;
        bool r6h_ret_no_cold   = cnwow_callee_returns_arg0_ex(k_retail_base, n_ret_base, 0xB6874ULL, NULL, 0, &cold_rva_ret);
        bool r6h_for_no_cold   = cnwow_callee_returns_arg0_ex(k_forever_base, n_for_base, 0xB5AE4ULL, NULL, 0, &cold_rva_for);
        bool r6h_ret_callee    = cnwow_callee_returns_arg0_ex(k_retail_base, n_ret_base, 0xB6874ULL,
                                                              k_wow_noreturn_trap, n_trap, NULL);
        bool r6h_for_callee    = cnwow_callee_returns_arg0_ex(k_forever_base, n_for_base, 0xB5AE4ULL,
                                                              k_wow_noreturn_trap, n_trap, NULL);
        uint32_t r6h_retail    = cnwow_ctor_find_default_field_with_callee_ex(
            k_retail_ctor, n_ret_ctor, k_retail_base, n_ret_base, 0xB6874ULL, k_wow_noreturn_trap, n_trap);
        uint32_t r6h_forever   = cnwow_ctor_find_default_field_with_callee_ex(
            k_forever_ctor, n_for_ctor, k_forever_base, n_for_base, 0xB5AE4ULL, k_wow_noreturn_trap, n_trap);

        /* Adversarial counterexample A (prior round): ordinary helper returns ANOTHER object in X0, and caller writes
         * BOTH a static table pointer (`ADRP+ADD -> STR [X0,#0]`) AND bool field (`STRB W19, [X0,#0x40]`). */
        uint32_t t6i_helper_other_obj[] = {
            0xf9401000u, /* LDR X0, [X0, #0x20] — returns a different object! */
            0xd65f03c0u  /* RET */
        };
        uint32_t t6i_helper_alloc[] = {
            0xaa0003f3u, /* MOV X19, X0 */
            0x94000040u, /* BL malloc (returns new object in X0) */
            0xd65f03c0u  /* RET (returns X0 from malloc, NOT X19!) */
        };
        uint32_t t6i_caller_vtable_other[] = {
            0xaa0203f3u, /* MOV X19, X2 */
            0xaa0003f4u, /* MOV X20, X0 */
            0x94000010u, /* BL SomeHelper (returns another object) */
            0xd001c388u, /* ADRP X8, static_table */
            0x910f0108u, /* ADD X8, X8, #0x3C0 */
            0xf9000008u, /* STR X8, [X0, #0] (writes static table ptr to OTHER object!) */
            0x39010013u, /* STRB W19, [X0, #0x40] (writes bool to OTHER object!) */
            0xd65f03c0u  /* RET */
        };
        uint32_t t6i_caller_other_and_this[] = {
            0xaa0203f3u, /* MOV X19, X2 */
            0xaa0003f4u, /* MOV X20, X0 */
            0x94000010u, /* BL SomeHelper */
            0xd001c388u, 0x910f0108u, 0xf9000008u, /* static table ptr to [X0, #0] */
            0x39010013u, /* STRB W19, [X0, #0x40] */
            0x39032293u, /* STRB W19, [X20, #0xC8] (real `this`) */
            0xd65f03c0u  /* RET */
        };
        /* Adversarial counterexample B (caller branch): conditional branch skips restoring X0 = X20,
         * passing another object X8 on one path into a true return-arg0 callee! MUST return 0. */
        uint32_t t6i_caller_branch_skip[] = {
            0xaa0203f3u, /* MOV X19, X2 */
            0xaa0003f4u, /* MOV X20, X0 */
            0xaa0803e0u, /* MOV X0, X8 (another object on branch-taken path!) */
            0x34000041u, /* CBZ W1, +2 (skips MOV X0, X20 -> BL receives X8!) */
            0xaa1403e0u, /* MOV X0, X20 */
            0x94000010u, /* BL identity (returns arg0) */
            0x39010013u, /* STRB W19, [X0, #0x40] */
            0xd65f03c0u  /* RET */
        };
        uint32_t t6i_caller_bcond[]   = { 0x54000040u, 0x39032002u, 0xd65f03c0u }; /* B.EQ +2; STRB; RET */
        uint32_t t6i_caller_tbz[]     = { 0x36000041u, 0x39032002u, 0xd65f03c0u }; /* TBZ W1,#0,+2; STRB; RET */
        uint32_t t6i_caller_noterm[]  = { 0x39032002u, 0xd503201fu };              /* missing RET/B terminator */
        uint32_t cal_leaf_ok[]        = { 0xf9000401u, 0xd65f03c0u };              /* STR X1,[X0,#8]; RET */

        uint32_t r6i_vtable_other_rej =
            cnwow_ctor_find_default_field(t6i_caller_vtable_other, 8) |
            cnwow_ctor_find_default_field_with_callee(t6i_caller_vtable_other, 8, t6i_helper_other_obj, 2, 0x10000ULL) |
            cnwow_ctor_find_default_field_with_callee(t6i_caller_vtable_other, 8, t6i_helper_alloc, 3, 0x10000ULL) |
            cnwow_ctor_find_default_field_with_callee(t6i_caller_branch_skip, 8, cal_leaf_ok, 2, 0x10000ULL) |
            cnwow_ctor_find_default_field(t6i_caller_bcond, 3) |
            cnwow_ctor_find_default_field(t6i_caller_tbz, 3) |
            cnwow_ctor_find_default_field(t6i_caller_noterm, 2);
        /* When callee returns another object, caller's certain `this` (X20 -> 0xC8) still succeeds cleanly */
        uint32_t r6i_other_then_this = cnwow_ctor_find_default_field_with_callee(
            t6i_caller_other_and_this, 9, t6i_helper_other_obj, 2, 0x10000ULL);
        /* When callee DOES return `this`, two distinct stores (+0x40 on X0 and +0xC8 on X20) are ambiguous -> 0! */
        uint32_t r6i_ambig_with_base = cnwow_ctor_find_default_field_with_callee_ex(
            t6i_caller_other_and_this, 9, k_retail_base, n_ret_base, 0xB6874ULL, k_wow_noreturn_trap, n_trap);

        /* Adversarial counterexample C (cold BL returns to 2nd RET): real Base::Base layout with a RETURNING
         * cold BL target (and a 2nd RET right after the cold BL) MUST be rejected! */
        uint32_t cal_cold_ret_helper[] = { 0xf9401000u, 0xd65f03c0u }; /* returns another object! */
        uint32_t cal_cold_branch_trap[] = { 0x34000040u, 0xd4200020u, 0xd65f03c0u }; /* CBZ skips BRK -> RET */
        uint32_t cal_cold_no_trap[] = { 0xd503201fu, 0xd503201fu }; /* no BRK/UDF reached */
        uint32_t cal_cold_blr_trap[] = { 0xd63f0100u, 0xd4200020u }; /* indirect BLR before trap */
        uint32_t cal_base_with_ret2[sizeof(k_retail_base) / sizeof(k_retail_base[0]) + 1];
        memcpy(cal_base_with_ret2, k_retail_base, sizeof(k_retail_base));
        cal_base_with_ret2[n_ret_base] = 0xd65f03c0u; /* 2nd RET immediately after cold BL */
        uint32_t r6i_cold_ret_rej =
            cnwow_ctor_find_default_field_with_callee_ex(
                k_retail_ctor, n_ret_ctor, cal_base_with_ret2, n_ret_base + 1, 0xB6874ULL,
                cal_cold_ret_helper, 2) |
            cnwow_ctor_find_default_field_with_callee(
                k_retail_ctor, n_ret_ctor, cal_base_with_ret2, n_ret_base + 1, 0xB6874ULL);

        /* Exhaustive cnwow_callee_returns_arg0 + cnwow_insn_block_is_noreturn_trap proofs */
        uint32_t cal_cas_ro_ok[]    = { 0xaa0003f3u, 0xc8a8fd33u, 0xaa1303e0u, 0xd65f03c0u }; /* MOV X19,X0; CASAL X8,X19,[X9]; MOV X0,X19; RET */
        uint32_t cal_cas_clob[]     = { 0xaa0003f3u, 0xc8b3fd28u, 0xaa1303e0u, 0xd65f03c0u }; /* CASAL X19,X8,[X9] clobbers X19! */
        uint32_t cal_ldadd_clob[]   = { 0xaa0003f3u, 0xf8280133u, 0xaa1303e0u, 0xd65f03c0u }; /* LDADD X8,X19,[X9] clobbers X19! */
        uint32_t cal_mov32_trunc[]  = { 0x2a0003f3u, 0xaa1303e0u, 0xd65f03c0u }; /* 32-bit MOV W19,W0 truncates ptr! */
        uint32_t cal_loop_save[]    = { 0xaa0003f3u, 0x94000010u, 0x35ffffc1u, 0xaa1303e0u, 0xd65f03c0u }; /* CBNZ W1 -> idx 0 (save_idx)! */
        uint32_t cal_skip_restore[] = { 0xaa0003f3u, 0x94000010u, 0x34000061u, 0xaa1303e0u, 0xd503201fu, 0xd65f03c0u }; /* CBZ -> idx 5 (RET, skips MOV X0,X19)! */
        uint32_t cal_fake_bne_epi[] = {
            0xaa0003f3u, 0x94000010u, 0xeb08013fu, 0x54000061u, /* B.NE -> idx 6 (past RET!) */
            0xaa1303e0u, 0xd65f03c0u,
            0xaa0103e0u, 0xd65f03c0u  /* fake 2nd epilogue returning X1! */
        };
        uint32_t cal_br_indirect[]  = { 0xaa0003f3u, 0xd61f0100u, 0xaa1303e0u, 0xd65f03c0u }; /* BR X8 */
        uint32_t cal_clob_post[]    = { 0xaa0003f3u, 0xaa1303e0u, 0xaa0103e0u, 0xd65f03c0u }; /* MOV X0,X19; MOV X0,X1; RET */
        uint32_t cal_unknown_op[]   = { 0xaa0003f3u, 0x00000000u, 0xaa1303e0u, 0xd65f03c0u }; /* UDF in body -> fail closed */
        /* Real Retail Base::Base with cold stub replaced by direct BRK #1 passes without cold_target_insns,
         * while replacing with `MOV X0, X1` MUST fail! */
        uint32_t cal_direct_brk[sizeof(k_retail_base) / sizeof(k_retail_base[0])];
        memcpy(cal_direct_brk, k_retail_base, sizeof(cal_direct_brk));
        cal_direct_brk[n_ret_base - 1] = 0xd4200020u; /* direct BRK #1 */
        uint32_t cal_bad_cold[sizeof(k_retail_base) / sizeof(k_retail_base[0])];
        memcpy(cal_bad_cold, k_retail_base, sizeof(cal_bad_cold));
        cal_bad_cold[n_ret_base - 1] = 0xaa0103e0u; /* MOV X0, X1 instead of trap */

        /* v2.3.2: Schedule-resilient stack-canary prologue/epilogue verification (interleaved Clang -O2 instructions,
         * register-forwarding MOV, SP and X29 STUR/LDUR slots, short branchless leaf callee, post-B.NE LDP restore)
         * + adversarial rejections (mid-epilogue branch target, clobbered slot register, SP modified via SUB/AND/LD1/LDRAA,
         * overwritten prologue canary slot, leaf entry-loop back to idx 0, BL between B.NE and MOV X0, X19). */
        uint32_t cal_sched_sp[] = {
            0xd10103ffu, 0xaa0003f3u, 0x90000088u, 0xaa0103f4u, 0xf941f50au, 0x91000455u,
            0xf9400149u, 0xaa0303f6u, 0xf90017e9u, 0x94000010u, 0xf94017e8u, 0x9000008au,
            0x91000aabu, 0xf941f54au, 0xaa0803ecu, 0xf9400149u, 0xeb0c013fu, 0x54000081u,
            0xaa1303e0u, 0x910103ffu, 0xd65f03c0u, 0xd4200020u
        };
        uint32_t cal_sched_fp[] = {
            0xd10103ffu, 0x9100c3fdu, 0xaa0003f3u, 0x90000088u, 0xaa0103f4u, 0xf941f508u,
            0xf9400108u, 0xaa0203f5u, 0xf81e83a8u, 0x94000010u, 0x90000089u, 0xf85e83a8u,
            0xf941f529u, 0xaa0303f6u, 0xf9400129u, 0xeb09011fu, 0x54000081u, 0xaa1303e0u,
            0x910103ffu, 0xd65f03c0u, 0xd4200020u
        };
        uint32_t cal_sched_leaf[] = {
            0xd100c3ffu, 0x90000008u, 0xf941f508u, 0xf9400108u, 0xf90017e8u,
            0xb9001001u, 0xf94017e9u, 0x9000000au, 0xf941f54au, 0xf940014au,
            0xeb09015fu, 0x54000061u, 0x9100c3ffu, 0xd65f03c0u, 0xd4200020u
        };
        uint32_t cal_sched_post_bne_ldp[] = {
            0xd10103ffu, 0xaa0003f3u, 0x90000088u, 0xaa0103f4u, 0xf941f50au, 0x91000455u,
            0xf9400149u, 0xaa0303f6u, 0xf90017e9u, 0x94000010u, 0xf94017e8u, 0x9000008au,
            0x91000aabu, 0xf941f54au, 0xaa0803ecu, 0xf9400149u, 0xeb0c013fu, 0x540000a1u,
            0xa9417bfdu, /* LDP X29, X30, [SP, #0x10] scheduled between B.NE and MOV X0, X19 */
            0xaa1303e0u, 0x910103ffu, 0xd65f03c0u, 0xd4200020u
        };
        int n_sched_sp = (int)(sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0]));
        int n_sched_fp = (int)(sizeof(cal_sched_fp) / sizeof(cal_sched_fp[0]));
        int n_sched_leaf = (int)(sizeof(cal_sched_leaf) / sizeof(cal_sched_leaf[0]));
        int n_sched_ldp = (int)(sizeof(cal_sched_post_bne_ldp) / sizeof(cal_sched_post_bne_ldp[0]));

        uint32_t cal_sched_mid_br[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_mid_br, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_mid_br[9] = 0xb4000041u; /* CBZ X1 -> idx 11 (skips LDR X8, [SP, #0x28] at idx 10!) */

        uint32_t cal_sched_clob_slot[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_clob_slot, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_clob_slot[14] = 0xaa0103ecu; /* MOV X12, X1 instead of MOV X12, X8 */

        uint32_t cal_sched_mod_sp[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_mod_sp, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_mod_sp[9] = 0xd10043ffu; /* SUB SP, SP, #0x10 between store and check! */

        uint32_t cal_sched_and_sp[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_and_sp, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_and_sp[9] = 0x927ced1fu; /* AND SP, X8, #-16 between store and check! */

        uint32_t cal_sched_ld1_sp[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_ld1_sp, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_ld1_sp[9] = 0x4cdf73e0u; /* LD1 {V0.16B}, [SP], #16 post-index SP update! */

        uint32_t cal_sched_ldraa_sp[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_ldraa_sp, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_ldraa_sp[9] = 0xf8201fe8u; /* LDRAA X8, [SP, #8]! PAC writeback SP update! */

        uint32_t cal_sched_overwrite[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
        memcpy(cal_sched_overwrite, cal_sched_sp, sizeof(cal_sched_sp));
        cal_sched_overwrite[7] = 0xf90017e9u; /* STR X9, [SP, #0x28] (canary) */
        cal_sched_overwrite[8] = 0xf90017e1u; /* STR X1, [SP, #0x28] (overwrites canary with non-canary!) */

        uint32_t cal_sched_leaf_loop0[sizeof(cal_sched_leaf) / sizeof(cal_sched_leaf[0])];
        memcpy(cal_sched_leaf_loop0, cal_sched_leaf, sizeof(cal_sched_leaf));
        cal_sched_leaf_loop0[5] = 0xb4ffff61u; /* CBZ X1 -> idx 0 (re-enters SUB SP prologue!) */

        uint32_t cal_sched_post_bne_bl[sizeof(cal_sched_post_bne_ldp) / sizeof(cal_sched_post_bne_ldp[0])];
        memcpy(cal_sched_post_bne_bl, cal_sched_post_bne_ldp, sizeof(cal_sched_post_bne_ldp));
        cal_sched_post_bne_bl[18] = 0x94000010u; /* BL between B.NE and MOV X0, X19! */

        bool r6j_pos = cnwow_callee_returns_arg0(cal_leaf_ok, 2, 0x2000ULL) &&
                       cnwow_callee_returns_arg0(cal_cas_ro_ok, 4, 0x2000ULL) &&
                       cnwow_callee_returns_arg0(cal_direct_brk, n_ret_base, 0xB6874ULL) &&
                       cnwow_callee_returns_arg0(cal_sched_sp, n_sched_sp, 0x10000ULL) &&
                       cnwow_callee_returns_arg0(cal_sched_fp, n_sched_fp, 0x10000ULL) &&
                       cnwow_callee_returns_arg0(cal_sched_leaf, n_sched_leaf, 0x10000ULL) &&
                       cnwow_callee_returns_arg0(cal_sched_post_bne_ldp, n_sched_ldp, 0x10000ULL) &&
                       cnwow_ctor_find_default_field_with_callee(k_retail_ctor, n_ret_ctor, cal_sched_sp, n_sched_sp, 0x10000ULL) == 0xC8 &&
                       cnwow_insn_block_is_noreturn_trap(k_wow_noreturn_trap, n_trap);
        bool r6j_neg =
            r6h_ret_no_cold || r6h_for_no_cold ||
            cnwow_callee_returns_arg0(t6i_helper_other_obj, 2, 0x2000ULL) ||
            cnwow_callee_returns_arg0(t6i_helper_alloc, 3, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_cas_clob, 4, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_ldadd_clob, 4, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_mov32_trunc, 3, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_loop_save, 5, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_skip_restore, 6, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_fake_bne_epi, 8, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_br_indirect, 4, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_clob_post, 4, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_unknown_op, 4, 0x2000ULL) ||
            cnwow_callee_returns_arg0(cal_bad_cold, n_ret_base, 0xB6874ULL) ||
            cnwow_callee_returns_arg0(cal_sched_mid_br, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_clob_slot, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_mod_sp, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_and_sp, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_ld1_sp, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_ldraa_sp, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_overwrite, n_sched_sp, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_leaf_loop0, n_sched_leaf, 0x10000ULL) ||
            cnwow_callee_returns_arg0(cal_sched_post_bne_bl, n_sched_ldp, 0x10000ULL) ||
            cnwow_callee_returns_arg0_ex(cal_base_with_ret2, n_ret_base + 1, 0xB6874ULL, cal_cold_ret_helper, 2, NULL) ||
            cnwow_insn_block_is_noreturn_trap(cal_cold_ret_helper, 2) ||
            cnwow_insn_block_is_noreturn_trap(cal_cold_branch_trap, 3) ||
            cnwow_insn_block_is_noreturn_trap(cal_cold_no_trap, 2) ||
            cnwow_insn_block_is_noreturn_trap(cal_cold_blr_trap, 2);

        uint32_t t6k_ambig_certain[] = { 0x39010002u, 0x39032002u, 0xd65f03c0u };
        uint32_t t6k_bl2_after_base[] = {
            0xaa0203f3u, 0xaa0003f4u, 0x94000010u, 0x94000020u,
            0x39032013u, 0xd001c388u, 0x910f0108u, 0xf9000008u, 0xd65f03c0u
        };
        uint32_t r6k_reject =
            cnwow_ctor_find_default_field(t6k_ambig_certain, 3) |
            cnwow_ctor_find_default_field_with_callee_ex(
                t6k_bl2_after_base, 9, k_retail_base, n_ret_base, 0xB6874ULL, k_wow_noreturn_trap, n_trap);

        /* 6l: Direct SP/X29 byte-range overlap rejections vs disjoint/indirect controls (Item 02 first half) */
        const uint32_t sp_overlap_ops[] = {
            0x3900a7e1u, /* STRB W1, [SP, #0x29]   -> [0x29, 0x2A) overlaps [0x28, 0x30) */
            0xb9002fe1u, /* STR  W1, [SP, #0x2C]   -> [0x2C, 0x30) overlaps [0x28, 0x30) */
            0xa9020be1u, /* STP  X1, X2, [SP, #0x20] -> [0x20, 0x30) overlaps [0x28, 0x30) */
            0x3d800be0u, /* STR  Q0, [SP, #0x20]   -> [0x20, 0x30) overlaps [0x28, 0x30) */
            0xf8226be1u, /* STR  X1, [SP, X2]      -> dynamic SP register-offset store */
            0x190293e1u, /* STLURB W1, [SP, #0x29] -> [0x29, 0x2A) overlaps [0x28, 0x30) */
            0xd90283e1u, /* STLUR  X1, [SP, #0x28] -> [0x28, 0x30) overlaps [0x28, 0x30) */
        };
        const uint32_t sp_disjoint_ops[] = {
            0xb90027e1u, /* STR  W1, [SP, #0x24]   -> [0x24, 0x28) adjacent below */
            0x3900c3e1u, /* STRB W1, [SP, #0x30]   -> [0x30, 0x31) adjacent above */
            0xa9018be1u, /* STP  X1, X2, [SP, #0x18] -> [0x18, 0x28) adjacent below */
            0x3d8007e0u, /* STR  Q0, [SP, #0x10]   -> [0x10, 0x20) disjoint */
            0xf9001422u, /* STR  X2, [X1, #0x28]   -> indirect non-stack store (intentionally allowed) */
            0xd94283e1u, /* LDAPUR X1, [SP, #0x28] -> pure load-acquire (must not reject) */
        };
        bool r6l_ok = true;
        for (size_t oi = 0; oi < sizeof(sp_overlap_ops) / sizeof(sp_overlap_ops[0]); oi++) {
            uint32_t mut[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
            memcpy(mut, cal_sched_sp, sizeof(cal_sched_sp));
            mut[9] = sp_overlap_ops[oi];
            if (cnwow_callee_returns_arg0(mut, n_sched_sp, 0x10000ULL)) r6l_ok = false;
        }
        for (size_t di = 0; di < sizeof(sp_disjoint_ops) / sizeof(sp_disjoint_ops[0]); di++) {
            uint32_t mut[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0])];
            memcpy(mut, cal_sched_sp, sizeof(cal_sched_sp));
            mut[9] = sp_disjoint_ops[di];
            if (!cnwow_callee_returns_arg0(mut, n_sched_sp, 0x10000ULL)) r6l_ok = false;
        }
        {
            uint32_t fp_ov[sizeof(cal_sched_fp) / sizeof(cal_sched_fp[0])];
            memcpy(fp_ov, cal_sched_fp, sizeof(cal_sched_fp));
            fp_ov[9] = 0xb81ec3a1u; /* STUR W1, [X29, #-0x14] overlaps [-0x18, -0x10) */
            if (cnwow_callee_returns_arg0(fp_ov, n_sched_fp, 0x10000ULL)) r6l_ok = false;

            uint32_t fp_ok[sizeof(cal_sched_fp) / sizeof(cal_sched_fp[0])];
            memcpy(fp_ok, cal_sched_fp, sizeof(cal_sched_fp));
            fp_ok[9] = 0xb81e43a1u; /* STUR W1, [X29, #-0x1C] adjacent [-0x1C, -0x18) */
            if (!cnwow_callee_returns_arg0(fp_ok, n_sched_fp, 0x10000ULL)) r6l_ok = false;

            /* Cross-base SP <-> X29 stack-slot overlap (cal_sched_fp has X29 = SP + 48, slot [X29, #-24] == [SP, #24]) */
            uint32_t fp_xsp_ov[sizeof(cal_sched_fp) / sizeof(cal_sched_fp[0])];
            memcpy(fp_xsp_ov, cal_sched_fp, sizeof(cal_sched_fp));
            fp_xsp_ov[9] = 0xf9000feau; /* STR X10, [SP, #24] == [X29, #-24] -> MUST reject */
            if (cnwow_callee_returns_arg0(fp_xsp_ov, n_sched_fp, 0x10000ULL)) r6l_ok = false;
            fp_xsp_ov[9] = 0x390073eau; /* STRB W10, [SP, #28] overlaps [SP+24, SP+32) -> MUST reject */
            if (cnwow_callee_returns_arg0(fp_xsp_ov, n_sched_fp, 0x10000ULL)) r6l_ok = false;
            fp_xsp_ov[9] = 0xf9000beau; /* STR X10, [SP, #16] writes [SP+16, SP+24) disjoint -> MUST accept */
            if (!cnwow_callee_returns_arg0(fp_xsp_ov, n_sched_fp, 0x10000ULL)) r6l_ok = false;

            /* Reverse cross-base: canary at [SP, #0x28] (= SP + 40) with X29 = SP + 48 -> [X29, #-8] == [SP, #0x28] */
            uint32_t sp_xfp[sizeof(cal_sched_sp) / sizeof(cal_sched_sp[0]) + 1];
            sp_xfp[0] = cal_sched_sp[0]; /* SUB SP, SP, #64 */
            sp_xfp[1] = 0x9100c3fdu;     /* ADD X29, SP, #48 */
            for (int k = 1; k < n_sched_sp; k++) sp_xfp[k + 1] = cal_sched_sp[k];
            sp_xfp[10] = 0xf81f83aau; /* STUR X10, [X29, #-8] == [SP, #0x28] -> MUST reject */
            if (cnwow_callee_returns_arg0(sp_xfp, n_sched_sp + 1, 0x10000ULL)) r6l_ok = false;
            sp_xfp[10] = 0xf81f03aau; /* STUR X10, [X29, #-16] writes [SP+32, SP+40) disjoint -> MUST accept */
            if (!cnwow_callee_returns_arg0(sp_xfp, n_sched_sp + 1, 0x10000ULL)) r6l_ok = false;

            /* Finding 03: Fixed-point FCVTZS/FCVTZU (op0=x111, bit21=0) + unscaled + non-X0 + reserved x111 */
            uint32_t fp_fcvtzs_fix_x0[] = { 0x9e58fc00u, 0xd65f03c0u }; /* fcvtzs x0, d0, #1; ret -> REJECT */
            uint32_t fp_fcvtzu_fix_w0[] = { 0x1e19e000u, 0xd65f03c0u }; /* fcvtzu w0, s0, #8; ret -> REJECT */
            uint32_t fp_fcvtzs_int_x0[] = { 0x9e780000u, 0xd65f03c0u }; /* fcvtzs x0, d0;     ret -> REJECT */
            uint32_t fp_fcvtzs_fix_x9[] = { 0x9e58fc09u, 0xd65f03c0u }; /* fcvtzs x9, d0, #1; ret -> ACCEPT */
            uint32_t fp_x111_reserved[] = { 0x3e000000u, 0xd65f03c0u }; /* reserved op0=x111; ret -> REJECT */
            if (cnwow_callee_returns_arg0(fp_fcvtzs_fix_x0, 2, 0x2000ULL)) r6l_ok = false;
            if (cnwow_callee_returns_arg0(fp_fcvtzu_fix_w0, 2, 0x2000ULL)) r6l_ok = false;
            if (cnwow_callee_returns_arg0(fp_fcvtzs_int_x0, 2, 0x2000ULL)) r6l_ok = false;
            if (!cnwow_callee_returns_arg0(fp_fcvtzs_fix_x9, 2, 0x2000ULL)) r6l_ok = false;
            if (cnwow_callee_returns_arg0(fp_x111_reserved, 2, 0x2000ULL)) r6l_ok = false;
            /* Verify fixed-point FCVTZS X0 callee is also rejected through ctor->callee pipeline */
            uint32_t ctor_bl_fp[] = { 0xaa0203f3u, 0x94000010u, 0x39032013u, 0xd65f03c0u };
            if (cnwow_ctor_find_default_field_with_callee(ctor_bl_fp, 4, fp_fcvtzs_fix_x0, 2, 0x2000ULL) != 0) r6l_ok = false;
            if (cnwow_ctor_find_default_field_with_callee(ctor_bl_fp, 4, fp_fcvtzs_fix_x9, 2, 0x2000ULL) != 0xC8) r6l_ok = false;
        }

        /* 6m: Centralized window boundaries (at limit passes, limit + 1 fails) */
        bool r6m_ok = true;
        {
            /* ctor window = 64 */
            uint32_t ctor_lim[CNWOW_CAL_MAX_CTOR_INSNS + 1];
            ctor_lim[0] = 0x39032002u; /* STRB W2, [X0, #0xC8] */
            for (int k = 1; k < CNWOW_CAL_MAX_CTOR_INSNS; k++) ctor_lim[k] = 0xd503201fu;
            ctor_lim[CNWOW_CAL_MAX_CTOR_INSNS - 1] = 0xd65f03c0u; /* RET at idx 63 */
            if (cnwow_ctor_find_default_field(ctor_lim, CNWOW_CAL_MAX_CTOR_INSNS) != 0xC8) r6m_ok = false;
            ctor_lim[CNWOW_CAL_MAX_CTOR_INSNS - 1] = 0xd503201fu;
            ctor_lim[CNWOW_CAL_MAX_CTOR_INSNS] = 0xd65f03c0u; /* RET pushed to idx 64 */
            if (cnwow_ctor_find_default_field(ctor_lim, CNWOW_CAL_MAX_CTOR_INSNS) != 0) r6m_ok = false;

            /* callee window = 512 */
            uint32_t callee_lim[CNWOW_CAL_MAX_CALLEE_INSNS + 1];
            for (int k = 0; k < CNWOW_CAL_MAX_CALLEE_INSNS; k++) callee_lim[k] = 0xd503201fu;
            callee_lim[CNWOW_CAL_MAX_CALLEE_INSNS - 1] = 0xd65f03c0u; /* RET at idx 511 */
            if (!cnwow_callee_returns_arg0(callee_lim, CNWOW_CAL_MAX_CALLEE_INSNS, 0x10000ULL)) r6m_ok = false;
            callee_lim[CNWOW_CAL_MAX_CALLEE_INSNS - 1] = 0xd503201fu;
            callee_lim[CNWOW_CAL_MAX_CALLEE_INSNS] = 0xd65f03c0u; /* RET pushed to idx 512 */
            if (cnwow_callee_returns_arg0(callee_lim, CNWOW_CAL_MAX_CALLEE_INSNS, 0x10000ULL)) r6m_ok = false;

            /* cold trap window = 32 */
            uint32_t cold_lim[CNWOW_CAL_MAX_COLD_INSNS + 1];
            for (int k = 0; k < CNWOW_CAL_MAX_COLD_INSNS; k++) cold_lim[k] = 0xd503201fu;
            cold_lim[CNWOW_CAL_MAX_COLD_INSNS - 1] = 0xd4200020u; /* BRK #1 at idx 31 */
            if (!cnwow_insn_block_is_noreturn_trap(cold_lim, CNWOW_CAL_MAX_COLD_INSNS)) r6m_ok = false;
            cold_lim[CNWOW_CAL_MAX_COLD_INSNS - 1] = 0xd503201fu;
            cold_lim[CNWOW_CAL_MAX_COLD_INSNS] = 0xd4200020u; /* BRK pushed to idx 32 */
            if (cnwow_insn_block_is_noreturn_trap(cold_lim, CNWOW_CAL_MAX_COLD_INSNS)) r6m_ok = false;

            /* epilogue backtrack window = 24 (slot load at idx 10, CMP at idx 10+24=34 vs 10+25=35) */
            for (int over = 0; over <= 1; over++) {
                int pad = (CNWOW_CAL_MAX_EPI_BACK_INSNS - 6) + over; /* 18 (dist=24) vs 19 (dist=25) */
                uint32_t epi_buf[64];
                int w = 0;
                for (int k = 0; k < 16; k++) epi_buf[w++] = cal_sched_sp[k];
                for (int k = 0; k < pad; k++) epi_buf[w++] = 0xd503201fu;
                for (int k = 16; k < n_sched_sp; k++) epi_buf[w++] = cal_sched_sp[k];
                bool ok_epi = cnwow_callee_returns_arg0(epi_buf, w, 0x10000ULL);
                if (over == 0 && !ok_epi) r6m_ok = false;
                if (over == 1 && ok_epi)  r6m_ok = false;
            }

            /* B.NE -> MOV distance = 8 (pad 7 -> dist 8 passes; pad 8 -> dist 9 fails) */
            for (int over = 0; over <= 1; over++) {
                int pad = (CNWOW_CAL_MAX_BNE_TO_MOV - 1) + over; /* 7 vs 8 */
                uint32_t bne_buf[48];
                int w = 0;
                for (int k = 0; k < 17; k++) bne_buf[w++] = cal_sched_sp[k];
                bne_buf[w++] = 0x54000001u | (((uint32_t)(4 + pad)) << 5); /* B.NE -> ret_idx + 1 */
                for (int k = 0; k < pad; k++) bne_buf[w++] = 0xd503201fu;
                for (int k = 18; k < n_sched_sp; k++) bne_buf[w++] = cal_sched_sp[k];
                bool ok_bne = cnwow_callee_returns_arg0(bne_buf, w, 0x10000ULL);
                if (over == 0 && !ok_bne) r6m_ok = false;
                if (over == 1 && ok_bne)  r6m_ok = false;
            }
        }

        /* 6n: Multi-candidate selection (unique, equivalent merge in both orders, conflict in both orders, truncated) */
        bool r6n_ok = true;
        {
            cnwow_cal_candidate_t cA = { 0x1000ULL, 0x63715D0ULL, 0x63715F0ULL, 0xBBAB0ULL, 0xC8u, 0x63716B8ULL, 0x6371600ULL };
            cnwow_cal_candidate_t cA_dup = { 0x2000ULL, 0x63715D0ULL, 0x63715F0ULL, 0xBBAB0ULL, 0xC8u, 0x63716B8ULL, 0x6371600ULL };
            cnwow_cal_candidate_t cB_diff_rva = { 0x3000ULL, 0x63725D0ULL, 0x63725F0ULL, 0xBBAB0ULL, 0xC8u, 0x63726B8ULL, 0x6372600ULL };
            cnwow_cal_candidate_t cB_diff_obj = { 0x4000ULL, 0x63715E0ULL, 0x6371600ULL, 0xBBAB0ULL, 0xB8u, 0x63716B8ULL, 0x6371610ULL };
            int idx = -1;
            char cerr[256] = {0};

            /* Empty & non-truncated */
            if (cnwow_cal_select_unique_candidate(NULL, 0, false, &idx, cerr, sizeof(cerr)) != 0 || idx != -1) r6n_ok = false;
            /* Single unique */
            if (cnwow_cal_select_unique_candidate(&cA, 1, false, &idx, cerr, sizeof(cerr)) != 1 || idx != 0) r6n_ok = false;
            /* Equivalent merge: both [cA, cA_dup] and [cA_dup, cA] select canonical lowest str_ref_rva */
            cnwow_cal_candidate_t eq_ab[2] = { cA, cA_dup };
            cnwow_cal_candidate_t eq_ba[2] = { cA_dup, cA };
            if (cnwow_cal_select_unique_candidate(eq_ab, 2, false, &idx, cerr, sizeof(cerr)) != 1 || idx != 0) r6n_ok = false;
            if (cnwow_cal_select_unique_candidate(eq_ba, 2, false, &idx, cerr, sizeof(cerr)) != 1 || idx != 1) r6n_ok = false;
            /* Conflict (different uncensor_rva): MUST reject in BOTH orders */
            cnwow_cal_candidate_t cf_ab[2] = { cA, cB_diff_rva };
            cnwow_cal_candidate_t cf_ba[2] = { cB_diff_rva, cA };
            if (cnwow_cal_select_unique_candidate(cf_ab, 2, false, &idx, cerr, sizeof(cerr)) != -1 || !cerr[0]) r6n_ok = false;
            if (cnwow_cal_select_unique_candidate(cf_ba, 2, false, &idx, cerr, sizeof(cerr)) != -1 || !cerr[0]) r6n_ok = false;
            /* Conflict (same uncensor_rva but different obj_rva): MUST reject in BOTH orders */
            cnwow_cal_candidate_t co_ab[2] = { cA, cB_diff_obj };
            cnwow_cal_candidate_t co_ba[2] = { cB_diff_obj, cA };
            if (cnwow_cal_select_unique_candidate(co_ab, 2, false, &idx, cerr, sizeof(cerr)) != -1) r6n_ok = false;
            if (cnwow_cal_select_unique_candidate(co_ba, 2, false, &idx, cerr, sizeof(cerr)) != -1) r6n_ok = false;
            /* Conflict (identical obj & uncensor_rva, differing ONLY in cvar_ptr_rva): MUST reject + print cvar= + terminal=true */
            cnwow_cal_candidate_t cB_diff_cvar = cA;
            cB_diff_cvar.str_ref_rva = 0x5000ULL;
            cB_diff_cvar.cvar_ptr_rva = 0x6371999ULL;
            cnwow_cal_candidate_t cc_ab[2] = { cA, cB_diff_cvar };
            bool is_term = false;
            if (cnwow_cal_select_unique_candidate_ex(cc_ab, 2, false, false, &idx, &is_term, cerr, sizeof(cerr)) != -1 ||
                !is_term || !strstr(cerr, "obj=") || !strstr(cerr, "rva=") || !strstr(cerr, "cvar=")) r6n_ok = false;
            /* Truncated overflow: MUST fail closed & terminal=true even with 1 valid candidate */
            is_term = false;
            if (cnwow_cal_select_unique_candidate_ex(&cA, 1, true, false, &idx, &is_term, cerr, sizeof(cerr)) != -1 ||
                !is_term || !cerr[0]) r6n_ok = false;
            /* Incomplete read with 1 valid candidate: MUST fail closed & terminal=false (retryable!) */
            is_term = true;
            if (cnwow_cal_select_unique_candidate_ex(&cA, 1, false, true, &idx, &is_term, cerr, sizeof(cerr)) != -1 ||
                is_term || !cerr[0]) r6n_ok = false;
            /* Precedence: conflict + incomplete -> terminal=true (conflict wins); truncated + incomplete -> terminal=true */
            is_term = false;
            if (cnwow_cal_select_unique_candidate_ex(cf_ab, 2, false, true, &idx, &is_term, cerr, sizeof(cerr)) != -1 ||
                !is_term) r6n_ok = false;
            is_term = false;
            if (cnwow_cal_select_unique_candidate_ex(&cA, 1, true, true, &idx, &is_term, cerr, sizeof(cerr)) != -1 ||
                !is_term) r6n_ok = false;
        }

        /* 6o: Controlled end-to-end calibration scan via cnwow_calibrate_scan_with_reader()
         *     Covers: unique (ctor->callee->cold), equivalent merge, conflict (both orders),
         *     unreadable ref window/ctor/callee/cold, 4MB->16KB page-aligned fallback (0 failed vs >=1 failed),
         *     exact 256 vs 257 refs boundary, independent cur_default_val read failure, and section-tail short ctor. */
        bool r6o_ok = true;
        uint32_t r6o_fail = 0;
        bool r6p_ok = true;
        uint32_t r6p_fail = 0;
        {
            const uint64_t TEXT_RVA  = 0x3540ULL; /* intentionally non-16KB aligned like real Mach-O __text */
            const uint64_t TEXT_SIZE = 0x10000ULL;
            const uint64_t DATA_LO   = 0x90000ULL;
            const uint64_t DATA_SIZE = 0x10000ULL;
            uint8_t *tmem = (uint8_t *)calloc(1, TEXT_SIZE);
            uint8_t *dmem = (uint8_t *)calloc(1, DATA_SIZE);
            if (!tmem || !dmem) {
                r6o_fail |= 1u << 0;
            } else {
                mock_cal_vm_t vm;
                memset(&vm, 0, sizeof(vm));
                vm.base = 0x100000000ULL;
                vm.bin.valid = true;
                vm.bin.has_override_str = true;
                snprintf(vm.bin.uuid_str, sizeof(vm.bin.uuid_str), "11111111-2222-4333-8444-555555555555");
                vm.bin.text_sect_rva = TEXT_RVA;
                vm.bin.text_sect_size = TEXT_SIZE;
                vm.bin.override_str_rva = 0x80123ULL;
                vm.bin.data_rva_start = DATA_LO;
                vm.bin.data_rva_end = DATA_LO + DATA_SIZE;
                vm.text_mem = tmem;
                vm.data_mem = dmem;

                const uint64_t SITE0 = 0x4100ULL;
                const uint64_t SITE1 = 0x5100ULL;
                const uint64_t CTOR0 = 0x4800ULL;
                const uint64_t CTOR1 = 0x5800ULL;
                const uint64_t CALLEE1 = 0x5A00ULL; /* reads [0x5A00 .. 0x6200) (512 insns) */
                const uint64_t COLD1 = 0x7000ULL;   /* strictly disjoint from CALLEE1 read window */
                const uint64_t GUARD_A = 0x90100ULL; /* obj_A = 0x90120, uncensor_A = 0x901E8, cvar_A = 0x90130 */
                const uint64_t GUARD_B = 0x90400ULL; /* obj_B = 0x90420, uncensor_B = 0x904E8, cvar_B = 0x90430 */
                cnwow_calibration_t cal;

                /* 6o-1: Unique site with full ctor -> callee -> cold chain */
                memset(tmem, 0, TEXT_SIZE);
                memset(dmem, 0, DATA_SIZE);
                dmem[(GUARD_A + 0x20ULL + 0xC8ULL) - DATA_LO] = 1;
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR1);
                mock_cal_emit_base_ctor_chain(&vm, CTOR1, CALLEE1, COLD1);
                if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    !cal.found || cal.obj_rva != GUARD_A + 0x20ULL ||
                    cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.cvar_ptr_rva != GUARD_A + 0x30ULL ||
                    !cal.cur_default_readable || cal.cur_default_val != 1 ||
                    cal.unread_text_pages != 0 || cal.terminal_error) {
                    r6o_fail |= 1u << 1;
                }

                /* 6o-2: Equivalent merge (2 sites targeting identical obj/uncensor/cvar) picks lowest str_ref_rva */
                mock_cal_emit_site(&vm, SITE1, GUARD_A, 0x20u, CTOR0);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    !cal.found || cal.str_ref_rva != SITE0 + 12ULL ||
                    cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                    r6o_fail |= 1u << 2;
                }

                /* 6o-3: Conflict in BOTH orders [A, B] and [B, A] -> fail closed, terminal=true, prints obj/rva/cvar */
                for (int swap = 0; swap <= 1; swap++) {
                    memset(tmem, 0, TEXT_SIZE);
                    mock_cal_emit_simple_ctor(&vm, CTOR0);
                    mock_cal_emit_site(&vm, SITE0, swap ? GUARD_B : GUARD_A, 0x20u, CTOR0);
                    mock_cal_emit_site(&vm, SITE1, swap ? GUARD_A : GUARD_B, 0x20u, CTOR0);
                    if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        cal.found || !cal.terminal_error ||
                        !strstr(cal.error, "obj=") || !strstr(cal.error, "rva=") || !strstr(cal.error, "cvar=")) {
                        r6o_fail |= 1u << 3;
                    }
                }

                /* 6o-4: Unreadable second candidate (a) ref window, (b) ctor, (c) callee, (d) cold ->
                 *       ALL MUST prove the immediately preceding stage read succeeded (ok_watch_hits == 1),
                 *       the exact targeted stage read faulted once (fault_hits == 1), and calibration
                 *       failed closed with terminal_error == false (retryable)! */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                mock_cal_emit_base_ctor_chain(&vm, CTOR1, CALLEE1, COLD1);
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR0);
                mock_cal_emit_site(&vm, SITE1, GUARD_A, 0x20u, CTOR1);
                const uint64_t site1_win_rva = (SITE1 + 12ULL) - (uint64_t)CNWOW_CAL_REF_BEFORE_INSNS * 4ULL;
                const size_t   site1_win_len = (size_t)(CNWOW_CAL_REF_BEFORE_INSNS + CNWOW_CAL_REF_AFTER_INSNS) * sizeof(uint32_t);
                const size_t   ctor_read_len = (size_t)CNWOW_CAL_MAX_CTOR_INSNS * sizeof(uint32_t);
                const size_t   callee_read_len = (size_t)CNWOW_CAL_MAX_CALLEE_INSNS * sizeof(uint32_t);
                const size_t   cold_read_len = (size_t)CNWOW_CAL_MAX_COLD_INSNS * sizeof(uint32_t);
                const uint64_t stage_rvas[4]  = { site1_win_rva, CTOR1, CALLEE1, COLD1 };
                const size_t   stage_lens[4]  = { site1_win_len, ctor_read_len, callee_read_len, cold_read_len };
                const uint64_t prev_rvas[4]   = { CTOR0, site1_win_rva, CTOR1, CALLEE1 };
                const size_t   prev_lens[4]   = { ctor_read_len, site1_win_len, ctor_read_len, callee_read_len };
                for (int fi = 0; fi < 4; fi++) {
                    vm.fail_exact_read = true;
                    vm.fail_addr_lo = vm.base + stage_rvas[fi];
                    vm.fail_addr_hi = 0;
                    vm.fail_exact_len = stage_lens[fi];
                    vm.fault_hits = 0;
                    vm.ok_watch_addr = vm.base + prev_rvas[fi];
                    vm.ok_watch_len = prev_lens[fi];
                    vm.ok_watch_hits = 0;
                    if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        cal.found || cal.terminal_error ||
                        vm.ok_watch_hits != 1 || vm.fault_hits != 1 ||
                        !strstr(cal.error, "不完整") ||
                        !strstr(cal.error, "未读候选=1") ||
                        !strstr(cal.error, "已命中=1")) {
                        r6o_fail |= 1u << (4 + fi);
                    }
                }
                vm.fail_exact_read = false;
                vm.fail_exact_len = 0;
                vm.fail_addr_lo = vm.fail_addr_hi = 0;
                vm.fail_min_len = vm.fail_max_len = 0;
                vm.ok_watch_addr = 0;
                vm.ok_watch_len = 0;

                /* 6o-5: 4MB chunk read fails -> 16KB page-aligned fallback on unaligned __text (0x3540):
                 *       (a) all 16KB pages succeed -> passes with unread_text_pages == 0 & zero boundary straddles
                 *       (b) one unrelated 16KB page [0xC000..0x10000) fails -> fail closed, unread_text_pages >= 1, retryable */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR0);
                vm.fail_min_len = 0x4001u; /* force 4MB chunk read to fail, allowing <=16KB fallback reads */
                vm.require_aligned_fallback = true;
                vm.alignment_violated = false;
                if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    !cal.found || cal.unread_text_pages != 0 || vm.alignment_violated || cal.terminal_error) {
                    r6o_fail |= 1u << 8;
                }
                vm.fail_min_len = 0;
                vm.require_aligned_fallback = false;
                vm.fail_addr_lo = vm.base + 0xC000ULL;
                vm.fail_addr_hi = vm.base + 0x10000ULL;
                if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    cal.found || cal.unread_text_pages == 0 || cal.terminal_error) {
                    r6o_fail |= 1u << 9;
                }
                vm.fail_addr_lo = vm.fail_addr_hi = 0;

                /* 6o-6: Exact 256 vs 257 refs capacity boundary:
                 *       1 valid site + 255 dummy ADRP+ADD (= 256) -> succeeds;
                 *       +1 more dummy ADRP+ADD (= 257) -> fails closed with terminal_error == true */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR0);
                for (int d = 0; d < 255; d++) {
                    uint64_t drva = 0x6000ULL + (uint64_t)d * 12ULL;
                    mock_cal_put_insn(&vm, drva + 0, enc_adrp(1, drva + 0, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, drva + 4, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                }
                if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                    r6o_fail |= 1u << 10;
                }
                /* Add 256th dummy ref -> total 257 refs -> MUST reject with terminal_error == true */
                {
                    uint64_t drva = 0x6000ULL + 255ULL * 12ULL;
                    mock_cal_put_insn(&vm, drva + 0, enc_adrp(1, drva + 0, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, drva + 4, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                }
                if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    cal.found || !cal.terminal_error) {
                    r6o_fail |= 1u << 11;
                }

                /* 6o-7: Independent diagnostic cur_default_val unreadable MUST NOT fail address calibration */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR0);
                vm.fail_addr_lo = vm.base + GUARD_A + 0xE8ULL;
                vm.fail_addr_hi = vm.base + GUARD_A + 0xE9ULL;
                vm.fail_max_len = 1u;
                if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL ||
                    cal.cur_default_readable || cal.terminal_error) {
                    r6o_fail |= 1u << 12;
                }
                vm.fail_addr_lo = vm.fail_addr_hi = 0;
                vm.fail_max_len = 0;

                /* 6o-8: Section-tail short ctor (only 6 insns before text_end, no RET) reports exact "6/64" */
                memset(tmem, 0, TEXT_SIZE);
                uint64_t tail_ctor = TEXT_RVA + TEXT_SIZE - 24ULL; /* exactly 6 instructions left in __text */
                for (int k = 0; k < 6; k++) mock_cal_put_insn(&vm, tail_ctor + (uint64_t)k * 4ULL, 0xd503201fu);
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, tail_ctor);
                if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    cal.found || cal.terminal_error ||
                    !strstr(cal.error, "段尾仅剩 6/64")) {
                    r6o_fail |= 1u << 13;
                }
                /* Full 64-insn non-terminating ctor reports "超出 64/64" (not "段尾仅剩") */
                memset(tmem, 0, TEXT_SIZE);
                for (int k = 0; k < CNWOW_CAL_MAX_CTOR_INSNS; k++) {
                    mock_cal_put_insn(&vm, CTOR0 + (uint64_t)k * 4ULL, 0xd503201fu);
                }
                mock_cal_emit_site(&vm, SITE0, GUARD_A, 0x20u, CTOR0);
                if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                    cal.found || cal.terminal_error ||
                    !strstr(cal.error, "超出 64/64")) {
                    r6o_fail |= 1u << 14;
                }

                /* 6o-9: Real Blizzard WoW ARM64 call site layout (X19 guard across 2 intervening BLs,
                 *       ADD X21, X19, #0x20, ADRP/ADD X1 str, MOV X0, X21, BL CVarBool::CVarBool) */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_base_ctor_chain(&vm, CTOR1, CALLEE1, COLD1);
                {
                    uint64_t s = 0x5200ULL;
                    uint64_t helper_fn = 0x4800ULL;
                    mock_cal_put_insn(&vm, helper_fn, 0xd65f03c0u); /* RET */
                    mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, GUARD_A));
                    mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(GUARD_A & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 8,  0xc8dffe68u); /* LDAR X8, [X19] */
                    mock_cal_put_insn(&vm, s + 12, 0xf240011fu); /* TST X8, #1 */
                    mock_cal_put_insn(&vm, s + 16, 0x540001c1u); /* B.NE +56 (past BL ctor) */
                    mock_cal_put_insn(&vm, s + 20, 0xaa1303e0u); /* MOV X0, X19 */
                    mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, helper_fn)); /* BL ___cxa_guard_acquire */
                    mock_cal_put_insn(&vm, s + 28, 0x34000140u); /* CBZ W0, +40 (past BL ctor) */
                    mock_cal_put_insn(&vm, s + 32, enc_bl(s + 32, helper_fn)); /* BL GetRegion */
                    mock_cal_put_insn(&vm, s + 36, 0x7100141fu); /* CMP W0, #5 */
                    mock_cal_put_insn(&vm, s + 40, 0x1a9f17e2u); /* CSET W2, EQ */
                    mock_cal_put_insn(&vm, s + 44, enc_add_imm(21, 19, 0x20u)); /* ADD X21, X19, #0x20 */
                    mock_cal_put_insn(&vm, s + 48, enc_adrp(1, s + 48, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, s + 52, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 56, 0xaa1503e0u); /* MOV X0, X21 */
                    mock_cal_put_insn(&vm, s + 60, 0x52800004u); /* MOV W4, #0 */
                    mock_cal_put_insn(&vm, s + 64, enc_bl(s + 64, CTOR1));
                    if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        !cal.found || cal.guard_rva != GUARD_A || cal.obj_rva != GUARD_A + 0x20ULL ||
                        cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.cvar_ptr_rva != GUARD_A + 0x30ULL ||
                        cal.terminal_error) {
                        r6o_fail |= 1u << 15;
                    }
                }

                /* 6o-10 (Finding 01): Unrelated ADD X9, X8, #0x10 before ADD X0, X8, #0x40 MUST NOT
                 *       hijack X0! Only A -> exact A (+0x40); A & B (both orders) -> conflict rejected! */
                memset(tmem, 0, TEXT_SIZE);
                mock_cal_emit_simple_ctor(&vm, CTOR0);
                {
                    uint64_t s = SITE0;
                    mock_cal_put_insn(&vm, s + 0,  enc_adrp(8, s + 0, GUARD_A));
                    mock_cal_put_insn(&vm, s + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 8,  enc_add_imm(9, 8, 0x20u));  /* unrelated X9 = GUARD_A+0x20 */
                    mock_cal_put_insn(&vm, s + 12, enc_add_imm(0, 8, 0x40u));  /* real X0      = GUARD_A+0x40 */
                    mock_cal_put_insn(&vm, s + 16, enc_adrp(1, s + 16, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, s + 20, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                    if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        !cal.found || cal.obj_rva != GUARD_A + 0x40ULL ||
                        cal.uncensor_rva != GUARD_A + 0x108ULL || cal.terminal_error) {
                        r6o_fail |= 1u << 16;
                    }
                }
                for (int swap = 0; swap <= 1; swap++) {
                    memset(tmem, 0, TEXT_SIZE);
                    mock_cal_emit_simple_ctor(&vm, CTOR0);
                    uint64_t sa = swap ? SITE1 : SITE0;
                    uint64_t sb = swap ? SITE0 : SITE1;
                    /* Site A has unrelated ADD X9 = GUARD_A + 0x20 (matching B!) while real X0 = GUARD_A + 0x40 */
                    mock_cal_put_insn(&vm, sa + 0,  enc_adrp(8, sa + 0, GUARD_A));
                    mock_cal_put_insn(&vm, sa + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                    mock_cal_put_insn(&vm, sa + 8,  enc_add_imm(9, 8, 0x20u));
                    mock_cal_put_insn(&vm, sa + 12, enc_add_imm(0, 8, 0x40u));
                    mock_cal_put_insn(&vm, sa + 16, enc_adrp(1, sa + 16, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, sa + 20, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                    mock_cal_put_insn(&vm, sa + 24, enc_bl(sa + 24, CTOR0));
                    /* Site B passes GUARD_A + 0x20 in X0 */
                    mock_cal_emit_site(&vm, sb, GUARD_A, 0x20u, CTOR0);
                    if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        cal.found || !cal.terminal_error) {
                        r6o_fail |= 1u << 17;
                    }
                }

                /* 6o-11 (Finding 01): Unproven callsite variants (X0 clobbered, ADD X0 after BL,
                 *       CBZ bypassing ADD X0, X1 clobbered) MUST reject ENTIRE calibration (terminal_error)
                 *       both alone AND paired with a valid Site B in BOTH orders! */
                for (int variant = 0; variant < 4; variant++) {
                    for (int mode = 0; mode < 3; mode++) {
                        /* mode 0: bad only; mode 1: bad@SITE0 + good@SITE1; mode 2: good@SITE0 + bad@SITE1 */
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        uint64_t bad_s  = (mode == 2) ? SITE1 : SITE0;
                        uint64_t good_s = (mode == 2) ? SITE0 : SITE1;
                        if (mode != 0) mock_cal_emit_site(&vm, good_s, GUARD_B, 0x20u, CTOR0);

                        if (variant == 0) {
                            /* X0 overwritten by LDR X0, [X9] right before BL */
                            mock_cal_put_insn(&vm, bad_s + 0,  enc_adrp(8, bad_s + 0, GUARD_A));
                            mock_cal_put_insn(&vm, bad_s + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 8,  enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, bad_s + 12, enc_adrp(1, bad_s + 12, vm.bin.override_str_rva));
                            mock_cal_put_insn(&vm, bad_s + 16, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 20, 0xf9400120u); /* LDR X0, [X9] */
                            mock_cal_put_insn(&vm, bad_s + 24, enc_bl(bad_s + 24, CTOR0));
                        } else if (variant == 1) {
                            /* ADD X0, X8, #0x20 appears only AFTER BL ctor */
                            mock_cal_put_insn(&vm, bad_s + 0,  enc_adrp(8, bad_s + 0, GUARD_A));
                            mock_cal_put_insn(&vm, bad_s + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 8,  enc_adrp(1, bad_s + 8, vm.bin.override_str_rva));
                            mock_cal_put_insn(&vm, bad_s + 12, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 16, enc_bl(bad_s + 16, CTOR0));
                            mock_cal_put_insn(&vm, bad_s + 20, enc_add_imm(0, 8, 0x20u)); /* AFTER BL! */
                        } else if (variant == 2) {
                            /* Conditional CBZ W5 skips ADD X0, X8, #0x20 straight to ADRP X1 */
                            mock_cal_put_insn(&vm, bad_s + 0,  enc_adrp(8, bad_s + 0, GUARD_A));
                            mock_cal_put_insn(&vm, bad_s + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 8,  0x34000045u); /* CBZ W5, +8 (skips +12!) */
                            mock_cal_put_insn(&vm, bad_s + 12, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, bad_s + 16, enc_adrp(1, bad_s + 16, vm.bin.override_str_rva));
                            mock_cal_put_insn(&vm, bad_s + 20, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 24, enc_bl(bad_s + 24, CTOR0));
                        } else {
                            /* X1 overwritten by MOV X1, #0 right before BL ctor */
                            mock_cal_put_insn(&vm, bad_s + 0,  enc_adrp(8, bad_s + 0, GUARD_A));
                            mock_cal_put_insn(&vm, bad_s + 4,  enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 8,  enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, bad_s + 12, enc_adrp(1, bad_s + 12, vm.bin.override_str_rva));
                            mock_cal_put_insn(&vm, bad_s + 16, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                            mock_cal_put_insn(&vm, bad_s + 20, 0xd2800001u); /* MOV X1, #0 */
                            mock_cal_put_insn(&vm, bad_s + 24, enc_bl(bad_s + 24, CTOR0));
                        }

                        if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                            cal.found || !cal.terminal_error) {
                            r6o_fail |= 1u << (18 + variant);
                        }
                    }
                }

                /* 6o-12 (Finding 01): Truly equivalent duplicate references via different register paths
                 *       (direct ADD X0 vs X19->X21->MOV X0) in BOTH orders MUST succeed! */
                for (int swap = 0; swap <= 1; swap++) {
                    memset(tmem, 0, TEXT_SIZE);
                    mock_cal_emit_simple_ctor(&vm, CTOR0);
                    uint64_t s1 = swap ? SITE1 : SITE0;
                    uint64_t s2 = swap ? SITE0 : SITE1;
                    mock_cal_emit_site(&vm, s1, GUARD_A, 0x20u, CTOR0);
                    mock_cal_put_insn(&vm, s2 + 0,  enc_adrp(19, s2 + 0, GUARD_A));
                    mock_cal_put_insn(&vm, s2 + 4,  enc_add_imm(19, 19, (uint32_t)(GUARD_A & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s2 + 8,  enc_add_imm(21, 19, 0x20u));
                    mock_cal_put_insn(&vm, s2 + 12, enc_adrp(1, s2 + 12, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, s2 + 16, enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s2 + 20, 0xaa1503e0u); /* MOV X0, X21 */
                    mock_cal_put_insn(&vm, s2 + 24, enc_bl(s2 + 24, CTOR0));
                    if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        !cal.found || cal.obj_rva != GUARD_A + 0x20ULL ||
                        cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                        r6o_fail |= 1u << 22;
                    }
                }

                /* 6o-13 (Finding C): >4 MiB non-page-aligned __text cross-chunk overlap & 16KB page dedup */
                {
                    const uint64_t BIG_TEXT_RVA  = 0x3FE0ULL;    /* intentionally non-16KB-aligned */
                    const uint64_t BIG_TEXT_SIZE = 0x410000ULL;  /* >4 MiB: chunk 0 overlap straddles 0x400000 & 0x404000 */
                    uint8_t *big_tmem = (uint8_t *)calloc(1, (size_t)BIG_TEXT_SIZE);
                    if (!big_tmem) {
                        r6o_fail |= 1u << 23;
                    } else {
                        mock_cal_vm_t bvm;
                        memset(&bvm, 0, sizeof(bvm));
                        bvm.base = 0x104000000ULL;
                        bvm.text_mem = big_tmem;
                        bvm.data_mem = dmem;
                        bvm.bin.valid = true;
                        snprintf(bvm.bin.uuid_str, sizeof(bvm.bin.uuid_str), "11111111-2222-4333-8444-555555555555");
                        bvm.bin.text_vmaddr = 0x100000000ULL;
                        bvm.bin.text_vmsize = 0x500000ULL;
                        bvm.bin.text_sect_rva = BIG_TEXT_RVA;
                        bvm.bin.text_sect_size = BIG_TEXT_SIZE;
                        bvm.bin.data_rva_start = 0x600000ULL;
                        bvm.bin.data_rva_end   = 0x610000ULL;
                        bvm.bin.override_str_rva = 0x450120ULL;
                        bvm.bin.has_override_str = true;

                        const uint64_t BIG_GUARD = 0x601000ULL;
                        const uint64_t BIG_CTOR  = 0x405000ULL;
                        /* Place ADRP X1 at 0x403FD8 (chunk 0) and ADD X1 at 0x403FE4 (chunk 1 overlap)! */
                        const uint64_t CROSS_SITE = 0x403FCCULL;
                        mock_cal_emit_simple_ctor(&bvm, BIG_CTOR);
                        mock_cal_put_insn(&bvm, CROSS_SITE + 0,  enc_adrp(8, CROSS_SITE + 0, BIG_GUARD));
                        mock_cal_put_insn(&bvm, CROSS_SITE + 4,  enc_add_imm(8, 8, (uint32_t)(BIG_GUARD & 0xFFFULL)));
                        mock_cal_put_insn(&bvm, CROSS_SITE + 8,  enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&bvm, CROSS_SITE + 12, enc_adrp(1, CROSS_SITE + 12, bvm.bin.override_str_rva));
                        mock_cal_put_insn(&bvm, CROSS_SITE + 16, 0xd503201fu); /* NOP at 0x403FDC */
                        mock_cal_put_insn(&bvm, CROSS_SITE + 20, 0xd503201fu); /* NOP at 0x403FE0 (chunk 1 start) */
                        mock_cal_put_insn(&bvm, CROSS_SITE + 24, enc_add_imm(1, 1, (uint32_t)(bvm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&bvm, CROSS_SITE + 28, enc_bl(CROSS_SITE + 28, BIG_CTOR));

                        /* Normal read across 4 MiB chunk boundary */
                        if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &bvm, bvm.base, &bvm.bin, &cal) ||
                            !cal.found || cal.uncensor_rva != BIG_GUARD + 0xE8ULL ||
                            cal.unread_text_pages != 0 || cal.terminal_error) {
                            r6o_fail |= 1u << 23;
                        }
                        /* 16KB page-aligned fallback across non-aligned >4 MiB chunks (Finding C1: force chunk fail!) */
                        bvm.fail_min_len = 0x4001u;
                        bvm.fault_hits = 0;
                        bvm.aligned_page_reads = 0;
                        bvm.require_aligned_fallback = true;
                        bvm.alignment_violated = false;
                        if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &bvm, bvm.base, &bvm.bin, &cal) ||
                            !cal.found || cal.uncensor_rva != BIG_GUARD + 0xE8ULL ||
                            cal.unread_text_pages != 0 || bvm.alignment_violated || cal.terminal_error ||
                            bvm.fault_hits != 2 || bvm.aligned_page_reads < 256u) {
                            r6o_fail |= 1u << 24;
                        }
                        bvm.fail_min_len = 0;
                        bvm.require_aligned_fallback = false;
                        /* Mask ONLY ONE chunk-overlap boundary page [0x400000, 0x404000):
                         * MUST fail closed with retryable terminal_error==false AND unread_text_pages==1 (NOT 2!) */
                        bvm.fail_addr_lo = bvm.base + 0x400000ULL;
                        bvm.fail_addr_hi = bvm.base + 0x404000ULL;
                        if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &bvm, bvm.base, &bvm.bin, &cal) ||
                            cal.found || cal.terminal_error || cal.unread_text_pages != 1u) {
                            r6o_fail |= 1u << 25;
                        }
                        /* Mask TWO adjacent boundary pages [0x400000, 0x408000): MUST report unread_text_pages==2 */
                        bvm.fail_addr_lo = bvm.base + 0x400000ULL;
                        bvm.fail_addr_hi = bvm.base + 0x408000ULL;
                        if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &bvm, bvm.base, &bvm.bin, &cal) ||
                            cal.found || cal.terminal_error || cal.unread_text_pages != 2u) {
                            r6o_fail |= 1u << 26;
                        }
                        free(big_tmem);
                    }
                }

                /* 6o-14 (Finding 01a): Single hoisted string address (X19) shared across 2 calls:
                 *   (a) single A -> succeeds; (b) A, A -> succeeds;
                 *   (c) A, B -> conflict rejected; (d) B, A -> conflict rejected;
                 *   (e) A + unproven 2nd call -> rejected; (f) tail-call B for 2nd call (A,B / B,A / A,A);
                 *   (g) early-return RET diamond (A on arm1, B on arm2) -> rejected;
                 *   (h) escape controls (window end, stack spill, indirect BLR) -> rejected;
                 *   (i) candidate capacity overflow (>256 candidates from <=256 refs) -> rejected! */
                {
                    /* (a) Single hoisted X19 -> 1 call A -> clean restore + RET -> MUST succeed */
                    memset(tmem, 0, TEXT_SIZE);
                    mock_cal_emit_simple_ctor(&vm, CTOR0);
                    uint64_t s = 0x5200ULL;
                    mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                    mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                    mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                    mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                    mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                    mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                    mock_cal_put_insn(&vm, s + 28, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                    mock_cal_put_insn(&vm, s + 32, 0xd65f03c0u); /* RET */
                    if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                        r6o_fail |= 1u << 27;
                    }

                    /* (b/c/d/e) Single hoisted X19 shared across 2 BL calls: A+A (pass), A+B (fail), B+A (fail), A+unproven (fail) */
                    for (int mode = 0; mode < 4; mode++) {
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        uint64_t g1 = (mode == 2) ? GUARD_B : GUARD_A;
                        uint64_t g2 = (mode == 0) ? GUARD_A : ((mode == 1) ? GUARD_B : GUARD_A);
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, g1));
                        mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(g1 & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                        if (mode == 3) {
                            mock_cal_put_insn(&vm, s + 28, 0xf9400120u); /* LDR X0, [X9] -> unproven X0 */
                            mock_cal_put_insn(&vm, s + 32, 0xd503201fu);
                            mock_cal_put_insn(&vm, s + 36, 0xd503201fu);
                        } else {
                            mock_cal_put_insn(&vm, s + 28, enc_adrp(8, s + 28, g2));
                            mock_cal_put_insn(&vm, s + 32, enc_add_imm(8, 8, (uint32_t)(g2 & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 36, enc_add_imm(0, 8, 0x20u));
                        }
                        mock_cal_put_insn(&vm, s + 40, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 44, enc_bl(s + 44, CTOR0));
                        mock_cal_put_insn(&vm, s + 48, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                        mock_cal_put_insn(&vm, s + 52, 0xd65f03c0u); /* RET */

                        bool ok_m = cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal);
                        if (mode == 0) {
                            if (!ok_m || !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                                r6o_fail |= 1u << 28;
                            }
                        } else {
                            if (ok_m || cal.found || !cal.terminal_error) {
                                r6o_fail |= 1u << 28;
                            }
                        }
                    }

                    /* (f) Clang -O2/-Os sibling tail-call B CTOR0 as 2nd call: A+A passes, A+B & B+A reject! */
                    for (int mode = 0; mode < 3; mode++) {
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        uint64_t g1 = (mode == 2) ? GUARD_B : GUARD_A;
                        uint64_t g2 = (mode == 1) ? GUARD_B : GUARD_A;
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, g1));
                        mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(g1 & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                        mock_cal_put_insn(&vm, s + 28, enc_adrp(8, s + 28, g2));
                        mock_cal_put_insn(&vm, s + 32, enc_add_imm(8, 8, (uint32_t)(g2 & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 36, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 40, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 44, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 (clears X19, X1 stays STR_PTR) */
                        mock_cal_put_insn(&vm, s + 48, enc_b(s + 48, CTOR0)); /* sibling tail-call B CTOR0! */
                        bool ok_t = cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal);
                        if (mode == 0) {
                            if (!ok_t || !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                                r6o_fail |= 1u << 29;
                            }
                        } else {
                            if (ok_t || cal.found || !cal.terminal_error) {
                                r6o_fail |= 1u << 29;
                            }
                        }
                    }

                    /* (g) Early-return RET diamond + (h) escape controls (window end, stack spill, BLR) -> MUST reject! */
                    for (int esc = 0; esc < 4; esc++) {
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        if (esc == 0) {
                            /* Early-return RET diamond: CBZ W5 -> s+32 (arm2 with GUARD_B) */
                            mock_cal_put_insn(&vm, s + 8,  0x340000c5u); /* CBZ W5, +24 -> s+32 */
                            mock_cal_put_insn(&vm, s + 12, enc_adrp(8, s + 12, GUARD_A));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 20, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, s + 24, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 28, enc_bl(s + 28, CTOR0));
                            /* Wait: put RET at s+32 and arm2 at s+36 -> adjust CBZ to +28 (0x340000e5) */
                            mock_cal_put_insn(&vm, s + 8,  0x340000e5u); /* CBZ W5, +28 -> s+36 */
                            mock_cal_put_insn(&vm, s + 32, 0xd65f03c0u); /* RET on arm1 */
                            mock_cal_put_insn(&vm, s + 36, enc_adrp(8, s + 36, GUARD_B));
                            mock_cal_put_insn(&vm, s + 40, enc_add_imm(8, 8, (uint32_t)(GUARD_B & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 44, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, s + 48, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 52, enc_bl(s + 52, CTOR0));
                            mock_cal_put_insn(&vm, s + 56, 0xd65f03c0u); /* RET on arm2 */
                        } else if (esc == 1) {
                            /* Window-end escape: X19 stays alive through 64 NOPs past end of AFTER window */
                            mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                            mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                            for (int k = 0; k < CNWOW_CAL_REF_AFTER_INSNS; k++) {
                                mock_cal_put_insn(&vm, s + 28 + (uint64_t)k * 4ULL, 0xd503201fu); /* NOPs */
                            }
                        } else if (esc == 2) {
                            /* Stack spill escape: STR X19, [SP, #8] before RET */
                            mock_cal_put_insn(&vm, s + 8,  0xf90007f3u); /* STR X19, [SP, #8] */
                            mock_cal_put_insn(&vm, s + 12, enc_adrp(8, s + 12, GUARD_A));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 20, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, s + 24, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 28, enc_bl(s + 28, CTOR0));
                            mock_cal_put_insn(&vm, s + 32, 0xa8c24ff4u);
                            mock_cal_put_insn(&vm, s + 36, 0xd65f03c0u);
                        } else {
                            /* Indirect call BLR X8 while X19 holds overrideArchive */
                            mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                            mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                            mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                            mock_cal_put_insn(&vm, s + 28, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 32, 0xd63f0100u); /* BLR X8 */
                            mock_cal_put_insn(&vm, s + 36, 0xa8c24ff4u);
                            mock_cal_put_insn(&vm, s + 40, 0xd65f03c0u);
                        }
                        if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                            cal.found || !cal.terminal_error) {
                            r6o_fail |= 1u << 30;
                        }
                    }

                    /* (i) Candidate capacity overflow: 129 refs × 2 equivalent calls each = 258 candidates (>256)
                     *     while nrefs = 129 (<=256) -> MUST reject with terminal_error == true! */
                    memset(tmem, 0, TEXT_SIZE);
                    mock_cal_emit_simple_ctor(&vm, CTOR0);
                    for (int idx_r = 0; idx_r < 129; idx_r++) {
                        uint64_t rs = 0x5000ULL + (uint64_t)idx_r * 64ULL;
                        mock_cal_put_insn(&vm, rs + 0,  enc_adrp(19, rs + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, rs + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, rs + 8,  enc_adrp(8, rs + 8, GUARD_A));
                        mock_cal_put_insn(&vm, rs + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, rs + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, rs + 20, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, rs + 24, enc_bl(rs + 24, CTOR0));
                        mock_cal_put_insn(&vm, rs + 28, enc_adrp(8, rs + 28, GUARD_A));
                        mock_cal_put_insn(&vm, rs + 32, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, rs + 36, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, rs + 40, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, rs + 44, enc_bl(rs + 44, CTOR0));
                        mock_cal_put_insn(&vm, rs + 48, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                        mock_cal_put_insn(&vm, rs + 52, 0xd65f03c0u); /* RET */
                    }
                    if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                        cal.found || !cal.terminal_error) {
                        r6o_fail |= 1u << 31;
                    }
                }

                /* Test 6p (Findings 01b & 01c):
                 *   01b: In-window adjacent tail-call B (forward-adjacent in +64 window, backward-adjacent in -24
                 *        window, exact win_n boundary, and unreadable in-window B target) -> completely
                 *        link-order-invariant (single A & A+A succeed even when ctor stores X1 into [X0,#8];
                 *        A+B & B+A reject with terminal_error; unreadable target fails closed as incomplete).
                 *   01c: Conditional key selection (CSEL X1, X19, X8, NE; branched CBZ diamond; ADD X1, X19, X8;
                 *        combined 01b+01c; plus positive controls: fixed distinct key while X19 live, and
                 *        CSEL X1, X19, X19, NE). */
                {
                    /* Helper: emit a ctor that ALSO stores X1 into [X0, #8] (STR X1, [X0, #8] = 0xf9000401)
                     * so we prove eval_callsite_window NEVER penetrates across in-window tail-call B! */
                    uint64_t s = 0x5200ULL;
                    uint64_t other_str_rva = vm.bin.override_str_rva + 0x20ULL; /* distinct key "different" */

                    /* (01b-1) Forward-adjacent ctor right after caller (inside +64 window) AND
                     *         Backward-adjacent ctor right before caller (inside -24 window):
                     *         modes: 0=single A tail-B, 1=A+A (BL+B), 2=A+B (BL+B), 3=B+A (BL+B) */
                    for (int dir = 0; dir < 2; dir++) {
                        uint64_t adj_ctor = (dir == 0) ? (s + 56ULL) : (s - 32ULL);
                        for (int mode = 0; mode < 4; mode++) {
                            memset(tmem, 0, TEXT_SIZE);
                            mock_cal_put_insn(&vm, adj_ctor + 0,  0xf9000401u); /* STR X1, [X0, #8] */
                            mock_cal_put_insn(&vm, adj_ctor + 4,  0x39032002u); /* STRB W2, [X0, #0xC8] */
                            mock_cal_put_insn(&vm, adj_ctor + 8,  0xd65f03c0u); /* RET */

                            if (mode == 0) {
                                /* Single A, tail-call B only */
                                mock_cal_put_insn(&vm, s + 0,  enc_adrp(1, s + 0, vm.bin.override_str_rva));
                                mock_cal_put_insn(&vm, s + 4,  enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                                mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                                mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                                mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                                mock_cal_put_insn(&vm, s + 20, enc_b(s + 20, adj_ctor));
                            } else {
                                uint64_t g1 = (mode == 3) ? GUARD_B : GUARD_A;
                                uint64_t g2 = (mode == 2) ? GUARD_B : GUARD_A;
                                mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                                mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                                mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, g1));
                                mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(g1 & 0xFFFULL)));
                                mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                                mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                                mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, adj_ctor));
                                mock_cal_put_insn(&vm, s + 28, enc_adrp(8, s + 28, g2));
                                mock_cal_put_insn(&vm, s + 32, enc_add_imm(8, 8, (uint32_t)(g2 & 0xFFFULL)));
                                mock_cal_put_insn(&vm, s + 36, enc_add_imm(0, 8, 0x20u));
                                mock_cal_put_insn(&vm, s + 40, 0xaa1303e1u); /* MOV X1, X19 */
                                mock_cal_put_insn(&vm, s + 44, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                                mock_cal_put_insn(&vm, s + 48, enc_b(s + 48, adj_ctor));
                            }

                            bool ok_b = cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal);
                            if (mode <= 1) {
                                if (!ok_b || !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                                    r6p_fail |= 1u << (dir * 4 + mode);
                                }
                            } else {
                                if (ok_b || cal.found || !cal.terminal_error) {
                                    r6p_fail |= 1u << (dir * 4 + mode);
                                }
                            }
                        }
                    }

                    /* (01b-2) Exact win_n boundary: ctor placed at s + AFTER*4 (tgt == win_n) -> Single A MUST succeed! */
                    {
                        uint64_t edge_ctor = s + (uint64_t)CNWOW_CAL_REF_AFTER_INSNS * 4ULL;
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_put_insn(&vm, edge_ctor + 0, 0xf9000401u); /* STR X1, [X0, #8] */
                        mock_cal_put_insn(&vm, edge_ctor + 4, 0x39032002u); /* STRB W2, [X0, #0xC8] */
                        mock_cal_put_insn(&vm, edge_ctor + 8, 0xd65f03c0u); /* RET */
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(1, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                        mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 20, enc_b(s + 20, edge_ctor));
                        if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                            !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                            r6p_fail |= 1u << 8;
                        }
                    }

                    /* (01b-3) Unreadable in-window B target -> MUST fail closed as incomplete (non-terminal)! */
                    {
                        uint64_t adj_ctor = s + 40ULL;
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, adj_ctor);
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(1, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(1, 1, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                        mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 20, enc_b(s + 20, adj_ctor));
                        vm.fail_addr_lo = vm.base + adj_ctor;
                        vm.fail_addr_hi = vm.base + adj_ctor + 4ULL;
                        vm.fail_exact_read = true;
                        vm.fail_exact_len = (size_t)CNWOW_CAL_MAX_CTOR_INSNS * 4u;
                        vm.fault_hits = 0;
                        bool ok_ur = cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal);
                        vm.fail_addr_lo = vm.fail_addr_hi = 0;
                        vm.fail_exact_read = false;
                        vm.fail_exact_len = 0;
                        if (ok_ur || cal.found || cal.terminal_error || vm.fault_hits != 1) {
                            r6p_fail |= 1u << 9;
                        }
                    }

                    /* (01c-1) Positive control: A("overrideArchive") + B("different") + A("overrideArchive")
                     *         while X19 stays hoisted -> MUST succeed and save A! */
                    {
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, GUARD_A));
                        mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                        /* Call #2: B with provably distinct key other_str_rva while X19 still live! */
                        mock_cal_put_insn(&vm, s + 28, enc_adrp(8, s + 28, GUARD_B));
                        mock_cal_put_insn(&vm, s + 32, enc_add_imm(8, 8, (uint32_t)(GUARD_B & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 36, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 40, enc_adrp(1, s + 40, other_str_rva));
                        mock_cal_put_insn(&vm, s + 44, enc_add_imm(1, 1, (uint32_t)(other_str_rva & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 48, enc_bl(s + 48, CTOR0));
                        /* Call #3: A with X19 again */
                        mock_cal_put_insn(&vm, s + 52, enc_adrp(8, s + 52, GUARD_A));
                        mock_cal_put_insn(&vm, s + 56, enc_add_imm(8, 8, (uint32_t)(GUARD_A & 0xFFFULL)));
                        mock_cal_put_insn(&vm, s + 60, enc_add_imm(0, 8, 0x20u));
                        mock_cal_put_insn(&vm, s + 64, 0xaa1303e1u); /* MOV X1, X19 */
                        mock_cal_put_insn(&vm, s + 68, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                        mock_cal_put_insn(&vm, s + 72, enc_b(s + 72, CTOR0));
                        if (!cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                            !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                            r6p_fail |= 1u << 10;
                        }
                    }

                    /* (01c-2) Conditional CSEL key: A(fixed)+B(CSEL), B(CSEL)+A(fixed),
                     *         combined 01b+01c (in-window B + CSEL), ADD X1, X19, X8 -> ALL MUST REJECT!
                     *         Plus identical-arm CSEL X1, X19, X19, NE (A+A) -> MUST SUCCEED! */
                    for (int cmode = 0; cmode < 5; cmode++) {
                        /* cmode 0: A(fixed) then B(CSEL X1, X19, X8, NE) -> out-of-window B CTOR0 (reject)
                         * cmode 1: B(CSEL X1, X19, X8, NE) then A(fixed) -> out-of-window B CTOR0 (reject)
                         * cmode 2: A(fixed) then B(CSEL X1, X19, X8, NE) -> IN-WINDOW adj_ctor (reject)
                         * cmode 3: A(fixed) then B(ADD X1, X19, X8) -> out-of-window B CTOR0 (reject)
                         * cmode 4: A(fixed) then A(CSEL X1, X19, X19, NE) -> out-of-window B CTOR0 (PASS) */
                        uint64_t tgt_ctor = (cmode == 2) ? (s + 72ULL) : CTOR0;
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_put_insn(&vm, tgt_ctor + 0, 0xf9000401u); /* STR X1, [X0, #8] */
                        mock_cal_put_insn(&vm, tgt_ctor + 4, 0x39032002u); /* STRB W2, [X0, #0xC8] */
                        mock_cal_put_insn(&vm, tgt_ctor + 8, 0xd65f03c0u); /* RET */

                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        if (cmode == 1) {
                            /* Call #1: B with CSEL X1, X19, X8, NE */
                            mock_cal_put_insn(&vm, s + 8,  enc_adrp(8, s + 8, other_str_rva));
                            mock_cal_put_insn(&vm, s + 12, enc_add_imm(8, 8, (uint32_t)(other_str_rva & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 16, 0x9a881261u); /* CSEL X1, X19, X8, NE */
                            mock_cal_put_insn(&vm, s + 20, enc_adrp(9, s + 20, GUARD_B));
                            mock_cal_put_insn(&vm, s + 24, enc_add_imm(9, 9, (uint32_t)(GUARD_B & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 28, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 32, enc_bl(s + 32, tgt_ctor));
                            /* Call #2: A with fixed X19 */
                            mock_cal_put_insn(&vm, s + 36, enc_adrp(9, s + 36, GUARD_A));
                            mock_cal_put_insn(&vm, s + 40, enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 44, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 48, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 52, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                            mock_cal_put_insn(&vm, s + 56, enc_b(s + 56, tgt_ctor));
                        } else {
                            /* Call #1: A with fixed X19 */
                            mock_cal_put_insn(&vm, s + 8,  enc_adrp(9, s + 8, GUARD_A));
                            mock_cal_put_insn(&vm, s + 12, enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, tgt_ctor));
                            /* Call #2: B (or A for cmode 4) with CSEL / ADD reg */
                            uint64_t g2 = (cmode == 4) ? GUARD_A : GUARD_B;
                            mock_cal_put_insn(&vm, s + 28, enc_adrp(8, s + 28, other_str_rva));
                            mock_cal_put_insn(&vm, s + 32, enc_add_imm(8, 8, (uint32_t)(other_str_rva & 0xFFFULL)));
                            if (cmode == 3) {
                                mock_cal_put_insn(&vm, s + 36, 0x8b080261u); /* ADD X1, X19, X8 */
                            } else if (cmode == 4) {
                                mock_cal_put_insn(&vm, s + 36, 0x9a931261u); /* CSEL X1, X19, X19, NE */
                            } else {
                                mock_cal_put_insn(&vm, s + 36, 0x9a881261u); /* CSEL X1, X19, X8, NE */
                            }
                            mock_cal_put_insn(&vm, s + 40, enc_adrp(9, s + 40, g2));
                            mock_cal_put_insn(&vm, s + 44, enc_add_imm(9, 9, (uint32_t)(g2 & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 48, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 52, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                            mock_cal_put_insn(&vm, s + 56, enc_b(s + 56, tgt_ctor));
                        }
                        bool ok_c = cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal);
                        if (cmode == 4) {
                            if (!ok_c || !cal.found || cal.uncensor_rva != GUARD_A + 0xE8ULL || cal.terminal_error) {
                                r6p_fail |= 1u << (11 + cmode);
                            }
                        } else {
                            if (ok_c || cal.found || !cal.terminal_error) {
                                r6p_fail |= 1u << (11 + cmode);
                            }
                        }
                    }

                    /* (01c-3) Branched CBZ diamond conditional key (A fixed + B diamond, and swapped B diamond + A fixed)
                     *         -> BOTH MUST REJECT with terminal_error == true! */
                    for (int swap = 0; swap < 2; swap++) {
                        memset(tmem, 0, TEXT_SIZE);
                        mock_cal_emit_simple_ctor(&vm, CTOR0);
                        mock_cal_put_insn(&vm, s + 0,  enc_adrp(19, s + 0, vm.bin.override_str_rva));
                        mock_cal_put_insn(&vm, s + 4,  enc_add_imm(19, 19, (uint32_t)(vm.bin.override_str_rva & 0xFFFULL)));
                        if (swap == 0) {
                            /* Call #1: A fixed */
                            mock_cal_put_insn(&vm, s + 8,  enc_adrp(9, s + 8, GUARD_A));
                            mock_cal_put_insn(&vm, s + 12, enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 16, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 20, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 24, enc_bl(s + 24, CTOR0));
                            /* Call #2: CBZ W5 -> diff (+12 -> s+40), else MOV X1, X19; B merge (+12 -> s+48) */
                            mock_cal_put_insn(&vm, s + 28, 0x34000065u); /* CBZ W5, +12 -> s+40 */
                            mock_cal_put_insn(&vm, s + 32, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 36, enc_b(s + 36, s + 48));
                            mock_cal_put_insn(&vm, s + 40, enc_adrp(1, s + 40, other_str_rva));
                            mock_cal_put_insn(&vm, s + 44, enc_add_imm(1, 1, (uint32_t)(other_str_rva & 0xFFFULL)));
                            /* merge at s+48 */
                            mock_cal_put_insn(&vm, s + 48, enc_adrp(9, s + 48, GUARD_B));
                            mock_cal_put_insn(&vm, s + 52, enc_add_imm(9, 9, (uint32_t)(GUARD_B & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 56, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 60, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                            mock_cal_put_insn(&vm, s + 64, enc_b(s + 64, CTOR0));
                        } else {
                            /* Call #1: B diamond */
                            mock_cal_put_insn(&vm, s + 8,  0x34000065u); /* CBZ W5, +12 -> s+20 */
                            mock_cal_put_insn(&vm, s + 12, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 16, enc_b(s + 16, s + 28));
                            mock_cal_put_insn(&vm, s + 20, enc_adrp(1, s + 20, other_str_rva));
                            mock_cal_put_insn(&vm, s + 24, enc_add_imm(1, 1, (uint32_t)(other_str_rva & 0xFFFULL)));
                            /* merge at s+28 */
                            mock_cal_put_insn(&vm, s + 28, enc_adrp(9, s + 28, GUARD_B));
                            mock_cal_put_insn(&vm, s + 32, enc_add_imm(9, 9, (uint32_t)(GUARD_B & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 36, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 40, enc_bl(s + 40, CTOR0));
                            /* Call #2: A fixed */
                            mock_cal_put_insn(&vm, s + 44, enc_adrp(9, s + 44, GUARD_A));
                            mock_cal_put_insn(&vm, s + 48, enc_add_imm(9, 9, (uint32_t)(GUARD_A & 0xFFFULL)));
                            mock_cal_put_insn(&vm, s + 52, enc_add_imm(0, 9, 0x20u));
                            mock_cal_put_insn(&vm, s + 56, 0xaa1303e1u); /* MOV X1, X19 */
                            mock_cal_put_insn(&vm, s + 60, 0xa8c24ff4u); /* LDP X20, X19, [SP], #32 */
                            mock_cal_put_insn(&vm, s + 64, enc_b(s + 64, CTOR0));
                        }
                        if (cnwow_calibrate_scan_with_reader(mock_cal_vm_read, &vm, vm.base, &vm.bin, &cal) ||
                            cal.found || !cal.terminal_error) {
                            r6p_fail |= 1u << (16 + swap);
                        }
                    }
                }
            }
            free(tmem);
            free(dmem);
            r6o_ok = (r6o_fail == 0);
            r6p_ok = (r6p_fail == 0);
        }

        printf("[Test 6 Ctor ARM64] 6a=0x%X 6b=0x%X 6c=0x%X 6d=0x%X 6e=0x%X 6f=0x%X 6g=0x%X/0x%X | 6h(no=%u ret=0x%X/%d for=0x%X/%d) | 6i(rej=0x%X cold=0x%X this=0x%X amb=0x%X) | 6j(pos=%d neg=%d) 6k=0x%X 6l=%d 6m=%d 6n=%d 6o=%d(fail=0x%X) 6p=%d(fail=0x%X)\n",
               r6a, r6b, r6c, r6d, r6e, r6f_bad, r6g_and, r6g_uxtb,
               r6h_no_callee, r6h_retail, r6h_ret_callee, r6h_forever, r6h_for_callee,
               r6i_vtable_other_rej, r6i_cold_ret_rej, r6i_other_then_this, r6i_ambig_with_base,
               r6j_pos, r6j_neg, r6k_reject, r6l_ok, r6m_ok, r6n_ok, r6o_ok, r6o_fail, r6p_ok, r6p_fail);
        if (r6a != 0xC8 || r6b != 0xC8 || r6c != 0xC8 || r6d != 0 || r6e != 0 ||
            r6f_bad != 0 || r6g_and != 0xC8 || r6g_uxtb != 0xC8 ||
            r6h_no_callee != 0 || cold_rva_ret == 0 || cold_rva_for == 0 ||
            !r6h_ret_callee || !r6h_for_callee ||
            r6h_retail != 0xC8 || r6h_forever != 0xC8 ||
            r6i_vtable_other_rej != 0 || r6i_cold_ret_rej != 0 ||
            r6i_other_then_this != 0xC8 || r6i_ambig_with_base != 0 ||
            !r6j_pos || r6j_neg || r6k_reject != 0 ||
            !r6l_ok || !r6m_ok || !r6n_ok || !r6o_ok || !r6p_ok) {
            printf("  FAIL Test 6!\n");
            fails++;
        }
    }

    /* ---- Test 7: Full self Mach-O disk vs in-memory parity + ADRP UBSan scan (run AFTER Test 4
     *      so reading argv[0]'s __TEXT,__const via stdio cannot leave RAW_CDE bytes in freed heap!) ---- */
    {
        uint64_t sb = 0;
        char m[32] = {0}, err[128] = {0};
        cnwow_binary_info_t self_full, self_mem;
        if (!cnwow_inspect_binary_ex(argv[0], true, &self_full, err, sizeof(err)) || !self_full.valid ||
            !cnwow_get_main_base(mach_task_self(), &sb, m, sizeof(m)) ||
            !cnwow_inspect_binary_from_task(mach_task_self(), sb, argv[0], true, &self_mem, err, sizeof(err)) ||
            !self_mem.valid) {
            printf("  FAIL Test 7 disk/mem self Mach-O inspect: %s\n", err);
            fails++;
        } else {
            if (strcmp(self_full.uuid_str, self_mem.uuid_str) != 0 ||
                self_full.text_vmaddr != self_mem.text_vmaddr ||
                self_full.text_vmsize != self_mem.text_vmsize ||
                self_full.text_sect_rva != self_mem.text_sect_rva ||
                self_full.text_sect_size != self_mem.text_sect_size ||
                self_full.data_rva_start != self_mem.data_rva_start ||
                self_full.data_rva_end != self_mem.data_rva_end ||
                self_full.data_const_start != self_mem.data_const_start ||
                self_full.data_const_end != self_mem.data_const_end ||
                self_full.has_override_str != self_mem.has_override_str ||
                self_full.override_str_rva != self_mem.override_str_rva) {
                printf("  FAIL Test 7 disk vs in-memory Mach-O mismatch!\n");
                fails++;
            }
#if !defined(__SANITIZE_ADDRESS__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer)
            if (!self_mem.has_override_str || self_mem.override_str_rva == 0) {
                printf("  FAIL Test 7 expected non-zero override_str_rva\n");
                fails++;
            }
#endif
#endif
#endif
            cnwow_str_ref_t refs[4];
            uint32_t rets = 0;
            cnwow_binary_info_t scan_bi = self_mem;
            if (!scan_bi.has_override_str) {
                scan_bi.has_override_str = true;
                scan_bi.override_str_rva = scan_bi.text_sect_rva;
            }
            int nr = cnwow_find_override_archive_refs(mach_task_self(), sb, &scan_bi, refs, 4, &rets);
            printf("[Test 7 Mem+ADRP] mem_str_rva=0x%llX rets=%u refs=%d\n",
                   (unsigned long long)self_mem.override_str_rva, rets, nr);
            if (rets == 0) {
                printf("  FAIL Test 7 expected non-zero RET instructions in self __TEXT\n");
                fails++;
            }
        }
    }

    printf("\n=== CORE TESTS: %s (fails=%d) ===\n", fails == 0 ? "ALL PASSED" : "FAILED", fails);
    return fails == 0 ? 0 : 1;
}
