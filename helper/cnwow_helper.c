#include "../core/mach_patcher.h"
#include "instance_lock.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <limits.h>
#include <time.h>
#include <sys/time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/types.h>

#define HELPER_VER        "2.0.0"
#define SOCK_PATH         "/var/run/cnwow-patcher.sock"
#define PID_PATH          "/var/run/cnwow-patcher.pid"
#define CACHE_DIR         "/Library/Application Support/CN-WoW Patcher"
#define CACHE_FILE        "/Library/Application Support/CN-WoW Patcher/offsets.tsv"
#define PREFS_FILE        "/Library/Application Support/CN-WoW Patcher/prefs.ini"

#define MAX_CLIENTS       8
#define MAX_PROCS         16
#define MAX_OFFSETS       64
#define BUILTIN_OFFSETS   2
#define LOG_RING_CAP      50
#define LOG_ENTRY_CAP     560
#define CLIENT_INBUF_CAP  1024
#define CLIENT_OUTBUF_CAP 32768
#define PIN_WINDOW_MS              3500
#define PATCH_GUARD_MS             120000
#define RETAIL_ACTIVE_S            120
#define RETAIL_EXPECTED_PARSED     2        /* Retail 12.1.7+ allocates 2 parsed runtime copies (1 raw + 2 parsed = 3) */
#define RETAIL_FAST_WINDOW_MS      10000ULL /* Unpatched critical window: 150ms cadence */
#define RETAIL_COMPLETION_FAST_MS  12000ULL /* Waiting for 2nd parsed copy: 250ms post-scan cadence */
#define RETAIL_COMPLETION_LIMIT_MS 25000ULL /* Hard cap after 1st parsed copy (single-copy builds & slow cold boots) */
#define RETAIL_CONFIRM_DELAY_MS    1500ULL  /* Post-full-match confirmation delay */

typedef enum {
    REGION_UNKNOWN = 0,
    REGION_CN      = 1,
    REGION_NON_CN  = 2,
} cnwow_region_t;

typedef struct {
    int fd;
    bool dead;
    char inbuf[CLIENT_INBUF_CAP];
    size_t inlen;
    bool in_discard;            /* dropping an overlong unterminated line until '\n' */
    char outbuf[CLIENT_OUTBUF_CAP];
    size_t outlen;
} client_slot_t;

typedef struct {
    char uuid[40];
    uint64_t uncensor_rva;
    uint64_t cvar_ptr_rva;
} offset_entry_t;

typedef struct {
    pid_t pid;
    uint64_t start_time_us;
    cnwow_flavor_t flavor;
    char path[4096];
    bool pin_started;
    bool pin_done;
    bool pin_ok;
    int32_t cvar_val_after;     /* 0 = verified active, >0 = missed, -1 = unknown */
    bool calibrating;
    bool need_restart;
    bool paused_launch;         /* launched while anti-censorship was paused */
    bool non_cn_skipped;        /* portal != CN: non-CN servers are uncensored & unblocked natively */
    bool region_unknown;        /* Config.wtf missing/unreadable or no valid portal: fail-closed skip */
    bool unsupported_flavor_skipped; /* flavor not in supported allowlist (Retail / Forever only) */
    /* Retail locale patching (CN servers only, regardless of client language) */
    int target_exp;
    uint64_t launch_ms;
    uint64_t last_retail_scan_ms;
    uint64_t last_retail_scan_end_ms;
    uint64_t retail_first_parsed_ms;
    uint64_t parsed_confirm_at_ms;
    int retail_parsed_peak;     /* max stats.parsed_matched observed so far */
    bool retail_raw_seen;
    bool retail_patched;        /* true once parsed runtime map (or <=12.1.5 record) matched & written cleanly */
    bool retail_write_failed;   /* true if mach_vm_write failed on a matched parsed record */
    bool retail_done;           /* true after final confirmation pass -> stop all scanning */
    bool retail_gave_up;
    bool retail_logged_easter;
} tracked_proc_t;

static volatile sig_atomic_t g_running = 1;
static bool g_daemon_mode = false;
static pid_t g_parent_pid = 0;
static uid_t g_allowed_uid = (uid_t)-1;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_watch_cond = PTHREAD_COND_INITIALIZER;
static uint64_t g_watch_wake_seq = 0;
static uint64_t g_retail_wake_seq = 0;
static client_slot_t g_clients[MAX_CLIENTS];
static int g_client_count = 0;

static char g_log_ring[LOG_RING_CAP][LOG_ENTRY_CAP];
static int g_log_ring_head = 0;
static int g_log_ring_count = 0;

static offset_entry_t g_offsets[MAX_OFFSETS];
static int g_offset_count = 0;

static tracked_proc_t g_procs[MAX_PROCS];
static int g_proc_count = 0;

static bool g_bnet_running = false;
static bool g_uncensor_enabled = true;
static bool g_fast_gear = false;
static time_t g_wake_until = 0;

static bool g_chaos_on = false;
static int g_chaos_fixed = 0;   /* 0 = random, 1..12 = fixed version */
static bool g_prefs_loaded = false;
static int g_last_exp = 11;

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

/* Non-blocking framed write helper: attempts immediate send when queue is empty,
 * buffers any short-write / EAGAIN remainder for main()'s select(wfds) drain. */
static void queue_to_client_locked(client_slot_t *c, const char *data, size_t len) {
    if (!c || c->dead || len == 0) return;
    const char *p = data;
    size_t rem = len;

    if (c->outlen == 0) {
        while (rem > 0) {
            ssize_t n = send(c->fd, p, rem, 0);
            if (n > 0) {
                p += (size_t)n;
                rem -= (size_t)n;
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            } else {
                c->dead = true;
                return;
            }
        }
    }

    if (rem > 0) {
        if (c->outlen + rem > CLIENT_OUTBUF_CAP) {
            c->dead = true;
            return;
        }
        memcpy(c->outbuf + c->outlen, p, rem);
        c->outlen += rem;
    }
}

static void flush_client_outbuf_locked(client_slot_t *c) {
    if (!c || c->dead || c->outlen == 0) return;
    size_t off = 0;
    while (off < c->outlen) {
        ssize_t n = send(c->fd, c->outbuf + off, c->outlen - off, 0);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            c->dead = true;
            c->outlen = 0;
            return;
        }
    }
    if (off > 0) {
        size_t left = c->outlen - off;
        if (left > 0) memmove(c->outbuf, c->outbuf + off, left);
        c->outlen = left;
    }
}

static void send_line_to_fd_locked(int fd, const char *line) {
    size_t len = strlen(line);
    for (int i = 0; i < g_client_count; i++) {
        if (g_clients[i].fd == fd && !g_clients[i].dead) {
            queue_to_client_locked(&g_clients[i], line, len);
            break;
        }
    }
}

static void broadcast_line_locked(const char *line) {
    size_t len = strlen(line);
    for (int i = 0; i < g_client_count; i++) {
        if (!g_clients[i].dead) {
            queue_to_client_locked(&g_clients[i], line, len);
        }
    }
}

static void emit_log(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);

    char entry[LOG_ENTRY_CAP];
    snprintf(entry, sizeof(entry), "[%02d:%02d:%02d] %s",
             lt.tm_hour, lt.tm_min, lt.tm_sec, msg);

    char line[LOG_ENTRY_CAP + 8];
    snprintf(line, sizeof(line), "LOG\t%s\n", entry);

    pthread_mutex_lock(&g_lock);
    snprintf(g_log_ring[g_log_ring_head], LOG_ENTRY_CAP, "%s", entry);
    g_log_ring_head = (g_log_ring_head + 1) % LOG_RING_CAP;
    if (g_log_ring_count < LOG_RING_CAP) g_log_ring_count++;
    broadcast_line_locked(line);
    pthread_mutex_unlock(&g_lock);
}

typedef struct {
    bool present;
    bool any_verified;
    bool any_locked;
    bool any_pinning;
    bool any_calibrating;
    bool any_need_restart;
    bool any_failed;
    bool any_paused;
    bool any_non_cn;
    bool any_region_unknown;
} state_bucket_t;

static bool is_supported_flavor(cnwow_flavor_t flavor) {
    return (flavor == CNWOW_FLAVOR_RETAIL || flavor == CNWOW_FLAVOR_FOREVER);
}

static bool is_uid_isolated_mode(void) {
    return (!g_daemon_mode && g_allowed_uid != (uid_t)-1);
}

