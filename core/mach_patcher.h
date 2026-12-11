#ifndef CNWOW_MACH_PATCHER_H
#define CNWOW_MACH_PATCHER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <signal.h>
#include <sys/types.h>
#include <mach/mach.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CNWOW_FLAVOR_UNKNOWN      = 0,
    CNWOW_FLAVOR_RETAIL       = 1,
    CNWOW_FLAVOR_FOREVER      = 2,
    CNWOW_FLAVOR_CLASSIC      = 3,
    CNWOW_FLAVOR_CLASSIC_ERA  = 4,
    CNWOW_FLAVOR_CLASSIC_TITAN = 5,
    CNWOW_FLAVOR_ANNIVERSARY  = 6,
    CNWOW_FLAVOR_OTHER        = 7,
} cnwow_flavor_t;

typedef struct {
    pid_t pid;
    uid_t uid;                  /* effective owner UID (e_ucred.cr_uid) for per-user isolation */
    uint64_t start_time_us;     /* process start timestamp (us since epoch) for PID-reuse & age checks */
    cnwow_flavor_t flavor;
    bool path_unknown;          /* true if comm matched WoW candidate but proc_pidpath transiently failed */
    char path[4096];
} cnwow_proc_t;

typedef struct {
    pid_t pid;
    uid_t uid;
    uint64_t start_time_us;
    char comm[32];
} cnwow_proc_entry_t;

typedef int (*cnwow_pidpath_fn_t)(pid_t pid, void *buf, uint32_t bufsize);

typedef struct {
    bool valid;
    char binary_path[4096];
    char uuid_str[40];          /* 36-char RFC4122 UUID + NUL */
    uint64_t text_vmaddr;       /* unslid __TEXT vmaddr (usually 0x100000000) */
    uint64_t text_vmsize;
    uint64_t text_sect_rva;     /* (__TEXT,__text) RVA relative to text_vmaddr */
    uint64_t text_sect_size;
    uint64_t data_rva_start;    /* __DATA RVA start relative to text_vmaddr */
    uint64_t data_rva_end;      /* __DATA RVA end relative to text_vmaddr */
    uint64_t data_const_start;  /* __DATA_CONST RVA start */
    uint64_t data_const_end;    /* __DATA_CONST RVA end */
    uint64_t override_str_rva;  /* RVA of "overrideArchive" in __TEXT,__cstring */
    bool has_override_str;
} cnwow_binary_info_t;

typedef struct {
    uint64_t ref_rva;           /* RVA of ADRP instruction referencing overrideArchive */
    uint64_t add_rva;           /* RVA of matching ADD instruction */
    int reg;                    /* destination register (0..30) */
} cnwow_str_ref_t;

typedef struct {
    uint64_t insn_rva;          /* RVA of ADRP instruction */
    uint64_t target_rva;        /* Resolved RVA inside __DATA */
    char op_desc[32];           /* e.g. "adrp+strb", "adrp+add", "adrp+ldr" */
    uint8_t cur_byte;
    uint32_t cur_u32;
    bool read_ok;
} cnwow_data_candidate_t;

/* SIP debugging status: returns 0 if CSR_ALLOW_TASK_FOR_PID is allowed, 1 if restricted, -1 on error */
int cnwow_check_sip_debug_allowed(void);

/* Process discovery (single-sysctl fast path): returns >= 0 on valid snapshot, -1 on enumeration error */
int cnwow_collect_wow_candidates(
    const cnwow_proc_entry_t *entries,
    int entry_count,
    cnwow_pidpath_fn_t pidpath_fn,
    cnwow_proc_t *out,
    int max_count,
    bool *out_bnet_running,
    bool filter_uid,
    uid_t target_uid,
    bool include_path_unknown
);
int cnwow_scan_processes_ex(cnwow_proc_t *out, int max_count, bool *out_bnet_running,
                            bool filter_uid, uid_t target_uid, bool include_path_unknown);
int cnwow_scan_processes_for_uid(cnwow_proc_t *out, int max_count, bool *out_bnet_running,
                                 bool filter_uid, uid_t target_uid);
int cnwow_scan_processes(cnwow_proc_t *out, int max_count, bool *out_bnet_running);
int cnwow_find_wow_procs(cnwow_proc_t *out, int max_count);
bool cnwow_is_bnet_running(void);
cnwow_flavor_t cnwow_flavor_from_path(const char *path);
const char *cnwow_flavor_name(cnwow_flavor_t flavor);

typedef enum {
    CNWOW_WTF_OK          = 0, /* key found with valid non-empty value */
    CNWOW_WTF_NOT_FOUND   = 1, /* file missing, key missing, or malformed/empty last value */
    CNWOW_WTF_PERM_DENIED = 2, /* fopen() failed with EPERM/EACCES (macOS TCC blocked external/protected dir) */
} cnwow_wtf_status_t;

