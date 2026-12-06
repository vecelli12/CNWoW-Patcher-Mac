#include "../core/mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <time.h>
#include <sys/time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/types.h>

#define HELPER_VER        "1.12.1"
#define SOCK_PATH         "/tmp/cnwow-patcher.sock"
#define PID_PATH          "/tmp/cnwow-patcher.pid"
#define CACHE_DIR         "/Library/Application Support/CN-WoW Patcher"
#define CACHE_FILE        "/Library/Application Support/CN-WoW Patcher/offsets.tsv"
#define LEGACY_CACHE_DIR  "/Users/Shared/CN-WoW Patcher"
#define LEGACY_CACHE      "/Users/Shared/CN-WoW Patcher/offsets.tsv"

#define MAX_CLIENTS       8
#define MAX_PROCS         16
#define MAX_OFFSETS       64
#define LOG_RING_CAP      50
#define LOG_ENTRY_CAP     560
#define PIN_WINDOW_MS     3500
#define PATCH_GUARD_MS    120000
#define RETAIL_ACTIVE_S   120

typedef struct {
    int fd;
    bool dead;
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
    bool non_cn_skipped;        /* portal != CN: non-CN realms are uncensored natively */
    /* Retail locale patching */
    bool non_zhcn_locale;       /* textLocale != zhCN: no 7.0 loading screen lock */
    int target_exp;
    uint64_t launch_ms;
    uint64_t last_retail_scan_ms;
    uint64_t parsed_confirm_at_ms;
    bool retail_raw_seen;
    bool retail_patched;        /* true once parsed runtime map (or <=12.1.5 record) matched/patched */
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
static int g_last_exp = 11;

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void broadcast_line_locked(const char *line) {
    size_t len = strlen(line);
    for (int i = 0; i < g_client_count; i++) {
        if (g_clients[i].dead) continue;
        ssize_t n = send(g_clients[i].fd, line, len, 0);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            /* Never close(fd) from worker threads while main() may be in select()/recv();
             * mark dead and let main() reap and close safely. */
            g_clients[i].dead = true;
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

static void build_state_line_locked(char *buf, size_t cap) {
    bool has_game = (g_proc_count > 0);
    bool has_forever = false;
    bool has_retail = false;
    const char *uncensor_state = "idle";

    bool any_active = false;
    bool any_pinning = false;
    bool any_calibrating = false;
    bool any_need_restart = false;
    bool any_failed = false;
    bool any_paused = false;
    bool any_non_cn = false;
    bool any_retail_zhcn = false;
    bool any_retail_patched = false;
    bool any_retail_gave_up = false;

    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].flavor == CNWOW_FLAVOR_FOREVER) has_forever = true;
        if (g_procs[i].flavor == CNWOW_FLAVOR_RETAIL) {
            has_retail = true;
            if (!g_procs[i].non_zhcn_locale) any_retail_zhcn = true;
            if (g_procs[i].retail_patched) any_retail_patched = true;
            if (g_procs[i].retail_gave_up) any_retail_gave_up = true;
        }
        if (g_procs[i].non_cn_skipped) any_non_cn = true;
        else if (g_procs[i].paused_launch) any_paused = true;
        else if (g_procs[i].calibrating) any_calibrating = true;
        else if (g_procs[i].need_restart) any_need_restart = true;
        else if (g_procs[i].pin_done) {
            if (g_procs[i].pin_ok && (g_procs[i].cvar_val_after == 0 || g_procs[i].cvar_val_after < 0))
                any_active = true;
            else
                any_failed = true;
        } else if (g_procs[i].pin_started) {
            any_pinning = true;
        }
    }

    if (!g_uncensor_enabled && !has_game) uncensor_state = "paused";
    else if (any_calibrating) uncensor_state = "calibrating";
    else if (any_pinning) uncensor_state = "pinning";
    else if (any_active) uncensor_state = "active";
    else if (any_non_cn) uncensor_state = "non_cn";
    else if (any_paused) uncensor_state = "paused";
    else if (any_need_restart) uncensor_state = "need_restart";
    else if (any_failed) uncensor_state = "failed";

    int rpatch = 0;
    if (any_retail_patched) rpatch = 1;
    else if (has_retail && !any_retail_zhcn) rpatch = 3;
    else if (any_retail_gave_up) rpatch = 2;

    int sip_ok = (cnwow_check_sip_debug_allowed() == 0) ? 1 : 0;

    snprintf(buf, cap,
             "STATE\tsip=%d\tbnet=%d\tgame=%d\tforever=%d\tretail=%d\tprocs=%d\tuncensor=%s\texp=%d\tchaos=%d\tfixed=%d\tenabled=%d\tgear=%s\trpatch=%d\n",
             sip_ok, g_bnet_running ? 1 : 0, has_game ? 1 : 0,
             has_forever ? 1 : 0, has_retail ? 1 : 0, g_proc_count,
             uncensor_state, g_last_exp, g_chaos_on ? 1 : 0, g_chaos_fixed,
             g_uncensor_enabled ? 1 : 0, g_fast_gear ? "fast" : "idle", rpatch);
}