static void accumulate_proc_state(state_bucket_t *b, const tracked_proc_t *p) {
    if (p->unsupported_flavor_skipped) return;
    b->present = true;
    if (p->non_cn_skipped) b->any_non_cn = true;
    else if (p->region_unknown) b->any_region_unknown = true;
    else if (p->paused_launch) b->any_paused = true;
    else if (p->calibrating) b->any_calibrating = true;
    else if (p->need_restart) b->any_need_restart = true;
    else if (p->pin_done) {
        if (p->pin_ok && p->cvar_val_after == 0)
            b->any_verified = true;
        else if (p->pin_ok && p->cvar_val_after < 0)
            b->any_locked = true;
        else
            b->any_failed = true;
    } else if (p->pin_started) {
        b->any_pinning = true;
    }
}

static const char *resolve_bucket_state(const state_bucket_t *b, bool is_global) {
    if (!b->present) {
        return (is_global && !g_uncensor_enabled) ? "paused" : "idle";
    }
    if (b->any_calibrating) return "calibrating";
    if (b->any_pinning) return "pinning";
    if (b->any_failed) return "failed";
    if (b->any_need_restart) return "need_restart";
    if (b->any_locked) return "locked";
    if (b->any_region_unknown) return "region_unknown";
    if (b->any_verified && b->any_paused) return "partial";
    if (b->any_verified) return "active";
    if (b->any_paused) return "paused";
    if (b->any_non_cn) return "non_cn";
    return "idle";
}

static void build_state_line_locked(char *buf, size_t cap) {
    int active_proc_count = 0;
    state_bucket_t all_b, forever_b, retail_b;
    memset(&all_b, 0, sizeof(all_b));
    memset(&forever_b, 0, sizeof(forever_b));
    memset(&retail_b, 0, sizeof(retail_b));
    bool any_retail_patched = false;
    bool any_retail_gave_up = false;
    bool any_retail_write_failed = false;

    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].unsupported_flavor_skipped) continue;
        active_proc_count++;
        accumulate_proc_state(&all_b, &g_procs[i]);
        if (g_procs[i].flavor == CNWOW_FLAVOR_FOREVER) {
            accumulate_proc_state(&forever_b, &g_procs[i]);
        } else if (g_procs[i].flavor == CNWOW_FLAVOR_RETAIL) {
            accumulate_proc_state(&retail_b, &g_procs[i]);
            if (!g_procs[i].non_cn_skipped && !g_procs[i].region_unknown && !g_procs[i].paused_launch) {
                if (g_procs[i].retail_patched) any_retail_patched = true;
                if (g_procs[i].retail_gave_up) any_retail_gave_up = true;
                if (g_procs[i].retail_write_failed) any_retail_write_failed = true;
            }
        }
    }
    bool has_game = (active_proc_count > 0);

    const char *uncensor_state = resolve_bucket_state(&all_b, true);
    const char *forever_state  = resolve_bucket_state(&forever_b, false);
    const char *retail_state   = resolve_bucket_state(&retail_b, false);

    /* rpatch: 0=scanning, 1=patched/confirmed, 2=gave_up, 3=write_failed, 4=partial */
    int rpatch = 0;
    if (any_retail_write_failed) rpatch = 3;
    else if (any_retail_patched && any_retail_gave_up) rpatch = 4;
    else if (any_retail_patched) rpatch = 1;
    else if (any_retail_gave_up) rpatch = 2;

    int sip_ok = (cnwow_check_sip_debug_allowed() == 0) ? 1 : 0;

    snprintf(buf, cap,
             "STATE\tsip=%d\tbnet=%d\tgame=%d\tforever=%d\tretail=%d\tprocs=%d\tuncensor=%s\tfstate=%s\trstate=%s\texp=%d\tchaos=%d\tfixed=%d\tenabled=%d\tgear=%s\trpatch=%d\n",
             sip_ok, g_bnet_running ? 1 : 0, has_game ? 1 : 0,
             forever_b.present ? 1 : 0, retail_b.present ? 1 : 0, active_proc_count,
             uncensor_state, forever_state, retail_state,
             g_last_exp, g_chaos_on ? 1 : 0, g_chaos_fixed,
             g_uncensor_enabled ? 1 : 0, g_fast_gear ? "fast" : "idle", rpatch);
}

static void broadcast_state(void) {
    char line[512];
    pthread_mutex_lock(&g_lock);
    build_state_line_locked(line, sizeof(line));
    broadcast_line_locked(line);
    pthread_mutex_unlock(&g_lock);
}

/* ---- Atomic root-owned file writer (temp + fsync + rename) ---- */
static bool atomic_write_file(const char *dir, const char *path, const char *content, size_t len) {
    if (dir && dir[0]) {
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return false;
        if (geteuid() == 0) {
            (void)chown(dir, 0, 0);
            (void)chmod(dir, 0755);
        }
    }
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) return false;

    bool ok = true;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, content + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    if (ok && geteuid() == 0) {
        if (fchown(fd, 0, 0) != 0) ok = false;
    }
    if (ok && fchmod(fd, 0644) != 0) ok = false;
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;

    if (!ok) {
        unlink(tmp);
        return false;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

/* ---- Offset cache (UUID -> uncensor_rva, cvar_ptr_rva) in root-owned /Library/Application Support ---- */
static bool add_offset_locked(const char *uuid, uint64_t uncensor_rva, uint64_t cvar_ptr_rva, bool *out_evicted) {
    if (out_evicted) *out_evicted = false;
    for (int i = 0; i < g_offset_count; i++) {
        if (strcmp(g_offsets[i].uuid, uuid) == 0) {
            g_offsets[i].uncensor_rva = uncensor_rva;
            g_offsets[i].cvar_ptr_rva = cvar_ptr_rva;
            return true;
        }
    }
    if (g_offset_count >= MAX_OFFSETS) {
        /* Evict oldest dynamic entry while preserving built-in entries [0..BUILTIN_OFFSETS-1] */
        if (BUILTIN_OFFSETS >= MAX_OFFSETS) return false;
        memmove(&g_offsets[BUILTIN_OFFSETS], &g_offsets[BUILTIN_OFFSETS + 1],
                sizeof(g_offsets[0]) * (size_t)(MAX_OFFSETS - BUILTIN_OFFSETS - 1));
        g_offset_count = MAX_OFFSETS - 1;
        if (out_evicted) *out_evicted = true;
    }
    snprintf(g_offsets[g_offset_count].uuid, sizeof(g_offsets[0].uuid), "%s", uuid);
    g_offsets[g_offset_count].uncensor_rva = uncensor_rva;
    g_offsets[g_offset_count].cvar_ptr_rva = cvar_ptr_rva;
    g_offset_count++;
    return true;
}

static bool lookup_offset_locked(const char *uuid, uint64_t *out_rva, uint64_t *out_cvar_ptr) {
    for (int i = 0; i < g_offset_count; i++) {
        if (strcmp(g_offsets[i].uuid, uuid) == 0) {
            *out_rva = g_offsets[i].uncensor_rva;
            *out_cvar_ptr = g_offsets[i].cvar_ptr_rva;
            return true;
        }
    }
    return false;
}

static bool save_offsets_to_path_locked(const char *dir, const char *path) {
    char buf[MAX_OFFSETS * 96];
    size_t pos = 0;
    for (int i = 0; i < g_offset_count; i++) {
        int n = snprintf(buf + pos, sizeof(buf) - pos, "%s\t0x%llX\t0x%llX\n",
                         g_offsets[i].uuid,
                         (unsigned long long)g_offsets[i].uncensor_rva,
                         (unsigned long long)g_offsets[i].cvar_ptr_rva);
        if (n < 0 || (size_t)n >= sizeof(buf) - pos) return false;
        pos += (size_t)n;
    }
    return atomic_write_file(dir, path, buf, pos);
}

static bool save_offsets_locked(void) {
    return save_offsets_to_path_locked(CACHE_DIR, CACHE_FILE);
}

static void load_offsets_from_file_locked(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (geteuid() == 0 && st.st_uid != 0)) {
        close(fd);
        return;
    }
    FILE *fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char uuid[40] = {0};
        unsigned long long rva = 0, cptr = 0;
        if (sscanf(line, "%39s\t%llx\t%llx", uuid, &rva, &cptr) >= 2 && rva > 0) {
            (void)add_offset_locked(uuid, (uint64_t)rva, (uint64_t)cptr, NULL);
        }
    }
    fclose(fp);
}

/* ---- Persisted daemon preferences (chaos mode survives reboot without launching GUI) ---- */
static bool save_prefs_to_path_locked(const char *dir, const char *path) {
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "chaos=%d\nfixed=%d\n",
                     g_chaos_on ? 1 : 0, g_chaos_fixed);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return false;
    return atomic_write_file(dir, path, buf, (size_t)n);
}