/* Read a "SET <key> \"<val>\"" entry from <flavor_dir>/WTF/Config.wtf (last occurrence wins).
 * Stream variant fails closed if ferror(fp) is triggered mid-read (e.g., external drive EIO). */
cnwow_wtf_status_t cnwow_read_wtf_value_fp(FILE *fp, const char *key, char *out, size_t cap);
cnwow_wtf_status_t cnwow_read_wtf_value_ex(const char *exec_path, const char *key, char *out, size_t cap);
bool cnwow_read_wtf_value(const char *exec_path, const char *key, char *out, size_t cap);

/* Static Mach-O arm64 slice inspection (read-only, works before SIP change) */
bool cnwow_inspect_binary_ex(const char *binary_path, bool scan_strings, cnwow_binary_info_t *out, char *errbuf, size_t errcap);
bool cnwow_inspect_binary(const char *binary_path, cnwow_binary_info_t *out, char *errbuf, size_t errcap);
/* Live in-memory Mach-O arm64 inspection fallback via task_for_pid (zero disk I/O, immune to TCC EPERM) */
bool cnwow_inspect_binary_from_task(
    mach_port_t task,
    uint64_t base,
    const char *path_hint,
    bool scan_strings,
    cnwow_binary_info_t *out,
    char *errbuf,
    size_t errcap
);

/* Verify that a running image's Mach-O UUID and segment bounds match expected_bin (fail-closed). */
bool cnwow_verify_running_binary_identity(
    const cnwow_binary_info_t *expected_bin,
    const cnwow_binary_info_t *running_bin,
    char *errbuf,
    size_t errcap
);

/* Verify that live PID currently exists with kernel p_starttime == expected_start_us (>0). */
bool cnwow_verify_proc_start_us(pid_t pid, uint64_t expected_start_us);

/* Mach task attachment & ASLR __TEXT base address resolution */
kern_return_t cnwow_attach_task(pid_t pid, mach_port_t *out_task);
bool cnwow_get_main_base(mach_port_t task, uint64_t *out_base, char *method_buf, size_t method_cap);

/* Safe Mach VM read/write wrappers */
bool cnwow_vm_read(mach_port_t task, uint64_t addr, void *buf, size_t len);
bool cnwow_vm_write_byte(mach_port_t task, uint64_t addr, uint8_t val, kern_return_t *out_kr);

/* Runtime decrypted __text scanner for ARM64 ADRP+ADD references to overrideArchive */
int cnwow_find_override_archive_refs(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_str_ref_t *out_refs,
    int max_refs,
    uint32_t *out_ret_count
);

/* Inspect window around a code RVA and extract __DATA references + raw instruction dump */
int cnwow_analyze_ref_window(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    uint64_t center_rva,
    int before_insns,
    int after_insns,
    cnwow_data_candidate_t *out_cands,
    int max_cands,
    uint32_t *out_raw_insns,
    int max_raw_insns,
    uint64_t *out_window_start_rva
);

/* Centralized ARM64 auto-calibration scan window limits */
#define CNWOW_CAL_MAX_REFS           256
#define CNWOW_CAL_REF_BEFORE_INSNS   24
#define CNWOW_CAL_REF_AFTER_INSNS    64
#define CNWOW_CAL_MAX_CTOR_INSNS     64
#define CNWOW_CAL_MAX_CALLEE_INSNS   512
#define CNWOW_CAL_MAX_COLD_INSNS     32
#define CNWOW_CAL_MAX_EPI_BACK_INSNS 24
#define CNWOW_CAL_MAX_BNE_TO_MOV     8

/* Structured running-image identity verification failure classification */
typedef enum {
    CNWOW_ID_FAIL_NONE       = 0, /* identity verified (or non-identity business failure) */
    CNWOW_ID_FAIL_UNREADABLE = 1, /* running Mach-O image temporarily unreadable -> downgrade to PENDING */
    CNWOW_ID_FAIL_MISMATCH   = 2, /* running Mach-O UUID/segment or process instance mismatched -> REJECTED */
} cnwow_id_fail_t;

/* Single qualified overrideArchive calibration candidate extracted from one code reference */
typedef struct {
    uint64_t str_ref_rva;
    uint64_t guard_rva;
    uint64_t obj_rva;
    uint64_t ctor_rva;
    uint32_t field_offset;
    uint64_t uncensor_rva;
    uint64_t cvar_ptr_rva;
} cnwow_cal_candidate_t;