static void broadcast_state(void) {
    char line[512];
    pthread_mutex_lock(&g_lock);
    build_state_line_locked(line, sizeof(line));
    broadcast_line_locked(line);
    pthread_mutex_unlock(&g_lock);
}

/* ---- Offset cache (UUID -> uncensor_rva, cvar_ptr_rva) in root-owned /Library/Application Support ---- */
static void add_offset_locked(const char *uuid, uint64_t uncensor_rva, uint64_t cvar_ptr_rva) {
    for (int i = 0; i < g_offset_count; i++) {
        if (strcmp(g_offsets[i].uuid, uuid) == 0) {
            g_offsets[i].uncensor_rva = uncensor_rva;
            g_offsets[i].cvar_ptr_rva = cvar_ptr_rva;
            return;
        }
    }
    if (g_offset_count < MAX_OFFSETS) {
        snprintf(g_offsets[g_offset_count].uuid, sizeof(g_offsets[0].uuid), "%s", uuid);
        g_offsets[g_offset_count].uncensor_rva = uncensor_rva;
        g_offsets[g_offset_count].cvar_ptr_rva = cvar_ptr_rva;
        g_offset_count++;
    }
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

static void save_offsets_locked(void) {
    mkdir(CACHE_DIR, 0755);
    chown(CACHE_DIR, 0, 0);
    chmod(CACHE_DIR, 0755);

    FILE *fp = fopen(CACHE_FILE, "w");
    if (!fp) return;
    for (int i = 0; i < g_offset_count; i++) {
        fprintf(fp, "%s\t0x%llX\t0x%llX\n",
                g_offsets[i].uuid,
                (unsigned long long)g_offsets[i].uncensor_rva,
                (unsigned long long)g_offsets[i].cvar_ptr_rva);
    }
    fclose(fp);
    chown(CACHE_FILE, 0, 0);
    chmod(CACHE_FILE, 0644);
}

static void load_offsets_from_file_locked(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char uuid[40] = {0};
        unsigned long long rva = 0, cptr = 0;
        if (sscanf(line, "%39s\t%llx\t%llx", uuid, &rva, &cptr) >= 2 && rva > 0) {
            add_offset_locked(uuid, (uint64_t)rva, (uint64_t)cptr);
        }
    }
    fclose(fp);
}