static bool load_prefs_from_path_locked(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (geteuid() == 0 && st.st_uid != 0)) {
        close(fd);
        return false;
    }
    FILE *fp = fdopen(fd, "r");
    if (!fp) {
        close(fd);
        return false;
    }
    bool got_any = false;
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        int v = 0;
        if (sscanf(line, "chaos=%d", &v) == 1) {
            g_chaos_on = (v != 0);
            got_any = true;
        } else if (sscanf(line, "fixed=%d", &v) == 1) {
            g_chaos_fixed = (v >= 0 && v <= 12) ? v : 0;
            got_any = true;
        }
    }
    fclose(fp);
    return got_any;
}

static void load_offsets(void) {
    bool save_ok = true;
    pthread_mutex_lock(&g_lock);
    g_offset_count = 0;
    /* Built-in verified entries (arm64) */
    (void)add_offset_locked("E95BF3DF-2B77-32EF-A9BB-E6FE867B8D70", 0x6326BD8ULL, 0x6326B20ULL, NULL); /* WoW Forever 1.60.1.71309 */
    (void)add_offset_locked("511EEEFB-B0FE-3CCD-95F3-20F34610C75D", 0x63656B8ULL, 0x6365600ULL, NULL); /* WoW Retail  12.1.7.71319 */

    load_offsets_from_file_locked(CACHE_FILE);
    save_ok = save_offsets_locked();
    /* Only system-wide daemon shares PREFS_FILE; on-demand mode stays isolated to the caller's UserDefaults */
    g_prefs_loaded = g_daemon_mode ? load_prefs_from_path_locked(PREFS_FILE) : false;
    pthread_mutex_unlock(&g_lock);

    if (!save_ok) {
        emit_log("警告: 偏移缓存文件写入失败 (%s)", CACHE_FILE);
    }
}

static cnwow_region_t classify_region(const char *exec_path, char *out_portal, size_t cap) {
    if (out_portal && cap > 0) out_portal[0] = '\0';
    char portal[64] = {0};
    if (!cnwow_read_wtf_value(exec_path, "portal", portal, sizeof(portal)) || portal[0] == '\0') {
        return REGION_UNKNOWN;
    }
    if (out_portal && cap > 0) snprintf(out_portal, cap, "%s", portal);
    return (strcasecmp(portal, "CN") == 0) ? REGION_CN : REGION_NON_CN;
}

static int pick_target_expansion_locked(void) {
    if (!g_chaos_on) return 11;
    if (g_chaos_fixed >= 1 && g_chaos_fixed <= 12) return g_chaos_fixed - 1;
    return (int)(arc4random_uniform(12));
}

/* ---- Per-PID Anti-Censorship Worker Thread ---- */
typedef struct {
    pid_t pid;
    uint64_t start_time_us;
    cnwow_flavor_t flavor;
    char path[4096];
} worker_arg_t;

typedef struct {
    pid_t pid;
    uint64_t start_time_us;
    cnwow_flavor_t flavor;
    uint64_t rva;
} phase1_ctx_t;

static void on_uncensor_phase1(const cnwow_pin_report_t *rep, void *vctx) {
    const phase1_ctx_t *ctx = (const phase1_ctx_t *)vctx;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].pid == ctx->pid && g_procs[i].start_time_us == ctx->start_time_us) {
            g_procs[i].pin_done = true;
            g_procs[i].pin_ok = rep->ok;
            g_procs[i].cvar_val_after = rep->cvar_val_after;
        }
    }
    pthread_mutex_unlock(&g_lock);

    if (rep->ok) {
        const char *mode_str = rep->used_remap ? "共享内存直写" : "内核直写";
        if (rep->cvar_val_after == 0) {
            emit_log("反和谐已生效 [%s] (PID %d, %s, 拦截=%llu次, 耗时=%llums, RVA 0x%llX, overrideArchive=0 已验证)",
                     cnwow_flavor_name(ctx->flavor), ctx->pid, mode_str,
                     (unsigned long long)rep->saw_nonzero_cnt,
                     (unsigned long long)rep->elapsed_ms,
                     (unsigned long long)ctx->rva);
        } else if (rep->cvar_val_after > 0) {
            emit_log("警告: 反和谐锁定后游戏 CVar 值仍为 %d (PID %d, %s, 拦截=%llu次, 耗时=%llums)，请重开一次",
                     rep->cvar_val_after, ctx->pid, mode_str,
                     (unsigned long long)rep->saw_nonzero_cnt,
                     (unsigned long long)rep->elapsed_ms);
        } else {
            emit_log("反和谐已锁定 [%s] (PID %d, %s, 耗时=%llums, RVA 0x%llX)",
                     cnwow_flavor_name(ctx->flavor), ctx->pid, mode_str,
                     (unsigned long long)rep->elapsed_ms,
                     (unsigned long long)ctx->rva);
        }
    } else {
        emit_log("反和谐失败 (PID %d): %s", ctx->pid, rep->error);
    }

    broadcast_state();
}

static void *uncensor_worker(void *arg) {
    worker_arg_t *wa = (worker_arg_t *)arg;
    pid_t pid = wa->pid;
    uint64_t start_time_us = wa->start_time_us;
    cnwow_flavor_t flavor = wa->flavor;
    char path[4096];
    snprintf(path, sizeof(path), "%s", wa->path);
    free(wa);

    cnwow_binary_info_t bin;
    char err[256] = {0};
    /* Fast header-only parse first (skips 4MB __cstring read on cached launches) */
    if (!cnwow_inspect_binary_ex(path, false, &bin, err, sizeof(err))) {
        emit_log("PID %d 二进制解析失败: %s", pid, err);
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_proc_count; i++) {
            if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                g_procs[i].pin_done = true;
                g_procs[i].pin_ok = false;
            }
        }
        pthread_mutex_unlock(&g_lock);
        broadcast_state();
        return NULL;
    }

    uint64_t rva = 0, cvar_ptr_rva = 0;
    pthread_mutex_lock(&g_lock);
    bool cached = lookup_offset_locked(bin.uuid_str, &rva, &cvar_ptr_rva);
    pthread_mutex_unlock(&g_lock);

    if (!cached) {
        /* Full parse including __cstring scan for overrideArchive calibration */
        cnwow_inspect_binary_ex(path, true, &bin, err, sizeof(err));

        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_proc_count; i++) {
            if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) g_procs[i].calibrating = true;
        }
        pthread_mutex_unlock(&g_lock);
        broadcast_state();
        emit_log("检测到新版本 [%s] (UUID %.8s…)，正在自动校准反和谐偏移…",
                 cnwow_flavor_name(flavor), bin.uuid_str);

        /* Allow up to 30s for slow cold-boot __text decryption (exits early if process dies) */
        bool cal_ok = false;
        cnwow_calibration_t cal;
        memset(&cal, 0, sizeof(cal));
        for (int attempt = 0; attempt < 60 && g_running; attempt++) {
            usleep(500000);
            if (kill(pid, 0) != 0 && errno == ESRCH) {
                snprintf(cal.error, sizeof(cal.error), "目标进程在校准完成前已退出");
                break;
            }
            mach_port_t task = MACH_PORT_NULL;
            if (cnwow_attach_task(pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) continue;
            uint64_t base = 0;
            char m[32] = {0};
            if (cnwow_get_main_base(task, &base, m, sizeof(m))) {
                if (cnwow_auto_calibrate(task, base, &bin, &cal)) {
                    cal_ok = true;
                    mach_port_deallocate(mach_task_self(), task);
                    break;
                }
            }
            mach_port_deallocate(mach_task_self(), task);
        }

        bool cache_saved = false;
        bool evicted_old = false;
        pthread_mutex_lock(&g_lock);
        if (cal_ok) {
            if (add_offset_locked(bin.uuid_str, cal.uncensor_rva, cal.cvar_ptr_rva, &evicted_old)) {
                cache_saved = save_offsets_locked();
            }
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                    g_procs[i].calibrating = false;
                    g_procs[i].need_restart = true;
                }
            }
        } else {
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                    g_procs[i].calibrating = false;
                    g_procs[i].pin_done = true;
                    g_procs[i].pin_ok = false;
                }
            }
        }
        pthread_mutex_unlock(&g_lock);

        if (cal_ok) {
            if (evicted_old) {
                emit_log("提示: 偏移缓存已满 (%d 条)，已自动淘汰最早的旧版本记录", MAX_OFFSETS);
            }
            if (cache_saved) {
                emit_log("新版本校准成功! RVA=0x%llX (已自动缓存)，请重启一次游戏即可立即生效",
                         (unsigned long long)cal.uncensor_rva);
            } else {
                emit_log("新版本校准成功! RVA=0x%llX（警告: 缓存写盘失败，请重启游戏生效；重开后台后可能需重新校准）",
                         (unsigned long long)cal.uncensor_rva);
            }
        } else {
            emit_log("新版本自动校准失败: %s", cal.error[0] ? cal.error : "未知错误");
        }
        broadcast_state();
        return NULL;
    }

    phase1_ctx_t pctx = { pid, start_time_us, flavor, rva };
    cnwow_pin_report_t rep;
    cnwow_pin_uncensor_ex(
        pid, &bin, rva, cvar_ptr_rva, PIN_WINDOW_MS, PATCH_GUARD_MS,
        &g_running, on_uncensor_phase1, &pctx, &rep
    );
    if (rep.late_intercepts > 0) {
        emit_log("登录阶段补充拦截 [%s] (PID %d): 重新压回 %llu 次",
                 cnwow_flavor_name(flavor), pid, (unsigned long long)rep.late_intercepts);
    }
    return NULL;
}

