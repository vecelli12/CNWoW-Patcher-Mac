#include "../core/mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <mach/mach.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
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
static uint32_t read_u32(const uint8_t *p) { uint32_t v = 0; memcpy(&v, p, 4); return v; }

/* Simulated WoW __DATA globals for Phase 1 + Phase 2 live mach_vm_remap pin test */
typedef struct {
    uint8_t pad[0x14];
    _Atomic uint32_t val;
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
    atomic_store_explicit(&g_fake_cvar.val, 1, memory_order_release);
    atomic_store_explicit(&g_fake_default_byte, 1, memory_order_release);
    atomic_store_explicit(&g_fake_cvar_slot, (uint64_t)(uintptr_t)&g_fake_cvar, memory_order_release);

    /* Simulate login re-registration at t=800ms (after Phase 1 already completed!) */
    usleep(720000);
    atomic_store_explicit(&g_fake_cvar.val, 1, memory_order_release);
    atomic_store_explicit(&g_fake_default_byte, 1, memory_order_release);
    return NULL;
}

int main(int argc, char **argv) {
    (void)argc;
    int fails = 0;

    /* ---- Test 1: cnwow_inspect_binary_ex fast vs full on self + local WoW binaries if present ---- */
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
            if (cnwow_read_wtf_value(fake_exec, "portal", portal, sizeof(portal)) || portal[0] != '\0') {
                printf("  FAIL Test 2 unterminated quoted portal did not fail closed\n");
                fails++;
            }
        }
        unlink(wtffile);
        rmdir(wtfdir);
        rmdir(tmpdir);

        /* Direct parent flavor classification (ancestor _retail_ must NOT spoof _classic_) */
        if (cnwow_flavor_from_path("/Volumes/_retail_/WoW/_classic_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_CLASSIC ||
            cnwow_flavor_from_path("/Volumes/_classic_/WoW/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_FOREVER ||
            cnwow_flavor_from_path("/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft") != CNWOW_FLAVOR_RETAIL) {
            printf("  FAIL Test 2 direct-parent flavor check failed\n");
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

        const uint8_t raw_cde[24] = {
            0x06,0,0,0, 0x06,0,0,0, 0x09,0,0,0, 0x01,0,0,0,
            0x10,0,0,0, 0x01,0,0,0
        };
        size_t off_p2 = (2 * 1024 * 1024) - 4;
        memcpy(region + off_p2, raw_cde, 24);

        cnwow_retail_scan_t st;
        cnwow_patch_retail_locale(getpid(), 11, &st);
        printf("[Test 4a Raw Only]     patched=%d raw=%d parsed=%d wf=%d\n",
               st.patched, st.raw_matched, st.parsed_matched, st.write_failed);
        if (st.patched != 1 || st.raw_matched != 1 || st.parsed_matched != 0 ||
            st.write_failed != 0 || read_u32(region + off_p2 + 4) != 11) {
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
        memcpy(region + off_bad_raw, raw_cde, 24);
        write_u32(region + off_bad_raw + 4, 12u);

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

        cnwow_patch_retail_locale(getpid(), 6, &st);
        printf("[Test 4b Already Tgt]  patched=%d raw=%d parsed=%d pwf=%d\n",
               st.patched, st.raw_matched, st.parsed_matched, st.parsed_write_failed);
        if (st.patched != 0 || st.raw_matched != 1 || st.parsed_matched != 2 || st.parsed_write_failed != 0) {
            printf("  FAIL Test 4b!\n");
            fails++;
        }

        /* Also verify lower enum bound (cur=0 is valid 0..11) */
        write_u32(region + off_p3_a + 4, 0);

        size_t rss_before = get_rss_kb();
        cnwow_patch_retail_locale(getpid(), 11, &st);
        size_t rss_after = get_rss_kb();
        printf("[Test 4c Retail 12.0]  patched=%d raw=%d parsed=%d | RSS %zuKB -> %zuKB\n",
               st.patched, st.raw_matched, st.parsed_matched, rss_before, rss_after);
        if (st.patched != 3 || st.raw_matched != 1 || st.parsed_matched != 2 ||
            st.parsed_write_failed != 0 ||
            read_u32(region + off_p2 + 4) != 11 ||
            read_u32(region + off_p3_a + 4) != 11 ||
            read_u32(region + off_p3_b + 4) != 11 ||
            region[off_legacy + 3] != (uint8_t)(0x40 + 6 * 2) ||
            read_u32(region + off_bad_raw + 4) != 12u ||
            read_u32(region + off_bad_parsed + 4) != 0x12345678u) {
            printf("  FAIL Test 4c!\n");
            fails++;
        }

        /* Confirm pass when all valid entries already at 11 (upper enum bound 11 <= 11) */
        cnwow_patch_retail_locale(getpid(), 11, &st);
        if (st.patched != 0 || st.raw_matched != 1 || st.parsed_matched != 2 || st.write_failed != 0) {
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
                memcpy(big + base_off, raw_cde, 24);
            }
            double t0 = now_ms();
            cnwow_patch_retail_locale(getpid(), 11, &st);
            double dt = now_ms() - t0;
            printf("[Test 4d NEON 64MB]    patched=%d raw=%d (exp 16/16) in %.1fms\n",
                   st.patched, st.raw_matched, dt);
            if (st.patched != 16 || st.raw_matched != 16) {
                printf("  FAIL Test 4d!\n");
                fails++;
            }
            munmap(big, BIG_SZ);
        }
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
                atomic_store(&g_fake_default_byte, 0);
                atomic_store(&g_fake_cvar_slot, 0);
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
                printf("[Test 5 Phase1+2] ok=%d remap=%d | P1=%.0fms (saw=%llu, cvar=%d) | P2 late=%llu | def=%u cvar=%u\n",
                       ok, rep.used_remap, pctx.called_ms,
                       (unsigned long long)pctx.saw_nonzero, pctx.cvar_val,
                       (unsigned long long)rep.late_intercepts, final_def, final_cvar);
                if (!ok || !rep.used_remap || !pctx.called || pctx.called_ms > 1200.0 ||
                    pctx.saw_nonzero < 1 || pctx.cvar_val != 0 ||
                    rep.late_intercepts < 1 || final_def != 0 || final_cvar != 0) {
                    printf("  FAIL Test 5!\n");
                    fails++;
                }
            }
        }
    }

    /* ---- Test 6: ARM64 CVarBool ctor register-tracking & safety guards ---- */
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

        printf("[Test 6 Ctor ARM64] 6a=0x%X 6b=0x%X 6c=0x%X 6d=0x%X 6e=0x%X\n",
               r6a, r6b, r6c, r6d, r6e);
        if (r6a != 0xC8 || r6b != 0xC8 || r6c != 0xC8 || r6d != 0 || r6e != 0) {
            printf("  FAIL Test 6!\n");
            fails++;
        }
    }

    printf("\n=== CORE TESTS: %s (fails=%d) ===\n", fails == 0 ? "ALL PASSED" : "FAILED", fails);
    return fails == 0 ? 0 : 1;
}