static void load_offsets(void) {
    pthread_mutex_lock(&g_lock);
    /* Built-in verified entries (arm64) */
    add_offset_locked("E95BF3DF-2B77-32EF-A9BB-E6FE867B8D70", 0x6326BD8ULL, 0x6326B20ULL); /* WoW Forever 1.60.1.71309 */
    add_offset_locked("511EEEFB-B0FE-3CCD-95F3-20F34610C75D", 0x63656B8ULL, 0x6365600ULL); /* WoW Retail  12.1.7.71319 */

    /* Migrate legacy world-writable /Users/Shared cache into root-owned /Library/Application Support */
    bool had_legacy = (access(LEGACY_CACHE, R_OK) == 0);
    if (had_legacy) {
        load_offsets_from_file_locked(LEGACY_CACHE);
    }
    load_offsets_from_file_locked(CACHE_FILE);
    save_offsets_locked();
    if (had_legacy) {
        unlink(LEGACY_CACHE);
        rmdir(LEGACY_CACHE_DIR);
    }
    pthread_mutex_unlock(&g_lock);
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

        bool cal_ok = false;
        cnwow_calibration_t cal;
        memset(&cal, 0, sizeof(cal));
        for (int attempt = 0; attempt < 16 && g_running; attempt++) {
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

        pthread_mutex_lock(&g_lock);
        if (cal_ok) {
            add_offset_locked(bin.uuid_str, cal.uncensor_rva, cal.cvar_ptr_rva);
            save_offsets_locked();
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
            emit_log("新版本校准成功! RVA=0x%llX (已自动缓存)，请重启一次游戏即可立即生效",
                     (unsigned long long)cal.uncensor_rva);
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
    int nb = cnwow_scan_processes(boot_procs, MAX_PROCS, &boot_bnet);
    uint64_t boot_ms = helper_monotonic_ms();
    uint64_t boot_us = wall_now_us();

    bool boot_non_cn[MAX_PROCS] = {0};
    bool boot_non_zhcn[MAX_PROCS] = {0};
    for (int i = 0; i < nb; i++) {
        char portal[64] = {0};
        if (cnwow_read_wtf_value(boot_procs[i].path, "portal", portal, sizeof(portal)) &&
            strcasecmp(portal, "CN") != 0) {
            boot_non_cn[i] = true;
        }
        if (boot_procs[i].flavor == CNWOW_FLAVOR_RETAIL) {
            char loc[64] = {0};
            if (cnwow_read_wtf_value(boot_procs[i].path, "textLocale", loc, sizeof(loc)) &&
                strcasecmp(loc, "zhCN") != 0) {
                boot_non_zhcn[i] = true;
            }
        }
    }

    pthread_mutex_lock(&g_lock);
    g_bnet_running = boot_bnet;
    for (int i = 0; i < nb && g_proc_count < MAX_PROCS; i++) {
        tracked_proc_t *tp = &g_procs[g_proc_count++];
        memset(tp, 0, sizeof(*tp));
        tp->pid = boot_procs[i].pid;
        tp->start_time_us = boot_procs[i].start_time_us;
        tp->flavor = boot_procs[i].flavor;
        snprintf(tp->path, sizeof(tp->path), "%s", boot_procs[i].path);
        tp->pin_started = true;
        tp->pin_done = false;
        tp->non_cn_skipped = boot_non_cn[i];
        tp->non_zhcn_locale = boot_non_zhcn[i];
        tp->need_restart = !boot_non_cn[i];
        tp->cvar_val_after = -1;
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
    if (nb > 0) {
        emit_log("检测到已有 %d 个运行中的游戏进程（反和谐需在游戏启动前开启本工具，请重启游戏）", nb);
    }

    uint64_t ms_since_heartbeat = 0;
    while (g_running) {
        if (!g_daemon_mode && g_parent_pid > 1) {
            if (kill(g_parent_pid, 0) != 0 && errno == ESRCH) {
                g_running = 0;
                break;
            }
        }

        cnwow_proc_t cur[MAX_PROCS];
        bool bnet_now = false;
        int n = cnwow_scan_processes(cur, MAX_PROCS, &bnet_now);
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

        /* Step 2: Outside lock, read Config.wtf gates (portal & textLocale) only for newly launched PIDs */
        typedef struct {
            bool non_cn;
            bool non_zhcn;
            char portal[64];
            char locale[64];
        } wtf_gate_t;
        wtf_gate_t gates[MAX_PROCS];
        for (int k = 0; k < nnew; k++) {
            int i = new_idx[k];
            memset(&gates[k], 0, sizeof(gates[k]));
            if (cnwow_read_wtf_value(cur[i].path, "portal", gates[k].portal, sizeof(gates[k].portal)) &&
                strcasecmp(gates[k].portal, "CN") != 0) {
                gates[k].non_cn = true;
            }
            if (cur[i].flavor == CNWOW_FLAVOR_RETAIL) {
                if (cnwow_read_wtf_value(cur[i].path, "textLocale", gates[k].locale, sizeof(gates[k].locale)) &&
                    strcasecmp(gates[k].locale, "zhCN") != 0) {
                    gates[k].non_zhcn = true;
                }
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
            tp->non_cn_skipped = gates[k].non_cn;
            tp->non_zhcn_locale = gates[k].non_zhcn;
            tp->target_exp = pick_target_expansion_locked();
            tp->launch_ms = now_ms;
            tp->last_retail_scan_ms = 0;
            if (tp->flavor == CNWOW_FLAVOR_RETAIL && !tp->non_zhcn_locale) {
                g_last_exp = tp->target_exp;
                if (g_uncensor_enabled) wake_retail = true;
            }
            changed = true;

            if (gates[k].non_cn) {
                /* Non-CN realm: uncensored natively, skip anti-censorship memory write */
            } else if (!g_uncensor_enabled) {
                tp->paused_launch = true;
            } else {
                tp->pin_started = true;
                worker_arg_t *wa = (worker_arg_t *)malloc(sizeof(worker_arg_t));
                if (wa) {
                    wa->pid = cur[i].pid;
                    wa->start_time_us = cur[i].start_time_us;
                    wa->flavor = cur[i].flavor;
                    snprintf(wa->path, sizeof(wa->path), "%s", cur[i].path);
                    pthread_t th;
                    if (pthread_create(&th, NULL, uncensor_worker, wa) == 0) {
                        pthread_detach(th);
                    } else {
                        free(wa);
                    }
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
            if (gates[k].non_cn) {
                emit_log("PID %d [%s]: 区域为 %s（非国服），跳过反和谐",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor), gates[k].portal);
            }
            if (gates[k].non_zhcn) {
                emit_log("PID %d: 正式服语言为 %s（非 zhCN），跳过载入界面修复",
                         cur[i].pid, gates[k].locale);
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

/* ---- Retail (_retail_) Loading Screen Patcher Thread ---- */
static void *retail_thread(void *arg) {
    (void)arg;
    bool cur_urgent_qos = false;
    while (g_running) {
        pid_t todo_pid[MAX_PROCS];
        uint64_t todo_start[MAX_PROCS];
        int todo_target[MAX_PROCS];
        bool todo_confirm[MAX_PROCS];
        int ntodo = 0;
        pid_t gave_up_pids[MAX_PROCS];
        bool gave_up_raw[MAX_PROCS];
        int ngave = 0;
        bool any_urgent = false;
        uint64_t now_ms = helper_monotonic_ms();
        uint64_t rseq = 0;

        pthread_mutex_lock(&g_lock);
        rseq = g_retail_wake_seq;
        if (g_uncensor_enabled) {
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].flavor != CNWOW_FLAVOR_RETAIL ||
                    g_procs[i].paused_launch ||
                    g_procs[i].non_zhcn_locale ||
                    g_procs[i].retail_done ||
                    g_procs[i].retail_gave_up) {
                    continue;
                }
                uint64_t age_ms = (now_ms >= g_procs[i].launch_ms) ? (now_ms - g_procs[i].launch_ms) : 0;
                if (!g_procs[i].retail_patched && age_ms >= (uint64_t)RETAIL_ACTIVE_S * 1000ULL) {
                    g_procs[i].retail_gave_up = true;
                    g_procs[i].retail_done = true;
                    gave_up_pids[ngave] = g_procs[i].pid;
                    gave_up_raw[ngave] = g_procs[i].retail_raw_seen;
                    ngave++;
                    continue;
                }
                bool is_confirm = g_procs[i].retail_patched;
                bool due = false;
                if (is_confirm) {
                    if (now_ms >= g_procs[i].parsed_confirm_at_ms) due = true;
                    else any_urgent = true;
                } else if (age_ms < 10000ULL) {
                    /* Critical login-screen window (<10s): fast 150ms NEON scans to beat warm-start login art! */
                    any_urgent = true;
                    if (g_procs[i].last_retail_scan_ms == 0 ||
                        (now_ms - g_procs[i].last_retail_scan_ms) >= 150ULL) {
                        due = true;
                    }
                } else {
                    /* Slow cold-boot fallback (10s..120s): low-power 3s interval */
                    if (g_procs[i].last_retail_scan_ms == 0 ||
                        (now_ms - g_procs[i].last_retail_scan_ms) >= 3000ULL) {
                        due = true;
                    }
                }
                if (due) {
                    g_procs[i].last_retail_scan_ms = now_ms;
                    todo_pid[ntodo] = g_procs[i].pid;
                    todo_start[ntodo] = g_procs[i].start_time_us;
                    todo_target[ntodo] = g_procs[i].target_exp;
                    todo_confirm[ntodo] = is_confirm;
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

        for (int i = 0; i < ntodo && g_running; i++) {
            uint64_t scan_t0 = helper_monotonic_ms();
            cnwow_retail_scan_t stats;
            cnwow_patch_retail_locale(todo_pid[i], todo_target[i], &stats);
            uint64_t scan_ms = helper_monotonic_ms() - scan_t0;

            if (todo_confirm[i]) {
                /* Single post-parsed confirmation pass: catches any staggered 2nd parsed copy, then stops permanently */
                pthread_mutex_lock(&g_lock);
                for (int j = 0; j < g_proc_count; j++) {
                    if (g_procs[j].pid == todo_pid[i] && g_procs[j].start_time_us == todo_start[i]) {
                        g_procs[j].retail_done = true;
                    }
                }
                pthread_mutex_unlock(&g_lock);
                if (stats.patched > 0) {
                    emit_log("正式服载入界面 (PID %d): 复核补修 %d 处 → %d.0 (耗时 %llums，扫描完成)",
                             todo_pid[i], stats.patched, todo_target[i] + 1, (unsigned long long)scan_ms);
                }
            } else if (stats.parsed_matched > 0) {
                bool log_easter = false;
                uint64_t done_ms = helper_monotonic_ms();
                pthread_mutex_lock(&g_lock);
                for (int j = 0; j < g_proc_count; j++) {
                    if (g_procs[j].pid == todo_pid[i] && g_procs[j].start_time_us == todo_start[i]) {
                        g_procs[j].retail_patched = true;
                        if (todo_target[i] == 6) {
                            /* Target is 7.0 Legion: no modification needed, stop immediately */
                            g_procs[j].retail_done = true;
                        } else {
                            /* Schedule 1 single confirmation pass 1.2s later to catch staggered copies */
                            g_procs[j].parsed_confirm_at_ms = done_ms + 1200ULL;
                        }
                        if (stats.raw_matched > 0) g_procs[j].retail_raw_seen = true;
                        if (!g_procs[j].retail_logged_easter) {
                            g_procs[j].retail_logged_easter = true;
                            log_easter = true;
                        }
                        g_last_exp = todo_target[i];
                    }
                }
                pthread_mutex_unlock(&g_lock);

                if (stats.patched > 0) {
                    emit_log("正式服载入界面 (PID %d): 已修改 %d 处 → %d.0 (单次扫描 %llums，运行时表就绪)",
                             todo_pid[i], stats.patched, todo_target[i] + 1, (unsigned long long)scan_ms);
                } else {
                    emit_log("正式服载入界面 (PID %d): 已确认运行时表匹配 %d 处，保持 %d.0 (耗时 %llums)",
                             todo_pid[i], stats.parsed_matched, todo_target[i] + 1, (unsigned long long)scan_ms);
                }
                if (log_easter) {
                    if (todo_target[i] == 6) emit_log("你中奖了！扎昆守护着你！");
                    else if (todo_target[i] == 2) emit_log("龙飞走了，堡垒化了…");
                    else if (todo_target[i] == 1) emit_log("光源远征了…");
                }
                broadcast_state();
            } else if (stats.raw_matched > 0) {
                pthread_mutex_lock(&g_lock);
                for (int j = 0; j < g_proc_count; j++) {
                    if (g_procs[j].pid == todo_pid[i] && g_procs[j].start_time_us == todo_start[i]) {
                        g_procs[j].retail_raw_seen = true;
                    }
                }
                pthread_mutex_unlock(&g_lock);
                if (stats.patched > 0) {
                    emit_log("正式服载入界面 (PID %d): 已修原始副本 %d 处 → %d.0 (耗时 %llums，等待运行时表…)",
                             todo_pid[i], stats.patched, todo_target[i] + 1, (unsigned long long)scan_ms);
                }
            }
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
            pthread_mutex_lock(&g_lock);
            g_chaos_on = (ch != 0);
            g_chaos_fixed = fx;
            pthread_mutex_unlock(&g_lock);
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
    } else if (strncmp(line, "PING", 4) == 0) {
        char st[512];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(st, sizeof(st));
        ssize_t n = send(fd, st, strlen(st), 0);
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            for (int i = 0; i < g_client_count; i++) {
                if (g_clients[i].fd == fd) g_clients[i].dead = true;
            }
        }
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

    /* Enforce single instance: cleanly stop any previous cnwow-helper */
    {
        FILE *pf = fopen(PID_PATH, "r");
        if (pf) {
            int old_pid = 0;
            if (fscanf(pf, "%d", &old_pid) == 1 && old_pid > 1 && old_pid != (int)getpid()) {
                kill((pid_t)old_pid, SIGTERM);
                for (int w = 0; w < 20; w++) {
                    if (kill((pid_t)old_pid, 0) != 0 && errno == ESRCH) break;
                    usleep(25000);
                }
            }
            fclose(pf);
        }
        pf = fopen(PID_PATH, "w");
        if (pf) {
            fprintf(pf, "%d\n", (int)getpid());
            fclose(pf);
            chmod(PID_PATH, 0644);
        }
    }

    load_offsets();
    {
        pthread_mutex_lock(&g_lock);
        int noff = g_offset_count;
        pthread_mutex_unlock(&g_lock);
        emit_log("核心服务 v%s 已启动 (%s，已加载 %d 条版本偏移)",
                 HELPER_VER, g_daemon_mode ? "免密常驻" : "按需模式", noff);
    }

    unlink(SOCK_PATH);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        perror("socket");
        return 1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCK_PATH);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(srv);
        return 1;
    }
    chmod(SOCK_PATH, 0666);
    if (listen(srv, 8) != 0) {
        perror("listen");
        close(srv);
        unlink(SOCK_PATH);
        return 1;
    }
    fcntl(srv, F_SETFL, O_NONBLOCK);

    pthread_t th_watch, th_retail;
    pthread_create(&th_watch, NULL, watch_thread, NULL);
    pthread_create(&th_retail, NULL, retail_thread, NULL);

    while (g_running) {
        /* Sole owner of client close(fd): reap any slots marked dead by worker threads */
        int dead_fds[MAX_CLIENTS];
        int ndead = 0;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        int maxfd = srv;

        pthread_mutex_lock(&g_lock);
        int cw = 0;
        for (int i = 0; i < g_client_count; i++) {
            if (g_clients[i].dead) {
                dead_fds[ndead++] = g_clients[i].fd;
            } else {
                if (cw != i) g_clients[cw] = g_clients[i];
                FD_SET(g_clients[cw].fd, &rfds);
                if (g_clients[cw].fd > maxfd) maxfd = g_clients[cw].fd;
                cw++;
            }
        }
        g_client_count = cw;
        pthread_mutex_unlock(&g_lock);

        for (int i = 0; i < ndead; i++) close(dead_fds[i]);

        struct timeval tv = { 0, 200000 };
        int r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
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
                    char ready[160], st[512];
                    int sip_ok = (cnwow_check_sip_debug_allowed() == 0) ? 1 : 0;
                    bool accepted = false;
                    pthread_mutex_lock(&g_lock);
                    snprintf(ready, sizeof(ready), "READY\t%d\t%d\t%d\t%s\t%d\n",
                             (int)getpid(), sip_ok, g_daemon_mode ? 1 : 0, HELPER_VER,
                             g_uncensor_enabled ? 1 : 0);
                    if (g_client_count < MAX_CLIENTS) {
                        int nosig = 1;
                        setsockopt(cfd, SOL_SOCKET, SO_NOSIGPIPE, &nosig, sizeof(nosig));
                        int sndbuf = 65536;
                        setsockopt(cfd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
                        int slot = g_client_count;
                        g_clients[g_client_count].fd = cfd;
                        g_clients[g_client_count].dead = false;
                        g_client_count++;
                        accepted = true;
                        send(cfd, ready, strlen(ready), 0);
                        build_state_line_locked(st, sizeof(st));
                        send(cfd, st, strlen(st), 0);
                        /* Replay recent in-memory log ring (oldest -> newest) */
                        int start = (g_log_ring_count < LOG_RING_CAP) ? 0 : g_log_ring_head;
                        for (int li = 0; li < g_log_ring_count; li++) {
                            int idx = (start + li) % LOG_RING_CAP;
                            char hline[LOG_ENTRY_CAP + 8];
                            int hlen = snprintf(hline, sizeof(hline), "HIST\t%s\n", g_log_ring[idx]);
                            if (hlen > 0) {
                                size_t slen = ((size_t)hlen < sizeof(hline)) ? (size_t)hlen : (sizeof(hline) - 1);
                                ssize_t sn = send(cfd, hline, slen, 0);
                                if (sn < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                                    g_clients[slot].dead = true;
                                    break;
                                }
                            }
                        }
                    }
                    pthread_mutex_unlock(&g_lock);
                    if (!accepted) close(cfd);
                }
            }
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
            ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                continue;
            }
            if (n <= 0) {
                bool removed = false;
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
            } else {
                buf[n] = '\0';
                char *saveptr = NULL;
                for (char *tok = strtok_r(buf, "\n", &saveptr); tok; tok = strtok_r(NULL, "\n", &saveptr)) {
                    handle_client_cmd(fd, tok);
                }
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
    unlink(PID_PATH);
    return 0;
}