static uint64_t wall_now_us(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec;
}

static uint64_t helper_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* ---- Adaptive Low-Power Process Watcher (1 sysctl per tick; 15ms burst / 40ms bnet / 500ms standby) ---- */
static void *watch_thread(void *arg) {
    (void)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);

    cnwow_proc_t boot_procs[MAX_PROCS];
    bool boot_bnet = false;
    bool uid_filter = is_uid_isolated_mode();
    int nb = cnwow_scan_processes_for_uid(boot_procs, MAX_PROCS, &boot_bnet, uid_filter, g_allowed_uid);
    if (nb < 0) {
        emit_log("警告: 启动时读取系统进程列表失败，将在下一轮重试");
        nb = 0;
    }
    uint64_t boot_ms = helper_monotonic_ms();
    uint64_t boot_us = wall_now_us();

    cnwow_region_t boot_reg[MAX_PROCS];
    bool boot_supported[MAX_PROCS];
    for (int i = 0; i < nb; i++) {
        boot_supported[i] = is_supported_flavor(boot_procs[i].flavor);
        boot_reg[i] = boot_supported[i] ? classify_region(boot_procs[i].path, NULL, 0) : REGION_UNKNOWN;
    }

    int boot_need_restart_cnt = 0;
    pthread_mutex_lock(&g_lock);
    g_bnet_running = boot_bnet;
    for (int i = 0; i < nb && g_proc_count < MAX_PROCS; i++) {
        tracked_proc_t *tp = &g_procs[g_proc_count++];
        memset(tp, 0, sizeof(*tp));
        tp->pid = boot_procs[i].pid;
        tp->start_time_us = boot_procs[i].start_time_us;
        tp->flavor = boot_procs[i].flavor;
        snprintf(tp->path, sizeof(tp->path), "%s", boot_procs[i].path);
        tp->cvar_val_after = -1;
        if (!boot_supported[i]) {
            tp->unsupported_flavor_skipped = true;
            tp->retail_done = true;
            continue;
        }
        tp->pin_started = true;
        tp->pin_done = false;
        tp->non_cn_skipped = (boot_reg[i] == REGION_NON_CN);
        tp->region_unknown = (boot_reg[i] == REGION_UNKNOWN);
        tp->need_restart   = (boot_reg[i] == REGION_CN);
        if (tp->need_restart) boot_need_restart_cnt++;
        tp->target_exp = pick_target_expansion_locked();
        uint64_t age_ms = (boot_procs[i].start_time_us > 0 && boot_us > boot_procs[i].start_time_us)
                              ? ((boot_us - boot_procs[i].start_time_us) / 1000ULL)
                              : 0;
        tp->launch_ms = (age_ms < boot_ms) ? (boot_ms - age_ms) : 0;
        if (age_ms >= (uint64_t)RETAIL_ACTIVE_S * 1000ULL) {
            /* Already running past 2-min window: hands off, do not scan old game process */
            tp->retail_gave_up = true;
            tp->retail_done = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    for (int i = 0; i < nb; i++) {
        if (!boot_supported[i]) {
            emit_log("PID %d [%s]: 未适配客户端版本（仅支持正式服与无限服），已安全跳过",
                     boot_procs[i].pid, cnwow_flavor_name(boot_procs[i].flavor));
        }
    }
    if (boot_need_restart_cnt > 0) {
        emit_log("检测到已有 %d 个运行中的国服游戏进程（反和谐需在游戏启动前开启本工具，请重启游戏）",
                 boot_need_restart_cnt);
    }

    uint64_t ms_since_heartbeat = 0;
    bool scan_err_logged = false;
    while (g_running) {
        if (!g_daemon_mode && g_parent_pid > 1) {
            if (kill(g_parent_pid, 0) != 0 && errno == ESRCH) {
                g_running = 0;
                break;
            }
        }

        cnwow_proc_t cur[MAX_PROCS];
        bool bnet_now = false;
        int n = cnwow_scan_processes_for_uid(cur, MAX_PROCS, &bnet_now, uid_filter, g_allowed_uid);
        if (n < 0) {
            /* Transient sysctl/memory failure: preserve last valid snapshot instead of clearing g_procs */
            if (!scan_err_logged) {
                emit_log("警告: 暂时无法读取系统进程列表，保留当前状态并继续重试");
                scan_err_logged = true;
            }
            struct timespec rel = { 0, 100000000L }; /* 100ms */
            pthread_mutex_lock(&g_lock);
            if (g_running) pthread_cond_timedwait_relative_np(&g_watch_cond, &g_lock, &rel);
            pthread_mutex_unlock(&g_lock);
            continue;
        }
        scan_err_logged = false;
        time_t now_s = time(NULL);
        bool changed = false;

        /* Step 1: Under lock, prune exited/reused PIDs and collect newly launched indices */
        int new_idx[MAX_PROCS];
        int nnew = 0;
        pthread_mutex_lock(&g_lock);
        if (bnet_now != g_bnet_running) {
            g_bnet_running = bnet_now;
            changed = true;
        }
        bool wake_burst = g_uncensor_enabled && (now_s < g_wake_until);
        bool fast = g_uncensor_enabled && (g_bnet_running || wake_burst);
        if (fast != g_fast_gear) {
            g_fast_gear = fast;
            changed = true;
        }

        int w = 0;
        for (int i = 0; i < g_proc_count; i++) {
            bool alive = false;
            for (int j = 0; j < n; j++) {
                if (g_procs[i].pid == cur[j].pid &&
                    g_procs[i].start_time_us == cur[j].start_time_us) {
                    alive = true;
                    break;
                }
            }
            if (alive) {
                if (w != i) g_procs[w] = g_procs[i];
                w++;
            } else {
                changed = true;
            }
        }
        g_proc_count = w;

        for (int i = 0; i < n; i++) {
            bool known = false;
            for (int j = 0; j < g_proc_count; j++) {
                if (g_procs[j].pid == cur[i].pid &&
                    g_procs[j].start_time_us == cur[i].start_time_us) {
                    known = true;
                    break;
                }
            }
            if (!known && nnew < MAX_PROCS) {
                new_idx[nnew++] = i;
            }
        }
        pthread_mutex_unlock(&g_lock);

        /* Step 2: Outside lock, enforce flavor allowlist & Config.wtf portal gate only for newly launched PIDs.
         * Fail-closed rule: only Retail/Forever with explicit portal="CN" are attached; everything else is skipped. */
        typedef struct {
            bool supported;
            cnwow_region_t region;
            char portal[64];
            bool spawn_failed;
        } wtf_gate_t;
        wtf_gate_t gates[MAX_PROCS];
        for (int k = 0; k < nnew; k++) {
            int i = new_idx[k];
            memset(&gates[k], 0, sizeof(gates[k]));
            gates[k].supported = is_supported_flavor(cur[i].flavor);
            if (gates[k].supported) {
                gates[k].region = classify_region(cur[i].path, gates[k].portal, sizeof(gates[k].portal));
            }
        }

        /* Step 3: Under lock, register new processes & launch anti-censorship workers */
        uint64_t now_ms = helper_monotonic_ms();
        bool wake_retail = false;
        pthread_mutex_lock(&g_lock);
        for (int k = 0; k < nnew && g_proc_count < MAX_PROCS; k++) {
            int i = new_idx[k];
            tracked_proc_t *tp = &g_procs[g_proc_count++];
            memset(tp, 0, sizeof(*tp));
            tp->pid = cur[i].pid;
            tp->start_time_us = cur[i].start_time_us;
            tp->flavor = cur[i].flavor;
            snprintf(tp->path, sizeof(tp->path), "%s", cur[i].path);
            tp->cvar_val_after = -1;
            if (!gates[k].supported) {
                tp->unsupported_flavor_skipped = true;
                tp->retail_done = true;
                continue;
            }
            tp->non_cn_skipped = (gates[k].region == REGION_NON_CN);
            tp->region_unknown = (gates[k].region == REGION_UNKNOWN);
            tp->target_exp = pick_target_expansion_locked();
            tp->launch_ms = now_ms;
            tp->last_retail_scan_ms = 0;
            if (tp->flavor == CNWOW_FLAVOR_RETAIL && gates[k].region == REGION_CN) {
                g_last_exp = tp->target_exp;
                if (g_uncensor_enabled) wake_retail = true;
            }
            changed = true;

            if (gates[k].region != REGION_CN) {
                /* Non-CN or region-unknown: fail-closed, never attach or patch */
            } else if (!g_uncensor_enabled) {
                tp->paused_launch = true;
            } else {
                tp->pin_started = true;
                worker_arg_t *wa = (worker_arg_t *)malloc(sizeof(worker_arg_t));
                bool spawned = false;
                if (wa) {
                    wa->pid = cur[i].pid;
                    wa->start_time_us = cur[i].start_time_us;
                    wa->flavor = cur[i].flavor;
                    snprintf(wa->path, sizeof(wa->path), "%s", cur[i].path);
                    pthread_t th;
                    if (pthread_create(&th, NULL, uncensor_worker, wa) == 0) {
                        pthread_detach(th);
                        spawned = true;
                    } else {
                        free(wa);
                    }
                }
                if (!spawned) {
                    tp->pin_done = true;
                    tp->pin_ok = false;
                    gates[k].spawn_failed = true;
                }
            }
        }
        if (wake_retail) {
            g_retail_wake_seq++;
            pthread_cond_broadcast(&g_watch_cond);
        }
        bool is_fast = g_fast_gear;
        uint64_t seq_before_sleep = g_watch_wake_seq;
        pthread_mutex_unlock(&g_lock);

        for (int k = 0; k < nnew; k++) {
            int i = new_idx[k];
            if (!gates[k].supported) {
                emit_log("PID %d [%s]: 未适配客户端版本（仅支持正式服与无限服），已安全跳过",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor));
            } else if (gates[k].region == REGION_NON_CN) {
                emit_log("PID %d [%s]: 区域为 %s（非国服），已全部跳过",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor), gates[k].portal);
            } else if (gates[k].region == REGION_UNKNOWN) {
                emit_log("PID %d [%s]: 未检测到 Config.wtf 区服配置，已安全跳过（登录一次国服后重启游戏生效）",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor));
            } else if (gates[k].spawn_failed) {
                emit_log("错误: 无法为 PID %d [%s] 启动反和谐工作线程",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor));
            }
        }

        uint32_t sleep_ms = wake_burst ? 15u : (is_fast ? 40u : 500u);
        if (changed) {
            broadcast_state();
            ms_since_heartbeat = 0;
        } else {
            ms_since_heartbeat += sleep_ms;
            if (ms_since_heartbeat >= 1000ULL) {
                broadcast_state();
                ms_since_heartbeat = 0;
            }
        }

        /* Condition-variable sleep: wakes in <0.1ms on WAKE / ENABLED / QUIT instead of waiting out 500ms */
        struct timespec rel;
        rel.tv_sec  = (time_t)(sleep_ms / 1000u);
        rel.tv_nsec = (long)(sleep_ms % 1000u) * 1000000L;
        pthread_mutex_lock(&g_lock);
        if (g_running && g_watch_wake_seq == seq_before_sleep) {
            pthread_cond_timedwait_relative_np(&g_watch_cond, &g_lock, &rel);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* ---- Retail (_retail_) Loading Screen Patcher State Machine & Thread ---- */
typedef enum {
    RETAIL_PLAN_WAIT = 0,         /* Not due yet */
    RETAIL_PLAN_SCAN_INITIAL = 1, /* Scanning for parsed runtime copies (0 or < expected) */
    RETAIL_PLAN_SCAN_CONFIRM = 2, /* >= expected parsed copies seen; running post-delay stability check */
    RETAIL_PLAN_GIVE_UP = 3,      /* 2-min window expired without seeing any parsed copy */
    RETAIL_PLAN_DONE_SINGLE = 4,  /* >= 1 parsed copy patched; post-first-parsed cap reached cleanly */
} retail_plan_t;

typedef enum {
    RETAIL_EVT_NONE = 0,
    RETAIL_EVT_RAW_ONLY,
    RETAIL_EVT_FIRST_PARSED,
    RETAIL_EVT_EXTRA_PARSED,
    RETAIL_EVT_CONFIRM_REARMED,
    RETAIL_EVT_CONFIRM_DONE,
    RETAIL_EVT_WRITE_FAILED,
} retail_evt_t;

static retail_plan_t retail_plan_next(const tracked_proc_t *p, uint64_t now_ms, bool *out_urgent) {
    if (!p || p->retail_done || p->retail_gave_up) return RETAIL_PLAN_WAIT;

    uint64_t age_ms = (now_ms >= p->launch_ms) ? (now_ms - p->launch_ms) : 0;

    if (!p->retail_patched) {
        if (age_ms >= (uint64_t)RETAIL_ACTIVE_S * 1000ULL) {
            return RETAIL_PLAN_GIVE_UP;
        }
        if (age_ms < RETAIL_FAST_WINDOW_MS) {
            /* Critical login-screen window (<10s): fast 150ms NEON scans to beat warm-start login art */
            if (out_urgent) *out_urgent = true;
            if (p->last_retail_scan_ms == 0 || (now_ms - p->last_retail_scan_ms) >= 150ULL) {
                return RETAIL_PLAN_SCAN_INITIAL;
            }
            return RETAIL_PLAN_WAIT;
        }
        /* Slow cold-boot fallback (10s..120s): low-power 3s interval */
        if (p->last_retail_scan_ms == 0 || (now_ms - p->last_retail_scan_ms) >= 3000ULL) {
            return RETAIL_PLAN_SCAN_INITIAL;
        }
        return RETAIL_PLAN_WAIT;
    }

    if (p->retail_parsed_peak < RETAIL_EXPECTED_PARSED) {
        /* 1 parsed copy seen so far: keep monitoring for staggered 2nd parsed copy (cold starts!) */
        uint64_t since_first = (p->retail_first_parsed_ms > 0 && now_ms >= p->retail_first_parsed_ms)
                                   ? (now_ms - p->retail_first_parsed_ms)
                                   : 0;
        if (since_first >= RETAIL_COMPLETION_LIMIT_MS) {
            return RETAIL_PLAN_DONE_SINGLE;
        }
        uint64_t idle_ms = (now_ms >= p->last_retail_scan_end_ms)
                               ? (now_ms - p->last_retail_scan_end_ms)
                               : 0;
        if (since_first < RETAIL_COMPLETION_FAST_MS) {
            if (out_urgent) *out_urgent = true;
            return (idle_ms >= 250ULL) ? RETAIL_PLAN_SCAN_INITIAL : RETAIL_PLAN_WAIT;
        }
        return (idle_ms >= 1000ULL) ? RETAIL_PLAN_SCAN_INITIAL : RETAIL_PLAN_WAIT;
    }

    /* >= RETAIL_EXPECTED_PARSED seen: wait for stability confirmation timer, then run confirm pass */
    if (out_urgent) *out_urgent = true;
    return (now_ms >= p->parsed_confirm_at_ms) ? RETAIL_PLAN_SCAN_CONFIRM : RETAIL_PLAN_WAIT;
}

static retail_evt_t retail_apply_scan_result(
    tracked_proc_t *p,
    retail_plan_t plan,
    const cnwow_retail_scan_t *stats,
    uint64_t done_ms,
    bool *out_broadcast,
    bool *out_easter
) {
    if (out_broadcast) *out_broadcast = false;
    if (out_easter) *out_easter = false;
    if (!p || !stats) return RETAIL_EVT_NONE;

    p->last_retail_scan_end_ms = done_ms;
    if (stats->raw_matched > 0) p->retail_raw_seen = true;

    uint64_t since_first = (p->retail_first_parsed_ms > 0 && done_ms >= p->retail_first_parsed_ms)
                               ? (done_ms - p->retail_first_parsed_ms)
                               : 0;

    if (stats->parsed_write_failed > 0) {
        bool was_wf = p->retail_write_failed;
        p->retail_write_failed = true;
        if (plan == RETAIL_PLAN_SCAN_CONFIRM ||
            (p->retail_patched && since_first >= RETAIL_COMPLETION_LIMIT_MS)) {
            p->retail_done = true;
        }
        if (!was_wf || plan == RETAIL_PLAN_SCAN_CONFIRM) {
            if (out_broadcast) *out_broadcast = true;
            return RETAIL_EVT_WRITE_FAILED;
        }
        return RETAIL_EVT_NONE;
    }

    if (plan == RETAIL_PLAN_SCAN_CONFIRM) {
        if (p->retail_write_failed) {
            p->retail_write_failed = false;
            if (out_broadcast) *out_broadcast = true;
        }
        if (stats->parsed_matched > p->retail_parsed_peak) {
            p->retail_parsed_peak = stats->parsed_matched;
        }
        if (stats->patched > 0 && since_first < RETAIL_COMPLETION_LIMIT_MS) {
            p->parsed_confirm_at_ms = done_ms + RETAIL_CONFIRM_DELAY_MS;
            return RETAIL_EVT_CONFIRM_REARMED;
        }
        p->retail_done = true;
        return RETAIL_EVT_CONFIRM_DONE;
    }

    if (stats->parsed_matched > 0) {
        bool was_patched = p->retail_patched;
        bool was_wf = p->retail_write_failed;
        p->retail_patched = true;
        p->retail_write_failed = false;
        if (p->retail_first_parsed_ms == 0) p->retail_first_parsed_ms = done_ms;
        if (stats->parsed_matched > p->retail_parsed_peak) {
            p->retail_parsed_peak = stats->parsed_matched;
        }
        if (p->target_exp == 6) {
            /* Target is 7.0 Legion: no modification needed, stop immediately */
            p->retail_done = true;
        } else if (p->retail_parsed_peak >= RETAIL_EXPECTED_PARSED) {
            p->parsed_confirm_at_ms = done_ms + RETAIL_CONFIRM_DELAY_MS;
        }
        if (!was_patched) {
            if (!p->retail_logged_easter) {
                p->retail_logged_easter = true;
                if (out_easter) *out_easter = true;
            }
            if (out_broadcast) *out_broadcast = true;
            return RETAIL_EVT_FIRST_PARSED;
        }
        if (was_wf && out_broadcast) *out_broadcast = true;
        return (stats->patched > 0) ? RETAIL_EVT_EXTRA_PARSED : RETAIL_EVT_NONE;
    }

    if (stats->raw_matched > 0 && stats->patched > 0) {
        return p->retail_patched ? RETAIL_EVT_EXTRA_PARSED : RETAIL_EVT_RAW_ONLY;
    }
    return RETAIL_EVT_NONE;
}

static void *retail_thread(void *arg) {
    (void)arg;
    bool cur_urgent_qos = false;
    while (g_running) {
        pid_t todo_pid[MAX_PROCS];
        uint64_t todo_start[MAX_PROCS];
        int todo_target[MAX_PROCS];
        retail_plan_t todo_plan[MAX_PROCS];
        int ntodo = 0;

        pid_t gave_up_pids[MAX_PROCS];
        bool gave_up_raw[MAX_PROCS];
        int ngave = 0;

        pid_t single_done_pids[MAX_PROCS];
        int single_done_peak[MAX_PROCS];
        bool single_done_wf[MAX_PROCS];
        int nsingle = 0;

        bool any_urgent = false;
        uint64_t now_ms = helper_monotonic_ms();
        uint64_t rseq = 0;

        pthread_mutex_lock(&g_lock);
        rseq = g_retail_wake_seq;
        if (g_uncensor_enabled) {
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].flavor != CNWOW_FLAVOR_RETAIL ||
                    g_procs[i].paused_launch ||
                    g_procs[i].non_cn_skipped ||
                    g_procs[i].region_unknown ||
                    g_procs[i].retail_done ||
                    g_procs[i].retail_gave_up) {
                    continue;
                }
                retail_plan_t plan = retail_plan_next(&g_procs[i], now_ms, &any_urgent);
                if (plan == RETAIL_PLAN_GIVE_UP) {
                    g_procs[i].retail_gave_up = true;
                    g_procs[i].retail_done = true;
                    gave_up_pids[ngave] = g_procs[i].pid;
                    gave_up_raw[ngave] = g_procs[i].retail_raw_seen;
                    ngave++;
                } else if (plan == RETAIL_PLAN_DONE_SINGLE) {
                    g_procs[i].retail_done = true;
                    single_done_pids[nsingle] = g_procs[i].pid;
                    single_done_peak[nsingle] = g_procs[i].retail_parsed_peak;
                    single_done_wf[nsingle] = g_procs[i].retail_write_failed;
                    nsingle++;
                } else if (plan == RETAIL_PLAN_SCAN_INITIAL || plan == RETAIL_PLAN_SCAN_CONFIRM) {
                    g_procs[i].last_retail_scan_ms = now_ms;
                    todo_pid[ntodo] = g_procs[i].pid;
                    todo_start[ntodo] = g_procs[i].start_time_us;
                    todo_target[ntodo] = g_procs[i].target_exp;
                    todo_plan[ntodo] = plan;
                    ntodo++;
                }
            }
        }
        pthread_mutex_unlock(&g_lock);

        if (any_urgent != cur_urgent_qos) {
            pthread_set_qos_class_self_np(any_urgent ? QOS_CLASS_USER_INTERACTIVE : QOS_CLASS_UTILITY, 0);
            cur_urgent_qos = any_urgent;
        }

        if (ngave > 0) {
            for (int i = 0; i < ngave; i++) {
                if (gave_up_raw[i]) {
                    emit_log("正式服载入界面 (PID %d): 2分钟内未检测到运行时解析表（已修原始副本），已停止扫描",
                             gave_up_pids[i]);
                } else {
                    emit_log("正式服载入界面 (PID %d): 2分钟内未匹配到 DB2 特征（反和谐不受影响），已停止扫描",
                             gave_up_pids[i]);
                }
            }
            broadcast_state();
        }
        for (int i = 0; i < nsingle; i++) {
            if (single_done_wf[i]) {
                emit_log("正式服载入界面 (PID %d): 已监听 25 秒，仍存在写入失败（运行时=%d 处），已停止扫描",
                         single_done_pids[i], single_done_peak[i]);
            } else {
                emit_log("正式服载入界面 (PID %d): 已持续监听 25 秒（运行时=%d 处，无新增副本），扫描完成",
                         single_done_pids[i], single_done_peak[i]);
            }
        }

        for (int i = 0; i < ntodo && g_running; i++) {
            uint64_t scan_t0 = helper_monotonic_ms();
            cnwow_retail_scan_t stats;
            cnwow_patch_retail_locale(todo_pid[i], todo_target[i], &stats);
            uint64_t done_ms = helper_monotonic_ms();
            uint64_t scan_ms = (done_ms >= scan_t0) ? (done_ms - scan_t0) : 0;

            bool found = false;
            bool need_broadcast = false;
            bool log_easter = false;
            bool is_done_now = false;
            int peak_now = 0;
            retail_evt_t evt = RETAIL_EVT_NONE;

            pthread_mutex_lock(&g_lock);
            for (int j = 0; j < g_proc_count; j++) {
                if (g_procs[j].pid == todo_pid[i] && g_procs[j].start_time_us == todo_start[i]) {
                    found = true;
                    evt = retail_apply_scan_result(&g_procs[j], todo_plan[i], &stats, done_ms,
                                                   &need_broadcast, &log_easter);
                    is_done_now = g_procs[j].retail_done;
                    peak_now = g_procs[j].retail_parsed_peak;
                    if (evt == RETAIL_EVT_FIRST_PARSED) {
                        g_last_exp = todo_target[i];
                    }
                    break;
                }
            }
            pthread_mutex_unlock(&g_lock);

            if (!found) continue;

            switch (evt) {
                case RETAIL_EVT_WRITE_FAILED:
                    if (todo_plan[i] == RETAIL_PLAN_SCAN_CONFIRM) {
                        emit_log("警告: 正式服载入界面复核写入失败 (PID %d, 失败=%d 处, 原始=%d, 运行时=%d, 耗时 %llums)",
                                 todo_pid[i], stats.parsed_write_failed, stats.raw_matched, stats.parsed_matched,
                                 (unsigned long long)scan_ms);
                    } else {
                        emit_log("警告: 正式服载入界面匹配 %d 处但写入失败 %d 处 (PID %d, 耗时 %llums)",
                                 stats.parsed_matched, stats.parsed_write_failed, todo_pid[i],
                                 (unsigned long long)scan_ms);
                    }
                    break;

                case RETAIL_EVT_FIRST_PARSED: {
                    const char *tail = is_done_now ? "扫描完成"
                                     : (peak_now >= RETAIL_EXPECTED_PARSED ? "即将复核…" : "继续监听补充副本…");
                    if (stats.patched > 0) {
                        emit_log("正式服载入界面 (PID %d): 已修改 %d 处 → %d.0 (原始=%d, 运行时=%d, 单次扫描 %llums，%s)",
                                 todo_pid[i], stats.patched, todo_target[i] + 1,
                                 stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms, tail);
                    } else {
                        emit_log("正式服载入界面 (PID %d): 已确认运行时表即为 %d.0 (原始=%d, 运行时=%d, 无需修改，耗时 %llums，%s)",
                                 todo_pid[i], todo_target[i] + 1,
                                 stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms, tail);
                    }
                    if (log_easter) {
                        if (todo_target[i] == 6) emit_log("你中奖了！扎昆守护着你！");
                        else if (todo_target[i] == 2) emit_log("龙飞走了，堡垒化了…");
                        else if (todo_target[i] == 1) emit_log("光源远征了…");
                    }
                    break;
                }

                case RETAIL_EVT_EXTRA_PARSED: {
                    const char *tail = (peak_now >= RETAIL_EXPECTED_PARSED) ? "即将复核…" : "继续监听补充副本…";
                    emit_log("正式服载入界面 (PID %d): 补充修改 %d 处 → %d.0 (原始=%d, 运行时=%d, 耗时 %llums，%s)",
                             todo_pid[i], stats.patched, todo_target[i] + 1,
                             stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms, tail);
                    break;
                }

                case RETAIL_EVT_CONFIRM_REARMED:
                    emit_log("正式服载入界面 (PID %d): 复核补修 %d 处 → %d.0 (原始=%d, 运行时=%d, 耗时 %llums，继续复核…)",
                             todo_pid[i], stats.patched, todo_target[i] + 1,
                             stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms);
                    break;

                case RETAIL_EVT_CONFIRM_DONE:
                    if (stats.patched > 0) {
                        emit_log("正式服载入界面 (PID %d): 复核补修 %d 处 → %d.0 (原始=%d, 运行时=%d, 耗时 %llums，扫描完成)",
                                 todo_pid[i], stats.patched, todo_target[i] + 1,
                                 stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms);
                    } else {
                        emit_log("正式服载入界面 (PID %d): 复核稳定 (原始=%d, 运行时=%d, 耗时 %llums，扫描完成)",
                                 todo_pid[i], stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms);
                    }
                    break;

                case RETAIL_EVT_RAW_ONLY:
                    emit_log("正式服载入界面 (PID %d): 已修原始副本 %d 处 → %d.0 (耗时 %llums，等待运行时表…)",
                             todo_pid[i], stats.patched, todo_target[i] + 1, (unsigned long long)scan_ms);
                    break;

                case RETAIL_EVT_NONE:
                default:
                    break;
            }

            if (need_broadcast) broadcast_state();
        }

        struct timespec rel = { 0, any_urgent ? 80000000L : 500000000L };
        pthread_mutex_lock(&g_lock);
        if (g_running && g_retail_wake_seq == rseq) {
            pthread_cond_timedwait_relative_np(&g_watch_cond, &g_lock, &rel);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void handle_client_cmd(int fd, const char *line) {
    if (strncmp(line, "MODE\t", 5) == 0) {
        int ch = 0, fx = 0;
        if (sscanf(line + 5, "%d\t%d", &ch, &fx) == 2) {
            bool saved = true;
            pthread_mutex_lock(&g_lock);
            g_chaos_on = (ch != 0);
            g_chaos_fixed = (fx >= 0 && fx <= 12) ? fx : 0;
            if (g_daemon_mode) {
                g_prefs_loaded = true;
                saved = save_prefs_to_path_locked(CACHE_DIR, PREFS_FILE);
            }
            pthread_mutex_unlock(&g_lock);
            if (!saved) {
                emit_log("警告: 混乱模式偏好写盘失败 (%s)", PREFS_FILE);
            }
            broadcast_state();
        }
    } else if (strncmp(line, "ENABLED\t", 8) == 0) {
        int en = 1;
        if (sscanf(line + 8, "%d", &en) == 1) {
            bool next = (en != 0);
            bool changed = false;
            pthread_mutex_lock(&g_lock);
            if (g_uncensor_enabled != next) {
                g_uncensor_enabled = next;
                changed = true;
                g_watch_wake_seq++;
                pthread_cond_broadcast(&g_watch_cond);
            }
            pthread_mutex_unlock(&g_lock);
            if (changed) {
                emit_log(next ? "反和谐已启用（后续新启动的游戏将自动生效）"
                              : "反和谐已暂停（后续新启动的游戏将保持原版，不会介入）");
                broadcast_state();
            }
        }
    } else if (strncmp(line, "WAKE", 4) == 0) {
        pthread_mutex_lock(&g_lock);
        g_wake_until = time(NULL) + 15;
        g_fast_gear = g_uncensor_enabled;
        g_watch_wake_seq++;
        pthread_cond_broadcast(&g_watch_cond);
        pthread_mutex_unlock(&g_lock);
        broadcast_state();
    } else if (strncmp(line, "PING", 4) == 0 || strncmp(line, "STATUS", 6) == 0) {
        char st[512];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(st, sizeof(st));
        send_line_to_fd_locked(fd, st);
        pthread_mutex_unlock(&g_lock);
    } else if (strncmp(line, "QUIT", 4) == 0) {
        if (!g_daemon_mode) {
            g_running = 0;
            pthread_mutex_lock(&g_lock);
            g_watch_wake_seq++;
            pthread_cond_broadcast(&g_watch_cond);
            pthread_mutex_unlock(&g_lock);
        }
    }
}

static int g_pid_fd = -1;

/*
 * Stateful per-connection line framer (#14):
 *  - Handles partial commands split across recv() calls without executing incomplete fragments.
 *  - Delivers multiple coalesced lines in order.
 *  - Drops overlong unterminated lines (> CLIENT_INBUF_CAP-1) cleanly until the next '\n'.
 *  - On EOF (eof == true), flushes any remaining valid non-empty trailing line.
 */
static int extract_client_lines(client_slot_t *c, const char *chunk, size_t n, bool eof,
                                char out_lines[][CLIENT_INBUF_CAP], int max_lines,
                                size_t *out_consumed) {
    int count = 0;
    size_t i = 0;
    for (; i < n; i++) {
        if (count >= max_lines) break;
        char ch = chunk[i];
        if (c->in_discard) {
            if (ch == '\n') c->in_discard = false;
            continue;
        }
        if (ch == '\n') {
            while (c->inlen > 0 && c->inbuf[c->inlen - 1] == '\r') c->inlen--;
            if (c->inlen > 0) {
                memcpy(out_lines[count], c->inbuf, c->inlen);
                out_lines[count][c->inlen] = '\0';
                count++;
            }
            c->inlen = 0;
        } else {
            if (c->inlen + 1 < CLIENT_INBUF_CAP) {
                c->inbuf[c->inlen++] = ch;
            } else {
                /* Line exceeds buffer cap without '\n': discard until next newline */
                c->inlen = 0;
                c->in_discard = true;
            }
        }
    }
    if (eof && i == n && !c->in_discard && c->inlen > 0 && count < max_lines) {
        while (c->inlen > 0 && c->inbuf[c->inlen - 1] == '\r') c->inlen--;
        if (c->inlen > 0) {
            memcpy(out_lines[count], c->inbuf, c->inlen);
            out_lines[count][c->inlen] = '\0';
            count++;
        }
        c->inlen = 0;
    }
    if (out_consumed) *out_consumed = i;
    return count;
}

#ifndef CNWOW_HELPER_TEST
int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--daemon") == 0) {
            g_daemon_mode = true;
        } else if (strcmp(argv[i], "--parent-pid") == 0 && i + 1 < argc) {
            g_parent_pid = (pid_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--uid") == 0 && i + 1 < argc) {
            g_allowed_uid = (uid_t)strtoul(argv[++i], NULL, 10);
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (geteuid() != 0) {
        fprintf(stderr, "cnwow-helper must run as root\n");
        return 1;
    }

    g_pid_fd = cnwow_acquire_instance_lock(PID_PATH, 0);
    if (g_pid_fd < 0) {
        fprintf(stderr, "cnwow-helper: failed to acquire instance lock (%s)\n", PID_PATH);
        return 1;
    }

    load_offsets();
    {
        pthread_mutex_lock(&g_lock);
        int noff = g_offset_count;
        bool ch_on = g_chaos_on;
        int ch_fx = g_chaos_fixed;
        pthread_mutex_unlock(&g_lock);
        if (g_daemon_mode && ch_on) {
            emit_log("核心服务 v%s 已启动 (免密常驻，已加载 %d 条版本偏移，已恢复混乱模式=%d)",
                     HELPER_VER, noff, ch_fx);
        } else if (g_daemon_mode) {
            emit_log("核心服务 v%s 已启动 (免密常驻，已加载 %d 条版本偏移)",
                     HELPER_VER, noff);
        } else if (is_uid_isolated_mode()) {
            emit_log("核心服务 v%s 已启动 (按需模式，仅限 UID %u，已加载 %d 条版本偏移)",
                     HELPER_VER, (unsigned)g_allowed_uid, noff);
        } else {
            emit_log("核心服务 v%s 已启动 (按需模式，已加载 %d 条版本偏移)",
                     HELPER_VER, noff);
        }
    }

    unlink(SOCK_PATH);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        cnwow_release_instance_lock(&g_pid_fd);
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCK_PATH);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(srv);
        cnwow_release_instance_lock(&g_pid_fd);
        return 1;
    }
    if (is_uid_isolated_mode() && chown(SOCK_PATH, g_allowed_uid, 0) == 0) {
        chmod(SOCK_PATH, 0600);
    } else {
        chmod(SOCK_PATH, 0666);
    }
    if (listen(srv, 8) != 0) {
        perror("listen");
        close(srv);
        unlink(SOCK_PATH);
        cnwow_release_instance_lock(&g_pid_fd);
        return 1;
    }
    fcntl(srv, F_SETFL, O_NONBLOCK);

    pthread_t th_watch, th_retail;
    if (pthread_create(&th_watch, NULL, watch_thread, NULL) != 0) {
        fprintf(stderr, "cnwow-helper: failed to start watch_thread\n");
        close(srv);
        unlink(SOCK_PATH);
        cnwow_release_instance_lock(&g_pid_fd);
        return 1;
    }
    if (pthread_create(&th_retail, NULL, retail_thread, NULL) != 0) {
        fprintf(stderr, "cnwow-helper: failed to start retail_thread\n");
        g_running = 0;
        pthread_mutex_lock(&g_lock);
        g_watch_wake_seq++;
        pthread_cond_broadcast(&g_watch_cond);
        pthread_mutex_unlock(&g_lock);
        pthread_join(th_watch, NULL);
        close(srv);
        unlink(SOCK_PATH);
        cnwow_release_instance_lock(&g_pid_fd);
        return 1;
    }

    while (g_running) {
        /* Sole owner of client close(fd): reap any slots marked dead by worker threads */
        int dead_fds[MAX_CLIENTS];
        int ndead = 0;
        fd_set rfds, wfds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_SET(srv, &rfds);
        int maxfd = srv;
        bool has_writers = false;

        pthread_mutex_lock(&g_lock);
        int cw = 0;
        for (int i = 0; i < g_client_count; i++) {
            if (g_clients[i].dead) {
                dead_fds[ndead++] = g_clients[i].fd;
            } else {
                if (cw != i) g_clients[cw] = g_clients[i];
                FD_SET(g_clients[cw].fd, &rfds);
                if (g_clients[cw].outlen > 0) {
                    FD_SET(g_clients[cw].fd, &wfds);
                    has_writers = true;
                }
                if (g_clients[cw].fd > maxfd) maxfd = g_clients[cw].fd;
                cw++;
            }
        }
        g_client_count = cw;
        pthread_mutex_unlock(&g_lock);

        for (int i = 0; i < ndead; i++) close(dead_fds[i]);

        struct timeval tv = { 0, 200000 };
        int r = select(maxfd + 1, &rfds, has_writers ? &wfds : NULL, NULL, &tv);
        if (r <= 0) continue;

        if (FD_ISSET(srv, &rfds)) {
            int cfd = accept(srv, NULL, NULL);
            if (cfd >= 0) {
                bool permit = false;
                uid_t euid = (uid_t)-1;
                gid_t egid = (gid_t)-1;
                if (getpeereid(cfd, &euid, &egid) == 0) {
                    if (g_allowed_uid != (uid_t)-1) {
                        permit = (euid == g_allowed_uid || euid == 0);
                    } else {
                        /* Daemon mode: allow root or standard macOS interactive user accounts (UID >= 500) */
                        permit = (euid == 0 || euid >= 500);
                    }
                }
                if (!permit) {
                    close(cfd);
                } else {
                    fcntl(cfd, F_SETFL, O_NONBLOCK);
                    char ready[256], st[512];
                    int sip_ok = (cnwow_check_sip_debug_allowed() == 0) ? 1 : 0;
                    bool accepted = false;
                    pthread_mutex_lock(&g_lock);
                    snprintf(ready, sizeof(ready),
                             "READY\tpid=%d\tsip=%d\tdaemon=%d\tver=%s\tenabled=%d\tprefs=%d\tchaos=%d\tfixed=%d\n",
                             (int)getpid(), sip_ok, g_daemon_mode ? 1 : 0, HELPER_VER,
                             g_uncensor_enabled ? 1 : 0, g_prefs_loaded ? 1 : 0,
                             g_chaos_on ? 1 : 0, g_chaos_fixed);
                    if (g_client_count < MAX_CLIENTS) {
                        int nosig = 1;
                        setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
                        int sndbuf = 65536;
                        setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
                        int slot = g_client_count;
                        memset(&g_clients[slot], 0, sizeof(g_clients[slot]));
                        g_clients[slot].fd = cfd;
                        g_clients[slot].dead = false;
                        g_client_count++;
                        accepted = true;
                        queue_to_client_locked(&g_clients[slot], ready, strlen(ready));
                        build_state_line_locked(st, sizeof(st));
                        queue_to_client_locked(&g_clients[slot], st, strlen(st));
                        /* Replay recent in-memory log ring (oldest -> newest) */
                        int start = (g_log_ring_count < LOG_RING_CAP) ? 0 : g_log_ring_head;
                        for (int li = 0; li < g_log_ring_count; li++) {
                            if (g_clients[slot].dead) break;
                            int idx = (start + li) % LOG_RING_CAP;
                            char hline[LOG_ENTRY_CAP + 8];
                            int hlen = snprintf(hline, sizeof(hline), "HIST\t%s\n", g_log_ring[idx]);
                            if (hlen > 0) {
                                size_t slen = ((size_t)hlen < sizeof(hline)) ? (size_t)hlen : (sizeof(hline) - 1);
                                queue_to_client_locked(&g_clients[slot], hline, slen);
                            }
                        }
                    }
                    pthread_mutex_unlock(&g_lock);
                    if (!accepted) close(cfd);
                }
            }
        }

        /* Drain pending outbound write buffers */
        if (has_writers) {
            pthread_mutex_lock(&g_lock);
            for (int i = 0; i < g_client_count; i++) {
                if (!g_clients[i].dead && g_clients[i].outlen > 0 && FD_ISSET(g_clients[i].fd, &wfds)) {
                    flush_client_outbuf_locked(&g_clients[i]);
                }
            }
            pthread_mutex_unlock(&g_lock);
        }

        int cur_fds[MAX_CLIENTS];
        int ncur = 0;
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_client_count; i++) {
            if (!g_clients[i].dead) cur_fds[ncur++] = g_clients[i].fd;
        }
        pthread_mutex_unlock(&g_lock);

        for (int i = 0; i < ncur; i++) {
            int fd = cur_fds[i];
            if (!FD_ISSET(fd, &rfds)) continue;
            char buf[512];
            ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                continue;
            }
            bool is_eof = (n <= 0);
            size_t total_len = is_eof ? 0 : (size_t)n;
            size_t offset = 0;
            bool slot_found = true;
            bool removed = false;

            while (slot_found) {
                char cmd_lines[16][CLIENT_INBUF_CAP];
                int ncmds = 0;
                size_t consumed = 0;
                bool pass_eof = is_eof && (offset == total_len);

                pthread_mutex_lock(&g_lock);
                slot_found = false;
                for (int k = 0; k < g_client_count; k++) {
                    if (g_clients[k].fd == fd) {
                        slot_found = true;
                        ncmds = extract_client_lines(&g_clients[k], buf + offset, total_len - offset,
                                                     pass_eof, cmd_lines, 16, &consumed);
                        break;
                    }
                }
                pthread_mutex_unlock(&g_lock);

                for (int c = 0; c < ncmds; c++) {
                    handle_client_cmd(fd, cmd_lines[c]);
                }
                offset += consumed;
                if (offset >= total_len && (ncmds == 0 || !is_eof)) break;
                if (consumed == 0 && ncmds == 0) break;
            }

            if (is_eof) {
                pthread_mutex_lock(&g_lock);
                int w = 0;
                for (int k = 0; k < g_client_count; k++) {
                    if (g_clients[k].fd == fd) {
                        removed = true;
                    } else {
                        if (w != k) g_clients[w] = g_clients[k];
                        w++;
                    }
                }
                g_client_count = w;
                pthread_mutex_unlock(&g_lock);
                if (removed) close(fd);
            }
        }
    }

    pthread_mutex_lock(&g_lock);
    g_watch_wake_seq++;
    pthread_cond_broadcast(&g_watch_cond);
    pthread_mutex_unlock(&g_lock);

    pthread_join(th_watch, NULL);
    pthread_join(th_retail, NULL);

    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_client_count; i++) close(g_clients[i].fd);
    g_client_count = 0;
    pthread_mutex_unlock(&g_lock);

    close(srv);
    unlink(SOCK_PATH);
    cnwow_release_instance_lock(&g_pid_fd);
    return 0;
}
#endif /* CNWOW_HELPER_TEST */
