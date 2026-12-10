#include "core_internal.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <mach/mach_vm.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* ---- Retail (_retail_) Loading Screen Fix: ClientDisplayExpansion (6 -> target) ---- */
#define RETAIL_MAX_EXPANSION    11u
#define RETAIL_WIDE_RADIUS      0x4000u  /* +/-16KB (~200 0x50-byte slab slots) */
#define RETAIL_MAX_PARSED_HITS  16

static const uint8_t RAW_CDE[24] = {
    0x06,0,0,0, 0x06,0,0,0, 0x09,0,0,0, 0x01,0,0,0,
    0x10,0,0,0, 0x01,0,0,0
};
static const uint8_t PAIR_65[8]  = { 0x06,0,0,0, 0x05,0,0,0 };
static const uint8_t PAIR_84[8]  = { 0x08,0,0,0, 0x04,0,0,0 };
static const uint8_t PAIR_91[8]  = { 0x09,0,0,0, 0x01,0,0,0 };
static const uint8_t PAIR_161[8] = { 0x10,0,0,0, 0x01,0,0,0 };
static const uint8_t SENTINEL[4] = { 0xFE,0xFF,0xFF,0xFF };
static const uint8_t EMPTY8[8]   = { 0xFE,0xFF,0xFF,0xFF, 0x00,0x00,0x00,0x00 };

typedef struct {
    uint64_t addr;
    bool patched;
    bool write_failed;
} retail_parsed_hit_t;