/* Reduce parsed calibration candidates into a single order-independent result:
 *  returns  1 and sets *out_idx if unique (or all parsed candidates agree on obj_rva/uncensor_rva/cvar_ptr_rva)
 *             and neither truncated nor incomplete,
 *  returns  0 if count == 0 and !truncated and !incomplete,
 *  returns -1 (fail-closed) on conflict among parsed candidates (terminal; takes priority over
 *             truncated/incomplete within the already-parsed set — note cnwow_calibrate_scan_with_reader()
 *             halts early on >256 reference overflow before per-ref parsing, also terminal),
 *             capacity truncation (terminal), or incomplete read of required text/candidate input (retryable). */
int cnwow_cal_select_unique_candidate_ex(
    const cnwow_cal_candidate_t *cands,
    int count,
    bool truncated,
    bool incomplete,
    int *out_idx,
    bool *out_terminal,
    char *errbuf,
    size_t errcap
);
int cnwow_cal_select_unique_candidate(
    const cnwow_cal_candidate_t *cands,
    int count,
    bool truncated,
    int *out_idx,
    char *errbuf,
    size_t errcap
);

/* Automatically resolve overrideArchive default-byte RVA from decrypted __TEXT,__text */
typedef struct {
    bool found;
    uint64_t str_ref_rva;       /* RVA of ADRP referencing "overrideArchive" */
    uint64_t guard_rva;         /* RVA of __cxa_guard in __DATA */
    uint64_t obj_rva;           /* RVA of CVarBool object in __DATA */
    uint64_t ctor_rva;          /* RVA of CVarBool::CVarBool in __TEXT */
    uint32_t field_offset;      /* Byte offset inside CVarBool (e.g. 0xC8) */
    uint64_t uncensor_rva;      /* Final RVA to pin to 0 (obj_rva + field_offset) */
    uint64_t cvar_ptr_rva;      /* RVA of CVar* pointer (obj_rva + 0x10) for verification */
    uint8_t cur_default_val;    /* Live byte at base + uncensor_rva (valid only if cur_default_readable) */
    bool cur_default_readable;  /* true iff cnwow_vm_read succeeded for cur_default_val */
    int32_t cur_cvar_val;       /* Live CVar int value at [cvar_ptr + 0x14], or -1 if unreadable */
    uint32_t ret_count;         /* Decrypted ARM64 RET count sanity metric */
    uint32_t unread_text_pages; /* Unique unreadable 16KB pages in __text fallback scan (0 on success) */
    bool terminal_error;        /* true ONLY for deterministic structural rejections (conflict / unproven callsite / >256 refs) */
    cnwow_id_fail_t identity_fail; /* structured running-image identity failure reason (NONE on normal business errors) */
    char error[256];
} cnwow_calibration_t;

/* Pure read callback used by cnwow_calibrate_scan_with_reader() (called by cnwow_auto_calibrate()
 * after running-image identity verification, and directly testable with controlled memory fixtures). */
typedef bool (*cnwow_vm_read_fn_t)(void *ctx, uint64_t addr, void *buf, size_t len);

bool cnwow_calibrate_scan_with_reader(
    cnwow_vm_read_fn_t read_fn,
    void *read_ctx,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
);

bool cnwow_auto_calibrate(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
);

/* Statically prove that an ARM64 instruction block unconditionally reaches a hardware trap
 * (BRK / UDF) with zero branches or RET instructions before the trap (cannot return to caller). */
bool cnwow_insn_block_is_noreturn_trap(const uint32_t *insns, int n);

/* Verify from ARM64 instructions of a direct BL callee (starting at callee_rva) that every
 * returning path preserves incoming arg0 (X0) into return value X0 (e.g. Base::Base returning `this`).
 * If a stack-canary cold branch invokes a direct BL at ret_idx + 1, it is accepted ONLY when
 * cold_target_insns is provided and independently proven noreturn via cnwow_insn_block_is_noreturn_trap(). */
bool cnwow_callee_returns_arg0_ex(
    const uint32_t *insns,
    int n,
    uint64_t callee_rva,
    const uint32_t *cold_target_insns,
    int cold_target_n,
    uint64_t *out_cold_target_rva
);
bool cnwow_callee_returns_arg0(const uint32_t *insns, int n, uint64_t callee_rva);

/* Extract default-value field offset from a straight-line ARM64 CVarBool::CVarBool constructor
 * (rejecting any conditional branches or indirect jumps). Post-BL X0 is trusted ONLY when the first
 * direct BL callee is independently proven via cnwow_callee_returns_arg0_ex() to return arg0. */
uint32_t cnwow_ctor_find_default_field_ex(
    const uint32_t *insns,
    int n,
    bool first_bl_returns_this,
    int *out_first_bl_idx
);
uint32_t cnwow_ctor_find_default_field_with_callee_ex(
    const uint32_t *ctor_insns,
    int ctor_n,
    const uint32_t *callee_insns,
    int callee_n,
    uint64_t callee_rva,
    const uint32_t *cold_target_insns,
    int cold_target_n
);
uint32_t cnwow_ctor_find_default_field_with_callee(
    const uint32_t *ctor_insns,
    int ctor_n,
    const uint32_t *callee_insns,
    int callee_n,
    uint64_t callee_rva
);
uint32_t cnwow_ctor_find_default_field(const uint32_t *insns, int n);