static bool contains_bytes(const uint8_t *hay, size_t haylen, const uint8_t *needle, size_t nlen) {
    if (nlen == 0 || haylen < nlen) return false;
    for (size_t i = 0; i + nlen <= haylen; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static bool is_empty_bucket8(const uint8_t *p) {
    return memcmp(p, EMPTY8, 8) == 0;
}

/* Verify buf[i..i+8) is the sole populated (6, 0..11) entry in a 64-byte 8-slot open-addressed
 * common_data hash table (the other 7 slots are EMPTY8 = FE FF FF FF 00 00 00 00). */
static bool is_exact_b1_table_at(const uint8_t *buf, size_t size, size_t i) {
    bool next_empty = (i + 16u <= size && is_empty_bucket8(buf + i + 8u));
    bool prev_empty = (i >= 8u && is_empty_bucket8(buf + i - 8u));
    if (!next_empty && !prev_empty) return false;
    for (int slot = 0; slot < 8; slot++) {
        size_t lead = (size_t)slot * 8u;
        if (i < lead) continue;
        size_t base = i - lead;
        if (base + 64u > size) continue;
        bool ok = true;
        for (int s = 0; s < 8; s++) {
            if (s == slot) continue;
            if (!is_empty_bucket8(buf + base + (size_t)s * 8u)) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

/* Search [lo..hi) for a sibling 64-byte hash-table cluster containing pair_a, pair_b, and EMPTY8. */
static bool has_hash_pair_cluster(
    const uint8_t *buf,
    size_t lo,
    size_t hi,
    const uint8_t pair_a[8],
    const uint8_t pair_b[8]
) {
    if (hi < lo + 8u) return false;
    for (size_t p = lo; p + 8u <= hi; p++) {
        if (buf[p] != pair_a[0] || memcmp(buf + p, pair_a, 8) != 0) continue;
        size_t wlo = (p > lo + 56u) ? (p - 56u) : lo;
        size_t whi = (p + 64u < hi) ? (p + 64u) : hi;
        if (contains_bytes(buf + wlo, whi - wlo, pair_b, 8) &&
            contains_bytes(buf + wlo, whi - wlo, EMPTY8, 8)) {
            return true;
        }
    }
    return false;
}

static void record_raw_addr(uint64_t *addrs, int *count, uint64_t addr) {
    if (!addrs || !count || addr == 0) return;
    for (int i = 0; i < *count; i++) {
        if (addrs[i] == addr) return;
    }
    if (*count < CNWOW_RETAIL_MAX_RAW_ADDRS) {
        addrs[(*count)++] = addr;
    }
}

static void record_parsed_hit(
    retail_parsed_hit_t *hits,
    int *count,
    uint64_t addr,
    bool patched,
    bool write_failed
) {
    if (!hits || !count || addr == 0) return;
    for (int i = 0; i < *count; i++) {
        if (hits[i].addr == addr) {
            if (patched) hits[i].patched = true;
            if (write_failed && !hits[i].patched) hits[i].write_failed = true;
            if (hits[i].patched) hits[i].write_failed = false;
            return;
        }
    }
    if (*count < RETAIL_MAX_PARSED_HITS) {
        hits[*count].addr = addr;
        hits[*count].patched = patched;
        hits[*count].write_failed = patched ? false : write_failed;
        (*count)++;
    }
}

static void apply_parsed_match(
    mach_port_t task,
    uint64_t val_addr,
    uint32_t cur,
    uint32_t want,
    retail_parsed_hit_t *hits,
    int *hit_count
) {
    if (hits && hit_count) {
        for (int i = 0; i < *hit_count; i++) {
            if (hits[i].addr == val_addr && (hits[i].patched || cur == want)) {
                return;
            }
        }
    }
    bool patched = false;
    bool wf = false;
    if (cur != want) {
        if (mach_vm_write(task, (mach_vm_address_t)val_addr, (vm_offset_t)(uintptr_t)&want, 4) == KERN_SUCCESS) {
            patched = true;
        } else {
            wf = true;
        }
    }
    record_parsed_hit(hits, hit_count, val_addr, patched, wf);
}

static bool is_valid_map_cap(uint64_t cap) {
    return (cap >= 4ULL && cap <= 64ULL && (cap & (cap - 1ULL)) == 0ULL);
}

static size_t map_count_empty(const uint8_t *buckets, size_t cap) {
    size_t n = 0;
    for (size_t s = 0; s < cap; s++) {
        if (is_empty_bucket8(buckets + s * 8u)) n++;
    }
    return n;
}

static bool map_has_slot_pair(const uint8_t *buckets, size_t cap, const uint8_t pair[8]) {
    for (size_t s = 0; s < cap; s++) {
        if (memcmp(buckets + s * 8u, pair, 8) == 0) return true;
    }
    return false;
}

/*
 * Heap-distance-independent Locale.db2 CommonData descriptor array matcher (12.1.7+):
 * WoW stores 3 contiguous 40-byte (0x28) open-addressed map descriptors for Locale.db2:
 *   Map 0: ClientDisplayExpansion (load_factor=0.75f, cap, ptr->B1, count=1)
 *   Map 1: Locale sibling col B   (load_factor=0.75f, cap, ptr->B2 [(16,1),(9,1)], count>=2)
 *   Map 2: Locale Cfg col C       (load_factor=0.75f, cap, ptr->B3 [(8,4),(6,5)],  count>=2)
 * Even when WoW's slab freelist places B1, B2, and B3 megabytes apart, their 3 descriptors
 * remain adjacent at fixed stride 0x28. We verify all 3 target bucket tables before writing B1.
 */
static inline void check_retail_desc_at(
    mach_port_t task,
    const uint8_t *buf,
    size_t size,
    int target,
    size_t p,
    retail_parsed_hit_t *parsed_hits,
    int *parsed_hit_count
) {
    if (task == MACH_PORT_NULL || p + 0x70u > size) return;
    uint32_t lf0 = 0, lf1 = 0, lf2 = 0;
    memcpy(&lf0, buf + p + 0x00u, 4);
    if (lf0 != 0x3f400000u) return;
    memcpy(&lf1, buf + p + 0x28u, 4);
    if (lf1 != 0x3f400000u) return;
    memcpy(&lf2, buf + p + 0x50u, 4);
    if (lf2 != 0x3f400000u) return;

    uint64_t cap0 = 0, ptr0 = 0, cnt0 = 0;
    uint64_t cap1 = 0, ptr1 = 0, cnt1 = 0;
    uint64_t cap2 = 0, ptr2 = 0, cnt2 = 0;
    memcpy(&cap0, buf + p + 0x08u, 8);
    memcpy(&ptr0, buf + p + 0x10u, 8);
    memcpy(&cnt0, buf + p + 0x18u, 8);
    memcpy(&cap1, buf + p + 0x30u, 8);
    memcpy(&ptr1, buf + p + 0x38u, 8);
    memcpy(&cnt1, buf + p + 0x40u, 8);
    memcpy(&cap2, buf + p + 0x58u, 8);
    memcpy(&ptr2, buf + p + 0x60u, 8);
    memcpy(&cnt2, buf + p + 0x68u, 8);

    if (!is_valid_map_cap(cap0) || !is_valid_map_cap(cap1) || !is_valid_map_cap(cap2)) return;
    if (cnt0 < 1ULL || cnt0 > cap0 || cnt1 < 2ULL || cnt1 > cap1 || cnt2 < 2ULL || cnt2 > cap2) return;
    if (!cnwow_int_is_valid_user_ptr(ptr0) || !cnwow_int_is_valid_user_ptr(ptr1) || !cnwow_int_is_valid_user_ptr(ptr2)) return;
    if (ptr0 == ptr1 || ptr0 == ptr2 || ptr1 == ptr2) return;

    uint8_t b0[64 * 8], b1[64 * 8], b2[64 * 8];
    if (!cnwow_vm_read(task, ptr0, b0, (size_t)cap0 * 8u)) return;
    if (map_count_empty(b0, (size_t)cap0) != (size_t)(cap0 - cnt0)) return;

    int hit_slot = -1;
    uint32_t cur = 0;
    for (size_t s = 0; s < (size_t)cap0; s++) {
        if (is_empty_bucket8(b0 + s * 8u)) continue;
        uint32_t k = 0, v = 0;
        memcpy(&k, b0 + s * 8u, 4);
        memcpy(&v, b0 + s * 8u + 4u, 4);
        if (k == 6u && v <= RETAIL_MAX_EXPANSION) {
            if (hit_slot >= 0) return; /* ambiguous duplicate key 6 */
            hit_slot = (int)s;
            cur = v;
        }
    }
    if (hit_slot < 0) return;

    if (!cnwow_vm_read(task, ptr1, b1, (size_t)cap1 * 8u)) return;
    if (map_count_empty(b1, (size_t)cap1) != (size_t)(cap1 - cnt1)) return;
    if (!map_has_slot_pair(b1, (size_t)cap1, PAIR_161) ||
        !map_has_slot_pair(b1, (size_t)cap1, PAIR_91)) return;

    if (!cnwow_vm_read(task, ptr2, b2, (size_t)cap2 * 8u)) return;
    if (map_count_empty(b2, (size_t)cap2) != (size_t)(cap2 - cnt2)) return;
    if (!map_has_slot_pair(b2, (size_t)cap2, PAIR_84) ||
        !map_has_slot_pair(b2, (size_t)cap2, PAIR_65)) return;

    apply_parsed_match(task, ptr0 + (uint64_t)hit_slot * 8ULL + 4ULL, cur, (uint32_t)target,
                       parsed_hits, parsed_hit_count);
}

static inline void check_retail_at(
    mach_port_t task,
    const uint8_t *buf,
    size_t size,
    uint64_t base_addr,
    int target,
    size_t i,
    int *raw_matched,
    uint64_t *raw_addrs,
    int *raw_addr_count,
    retail_parsed_hit_t *parsed_hits,
    int *parsed_hit_count
) {
    if (target < 0 || (uint32_t)target > RETAIL_MAX_EXPANSION) return;
    if (buf[i] != 0x06 || i + 8u > size ||
        buf[i+1] != 0 || buf[i+2] != 0 || buf[i+3] != 0) {
        return;
    }

    uint32_t cur = 0;
    memcpy(&cur, buf + i + 4, 4);
    /* ClientDisplayExpansion is an enum in 0..11; reject random pointers/metadata */
    if (cur > RETAIL_MAX_EXPANSION) return;

    uint32_t want = (uint32_t)target;

    /* 12.1.7+: raw common_data copy — READ-ONLY beacon!
     * Never mutate the raw CASC/DB2 decompression buffer before WoW finishes validating/parsing it;
     * only record its address to trigger the focused +/-16MB near-t2 burst scan for parsed B1 tables. */
    if (i + 24u <= size && memcmp(buf + i + 8, RAW_CDE + 8, 16) == 0) {
        (*raw_matched)++;
        record_raw_addr(raw_addrs, raw_addr_count, base_addr + i + 4);
    }

    /* 12.1.7+: parsed runtime map entry for record 6 (directly read by UI)
     *  - Tier 1: strict +/-0x100 neighbor check (PAIR_65 + PAIR_84)
     *  - Tier 2: exact 64-byte 8-slot B1 hash table + +/-16KB sibling cluster (B2 or B3),
     *            catching fragmented 0x50-byte freelist allocations where B3 drifts >256B away. */
    bool parsed_ok = false;
    if (i + 12u <= size && memcmp(buf + i + 8, SENTINEL, 4) == 0) {
        size_t lo = i > 0x100u ? i - 0x100u : 0;
        size_t hi = i + 0x100u;
        if (hi > size) hi = size;
        /* Exclude [i..i+8) so B3's own PAIR_65=(6,5) can never self-match if its next slot is empty */
        bool has_other_65 = contains_bytes(buf + lo, i - lo, PAIR_65, 8) ||
                            (i + 8u < hi && contains_bytes(buf + i + 8u, hi - (i + 8u), PAIR_65, 8));
        if (has_other_65 && contains_bytes(buf + lo, hi - lo, PAIR_84, 8)) {
            parsed_ok = true;
        }
    }
    if (!parsed_ok && is_exact_b1_table_at(buf, size, i)) {
        size_t lo = i > RETAIL_WIDE_RADIUS ? i - RETAIL_WIDE_RADIUS : 0;
        size_t hi = i + RETAIL_WIDE_RADIUS;
        if (hi > size) hi = size;
        if (has_hash_pair_cluster(buf, lo, hi, PAIR_161, PAIR_91) ||
            has_hash_pair_cluster(buf, lo, hi, PAIR_84, PAIR_65)) {
            parsed_ok = true;
        }
    }
    if (parsed_ok) {
        apply_parsed_match(task, base_addr + i + 4, cur, want, parsed_hits, parsed_hit_count);
    }
}

static int scan_retail_chunk(
    mach_port_t task,
    const uint8_t *buf,
    size_t size,
    uint64_t base_addr,
    int target,
    size_t scan_start,
    size_t scan_end,
    int *out_raw_matched,
    int *out_parsed_matched,
    int *out_write_failed,
    int *out_parsed_write_failed,
    uint64_t *out_raw_addrs,
    int *out_raw_addr_count,
    retail_parsed_hit_t *out_parsed_hits,
    int *out_parsed_hit_count
) {
    int raw_matched = 0;
    retail_parsed_hit_t local_hits[RETAIL_MAX_PARSED_HITS];
    int local_hit_count = 0;
    retail_parsed_hit_t *hits = out_parsed_hits ? out_parsed_hits : local_hits;
    int *hit_count = out_parsed_hits ? out_parsed_hit_count : &local_hit_count;

    if (target < 0 || (uint32_t)target > RETAIL_MAX_EXPANSION) return 0;
    if (scan_end > size) scan_end = size;
    size_t i = scan_start;

#if defined(__aarch64__)
    /* ARM64 NEON 16-byte SIMD fast filter: skips 99.95% of heap in 4 compares per 16 bytes.
     * Matches either (0x06, 0x00) for record ID 6 or (0x40, 0x3f) for float 0.75f load_factor. */
    const uint8x16_t v06 = vdupq_n_u8(0x06);
    const uint8x16_t v00 = vdupq_n_u8(0x00);
    const uint8x16_t v40 = vdupq_n_u8(0x40);
    const uint8x16_t v3f = vdupq_n_u8(0x3f);
    while (i + 16u <= scan_end && i + 17u <= size) {
        uint8x16_t a = vld1q_u8(buf + i);
        uint8x16_t b = vld1q_u8(buf + i + 1);
        uint8x16_t m1 = vandq_u8(vceqq_u8(a, v06), vceqq_u8(b, v00));
        uint8x16_t m2 = vandq_u8(vceqq_u8(a, v40), vceqq_u8(b, v3f));
        if (vmaxvq_u8(vorrq_u8(m1, m2)) != 0) {
            if (vmaxvq_u8(m1) != 0) {
                for (size_t k = i; k < i + 16u; k++) {
                    check_retail_at(task, buf, size, base_addr, target, k,
                                    &raw_matched,
                                    out_raw_addrs, out_raw_addr_count, hits, hit_count);
                }
            }
            if (vmaxvq_u8(m2) != 0) {
                for (size_t k = i; k < i + 16u; k++) {
                    if (k >= scan_start + 2u && buf[k] == 0x40 && buf[k + 1] == 0x3f) {
                        check_retail_desc_at(task, buf, size, target, k - 2u, hits, hit_count);
                    }
                }
            }
        }
        i += 16u;
    }
#endif

    for (size_t j = i; j < scan_end && j + 8u <= size; j++) {
        check_retail_at(task, buf, size, base_addr, target, j,
                        &raw_matched,
                        out_raw_addrs, out_raw_addr_count, hits, hit_count);
    }
    size_t desc_start = (i > scan_start + 2u) ? i : (scan_start + 2u);
    size_t desc_end = scan_end + 2u;
    if (desc_end + 1u > size) desc_end = (size > 0) ? (size - 1u) : 0;
    for (size_t j = desc_start; j < desc_end; j++) {
        if (buf[j] == 0x40 && buf[j + 1] == 0x3f) {
            check_retail_desc_at(task, buf, size, target, j - 2u, hits, hit_count);
        }
    }

    if (out_raw_matched) *out_raw_matched += raw_matched;

    if (!out_parsed_hits) {
        int parsed_patched = 0, parsed_wf = 0;
        for (int k = 0; k < local_hit_count; k++) {
            if (local_hits[k].patched) parsed_patched++;
            if (local_hits[k].write_failed) parsed_wf++;
        }
        if (out_parsed_matched) *out_parsed_matched += local_hit_count;
        if (out_write_failed) *out_write_failed += parsed_wf;
        if (out_parsed_write_failed) *out_parsed_write_failed += parsed_wf;
        return parsed_patched;
    }
    return 0;
}

#define RETAIL_CHUNK_BYTES (4u * 1024u * 1024u)
#define RETAIL_BACK_OVL    RETAIL_WIDE_RADIUS
#define RETAIL_FWD_OVL     (RETAIL_WIDE_RADIUS + 0x100u)

typedef struct {
    uint64_t read_addr;
    size_t want;
    size_t scan_start;
    size_t scan_end;
} retail_slice_t;

typedef struct {
    mach_port_t task;
    const retail_slice_t *slices;
    int nslices;
    int target;
    _Atomic int next_idx;
} retail_pool_t;

typedef struct {
    retail_pool_t *pool;
    int raw_patched;
    int raw_matched;
    int raw_write_failed;
    int raw_addr_count;
    uint64_t raw_addrs[CNWOW_RETAIL_MAX_RAW_ADDRS];
    int parsed_hit_count;
    retail_parsed_hit_t parsed_hits[RETAIL_MAX_PARSED_HITS];
} retail_worker_ctx_t;

static void *retail_pool_worker(void *arg) {
    retail_worker_ctx_t *ctx = (retail_worker_ctx_t *)arg;
    retail_pool_t *pool = ctx->pool;
    ctx->raw_patched = 0;
    ctx->raw_matched = 0;
    ctx->raw_write_failed = 0;
    ctx->raw_addr_count = 0;
    ctx->parsed_hit_count = 0;

    /* One mmap buffer per worker thread (returned immediately to macOS via munmap when scan finishes). */
    size_t buf_cap = RETAIL_BACK_OVL + RETAIL_CHUNK_BYTES + RETAIL_FWD_OVL;
    void *raw = mmap(NULL, buf_cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uint8_t *buf = (uint8_t *)raw;

    while (true) {
        int idx = atomic_fetch_add_explicit(&pool->next_idx, 1, memory_order_relaxed);
        if (idx >= pool->nslices) break;
        const retail_slice_t *sl = &pool->slices[idx];
        mach_vm_size_t got = 0;
        if (mach_vm_read_overwrite(pool->task, (mach_vm_address_t)sl->read_addr,
                                   (mach_vm_size_t)sl->want,
                                   (mach_vm_address_t)(uintptr_t)buf, &got) == KERN_SUCCESS &&
            got > sl->scan_start) {
            ctx->raw_patched += scan_retail_chunk(
                pool->task, buf, (size_t)got, sl->read_addr,
                pool->target, sl->scan_start, sl->scan_end,
                &ctx->raw_matched, NULL,
                &ctx->raw_write_failed, NULL,
                ctx->raw_addrs, &ctx->raw_addr_count,
                ctx->parsed_hits, &ctx->parsed_hit_count
            );
        }
    }

    munmap(raw, buf_cap);
    return NULL;
}

static bool append_retail_region_slices(
    retail_slice_t **slices_io,
    int *ns_io,
    int *cap_io,
    uint64_t reg_start,
    uint64_t reg_end,
    uint64_t scan_lo,
    uint64_t scan_hi
) {
    if (scan_lo < reg_start) scan_lo = reg_start;
    if (scan_hi > reg_end) scan_hi = reg_end;
    if (scan_lo >= scan_hi) return true;

    for (uint64_t cur = scan_lo; cur < scan_hi; ) {
        if (*ns_io == *cap_io) {
            int ncap = (*cap_io) * 2;
            retail_slice_t *nsl = (retail_slice_t *)realloc(*slices_io, sizeof(retail_slice_t) * (size_t)ncap);
            if (!nsl) return false;
            *slices_io = nsl;
            *cap_io = ncap;
        }
        size_t chunk_len = (scan_hi - cur < RETAIL_CHUNK_BYTES)
                               ? (size_t)(scan_hi - cur)
                               : RETAIL_CHUNK_BYTES;
        uint64_t avail_back = cur - reg_start;
        size_t back = (avail_back >= RETAIL_BACK_OVL) ? RETAIL_BACK_OVL : (size_t)avail_back;
        uint64_t avail_fwd = reg_end - (cur + chunk_len);
        size_t fwd = (avail_fwd >= RETAIL_FWD_OVL) ? RETAIL_FWD_OVL : (size_t)avail_fwd;

        retail_slice_t *sl = &(*slices_io)[(*ns_io)++];
        sl->read_addr  = cur - back;
        sl->want       = back + chunk_len + fwd;
        sl->scan_start = back;
        sl->scan_end   = back + chunk_len;
        cur += (uint64_t)chunk_len;
    }
    return true;
}

static int run_retail_slices(
    mach_port_t task,
    const retail_slice_t *slices,
    int ns,
    int target_expansion,
    cnwow_retail_scan_t *out_stats
) {
    if (ns <= 0) return 0;

    retail_pool_t pool;
    pool.task = task;
    pool.slices = slices;
    pool.nslices = ns;
    pool.target = target_expansion;
    atomic_init(&pool.next_idx, 0);

    enum { NT = 4 };
    int nworkers = (ns < NT) ? ns : NT;
    pthread_t th[NT];
    retail_worker_ctx_t wctx[NT];
    bool spawned[NT] = {0};

    if (nworkers == 1) {
        wctx[0].pool = &pool;
        retail_pool_worker(&wctx[0]);
    } else {
        for (int t = 0; t < nworkers; t++) {
            wctx[t].pool = &pool;
            if (pthread_create(&th[t], NULL, retail_pool_worker, &wctx[t]) == 0) {
                spawned[t] = true;
            } else {
                retail_pool_worker(&wctx[t]);
            }
        }
    }

    int total_raw_patched = 0, total_raw = 0, total_raw_wfail = 0;
    int merged_raw_addrs_n = 0;
    uint64_t merged_raw_addrs[CNWOW_RETAIL_MAX_RAW_ADDRS] = {0};
    int merged_parsed_n = 0;
    retail_parsed_hit_t merged_parsed[RETAIL_MAX_PARSED_HITS];

    for (int t = 0; t < nworkers; t++) {
        if (spawned[t]) pthread_join(th[t], NULL);
        total_raw_patched += wctx[t].raw_patched;
        total_raw += wctx[t].raw_matched;
        total_raw_wfail += wctx[t].raw_write_failed;
        for (int k = 0; k < wctx[t].raw_addr_count; k++) {
            record_raw_addr(merged_raw_addrs, &merged_raw_addrs_n, wctx[t].raw_addrs[k]);
        }
        for (int k = 0; k < wctx[t].parsed_hit_count; k++) {
            record_parsed_hit(merged_parsed, &merged_parsed_n,
                              wctx[t].parsed_hits[k].addr,
                              wctx[t].parsed_hits[k].patched,
                              wctx[t].parsed_hits[k].write_failed);
        }
    }

    int total_parsed_patched = 0, total_pwfail = 0;
    for (int k = 0; k < merged_parsed_n; k++) {
        if (merged_parsed[k].patched) total_parsed_patched++;
        if (merged_parsed[k].write_failed) total_pwfail++;
    }
    int total = total_raw_patched + total_parsed_patched;
    int total_wfail = total_raw_wfail + total_pwfail;

    if (out_stats) {
        out_stats->patched = total;
        out_stats->raw_patched = total_raw_patched;
        out_stats->parsed_patched = total_parsed_patched;
        out_stats->raw_matched = total_raw;
        out_stats->parsed_matched = merged_parsed_n;
        out_stats->write_failed = total_wfail;
        out_stats->parsed_write_failed = total_pwfail;
        out_stats->raw_addr_count = merged_raw_addrs_n;
        for (int k = 0; k < merged_raw_addrs_n; k++) {
            out_stats->raw_addrs[k] = merged_raw_addrs[k];
        }
    }
    return total;
}

int cnwow_patch_retail_locale_ex(
    pid_t pid,
    uint64_t expected_start_us,
    int target_expansion,
    cnwow_retail_scan_t *out_stats
) {
    if (out_stats) memset(out_stats, 0, sizeof(*out_stats));
    if (target_expansion < 0 || (uint32_t)target_expansion > RETAIL_MAX_EXPANSION) return 0;
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) return 0;
    mach_port_t task = MACH_PORT_NULL;
    if (cnwow_attach_task(pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) return 0;
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

    int cap = 512, ns = 0;
    retail_slice_t *slices = (retail_slice_t *)malloc(sizeof(retail_slice_t) * (size_t)cap);
    if (!slices) {
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

    mach_vm_address_t addr = 0;
    mach_vm_size_t size = 0;
    while (true) {
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t obj = MACH_PORT_NULL;
        kern_return_t kr = mach_vm_region(task, &addr, &size, VM_REGION_BASIC_INFO_64,
                                          (vm_region_info_t)&info, &cnt, &obj);
        if (obj != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj);
        if (kr != KERN_SUCCESS) break;

        bool rw = ((info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE));
        bool exec = ((info.protection & VM_PROT_EXECUTE) != 0);
        if (rw && !exec && !info.shared && size > 0 && size <= 0x80000000ULL) {
            uint64_t reg_start = (uint64_t)addr;
            uint64_t reg_end = (UINT64_MAX - reg_start < (uint64_t)size) ? UINT64_MAX : (reg_start + (uint64_t)size);
            if (!append_retail_region_slices(&slices, &ns, &cap, reg_start, reg_end, reg_start, reg_end)) {
                break;
            }
        }
        if (addr + size <= addr) break;
        addr += size;
    }

    int total = run_retail_slices(task, slices, ns, target_expansion, out_stats);
    free(slices);
    mach_port_deallocate(mach_task_self(), task);
    return total;
}

int cnwow_patch_retail_locale(pid_t pid, int target_expansion, cnwow_retail_scan_t *out_stats) {
    return cnwow_patch_retail_locale_ex(pid, 0, target_expansion, out_stats);
}

typedef struct {
    uint64_t lo;
    uint64_t hi;
} retail_window_t;

int cnwow_patch_retail_locale_near_ex(
    pid_t pid,
    uint64_t expected_start_us,
    int target_expansion,
    const uint64_t *centers,
    int center_count,
    uint64_t radius,
    cnwow_retail_scan_t *out_stats
) {
    if (out_stats) memset(out_stats, 0, sizeof(*out_stats));
    if (target_expansion < 0 || (uint32_t)target_expansion > RETAIL_MAX_EXPANSION) return 0;
    if (!centers || center_count <= 0 || radius == 0) return 0;
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) return 0;

    retail_window_t wins[CNWOW_RETAIL_MAX_RAW_ADDRS];
    int nw = 0;
    int limit = (center_count > CNWOW_RETAIL_MAX_RAW_ADDRS) ? CNWOW_RETAIL_MAX_RAW_ADDRS : center_count;
    for (int i = 0; i < limit; i++) {
        uint64_t c = centers[i];
        if (c == 0) continue;
        wins[nw].lo = (c > radius) ? (c - radius) : 0ULL;
        wins[nw].hi = (UINT64_MAX - c < radius) ? UINT64_MAX : (c + radius);
        nw++;
    }
    if (nw == 0) return 0;

    /* Sort by lo and merge overlapping windows so no address is ever scanned twice */
    for (int i = 1; i < nw; i++) {
        retail_window_t key = wins[i];
        int j = i - 1;
        while (j >= 0 && wins[j].lo > key.lo) {
            wins[j + 1] = wins[j];
            j--;
        }
        wins[j + 1] = key;
    }
    int mw = 0;
    for (int i = 0; i < nw; i++) {
        if (mw == 0 || wins[i].lo > wins[mw - 1].hi) {
            wins[mw++] = wins[i];
        } else if (wins[i].hi > wins[mw - 1].hi) {
            wins[mw - 1].hi = wins[i].hi;
        }
    }

    mach_port_t task = MACH_PORT_NULL;
    if (cnwow_attach_task(pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) return 0;
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

    int cap = 64, ns = 0;
    retail_slice_t *slices = (retail_slice_t *)malloc(sizeof(retail_slice_t) * (size_t)cap);
    if (!slices) {
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

    bool alloc_ok = true;
    for (int w = 0; w < mw && alloc_ok; w++) {
        mach_vm_address_t addr = (mach_vm_address_t)wins[w].lo;
        mach_vm_size_t size = 0;
        while ((uint64_t)addr < wins[w].hi) {
            vm_region_basic_info_data_64_t info;
            mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64;
            mach_port_t obj = MACH_PORT_NULL;
            kern_return_t kr = mach_vm_region(task, &addr, &size, VM_REGION_BASIC_INFO_64,
                                              (vm_region_info_t)&info, &cnt, &obj);
            if (obj != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj);
            if (kr != KERN_SUCCESS || (uint64_t)addr >= wins[w].hi) break;

            uint64_t reg_start = (uint64_t)addr;
            uint64_t reg_end = (UINT64_MAX - reg_start < (uint64_t)size) ? UINT64_MAX : (reg_start + (uint64_t)size);
            bool rw = ((info.protection & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE));
            bool exec = ((info.protection & VM_PROT_EXECUTE) != 0);
            if (rw && !exec && !info.shared && size > 0 && size <= 0x80000000ULL) {
                if (!append_retail_region_slices(&slices, &ns, &cap, reg_start, reg_end, wins[w].lo, wins[w].hi)) {
                    alloc_ok = false;
                    break;
                }
            }
            if (reg_end <= (uint64_t)addr) break;
            addr = (mach_vm_address_t)reg_end;
        }
    }

    int total = run_retail_slices(task, slices, ns, target_expansion, out_stats);
    free(slices);
    mach_port_deallocate(mach_task_self(), task);
    return total;
}

int cnwow_patch_retail_locale_near(
    pid_t pid,
    int target_expansion,
    const uint64_t *centers,
    int center_count,
    uint64_t radius,
    cnwow_retail_scan_t *out_stats
) {
    return cnwow_patch_retail_locale_near_ex(pid, 0, target_expansion, centers, center_count, radius, out_stats);
}