/* Validate 64-bit aligned, overflow-free, in-__DATA CVar* slot address (0 = omitted/invalid) */
uint64_t cnwow_resolve_cvar_slot_addr(uint64_t base, const cnwow_binary_info_t *bin, uint64_t cvar_ptr_rva);

/* Anti-censorship pin loop: writes 0 to (base + rva) for duration_ms, ONLY if rva is inside __DATA */
typedef struct {
    bool ok;
    bool used_remap;            /* true = mach_vm_remap direct shared-RAM pin (~ns latency) */
    uint64_t base;
    uint64_t target_addr;
    uint64_t writes_ok;
    uint64_t writes_fail;
    uint8_t first_seen_val;
    uint8_t last_seen_val;
    int32_t cvar_val_after;     /* [cvar_ptr + 0x14] after pin window, or -1 if unknown */
    uint64_t saw_nonzero_cnt;   /* how many times WoW flipped default byte to non-zero during startup */
    uint64_t late_intercepts;   /* how many times WoW flipped default byte to non-zero during post-startup guard */
    uint64_t cvar_init_ms;      /* ms when verified overrideArchive CVar* appeared */
    uint64_t elapsed_ms;
    kern_return_t last_kr;
    cnwow_id_fail_t identity_fail; /* structured running-image/instance identity failure reason */
    char error[256];
} cnwow_pin_report_t;

typedef void (*cnwow_pin_phase1_cb_t)(const cnwow_pin_report_t *report, void *ctx);

bool cnwow_pin_uncensor_inst_ex(
    pid_t pid,
    uint64_t expected_start_us, /* 0 = skip start-time check; >0 = enforce live p_starttime match */
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,      /* optional (0 to skip post-pin CVar* verification) */
    uint32_t duration_ms,
    uint32_t guard_total_ms,    /* 0 = exit after startup; e.g. 20000 = 20s low-power login/hotfix guard */
    const volatile sig_atomic_t *running_flag,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *report
);

bool cnwow_pin_uncensor_ex(
    pid_t pid,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,      /* optional (0 to skip post-pin CVar* verification) */
    uint32_t duration_ms,
    uint32_t guard_total_ms,    /* 0 = exit after startup; e.g. 20000 = 20s low-power login/hotfix guard */
    const volatile sig_atomic_t *running_flag,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *report
);

bool cnwow_pin_uncensor(
    pid_t pid,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,      /* optional (0 to skip post-pin CVar* verification) */
    uint32_t duration_ms,
    cnwow_pin_report_t *report
);

/* Retail (_retail_) loading screen fix: ClientDisplayExpansion (6 -> target, default 11).
 * raw_matched counts read-only raw common_data beacons (never mutated); parsed_matched counts runtime
 * parsed map entries that are directly read by the UI. raw_addrs records up to 4 matched raw beacon
 * addresses so callers can run high-frequency +/-16MB focused scans to catch short-lived runtime tables. */
#define CNWOW_RETAIL_MAX_RAW_ADDRS 4
#define CNWOW_RETAIL_NEAR_RADIUS   (16ULL * 1024ULL * 1024ULL)

typedef struct {
    int patched;
    int raw_patched;       /* always 0: raw common_data buffers are read-only beacons */
    int parsed_patched;
    int raw_matched;
    int parsed_matched;
    int write_failed;
    int parsed_write_failed;
    int raw_addr_count;
    uint64_t raw_addrs[CNWOW_RETAIL_MAX_RAW_ADDRS];
} cnwow_retail_scan_t;

int cnwow_patch_retail_locale_ex(
    pid_t pid,
    uint64_t expected_start_us, /* 0 = skip start-time check; >0 = enforce live p_starttime match */
    int target_expansion,
    cnwow_retail_scan_t *out_stats
);
int cnwow_patch_retail_locale(pid_t pid, int target_expansion, cnwow_retail_scan_t *out_stats);
int cnwow_patch_retail_locale_near_ex(
    pid_t pid,
    uint64_t expected_start_us, /* 0 = skip start-time check; >0 = enforce live p_starttime match */
    int target_expansion,
    const uint64_t *centers,
    int center_count,
    uint64_t radius,
    cnwow_retail_scan_t *out_stats
);
int cnwow_patch_retail_locale_near(
    pid_t pid,
    int target_expansion,
    const uint64_t *centers,
    int center_count,
    uint64_t radius,
    cnwow_retail_scan_t *out_stats
);

#ifdef __cplusplus
}
#endif

#endif /* CNWOW_MACH_PATCHER_H */
