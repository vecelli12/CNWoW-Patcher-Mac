#include "../core/mach_patcher.h"
#include "instance_lock.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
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

#define HELPER_VER        "2.4.6"
#define SOCK_PATH         "/var/run/cnwow-patcher.sock"
#define PID_PATH          "/var/run/cnwow-patcher.pid"
#define CACHE_DIR         "/Library/Application Support/CN-WoW Patcher"
#define CACHE_FILENAME    "offsets.tsv"
#define CACHE_FILE        "/Library/Application Support/CN-WoW Patcher/offsets.tsv"

#define MAX_CLIENTS       8
#define MAX_PROCS         16
#define MAX_OFFSETS       64
#define BUILTIN_OFFSETS   4
#define LOG_RING_CAP      50
#define LOG_ENTRY_CAP     560
#define CLIENT_INBUF_CAP  1024
#define CLIENT_OUTBUF_CAP 32768
#define PIN_WINDOW_MS              3500
#define PATCH_GUARD_MS             20000    /* 20s conservative post-startup login/hotfix guard, then release handle */
#define RETAIL_TARGET_EXP          11       /* 12.0 Midnight (expansion index 11) */
#define RETAIL_ACTIVE_S            120
#define RETAIL_EXPECTED_PARSED     2        /* Retail 12.1.7+ allocates up to 2 parsed runtime copies */
#define RETAIL_FAST_WINDOW_MS      10000ULL /* Unpatched critical window: 150ms cadence */
#define RETAIL_NEAR_T2_WINDOW_MS   6000ULL  /* Focused +/-16MB burst window after t2 (raw) appears */
#define RETAIL_NEAR_T2_INTERVAL_MS 15ULL    /* Post-scan gap between focused +/-16MB NEON scans */
#define RETAIL_FULL_FALLBACK_MS    150ULL   /* Full-heap fallback interval during near-t2 burst */
#define RETAIL_COMPLETION_FAST_MS  12000ULL /* Waiting for 2nd parsed copy: 250ms post-scan cadence */
#define RETAIL_COMPLETION_LIMIT_MS 25000ULL /* Hard cap after 1st parsed copy (single-copy builds & slow cold boots) */
#define RETAIL_CONFIRM_DELAY_MS    1500ULL  /* Post-full-match confirmation delay */

typedef enum {
    REGION_UNKNOWN     = 0,
    REGION_CN          = 1,
    REGION_NON_CN      = 2,
    REGION_PERM_DENIED = 3,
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

typedef enum {
    BIN_ID_PENDING  = 0, /* initial state before worker confirms Mach-O identity */
    BIN_ID_VERIFIED = 1, /* live Mach-O verified (and matches disk when disk is readable) */
    BIN_ID_REJECTED = 2, /* instance/binary identity rejected or worker failed to start */
} bin_id_state_t;

typedef struct {
    pid_t pid;
    uint64_t start_time_us;
    cnwow_flavor_t flavor;
    char path[4096];
    bin_id_state_t bin_id_state;
    bool pin_started;
    bool pin_done;
    bool pin_ok;
    int32_t cvar_val_after;     /* 0 = verified active, >0 = missed, -1 = unknown */
    bool calibrating;
    bool need_restart;
    bool paused_launch;         /* launched while anti-censorship was paused */
    bool non_cn_skipped;        /* portal != CN: non-CN servers are uncensored & unblocked natively */
    bool region_unknown;        /* Config.wtf missing or no valid portal: fail-closed skip */
    bool region_perm_denied;    /* Config.wtf unreadable due to EPERM/EACCES (macOS TCC on external/protected dir) */
    bool unsupported_flavor_skipped; /* flavor not in supported allowlist (Retail / Forever only) */
    bool path_unknown_boot;     /* pre-existing candidate seen at boot with transient proc_pidpath failure */
    /* Retail locale patching (CN servers only, fixed target 12.0 Midnight) */
    uint64_t launch_ms;
    uint64_t last_retail_scan_ms;
    uint64_t last_retail_scan_end_ms;
    uint64_t last_retail_full_scan_ms;
    uint64_t last_retail_near_scan_end_ms;
    uint64_t retail_t2_first_ms;
    uint64_t retail_t2_addrs[CNWOW_RETAIL_MAX_RAW_ADDRS];
    int retail_t2_count;
    uint64_t retail_first_parsed_ms;
    uint64_t retail_last_write_ms;
    uint64_t parsed_confirm_at_ms;
    int retail_parsed_peak;     /* max stats.parsed_matched observed so far */
    bool retail_raw_seen;       /* true once read-only raw common_data beacon matched */
    bool retail_patched;        /* true once parsed runtime map matched & written cleanly */
    bool retail_confirmed;      /* true ONLY once confirmation pass or verified single-copy completion confirms stability */
    bool retail_single_verified;/* true once 1-copy build stayed clean >= RETAIL_CONFIRM_DELAY_MS after last write */
    bool retail_unverified;     /* true if final confirmation/completion lacked stability evidence */
    bool retail_write_failed;   /* true if mach_vm_write failed on a matched parsed record */
    bool retail_done;           /* true after final confirmation pass -> stop all scanning */
    bool retail_gave_up;
} tracked_proc_t;

static volatile sig_atomic_t g_running = 1;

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
static bool g_cache_load_degraded = false;
static bool g_cache_dirty = false;
static uint64_t g_offset_epoch = 0;
static uint64_t g_cache_flushed_epoch = 0;
static pthread_cond_t g_cache_io_cond = PTHREAD_COND_INITIALIZER;
static bool g_cache_io_busy = false;

static tracked_proc_t g_procs[MAX_PROCS];
static int g_proc_count = 0;

static bool g_bnet_running = false;
static bool g_uncensor_enabled = true;
static bool g_fast_gear = false;
static time_t g_wake_until = 0;

static bool helper_is_running(void) {
    return __atomic_load_n(&g_running, __ATOMIC_RELAXED) != 0;
}

static void helper_request_stop(void) {
    __atomic_store_n(&g_running, 0, __ATOMIC_RELAXED);
}

static void on_signal(int sig) {
    (void)sig;
    helper_request_stop();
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
    bool any_perm_denied;
    bool any_region_unknown;
} state_bucket_t;

static bool is_supported_flavor(cnwow_flavor_t flavor) {
    return (flavor == CNWOW_FLAVOR_RETAIL || flavor == CNWOW_FLAVOR_FOREVER);
}

static void accumulate_proc_state(state_bucket_t *b, const tracked_proc_t *p) {
    if (p->unsupported_flavor_skipped) return;
    b->present = true;
    if (p->non_cn_skipped) b->any_non_cn = true;
    else if (p->region_perm_denied) b->any_perm_denied = true;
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
    if (b->any_perm_denied) return "perm_denied";
    if (b->any_region_unknown) return "region_unknown";
    if (b->any_verified && b->any_paused) return "partial";
    if (b->any_verified) return "active";
    if (b->any_paused) return "paused";
    if (b->any_non_cn) return "non_cn";
    return "idle";
}

static int encode_sip_ipc_status(int sip_rc) {
    if (sip_rc == 0) return 1;  /* allowed (debugging restrictions disabled) */
    if (sip_rc > 0)  return 0;  /* confirmed restricted (EPERM) */
    return -1;                  /* detection failed / unknown */
}

static void build_state_line_locked(char *buf, size_t cap) {
    int active_proc_count = 0;
    state_bucket_t all_b, forever_b, retail_b;
    memset(&all_b, 0, sizeof(all_b));
    memset(&forever_b, 0, sizeof(forever_b));
    memset(&retail_b, 0, sizeof(retail_b));
    bool any_retail_confirmed = false;
    bool any_retail_verifying = false;
    bool any_retail_unverified = false;
    bool any_retail_scanning = false;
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
            if (!g_procs[i].non_cn_skipped && !g_procs[i].region_perm_denied &&
                !g_procs[i].region_unknown && !g_procs[i].paused_launch &&
                !g_procs[i].need_restart && !g_procs[i].calibrating &&
                g_procs[i].bin_id_state != BIN_ID_REJECTED &&
                !(g_procs[i].bin_id_state != BIN_ID_VERIFIED && g_procs[i].pin_done && !g_procs[i].pin_ok)) {
                if (g_procs[i].retail_write_failed) {
                    any_retail_write_failed = true;
                } else if (g_procs[i].retail_patched) {
                    if (g_procs[i].retail_unverified) any_retail_unverified = true;
                    else if (g_procs[i].retail_confirmed) any_retail_confirmed = true;
                    else any_retail_verifying = true;
                } else if (g_procs[i].retail_gave_up) {
                    any_retail_gave_up = true;
                } else {
                    any_retail_scanning = true;
                }
            }
        }
    }
    bool has_game = (active_proc_count > 0);
    bool any_retail_touched = (any_retail_confirmed || any_retail_verifying || any_retail_unverified);

    const char *uncensor_state = resolve_bucket_state(&all_b, true);
    const char *forever_state  = resolve_bucket_state(&forever_b, false);
    const char *retail_state   = resolve_bucket_state(&retail_b, false);

    /* rpatch: 0=scanning, 1=confirmed_stable, 2=gave_up, 3=write_failed, 4=partial, 5=confirm_unverified, 6=written_verifying */
    int rpatch = 0;
    if (any_retail_write_failed) rpatch = 3;
    else if (any_retail_touched && (any_retail_gave_up || any_retail_scanning)) rpatch = 4;
    else if (any_retail_unverified) rpatch = 5;
    else if (any_retail_verifying) rpatch = 6;
    else if (any_retail_confirmed) rpatch = 1;
    else if (any_retail_gave_up) rpatch = 2;

    int sip_ipc = encode_sip_ipc_status(cnwow_check_sip_debug_allowed());

    snprintf(buf, cap,
             "STATE\tsip=%d\tbnet=%d\tgame=%d\tforever=%d\tretail=%d\tprocs=%d\tuncensor=%s\tfstate=%s\trstate=%s\tenabled=%d\tgear=%s\trpatch=%d\tperm=%d\n",
             sip_ipc, g_bnet_running ? 1 : 0, has_game ? 1 : 0,
             forever_b.present ? 1 : 0, retail_b.present ? 1 : 0, active_proc_count,
             uncensor_state, forever_state, retail_state,
             g_uncensor_enabled ? 1 : 0, g_fast_gear ? "fast" : "idle", rpatch,
             all_b.any_perm_denied ? 1 : 0);
}

static void broadcast_state(void) {
    char line[512];
    pthread_mutex_lock(&g_lock);
    build_state_line_locked(line, sizeof(line));
    broadcast_line_locked(line);
    pthread_mutex_unlock(&g_lock);
}

/* ---- Verified root-owned cache directory & atomic file I/O (*at + O_NOFOLLOW) ---- */
typedef ssize_t (*cache_read_fn_t)(int fd, void *buf, size_t len);
typedef bool (*cache_write_fn_t)(
    const char *dir,
    const char *path,
    const char *content,
    size_t len,
    uid_t required_uid
);

typedef enum {
    CACHE_LOAD_OK      = 0,
    CACHE_LOAD_MISSING = 1,
    CACHE_LOAD_FAILED  = 2,
} cache_load_status_t;

static uid_t default_cache_required_uid(void) {
    return (geteuid() == 0) ? (uid_t)0 : geteuid();
}

static bool resolve_cache_filename_in_dir(const char *dir, const char *path, char *out_name, size_t cap) {
    if (!dir || !dir[0] || !path || !path[0] || !out_name || cap == 0) return false;
    size_t dlen = strlen(dir);
    while (dlen > 1 && dir[dlen - 1] == '/') dlen--;
    if (strncmp(path, dir, dlen) != 0 || path[dlen] != '/') return false;
    const char *name = path + dlen + 1;
    while (*name == '/') name++;
    if (!name[0] || strchr(name, '/') != NULL) return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    int n = snprintf(out_name, cap, "%s", name);
    return (n > 0 && (size_t)n < cap);
}

/*
 * Open and verify the cache directory without ever following a terminal symlink or mutating
 * an already-existing anomalous path (symlink, non-directory, wrong owner, or unsafe mode).
 */
static int open_verified_cache_dir(
    const char *dir,
    bool create_if_missing,
    uid_t required_uid,
    bool *out_missing
) {
    if (out_missing) *out_missing = false;
    if (!dir || !dir[0]) return -1;

    struct stat lst;
    if (lstat(dir, &lst) != 0) {
        if (errno != ENOENT) return -1;
        if (!create_if_missing) {
            if (out_missing) *out_missing = true;
            return -1;
        }
        if (mkdir(dir, 0755) == 0) {
            int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (dfd < 0) return -1;
            struct stat st;
            if (fstat(dfd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != required_uid) {
                close(dfd);
                return -1;
            }
            if (required_uid == 0 && geteuid() == 0) {
                if (fchown(dfd, 0, 0) != 0) {
                    close(dfd);
                    return -1;
                }
            }
            if (fchmod(dfd, 0755) != 0) {
                close(dfd);
                return -1;
            }
            return dfd;
        }
        if (errno != EEXIST) return -1;
        if (lstat(dir, &lst) != 0) return -1;
    }

    /* Existing path: NEVER chown/chmod; strictly verify type, identity, owner & mode */
    if (!S_ISDIR(lst.st_mode)) return -1;

    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return -1;

    struct stat st;
    if (fstat(dfd, &st) != 0 ||
        !S_ISDIR(st.st_mode) ||
        st.st_dev != lst.st_dev ||
        st.st_ino != lst.st_ino ||
        st.st_uid != required_uid ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) != 0 ||
        (st.st_mode & S_IRWXU) != S_IRWXU) {
        close(dfd);
        return -1;
    }
    return dfd;
}

static bool atomic_write_file_in_dir(
    const char *dir,
    const char *path,
    const char *content,
    size_t len,
    uid_t required_uid
) {
    char filename[128];
    if (!resolve_cache_filename_in_dir(dir, path, filename, sizeof(filename))) return false;

    int dfd = open_verified_cache_dir(dir, true, required_uid, NULL);
    if (dfd < 0) return false;

    struct stat dst_st;
    if (fstatat(dfd, filename, &dst_st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(dst_st.st_mode) ||
            dst_st.st_uid != required_uid ||
            (dst_st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
            close(dfd);
            return false;
        }
    } else if (errno != ENOENT) {
        close(dfd);
        return false;
    }

    char tmp_name[192];
    int n = snprintf(tmp_name, sizeof(tmp_name), "%s.tmp.%d", filename, (int)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp_name)) {
        close(dfd);
        return false;
    }

    struct stat tmp_st;
    if (fstatat(dfd, tmp_name, &tmp_st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (!S_ISREG(tmp_st.st_mode) || tmp_st.st_uid != required_uid ||
            unlinkat(dfd, tmp_name, 0) != 0) {
            close(dfd);
            return false;
        }
    } else if (errno != ENOENT) {
        close(dfd);
        return false;
    }

    int fd = openat(dfd, tmp_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) {
        close(dfd);
        return false;
    }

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
    if (ok && required_uid == 0 && geteuid() == 0) {
        if (fchown(fd, 0, 0) != 0) ok = false;
    }
    if (ok && fchmod(fd, 0644) != 0) ok = false;
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;

    if (!ok) {
        (void)unlinkat(dfd, tmp_name, 0);
        close(dfd);
        return false;
    }
    if (renameat(dfd, tmp_name, dfd, filename) != 0) {
        (void)unlinkat(dfd, tmp_name, 0);
        close(dfd);
        return false;
    }
    close(dfd);
    return true;
}

/* ---- Offset cache (UUID -> uncensor_rva, cvar_ptr_rva) in root-owned /Library/Application Support ---- */
static bool add_offset_locked(const char *uuid, uint64_t uncensor_rva, uint64_t cvar_ptr_rva, bool *out_evicted) {
    if (out_evicted) *out_evicted = false;
    if (!uuid || !uuid[0] || uncensor_rva == 0) return false;
    for (int i = 0; i < g_offset_count; i++) {
        if (strcmp(g_offsets[i].uuid, uuid) == 0) {
            if (g_offsets[i].uncensor_rva != uncensor_rva) {
                return false; /* primary RVA conflict: preserve original record and reject */
            }
            if (cvar_ptr_rva != 0) {
                if (g_offsets[i].cvar_ptr_rva != 0 && g_offsets[i].cvar_ptr_rva != cvar_ptr_rva) {
                    return false; /* auxiliary cvar_ptr_rva conflict: preserve original record and reject */
                }
                g_offsets[i].cvar_ptr_rva = cvar_ptr_rva;
            }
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

static bool is_builtin_offset_uuid_locked(const char *uuid) {
    int bn = g_offset_count < BUILTIN_OFFSETS ? g_offset_count : BUILTIN_OFFSETS;
    for (int i = 0; i < bn; i++) {
        if (strcmp(g_offsets[i].uuid, uuid) == 0) return true;
    }
    return false;
}

static bool parse_strict_hex_u64(const char *s, uint64_t *out) {
    if (!s || !s[0] || !out) return false;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    if (!s[0]) return false;
    uint64_t val = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p != '\0'; p++) {
        uint64_t d = 0;
        if (*p >= '0' && *p <= '9') d = (uint64_t)(*p - '0');
        else if (*p >= 'a' && *p <= 'f') d = (uint64_t)(*p - 'a' + 10);
        else if (*p >= 'A' && *p <= 'F') d = (uint64_t)(*p - 'A' + 10);
        else return false;
        if (val > (UINT64_MAX >> 4)) return false;
        val = (val << 4) | d;
    }
    *out = val;
    return true;
}

static void parse_offset_line_into_stage(
    const char *line,
    offset_entry_t *staged,
    int *inout_count
) {
    if (!line || !staged || !inout_count) return;
    const char *t1 = strchr(line, '\t');
    if (!t1) return;

    size_t ulen = (size_t)(t1 - line);
    if (ulen == 0 || ulen >= 40) return;
    for (size_t i = 0; i < ulen; i++) {
        if (isspace((unsigned char)line[i])) return;
    }
    char uuid[40];
    memcpy(uuid, line, ulen);
    uuid[ulen] = '\0';

    const char *col2 = t1 + 1;
    const char *t2 = strchr(col2, '\t');
    uint64_t rva = 0, cptr = 0;

    if (!t2) {
        /* Valid legacy 2-column format: UUID\t<hex_rva> */
        if (!parse_strict_hex_u64(col2, &rva) || rva == 0) return;
        cptr = 0;
    } else {
        /* 3-column format: reject extra tabs, empty/malformed 3rd column, or trailing junk */
        if (strchr(t2 + 1, '\t') != NULL) return;
        size_t len2 = (size_t)(t2 - col2);
        if (len2 == 0 || len2 >= 32) return;
        char tok2[32];
        memcpy(tok2, col2, len2);
        tok2[len2] = '\0';
        if (!parse_strict_hex_u64(tok2, &rva) || rva == 0) return;
        if (!parse_strict_hex_u64(t2 + 1, &cptr)) return;
    }

    for (int i = 0; i < *inout_count; i++) {
        if (strcmp(staged[i].uuid, uuid) == 0) {
            if (staged[i].uncensor_rva != rva) {
                return; /* primary RVA conflict in duplicate line: preserve original, ignore conflict */
            }
            if (cptr != 0) {
                if (staged[i].cvar_ptr_rva != 0 && staged[i].cvar_ptr_rva != cptr) {
                    return; /* auxiliary cvar_ptr_rva conflict: preserve original, ignore conflict */
                }
                staged[i].cvar_ptr_rva = cptr;
            }
            return;
        }
    }
    if (*inout_count >= MAX_OFFSETS) {
        memmove(&staged[0], &staged[1], sizeof(staged[0]) * (size_t)(MAX_OFFSETS - 1));
        *inout_count = MAX_OFFSETS - 1;
    }
    snprintf(staged[*inout_count].uuid, sizeof(staged[0].uuid), "%s", uuid);
    staged[*inout_count].uncensor_rva = rva;
    staged[*inout_count].cvar_ptr_rva = cptr;
    (*inout_count)++;
}

static cache_load_status_t read_offsets_stage_from_dir(
    const char *dir,
    const char *path,
    uid_t required_uid,
    cache_read_fn_t read_fn,
    offset_entry_t *out_staged,
    int *out_count
) {
    *out_count = 0;
    char filename[128];
    if (!resolve_cache_filename_in_dir(dir, path, filename, sizeof(filename))) {
        return CACHE_LOAD_FAILED;
    }

    bool dir_missing = false;
    int dfd = open_verified_cache_dir(dir, false, required_uid, &dir_missing);
    if (dfd < 0) {
        return dir_missing ? CACHE_LOAD_MISSING : CACHE_LOAD_FAILED;
    }

    int fd = openat(dfd, filename, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int e = errno;
        close(dfd);
        return (e == ENOENT) ? CACHE_LOAD_MISSING : CACHE_LOAD_FAILED;
    }

    struct stat fst;
    if (fstat(fd, &fst) != 0 ||
        !S_ISREG(fst.st_mode) ||
        fst.st_uid != required_uid ||
        (fst.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        close(fd);
        close(dfd);
        return CACHE_LOAD_FAILED;
    }

    cache_read_fn_t rfn = read_fn ? read_fn : read;
    char rbuf[512] = {0};
    char lbuf[256] = {0};
    size_t lpos = 0;
    bool line_invalid = false;
    bool read_err = false;

    while (true) {
        ssize_t nr = rfn(fd, rbuf, sizeof(rbuf));
        if (nr < 0) {
            if (errno == EINTR) continue;
            read_err = true;
            break;
        }
        if (nr == 0) break;

        for (ssize_t i = 0; i < nr; i++) {
            char ch = rbuf[i];
            if (ch == '\n') {
                if (!line_invalid && lpos > 0) {
                    if (lbuf[lpos - 1] == '\r') lpos--;
                    lbuf[lpos] = '\0';
                    parse_offset_line_into_stage(lbuf, out_staged, out_count);
                }
                lpos = 0;
                line_invalid = false;
            } else if (!line_invalid) {
                if (ch == '\0') {
                    /* Embedded NUL in physical text row: discard entire row until '\n' (or EOF) */
                    line_invalid = true;
                } else if (lpos + 1 < sizeof(lbuf)) {
                    lbuf[lpos++] = ch;
                } else {
                    line_invalid = true;
                }
            }
        }
    }

    close(fd);
    close(dfd);

    if (read_err) {
        *out_count = 0;
        return CACHE_LOAD_FAILED;
    }
    if (!line_invalid && lpos > 0) {
        if (lbuf[lpos - 1] == '\r') lpos--;
        lbuf[lpos] = '\0';
        parse_offset_line_into_stage(lbuf, out_staged, out_count);
    }
    return CACHE_LOAD_OK;
}

static size_t format_offsets_tsv_locked(char *buf, size_t cap) {
    size_t pos = 0;
    for (int i = 0; i < g_offset_count; i++) {
        int n = snprintf(buf + pos, cap - pos, "%s\t0x%llX\t0x%llX\n",
                         g_offsets[i].uuid,
                         (unsigned long long)g_offsets[i].uncensor_rva,
                         (unsigned long long)g_offsets[i].cvar_ptr_rva);
        if (n < 0 || (size_t)n >= cap - pos) return (size_t)-1;
        pos += (size_t)n;
    }
    return pos;
}

static void cache_io_acquire(void) {
    pthread_mutex_lock(&g_lock);
    while (g_cache_io_busy) {
        pthread_cond_wait(&g_cache_io_cond, &g_lock);
    }
    g_cache_io_busy = true;
    pthread_mutex_unlock(&g_lock);
}

static void cache_io_release(void) {
    pthread_mutex_lock(&g_lock);
    g_cache_io_busy = false;
    pthread_cond_broadcast(&g_cache_io_cond);
    pthread_mutex_unlock(&g_lock);
}

/*
 * Unified production cache merge + serialized snapshot/publish entrypoint (R7 P2 #1 & P3 #10):
 *  - Serializes cache disk I/O via g_cache_io_busy (condvar) so g_lock is NEVER held across disk I/O
 *    (IPC stays unblocked), while guaranteeing snapshot generation and atomic publish happen in identical
 *    order so a slower older snapshot can never overwrite a newer concurrent calibration.
 *  - On degraded-cache recovery, merges disk + in-memory records and keeps g_cache_dirty=true until a clean
 *    atomic write succeeds, so recovered disk hits never drop in-memory calibrations made during read failure.
 */
typedef struct {
    char uuid[40];
    uint64_t disk_rva;
    uint64_t disk_cptr;
    uint64_t sess_rva;
    uint64_t sess_cptr;
} recovery_conflict_t;

typedef struct {
    bool entry_accepted;    /* true iff !add_entry or add_entry was accepted into in-memory cache */
    bool entry_conflict;    /* true iff add_entry was rejected due to same-UUID conflict */
    bool evicted_old;       /* true iff add_entry evicted an oldest dynamic record */
    bool wrote_disk;        /* true iff atomic disk write succeeded */
    bool recovery_conflict; /* true iff degraded-cache recovery discarded >=1 conflicting session record */
    bool persisted;         /* true iff on-disk cache reflects current accepted table */
} cache_sync_result_t;

static bool sync_and_persist_offsets_detailed(
    const char *dir,
    const char *path,
    uid_t required_uid,
    cache_read_fn_t read_fn,
    cache_write_fn_t write_fn,
    bool add_entry,
    const char *uuid,
    uint64_t uncensor_rva,
    uint64_t cvar_ptr_rva,
    cache_sync_result_t *out_res
) {
    cache_sync_result_t local_res;
    memset(&local_res, 0, sizeof(local_res));

    cache_write_fn_t wfn = write_fn ? write_fn : atomic_write_file_in_dir;
    bool persisted = false;

    cache_io_acquire();

    bool need_disk_reload = false;
    pthread_mutex_lock(&g_lock);
    need_disk_reload = g_cache_load_degraded;
    pthread_mutex_unlock(&g_lock);

    offset_entry_t disk_staged[MAX_OFFSETS];
    int ndisk = 0;
    cache_load_status_t rst = CACHE_LOAD_OK;
    if (need_disk_reload) {
        rst = read_offsets_stage_from_dir(dir, path, required_uid, read_fn, disk_staged, &ndisk);
    }

    char save_buf[MAX_OFFSETS * 96];
    size_t save_len = 0;
    uint64_t snap_epoch = 0;
    bool should_write = false;
    bool already_clean = false;
    recovery_conflict_t recovery_conflicts[MAX_OFFSETS];
    int recovery_conflict_cnt = 0;
    int recovery_evicted_cnt = 0;
    bool did_disk_reload_ok = false;

    pthread_mutex_lock(&g_lock);
    if (need_disk_reload && g_cache_load_degraded && rst != CACHE_LOAD_FAILED) {
        offset_entry_t session_dyn[MAX_OFFSETS];
        int nsession = 0;
        int bn = g_offset_count < BUILTIN_OFFSETS ? g_offset_count : BUILTIN_OFFSETS;
        for (int i = bn; i < g_offset_count; i++) {
            session_dyn[nsession++] = g_offsets[i];
        }
        g_offset_count = bn;
        if (rst == CACHE_LOAD_OK) {
            did_disk_reload_ok = true;
            for (int i = 0; i < ndisk; i++) {
                if (!is_builtin_offset_uuid_locked(disk_staged[i].uuid)) {
                    (void)add_offset_locked(disk_staged[i].uuid, disk_staged[i].uncensor_rva,
                                            disk_staged[i].cvar_ptr_rva, NULL);
                }
            }
        }
        /* Two-phase recovery merge against immutable pre-eviction disk_staged[] (04b):
         *  - Pass 1: judge ALL same-UUID conflicts & legacy 2-col complements against disk_staged[]
         *    BEFORE any new session entry can evict the oldest disk entry at capacity (MAX_OFFSETS).
         *  - Pass 2: insert genuinely new session UUIDs (not present in disk_staged[]) under normal
         *    FIFO capacity eviction, logging capacity evictions separately from conflict rejections. */
        bool sess_in_disk[MAX_OFFSETS];
        memset(sess_in_disk, 0, sizeof(sess_in_disk));
        bool recovery_changed = false;

        for (int i = 0; i < nsession; i++) {
            if (is_builtin_offset_uuid_locked(session_dyn[i].uuid)) {
                sess_in_disk[i] = true;
                continue;
            }
            if (!did_disk_reload_ok) continue;
            int disk_idx = -1;
            for (int d = 0; d < ndisk; d++) {
                if (strcmp(disk_staged[d].uuid, session_dyn[i].uuid) == 0) {
                    disk_idx = d;
                    break;
                }
            }
            if (disk_idx < 0) continue;
            sess_in_disk[i] = true;
            const offset_entry_t *de = &disk_staged[disk_idx];
            bool conflict = (de->uncensor_rva != session_dyn[i].uncensor_rva) ||
                            (session_dyn[i].cvar_ptr_rva != 0 && de->cvar_ptr_rva != 0 &&
                             de->cvar_ptr_rva != session_dyn[i].cvar_ptr_rva);
            if (conflict) {
                if (recovery_conflict_cnt < MAX_OFFSETS) {
                    recovery_conflict_t *rc = &recovery_conflicts[recovery_conflict_cnt++];
                    snprintf(rc->uuid, sizeof(rc->uuid), "%s", session_dyn[i].uuid);
                    rc->disk_rva  = de->uncensor_rva;
                    rc->disk_cptr = de->cvar_ptr_rva;
                    rc->sess_rva  = session_dyn[i].uncensor_rva;
                    rc->sess_cptr = session_dyn[i].cvar_ptr_rva;
                }
                continue;
            }
            /* Compatible with authoritative disk entry: update in-place only if still resident
             * (zero evictions), marking recovery_changed when complementing a legacy 2-col row. */
            uint64_t cur_rva = 0, cur_cptr = 0;
            if (lookup_offset_locked(session_dyn[i].uuid, &cur_rva, &cur_cptr)) {
                if (add_offset_locked(session_dyn[i].uuid, session_dyn[i].uncensor_rva,
                                      session_dyn[i].cvar_ptr_rva, NULL) &&
                    cur_cptr == 0 && session_dyn[i].cvar_ptr_rva != 0) {
                    recovery_changed = true;
                }
            }
        }

        for (int i = 0; i < nsession; i++) {
            if (sess_in_disk[i] || is_builtin_offset_uuid_locked(session_dyn[i].uuid)) continue;
            bool ev = false;
            if (add_offset_locked(session_dyn[i].uuid, session_dyn[i].uncensor_rva,
                                  session_dyn[i].cvar_ptr_rva, &ev)) {
                recovery_changed = true;
                if (ev) recovery_evicted_cnt++;
            }
        }

        g_cache_load_degraded = false;
        if (recovery_changed || rst == CACHE_LOAD_MISSING) {
            g_offset_epoch++;
            g_cache_dirty = true;
        } else {
            /* Recovered in-memory table matches disk authoritatively (any conflicting session entries
             * were discarded in favor of disk): avoid a redundant disk rewrite. */
            g_cache_dirty = false;
            g_cache_flushed_epoch = g_offset_epoch;
        }
    }

    bool add_ok = true;
    bool conflict_rejected = false;
    if (add_entry) {
        bool disk_snap_conflict = false;
        if (did_disk_reload_ok && uuid && uuid[0] && uncensor_rva != 0) {
            for (int d = 0; d < ndisk; d++) {
                if (strcmp(disk_staged[d].uuid, uuid) == 0) {
                    if (disk_staged[d].uncensor_rva != uncensor_rva ||
                        (cvar_ptr_rva != 0 && disk_staged[d].cvar_ptr_rva != 0 &&
                         disk_staged[d].cvar_ptr_rva != cvar_ptr_rva)) {
                        disk_snap_conflict = true;
                    }
                    break;
                }
            }
        }
        if (disk_snap_conflict) {
            add_ok = false;
            conflict_rejected = true;
        } else {
            add_ok = add_offset_locked(uuid, uncensor_rva, cvar_ptr_rva, &local_res.evicted_old);
            if (add_ok) {
                g_offset_epoch++;
                g_cache_dirty = true;
            } else if (uuid && uuid[0] && uncensor_rva != 0) {
                conflict_rejected = true;
            }
        }
    }
    local_res.entry_accepted = add_ok;
    local_res.entry_conflict = conflict_rejected;

    if (add_ok && !g_cache_load_degraded) {
        if (g_cache_dirty || g_cache_flushed_epoch < g_offset_epoch) {
            save_len = format_offsets_tsv_locked(save_buf, sizeof(save_buf));
            if (save_len != (size_t)-1) {
                snap_epoch = g_offset_epoch;
                should_write = true;
            }
        } else {
            already_clean = true;
        }
    }
    pthread_mutex_unlock(&g_lock);

    if (recovery_conflict_cnt > 0) {
        local_res.recovery_conflict = true;
        for (int i = 0; i < recovery_conflict_cnt; i++) {
            emit_log("警告: 缓存恢复时发现同 UUID 会话记录冲突 (UUID %.8s…, 保留磁盘 RVA=0x%llX/0x%llX, 舍弃会话 RVA=0x%llX/0x%llX)",
                     recovery_conflicts[i].uuid,
                     (unsigned long long)recovery_conflicts[i].disk_rva,
                     (unsigned long long)recovery_conflicts[i].disk_cptr,
                     (unsigned long long)recovery_conflicts[i].sess_rva,
                     (unsigned long long)recovery_conflicts[i].sess_cptr);
        }
    }
    if (recovery_evicted_cnt > 0) {
        emit_log("提示: 缓存恢复合并新记录时已达容量上限 (%d 条)，按容量策略淘汰 %d 条最旧记录",
                 MAX_OFFSETS, recovery_evicted_cnt);
    }
    if (conflict_rejected) {
        emit_log("警告: 拒绝写入冲突的同 UUID 偏移记录 (UUID %.8s…, 新 RVA=0x%llX/0x%llX)，已保留原记录",
                 uuid, (unsigned long long)uncensor_rva, (unsigned long long)cvar_ptr_rva);
    }

    if (should_write) {
        if (wfn(dir, path, save_buf, save_len, required_uid)) {
            pthread_mutex_lock(&g_lock);
            g_cache_flushed_epoch = snap_epoch;
            if (g_offset_epoch == snap_epoch) {
                g_cache_dirty = false;
            }
            pthread_mutex_unlock(&g_lock);
            persisted = true;
            local_res.wrote_disk = true;
        }
    } else if (already_clean) {
        persisted = true;
    }
    local_res.persisted = persisted;
    if (out_res) *out_res = local_res;

    cache_io_release();
    return persisted;
}

static bool sync_and_persist_offsets_full(
    const char *dir,
    const char *path,
    uid_t required_uid,
    cache_read_fn_t read_fn,
    cache_write_fn_t write_fn,
    bool add_entry,
    const char *uuid,
    uint64_t uncensor_rva,
    uint64_t cvar_ptr_rva,
    bool *out_evicted,
    bool *out_wrote_disk,
    bool *out_recovery_conflict
) {
    cache_sync_result_t res;
    bool ok = sync_and_persist_offsets_detailed(
        dir, path, required_uid, read_fn, write_fn,
        add_entry, uuid, uncensor_rva, cvar_ptr_rva, &res
    );
    if (out_evicted) *out_evicted = res.evicted_old;
    if (out_wrote_disk) *out_wrote_disk = res.wrote_disk;
    if (out_recovery_conflict) *out_recovery_conflict = res.recovery_conflict;
    return ok;
}

static bool sync_and_persist_offsets_ex(
    const char *dir,
    const char *path,
    uid_t required_uid,
    cache_read_fn_t read_fn,
    cache_write_fn_t write_fn,
    bool add_entry,
    const char *uuid,
    uint64_t uncensor_rva,
    uint64_t cvar_ptr_rva,
    bool *out_evicted,
    bool *out_wrote_disk
) {
    return sync_and_persist_offsets_full(
        dir, path, required_uid, read_fn, write_fn,
        add_entry, uuid, uncensor_rva, cvar_ptr_rva,
        out_evicted, out_wrote_disk, NULL
    );
}

static cache_load_status_t load_offsets_at_ex(
    const char *dir,
    const char *path,
    uid_t required_uid,
    cache_read_fn_t read_fn,
    bool *out_save_ok
) {
    cache_io_acquire();

    offset_entry_t staged[MAX_OFFSETS];
    int nstaged = 0;
    cache_load_status_t st = read_offsets_stage_from_dir(dir, path, required_uid, read_fn, staged, &nstaged);

    char init_buf[MAX_OFFSETS * 96];
    size_t init_len = 0;
    bool need_init_write = false;

    pthread_mutex_lock(&g_lock);
    g_offset_count = 0;
    g_cache_load_degraded = false;
    g_cache_dirty = false;
    g_offset_epoch = 0;
    g_cache_flushed_epoch = 0;
    /* Built-in verified entries (arm64) */
    (void)add_offset_locked("E95BF3DF-2B77-32EF-A9BB-E6FE867B8D70", 0x6326BD8ULL, 0x6326B20ULL, NULL); /* WoW Forever 1.60.1.71309 */
    (void)add_offset_locked("5289A0CD-ACD6-3AF0-82C4-2528928A1C50", 0x632EBD8ULL, 0x632EB20ULL, NULL); /* WoW Forever 1.60.1.71346 */
    (void)add_offset_locked("511EEEFB-B0FE-3CCD-95F3-20F34610C75D", 0x63656B8ULL, 0x6365600ULL, NULL); /* WoW Retail  12.1.7.71319 */
    (void)add_offset_locked("6EB15B05-7B92-3E76-8213-395F6D31C1EC", 0x63716B8ULL, 0x6371600ULL, NULL); /* WoW Retail  12.1.7.71401 */

    if (st == CACHE_LOAD_OK) {
        for (int i = 0; i < nstaged; i++) {
            if (!is_builtin_offset_uuid_locked(staged[i].uuid)) {
                (void)add_offset_locked(staged[i].uuid, staged[i].uncensor_rva, staged[i].cvar_ptr_rva, NULL);
            }
        }
    } else if (st == CACHE_LOAD_MISSING) {
        init_len = format_offsets_tsv_locked(init_buf, sizeof(init_buf));
        need_init_write = (init_len != (size_t)-1);
    } else {
        g_cache_load_degraded = true;
    }
    pthread_mutex_unlock(&g_lock);

    bool save_ok = true;
    if (st == CACHE_LOAD_MISSING) {
        save_ok = need_init_write && atomic_write_file_in_dir(dir, path, init_buf, init_len, required_uid);
        if (!save_ok) {
            pthread_mutex_lock(&g_lock);
            g_cache_dirty = true;
            pthread_mutex_unlock(&g_lock);
        }
    } else if (st == CACHE_LOAD_FAILED) {
        save_ok = false;
    }

    cache_io_release();
    if (out_save_ok) *out_save_ok = save_ok;
    return st;
}

static void load_offsets(void) {
    bool save_ok = true;
    cache_load_status_t st = load_offsets_at_ex(
        CACHE_DIR, CACHE_FILE, default_cache_required_uid(), NULL, &save_ok
    );
    if (st == CACHE_LOAD_FAILED) {
        emit_log("警告: 偏移缓存目录或文件校验/读取失败，已保留原文件且暂不覆盖 (%s)", CACHE_FILE);
    } else if (!save_ok) {
        emit_log("警告: 偏移缓存文件初始化写入失败 (%s)", CACHE_FILE);
    }
}

static cnwow_region_t classify_region(const char *exec_path, char *out_portal, size_t cap) {
    if (out_portal && cap > 0) out_portal[0] = '\0';
    char portal[64] = {0};
    cnwow_wtf_status_t st = cnwow_read_wtf_value_ex(exec_path, "portal", portal, sizeof(portal));
    if (st == CNWOW_WTF_PERM_DENIED) {
        return REGION_PERM_DENIED;
    }
    if (st != CNWOW_WTF_OK || portal[0] == '\0') {
        return REGION_UNKNOWN;
    }
    if (out_portal && cap > 0) snprintf(out_portal, cap, "%s", portal);
    return (strcasecmp(portal, "CN") == 0) ? REGION_CN : REGION_NON_CN;
}

static void emit_perm_denied_log(pid_t pid, cnwow_flavor_t flavor) {
    emit_log("PID %d [%s]: 读取 Config.wtf 被 macOS 权限拦截（外置硬盘或受保护目录），请在「系统设置 → 隐私与安全性 → 完全磁盘访问权限」中勾选 com.cnwow.patcher.helper 后重启游戏",
             pid, cnwow_flavor_name(flavor));
}

typedef struct {
    bool (*verify_instance)(pid_t pid, uint64_t expected_start_us);
    bool (*inspect_disk)(const char *path, bool scan_strings, cnwow_binary_info_t *out, char *err, size_t errcap);
    bool (*inspect_running)(pid_t pid, uint64_t expected_start_us, const char *path, bool scan_strings,
                            cnwow_binary_info_t *out, char *err, size_t errcap);
    bool (*calibrate_running)(pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin,
                              cnwow_calibration_t *out);
    bool (*pin_target)(pid_t pid, uint64_t expected_start_us, const cnwow_binary_info_t *bin,
                       uint64_t rva, uint64_t cvar_ptr_rva, cnwow_pin_phase1_cb_t on_phase1,
                       void *cb_ctx, cnwow_pin_report_t *rep);
    cache_read_fn_t cache_read;
    cache_write_fn_t cache_write;
} uncensor_target_ops_t;

static bool real_inspect_running_binary(
    pid_t pid,
    uint64_t expected_start_us,
    const char *path,
    bool scan_strings,
    cnwow_binary_info_t *out,
    char *err,
    size_t errcap
) {
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        if (err) snprintf(err, errcap, "目标进程已退出或 PID 已复用");
        return false;
    }
    mach_port_t task = MACH_PORT_NULL;
    if (cnwow_attach_task(pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) {
        if (err) snprintf(err, errcap, "无法附加到运行中进程 %d 校验镜像身份", (int)pid);
        return false;
    }
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        mach_port_deallocate(mach_task_self(), task);
        if (err) snprintf(err, errcap, "目标进程已退出或 PID 已复用");
        return false;
    }
    uint64_t base = 0;
    char method[32] = {0};
    for (int i = 0; i < 3000 && helper_is_running(); i++) {
        if (cnwow_get_main_base(task, &base, method, sizeof(method)) && base != 0) break;
        usleep(1000);
    }
    bool ok = false;
    if (base != 0) {
        ok = cnwow_inspect_binary_from_task(task, base, path, scan_strings, out, err, errcap);
    } else if (err) {
        snprintf(err, errcap, "未获取到运行中进程 %d 的主镜像基址", (int)pid);
    }
    mach_port_deallocate(mach_task_self(), task);
    return ok;
}

typedef enum {
    CAL_STEP_RETRY    = 0, /* transient / incomplete / decrypting -> continue startup retries */
    CAL_STEP_OK       = 1, /* calibrated successfully */
    CAL_STEP_TERMINAL = 2, /* deterministic rejection (exit/identity/conflict/truncated) -> stop immediately */
} cal_step_result_t;

typedef cal_step_result_t (*cal_attempt_fn_t)(void *ctx, cnwow_calibration_t *out);

static bool run_calibrate_retry_loop(
    cal_attempt_fn_t attempt_fn,
    void *ctx,
    int max_attempts,
    useconds_t sleep_us,
    cnwow_calibration_t *out,
    int *out_attempts
) {
    if (out_attempts) *out_attempts = 0;
    if (!attempt_fn || !out || max_attempts <= 0) return false;
    memset(out, 0, sizeof(*out));
    out->cur_cvar_val = -1;
    for (int attempt = 0; attempt < max_attempts && helper_is_running(); attempt++) {
        if (sleep_us > 0) usleep(sleep_us);
        if (out_attempts) (*out_attempts)++;
        cal_step_result_t step = attempt_fn(ctx, out);
        if (step == CAL_STEP_OK) return true;
        if (step == CAL_STEP_TERMINAL) return false;
    }
    return false;
}

typedef struct {
    pid_t pid;
    uint64_t expected_start_us;
    const cnwow_binary_info_t *bin;
} real_cal_ctx_t;

static cal_step_result_t real_calibrate_attempt(void *vctx, cnwow_calibration_t *out) {
    const real_cal_ctx_t *ctx = (const real_cal_ctx_t *)vctx;
    out->identity_fail = CNWOW_ID_FAIL_NONE;
    if ((kill(ctx->pid, 0) != 0 && errno == ESRCH) ||
        (ctx->expected_start_us != 0 && !cnwow_verify_proc_start_us(ctx->pid, ctx->expected_start_us))) {
        out->identity_fail = CNWOW_ID_FAIL_MISMATCH;
        snprintf(out->error, sizeof(out->error), "目标进程在校准完成前已退出或 PID 已复用");
        return CAL_STEP_TERMINAL;
    }
    mach_port_t task = MACH_PORT_NULL;
    if (cnwow_attach_task(ctx->pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) {
        out->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
        return CAL_STEP_RETRY;
    }
    if (ctx->expected_start_us != 0 && !cnwow_verify_proc_start_us(ctx->pid, ctx->expected_start_us)) {
        mach_port_deallocate(mach_task_self(), task);
        out->identity_fail = CNWOW_ID_FAIL_MISMATCH;
        snprintf(out->error, sizeof(out->error), "目标进程在校准完成前已退出或 PID 已复用");
        return CAL_STEP_TERMINAL;
    }
    uint64_t base = 0;
    char m[32] = {0};
    cal_step_result_t res = CAL_STEP_RETRY;
    if (!cnwow_get_main_base(task, &base, m, sizeof(m))) {
        out->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
    } else {
        cnwow_binary_info_t live_bin;
        char id_err[192] = {0};
        if (!cnwow_inspect_binary_from_task(task, base, ctx->bin->binary_path, false, &live_bin, id_err, sizeof(id_err))) {
            out->identity_fail = CNWOW_ID_FAIL_UNREADABLE;
            snprintf(out->error, sizeof(out->error), "%s",
                     id_err[0] ? id_err : "无法读取运行中进程镜像身份，已中止校准");
            mach_port_deallocate(mach_task_self(), task);
            return CAL_STEP_TERMINAL;
        }
        if (!cnwow_verify_running_binary_identity(ctx->bin, &live_bin, id_err, sizeof(id_err))) {
            out->identity_fail = CNWOW_ID_FAIL_MISMATCH;
            snprintf(out->error, sizeof(out->error), "%s",
                     id_err[0] ? id_err : "运行中进程镜像身份与校准目标不一致");
            mach_port_deallocate(mach_task_self(), task);
            return CAL_STEP_TERMINAL;
        }
        if (cnwow_auto_calibrate(task, base, ctx->bin, out)) {
            res = CAL_STEP_OK;
        } else if (out->terminal_error || out->identity_fail != CNWOW_ID_FAIL_NONE) {
            res = CAL_STEP_TERMINAL;
        }
    }
    mach_port_deallocate(mach_task_self(), task);
    return res;
}

static bool real_calibrate_running_binary(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    real_cal_ctx_t ctx = { pid, expected_start_us, bin };
    return run_calibrate_retry_loop(real_calibrate_attempt, &ctx, 60, 500000, out, NULL);
}

static bool real_pin_target_binary(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *rep
) {
    return cnwow_pin_uncensor_inst_ex(
        pid, expected_start_us, bin, rva, cvar_ptr_rva, PIN_WINDOW_MS, PATCH_GUARD_MS,
        &g_running, on_phase1, cb_ctx, rep
    );
}

static const uncensor_target_ops_t k_real_uncensor_ops = {
    .verify_instance   = cnwow_verify_proc_start_us,
    .inspect_disk      = cnwow_inspect_binary_ex,
    .inspect_running   = real_inspect_running_binary,
    .calibrate_running = real_calibrate_running_binary,
    .pin_target        = real_pin_target_binary,
};

/*
 * Resolve & confirm the running process's Mach-O identity (R6 P1 #2):
 *  - Always reads the running process's live in-memory Mach-O header/UUID; fails closed if unreadable.
 *  - If the disk binary is readable, confirms disk UUID & segment layout match the running image;
 *    if disk was replaced while an older image is still running, stops immediately with zero writes/saves.
 *  - If disk fopen() failed (e.g. external SSD TCC EPERM), uses the verified running in-memory image.
 */
static bool resolve_verified_client_binary(
    pid_t pid,
    uint64_t start_time_us,
    const char *path,
    bool scan_strings,
    const uncensor_target_ops_t *ops,
    cnwow_binary_info_t *out,
    char *err,
    size_t errcap
) {
    memset(out, 0, sizeof(*out));
    if (err && errcap > 0) err[0] = '\0';
    if (!ops || !ops->inspect_disk || !ops->inspect_running) return false;

    cnwow_binary_info_t disk_bin;
    char disk_err[192] = {0};
    bool disk_ok = ops->inspect_disk(path, scan_strings, &disk_bin, disk_err, sizeof(disk_err));

    cnwow_binary_info_t live_bin;
    char live_err[192] = {0};
    bool live_ok = ops->inspect_running(pid, start_time_us, path, (!disk_ok && scan_strings),
                                        &live_bin, live_err, sizeof(live_err));
    if (!live_ok) {
        if (err) {
            snprintf(err, errcap, "无法确认运行中客户端镜像身份: %s",
                     live_err[0] ? live_err : (disk_err[0] ? disk_err : "读取失败"));
        }
        return false;
    }

    if (disk_ok) {
        if (!cnwow_verify_running_binary_identity(&disk_bin, &live_bin, err, errcap)) {
            return false;
        }
        *out = disk_bin;
        return true;
    }

    *out = live_bin;
    return true;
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

static void apply_identity_fail_locked(tracked_proc_t *p, cnwow_id_fail_t id_fail) {
    if (!p) return;
    if (id_fail == CNWOW_ID_FAIL_MISMATCH) {
        p->bin_id_state = BIN_ID_REJECTED;
    } else if (id_fail == CNWOW_ID_FAIL_UNREADABLE && p->bin_id_state == BIN_ID_VERIFIED) {
        p->bin_id_state = BIN_ID_PENDING;
    }
}

static void on_uncensor_phase1(const cnwow_pin_report_t *rep, void *vctx) {
    const phase1_ctx_t *ctx = (const phase1_ctx_t *)vctx;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].pid == ctx->pid && g_procs[i].start_time_us == ctx->start_time_us) {
            if (rep->identity_fail != CNWOW_ID_FAIL_NONE) {
                apply_identity_fail_locked(&g_procs[i], rep->identity_fail);
            }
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

static void set_tracked_bin_id_state(pid_t pid, uint64_t start_time_us, bin_id_state_t state) {
    bool wake_retail = false;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
            g_procs[i].bin_id_state = state;
            if (state == BIN_ID_VERIFIED &&
                g_procs[i].flavor == CNWOW_FLAVOR_RETAIL &&
                g_uncensor_enabled) {
                wake_retail = true;
            }
            break;
        }
    }
    if (wake_retail) {
        g_retail_wake_seq++;
        pthread_cond_broadcast(&g_watch_cond);
    }
    pthread_mutex_unlock(&g_lock);
}

static bool is_tracked_bin_id_verified(pid_t pid, uint64_t expected_start_us) {
    if (expected_start_us == 0) return false;
    bool ok = false;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].pid == pid && g_procs[i].start_time_us == expected_start_us) {
            ok = (g_procs[i].bin_id_state == BIN_ID_VERIFIED);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static bool mark_tracked_pin_failed(pid_t pid, uint64_t start_time_us) {
    bool updated = false;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_proc_count; i++) {
        if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
            g_procs[i].calibrating = false;
            g_procs[i].pin_done = true;
            g_procs[i].pin_ok = false;
            updated = true;
        }
    }
    pthread_mutex_unlock(&g_lock);
    if (updated) {
        broadcast_state();
    }
    return updated;
}

static void run_uncensor_target_with_ops(
    pid_t pid,
    uint64_t start_time_us,
    cnwow_flavor_t flavor,
    const char *path,
    const uncensor_target_ops_t *ops,
    const char *cache_dir,
    const char *cache_file,
    uid_t cache_uid
) {
    if (!ops || !ops->verify_instance || start_time_us == 0 || !ops->verify_instance(pid, start_time_us)) {
        set_tracked_bin_id_state(pid, start_time_us, BIN_ID_REJECTED);
        if (mark_tracked_pin_failed(pid, start_time_us)) {
            emit_log("PID %d 实例身份核验失败，已终止反和谐以避免误附加", pid);
        }
        return;
    }

    cnwow_binary_info_t bin;
    char err[256] = {0};
    if (!resolve_verified_client_binary(pid, start_time_us, path, false, ops, &bin, err, sizeof(err))) {
        set_tracked_bin_id_state(pid, start_time_us, BIN_ID_REJECTED);
        emit_log("PID %d 二进制身份核验失败: %s", pid, err);
        mark_tracked_pin_failed(pid, start_time_us);
        return;
    }

    uint64_t rva = 0, cvar_ptr_rva = 0;
    bool need_recover = false;
    pthread_mutex_lock(&g_lock);
    bool cached = lookup_offset_locked(bin.uuid_str, &rva, &cvar_ptr_rva);
    if (!cached && g_cache_load_degraded) need_recover = true;
    pthread_mutex_unlock(&g_lock);

    if (need_recover) {
        (void)sync_and_persist_offsets_ex(
            cache_dir, cache_file, cache_uid,
            ops->cache_read, ops->cache_write,
            false, NULL, 0, 0, NULL, NULL
        );
        pthread_mutex_lock(&g_lock);
        cached = lookup_offset_locked(bin.uuid_str, &rva, &cvar_ptr_rva);
        pthread_mutex_unlock(&g_lock);
    }

    if (!cached) {
        /* Full parse including __cstring scan, re-confirming running image identity matches bin */
        cnwow_binary_info_t full_bin;
        if (!resolve_verified_client_binary(pid, start_time_us, path, true, ops, &full_bin, err, sizeof(err)) ||
            !cnwow_verify_running_binary_identity(&bin, &full_bin, err, sizeof(err))) {
            set_tracked_bin_id_state(pid, start_time_us, BIN_ID_REJECTED);
            emit_log("PID %d 校准前镜像身份核验失败: %s", pid, err);
            mark_tracked_pin_failed(pid, start_time_us);
            return;
        }
        bin = full_bin;

        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_proc_count; i++) {
            if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                g_procs[i].bin_id_state = BIN_ID_VERIFIED;
                g_procs[i].calibrating = true;
            }
        }
        pthread_mutex_unlock(&g_lock);
        broadcast_state();
        emit_log("检测到新版本 [%s] (UUID %.8s…)，正在自动校准反和谐偏移…",
                 cnwow_flavor_name(flavor), bin.uuid_str);

        cnwow_calibration_t cal;
        memset(&cal, 0, sizeof(cal));
        bool cal_ok = ops->calibrate_running(pid, start_time_us, &bin, &cal);
        if (cal_ok && !ops->verify_instance(pid, start_time_us)) {
            set_tracked_bin_id_state(pid, start_time_us, BIN_ID_REJECTED);
            cal_ok = false;
            snprintf(cal.error, sizeof(cal.error), "目标进程在校准提交前已退出或 PID 已复用");
        }

        bool cache_saved = false;
        bool evicted_old = false;

        if (cal_ok) {
            cache_sync_result_t sres;
            cache_saved = sync_and_persist_offsets_detailed(
                cache_dir, cache_file, cache_uid,
                ops->cache_read, ops->cache_write,
                true, bin.uuid_str, cal.uncensor_rva, cal.cvar_ptr_rva,
                &sres
            );
            evicted_old = sres.evicted_old;
            if (!sres.entry_accepted) {
                cal_ok = false;
                snprintf(cal.error, sizeof(cal.error), "%s",
                         sres.entry_conflict
                             ? "同 UUID 偏移记录与现有缓存冲突，已保留原有记录并拒绝提交"
                             : "校准记录未能写入偏移缓存");
            }
        }

        if (cal_ok) {
            pthread_mutex_lock(&g_lock);
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                    g_procs[i].calibrating = false;
                    g_procs[i].need_restart = true;
                }
            }
            pthread_mutex_unlock(&g_lock);
        } else {
            bool wake_retail = false;
            pthread_mutex_lock(&g_lock);
            for (int i = 0; i < g_proc_count; i++) {
                if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                    if (cal.identity_fail != CNWOW_ID_FAIL_NONE) {
                        apply_identity_fail_locked(&g_procs[i], cal.identity_fail);
                    }
                    g_procs[i].calibrating = false;
                    g_procs[i].pin_done = true;
                    g_procs[i].pin_ok = false;
                    if (g_procs[i].flavor == CNWOW_FLAVOR_RETAIL &&
                        g_procs[i].bin_id_state == BIN_ID_VERIFIED &&
                        g_uncensor_enabled) {
                        wake_retail = true;
                    }
                }
            }
            if (wake_retail) {
                g_retail_wake_seq++;
                pthread_cond_broadcast(&g_watch_cond);
            }
            pthread_mutex_unlock(&g_lock);
        }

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
        return;
    }

    /* Binary identity confirmed: release Retail loading screen thread immediately in parallel,
     * independent of whether pin_target succeeds or fails. */
    set_tracked_bin_id_state(pid, start_time_us, BIN_ID_VERIFIED);

    phase1_ctx_t pctx = { pid, start_time_us, flavor, rva };
    cnwow_pin_report_t rep;
    memset(&rep, 0, sizeof(rep));
    ops->pin_target(pid, start_time_us, &bin, rva, cvar_ptr_rva, on_uncensor_phase1, &pctx, &rep);
    if (rep.identity_fail != CNWOW_ID_FAIL_NONE) {
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_proc_count; i++) {
            if (g_procs[i].pid == pid && g_procs[i].start_time_us == start_time_us) {
                apply_identity_fail_locked(&g_procs[i], rep.identity_fail);
                break;
            }
        }
        pthread_mutex_unlock(&g_lock);
    }
    if (rep.late_intercepts > 0) {
        emit_log("登录阶段补充拦截 [%s] (PID %d): 重新压回 %llu 次",
                 cnwow_flavor_name(flavor), pid, (unsigned long long)rep.late_intercepts);
    }

    /* Flush any deferred dirty in-memory cache records without delaying Phase 1 pin */
    bool flush_pending = false;
    pthread_mutex_lock(&g_lock);
    flush_pending = g_cache_dirty;
    pthread_mutex_unlock(&g_lock);
    if (flush_pending) {
        (void)sync_and_persist_offsets_ex(
            cache_dir, cache_file, cache_uid,
            ops->cache_read, ops->cache_write,
            false, NULL, 0, 0, NULL, NULL
        );
    }
}

static void *uncensor_worker(void *arg) {
    worker_arg_t *wa = (worker_arg_t *)arg;
    pid_t pid = wa->pid;
    uint64_t start_time_us = wa->start_time_us;
    cnwow_flavor_t flavor = wa->flavor;
    char path[4096];
    snprintf(path, sizeof(path), "%s", wa->path);
    free(wa);

    run_uncensor_target_with_ops(
        pid, start_time_us, flavor, path, &k_real_uncensor_ops,
        CACHE_DIR, CACHE_FILE, default_cache_required_uid()
    );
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
typedef struct {
    bool baseline_established;
    bool scan_err_logged;
    uint64_t ms_since_heartbeat;
} watch_ctx_t;

typedef struct {
    int (*scan_processes)(cnwow_proc_t *out, int max_count, bool *out_bnet_running);
    cnwow_region_t (*classify_region_fn)(const char *exec_path, char *out_portal, size_t cap);
    bool (*spawn_worker)(pid_t pid, uint64_t start_time_us, cnwow_flavor_t flavor, const char *path);
} watch_ops_t;

static bool real_spawn_uncensor_worker(pid_t pid, uint64_t start_time_us, cnwow_flavor_t flavor, const char *path) {
    worker_arg_t *wa = (worker_arg_t *)malloc(sizeof(worker_arg_t));
    if (!wa) return false;
    wa->pid = pid;
    wa->start_time_us = start_time_us;
    wa->flavor = flavor;
    snprintf(wa->path, sizeof(wa->path), "%s", path);
    pthread_t th;
    if (pthread_create(&th, NULL, uncensor_worker, wa) != 0) {
        free(wa);
        return false;
    }
    pthread_detach(th);
    return true;
}

static int real_watch_scan_processes(cnwow_proc_t *out, int max_count, bool *out_bnet_running) {
    return cnwow_scan_processes_ex(out, max_count, out_bnet_running, false, 0, true);
}

static const watch_ops_t k_real_watch_ops = {
    .scan_processes     = real_watch_scan_processes,
    .classify_region_fn = classify_region,
    .spawn_worker       = real_spawn_uncensor_worker,
};

static void init_boot_tracked_proc(
    tracked_proc_t *tp,
    const cnwow_proc_t *proc,
    bool supported,
    cnwow_region_t reg,
    uint64_t boot_ms,
    uint64_t boot_us,
    int *need_restart_cnt
) {
    memset(tp, 0, sizeof(*tp));
    tp->pid = proc->pid;
    tp->start_time_us = proc->start_time_us;
    tp->flavor = proc->flavor;
    snprintf(tp->path, sizeof(tp->path), "%s", proc->path);
    tp->cvar_val_after = -1;
    if (proc->path_unknown) {
        tp->path_unknown_boot = true;
        tp->unsupported_flavor_skipped = true;
        tp->retail_done = true;
        return;
    }
    if (!supported) {
        tp->unsupported_flavor_skipped = true;
        tp->retail_done = true;
        return;
    }
    tp->pin_started = true;
    tp->pin_done = false;
    tp->non_cn_skipped = (reg == REGION_NON_CN);
    tp->region_perm_denied = (reg == REGION_PERM_DENIED);
    tp->region_unknown = (reg == REGION_UNKNOWN);
    tp->need_restart   = (reg == REGION_CN);
    if (tp->need_restart && need_restart_cnt) (*need_restart_cnt)++;
    uint64_t age_ms = (proc->start_time_us > 0 && boot_us > proc->start_time_us)
                          ? ((boot_us - proc->start_time_us) / 1000ULL)
                          : 0;
    tp->launch_ms = (age_ms < boot_ms) ? (boot_ms - age_ms) : 0;
    if (age_ms >= (uint64_t)RETAIL_ACTIVE_S * 1000ULL) {
        /* Already running past 2-min window: hands off, do not scan old game process */
        tp->retail_gave_up = true;
        tp->retail_done = true;
    }
}

/*
 * Single tick of the production process watcher:
 *  - While !baseline_established, retries on whole-snapshot failure (n < 0) WITHOUT establishing an empty baseline.
 *  - First valid snapshot (n >= 0) records pre-existing CN games as need_restart (and transient path-unknown
 *    candidates as path_unknown_boot placeholders) with ZERO worker dispatches.
 *  - After baseline, single-entry path_unknown keeps matching tracked instances alive (never pruned/re-dispatched),
 *    upgrades resolved path_unknown_boot entries in-place as pre-existing processes, and defers brand-new
 *    path_unknown candidates until their executable path can be read.
 */
static void watch_step(
    watch_ctx_t *wctx,
    const watch_ops_t *ops,
    uint32_t *out_sleep_ms,
    uint64_t *out_seq_before_sleep
) {
    if (out_sleep_ms) *out_sleep_ms = 100u;
    if (out_seq_before_sleep) {
        pthread_mutex_lock(&g_lock);
        *out_seq_before_sleep = g_watch_wake_seq;
        pthread_mutex_unlock(&g_lock);
    }
    if (!wctx || !ops || !ops->scan_processes || !ops->classify_region_fn || !ops->spawn_worker) return;

    cnwow_proc_t cur[MAX_PROCS];
    bool bnet_now = false;
    int n = ops->scan_processes(cur, MAX_PROCS, &bnet_now);
    if (n < 0) {
        if (!wctx->scan_err_logged) {
            if (!wctx->baseline_established) {
                emit_log("警告: 启动时读取系统进程列表失败，将在下一轮重试");
            } else {
                emit_log("警告: 暂时无法读取系统进程列表，保留当前状态并继续重试");
            }
            wctx->scan_err_logged = true;
        }
        return;
    }
    wctx->scan_err_logged = false;

    if (!wctx->baseline_established) {
        uint64_t boot_ms = helper_monotonic_ms();
        uint64_t boot_us = wall_now_us();
        time_t now_s = time(NULL);

        cnwow_region_t boot_reg[MAX_PROCS];
        bool boot_supported[MAX_PROCS];
        for (int i = 0; i < n; i++) {
            if (cur[i].path_unknown) {
                boot_supported[i] = false;
                boot_reg[i] = REGION_UNKNOWN;
            } else {
                boot_supported[i] = is_supported_flavor(cur[i].flavor);
                boot_reg[i] = boot_supported[i] ? ops->classify_region_fn(cur[i].path, NULL, 0) : REGION_UNKNOWN;
            }
        }

        int boot_need_restart_cnt = 0;
        pthread_mutex_lock(&g_lock);
        g_proc_count = 0;
        g_bnet_running = bnet_now;
        bool wake_burst = g_uncensor_enabled && (now_s < g_wake_until);
        g_fast_gear = g_uncensor_enabled && (g_bnet_running || wake_burst);
        for (int i = 0; i < n && g_proc_count < MAX_PROCS; i++) {
            tracked_proc_t *tp = &g_procs[g_proc_count++];
            init_boot_tracked_proc(tp, &cur[i], boot_supported[i], boot_reg[i],
                                   boot_ms, boot_us, &boot_need_restart_cnt);
        }
        bool is_fast = g_fast_gear;
        if (out_seq_before_sleep) *out_seq_before_sleep = g_watch_wake_seq;
        pthread_mutex_unlock(&g_lock);

        wctx->baseline_established = true;
        wctx->ms_since_heartbeat = 0;

        for (int i = 0; i < n; i++) {
            if (cur[i].path_unknown) continue;
            if (!boot_supported[i]) {
                emit_log("PID %d [%s]: 未适配客户端版本（仅支持正式服与无限服），已安全跳过",
                         cur[i].pid, cnwow_flavor_name(cur[i].flavor));
            } else if (boot_reg[i] == REGION_PERM_DENIED) {
                emit_perm_denied_log(cur[i].pid, cur[i].flavor);
            }
        }
        if (boot_need_restart_cnt > 0) {
            emit_log("检测到已有 %d 个运行中的国服游戏进程（反和谐需在游戏启动前开启本工具，请重启游戏）",
                     boot_need_restart_cnt);
        }
        broadcast_state();
        if (out_sleep_ms) *out_sleep_ms = wake_burst ? 15u : (is_fast ? 40u : 500u);
        return;
    }

    time_t now_s = time(NULL);
    bool changed = false;

    /* Step 1: Under lock, prune genuinely exited/reused PIDs, record resolved boot placeholders,
     * and collect newly launched indices (skipping transient path_unknown candidates). */
    int resolve_boot_idx[MAX_PROCS];
    int nresolve_boot = 0;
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
        int match_j = -1;
        for (int j = 0; j < n; j++) {
            if (g_procs[i].pid == cur[j].pid &&
                g_procs[i].start_time_us == cur[j].start_time_us) {
                match_j = j;
                break;
            }
        }
        if (match_j >= 0) {
            if (g_procs[i].path_unknown_boot && !cur[match_j].path_unknown && nresolve_boot < MAX_PROCS) {
                resolve_boot_idx[nresolve_boot++] = match_j;
            }
            if (w != i) g_procs[w] = g_procs[i];
            w++;
        } else {
            if (!g_procs[i].path_unknown_boot) changed = true;
        }
    }
    g_proc_count = w;

    for (int i = 0; i < n; i++) {
        if (cur[i].path_unknown) continue;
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

    /* Step 2: Outside lock, enforce flavor allowlist & Config.wtf portal gate for resolved boot placeholders
     * and newly launched PIDs. Fail-closed: only Retail/Forever with explicit portal="CN" are attached. */
    typedef struct {
        bool supported;
        cnwow_region_t region;
        char portal[64];
        bool spawn_failed;
    } wtf_gate_t;
    wtf_gate_t rboot_gates[MAX_PROCS];
    for (int k = 0; k < nresolve_boot; k++) {
        int i = resolve_boot_idx[k];
        memset(&rboot_gates[k], 0, sizeof(rboot_gates[k]));
        rboot_gates[k].supported = is_supported_flavor(cur[i].flavor);
        if (rboot_gates[k].supported) {
            rboot_gates[k].region = ops->classify_region_fn(cur[i].path, rboot_gates[k].portal, sizeof(rboot_gates[k].portal));
        }
    }
    wtf_gate_t gates[MAX_PROCS];
    for (int k = 0; k < nnew; k++) {
        int i = new_idx[k];
        memset(&gates[k], 0, sizeof(gates[k]));
        gates[k].supported = is_supported_flavor(cur[i].flavor);
        if (gates[k].supported) {
            gates[k].region = ops->classify_region_fn(cur[i].path, gates[k].portal, sizeof(gates[k].portal));
        }
    }

    /* Step 3: Under lock, finalize resolved boot placeholders (0 dispatches) and register/dispatch new processes */
    uint64_t now_ms = helper_monotonic_ms();
    uint64_t now_us = wall_now_us();
    int resolved_boot_need_restart_cnt = 0;
    pthread_mutex_lock(&g_lock);
    for (int k = 0; k < nresolve_boot; k++) {
        int i = resolve_boot_idx[k];
        for (int m = 0; m < g_proc_count; m++) {
            if (g_procs[m].pid == cur[i].pid &&
                g_procs[m].start_time_us == cur[i].start_time_us &&
                g_procs[m].path_unknown_boot) {
                init_boot_tracked_proc(&g_procs[m], &cur[i], rboot_gates[k].supported, rboot_gates[k].region,
                                       now_ms, now_us, &resolved_boot_need_restart_cnt);
                changed = true;
                break;
            }
        }
    }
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
        tp->region_perm_denied = (gates[k].region == REGION_PERM_DENIED);
        tp->region_unknown = (gates[k].region == REGION_UNKNOWN);
        tp->launch_ms = now_ms;
        tp->last_retail_scan_ms = 0;
        changed = true;

        if (gates[k].region != REGION_CN) {
            /* Non-CN or region-unknown: fail-closed, never attach or patch */
        } else if (!g_uncensor_enabled) {
            tp->paused_launch = true;
        } else {
            tp->pin_started = true;
            if (!ops->spawn_worker(cur[i].pid, cur[i].start_time_us, cur[i].flavor, cur[i].path)) {
                tp->bin_id_state = BIN_ID_REJECTED;
                tp->pin_done = true;
                tp->pin_ok = false;
                gates[k].spawn_failed = true;
            }
        }
    }
    bool is_fast = g_fast_gear;
    if (out_seq_before_sleep) *out_seq_before_sleep = g_watch_wake_seq;
    pthread_mutex_unlock(&g_lock);

    for (int k = 0; k < nresolve_boot; k++) {
        int i = resolve_boot_idx[k];
        if (!rboot_gates[k].supported) {
            emit_log("PID %d [%s]: 未适配客户端版本（仅支持正式服与无限服），已安全跳过",
                     cur[i].pid, cnwow_flavor_name(cur[i].flavor));
        } else if (rboot_gates[k].region == REGION_PERM_DENIED) {
            emit_perm_denied_log(cur[i].pid, cur[i].flavor);
        }
    }
    if (resolved_boot_need_restart_cnt > 0) {
        emit_log("检测到已有 %d 个运行中的国服游戏进程（反和谐需在游戏启动前开启本工具，请重启游戏）",
                 resolved_boot_need_restart_cnt);
    }
    for (int k = 0; k < nnew; k++) {
        int i = new_idx[k];
        if (!gates[k].supported) {
            emit_log("PID %d [%s]: 未适配客户端版本（仅支持正式服与无限服），已安全跳过",
                     cur[i].pid, cnwow_flavor_name(cur[i].flavor));
        } else if (gates[k].region == REGION_NON_CN) {
            emit_log("PID %d [%s]: 区域为 %s（非国服），已全部跳过",
                     cur[i].pid, cnwow_flavor_name(cur[i].flavor), gates[k].portal);
        } else if (gates[k].region == REGION_PERM_DENIED) {
            emit_perm_denied_log(cur[i].pid, cur[i].flavor);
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
        wctx->ms_since_heartbeat = 0;
    } else {
        wctx->ms_since_heartbeat += sleep_ms;
        if (wctx->ms_since_heartbeat >= 1000ULL) {
            broadcast_state();
            wctx->ms_since_heartbeat = 0;
        }
    }
    if (out_sleep_ms) *out_sleep_ms = sleep_ms;
}

static void *watch_thread(void *arg) {
    (void)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);

    watch_ctx_t wctx;
    memset(&wctx, 0, sizeof(wctx));
    while (helper_is_running()) {
        uint32_t sleep_ms = 100u;
        uint64_t seq_before_sleep = 0;
        watch_step(&wctx, &k_real_watch_ops, &sleep_ms, &seq_before_sleep);

        struct timespec rel;
        rel.tv_sec  = (time_t)(sleep_ms / 1000u);
        rel.tv_nsec = (long)(sleep_ms % 1000u) * 1000000L;
        pthread_mutex_lock(&g_lock);
        if (helper_is_running() && (!wctx.baseline_established || g_watch_wake_seq == seq_before_sleep)) {
            pthread_cond_timedwait_relative_np(&g_watch_cond, &g_lock, &rel);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

/* ---- Retail (_retail_) Loading Screen Patcher State Machine & Thread ---- */
typedef enum {
    RETAIL_PLAN_WAIT = 0,         /* Not due yet */
    RETAIL_PLAN_SCAN_INITIAL = 1, /* Full-heap scan for parsed runtime copies (0 or < expected) */
    RETAIL_PLAN_SCAN_CONFIRM = 2, /* >= expected parsed copies seen; running post-delay stability check */
    RETAIL_PLAN_GIVE_UP = 3,      /* 2-min window expired without seeing any parsed copy */
    RETAIL_PLAN_DONE_SINGLE = 4,  /* >= 1 parsed copy patched; post-first-parsed cap reached cleanly */
    RETAIL_PLAN_SCAN_NEAR_T2 = 5, /* High-frequency +/-16MB focused scan around matched t2 raw copies */
} retail_plan_t;

typedef enum {
    RETAIL_EVT_NONE = 0,
    RETAIL_EVT_RAW_ONLY,
    RETAIL_EVT_FIRST_PARSED,
    RETAIL_EVT_EXTRA_PARSED,
    RETAIL_EVT_CONFIRM_REARMED,
    RETAIL_EVT_CONFIRM_DONE,
    RETAIL_EVT_CONFIRM_UNVERIFIED,
    RETAIL_EVT_WRITE_FAILED,
} retail_evt_t;

static bool retail_in_t2_burst(const tracked_proc_t *p, uint64_t now_ms) {
    return (p && !p->retail_patched && !p->retail_done && !p->retail_gave_up &&
            p->retail_t2_count > 0 && p->retail_t2_first_ms > 0 &&
            now_ms >= p->retail_t2_first_ms &&
            (now_ms - p->retail_t2_first_ms) < RETAIL_NEAR_T2_WINDOW_MS);
}

static void merge_retail_t2_addrs(tracked_proc_t *p, const cnwow_retail_scan_t *stats, uint64_t done_ms) {
    if (!p || !stats || stats->raw_addr_count <= 0) return;
    int limit = stats->raw_addr_count;
    if (limit > CNWOW_RETAIL_MAX_RAW_ADDRS) limit = CNWOW_RETAIL_MAX_RAW_ADDRS;
    for (int i = 0; i < limit; i++) {
        uint64_t addr = stats->raw_addrs[i];
        if (addr == 0) continue;
        bool dup = false;
        for (int j = 0; j < p->retail_t2_count; j++) {
            if (p->retail_t2_addrs[j] == addr) {
                dup = true;
                break;
            }
        }
        if (!dup && p->retail_t2_count < CNWOW_RETAIL_MAX_RAW_ADDRS) {
            p->retail_t2_addrs[p->retail_t2_count++] = addr;
            if (p->retail_t2_first_ms == 0) {
                p->retail_t2_first_ms = done_ms;
            }
        }
    }
}

static retail_plan_t retail_plan_next(
    const tracked_proc_t *p,
    uint64_t now_ms,
    bool *out_urgent,
    bool *out_near_t2
) {
    if (!p || p->retail_done || p->retail_gave_up) return RETAIL_PLAN_WAIT;

    uint64_t age_ms = (now_ms >= p->launch_ms) ? (now_ms - p->launch_ms) : 0;

    if (!p->retail_patched) {
        if (age_ms >= (uint64_t)RETAIL_ACTIVE_S * 1000ULL) {
            return RETAIL_PLAN_GIVE_UP;
        }
        if (retail_in_t2_burst(p, now_ms)) {
            /* t2 raw copy appeared: scan +/-16MB every 15ms to catch short-lived t3 runtime tables,
             * with an interleaved 150ms full-heap fallback in case t3 lands in another heap zone. */
            if (out_urgent) *out_urgent = true;
            if (out_near_t2) *out_near_t2 = true;
            if (p->last_retail_full_scan_ms == 0 ||
                (now_ms >= p->last_retail_full_scan_ms &&
                 (now_ms - p->last_retail_full_scan_ms) >= RETAIL_FULL_FALLBACK_MS)) {
                return RETAIL_PLAN_SCAN_INITIAL;
            }
            if (p->last_retail_near_scan_end_ms == 0 ||
                (now_ms >= p->last_retail_near_scan_end_ms &&
                 (now_ms - p->last_retail_near_scan_end_ms) >= RETAIL_NEAR_T2_INTERVAL_MS)) {
                return RETAIL_PLAN_SCAN_NEAR_T2;
            }
            return RETAIL_PLAN_WAIT;
        }
        if (age_ms < RETAIL_FAST_WINDOW_MS) {
            /* Critical login-screen window (<10s): fast 150ms NEON scans to beat warm-start login art */
            if (out_urgent) *out_urgent = true;
            if (p->last_retail_scan_ms == 0 ||
                (now_ms >= p->last_retail_scan_ms && (now_ms - p->last_retail_scan_ms) >= 150ULL)) {
                return RETAIL_PLAN_SCAN_INITIAL;
            }
            return RETAIL_PLAN_WAIT;
        }
        /* Slow cold-boot fallback (10s..120s): low-power 3s interval */
        if (p->last_retail_scan_ms == 0 ||
            (now_ms >= p->last_retail_scan_ms && (now_ms - p->last_retail_scan_ms) >= 3000ULL)) {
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

static int retail_stats_parsed_patched(const cnwow_retail_scan_t *stats) {
    if (!stats) return 0;
    if (stats->parsed_patched > 0 || stats->raw_patched > 0) {
        return stats->parsed_patched;
    }
    /* Legacy caller compatibility when only aggregate stats->patched was populated */
    if (stats->patched > 0 && stats->parsed_matched > 0) {
        return stats->patched;
    }
    return 0;
}

static int retail_stats_raw_patched(const cnwow_retail_scan_t *stats) {
    if (!stats) return 0;
    if (stats->parsed_patched > 0 || stats->raw_patched > 0) {
        return stats->raw_patched;
    }
    if (stats->patched > 0 && stats->raw_matched > 0 && stats->parsed_matched == 0) {
        return stats->patched;
    }
    return 0;
}

static bool retail_finish_single_copy(tracked_proc_t *p, bool *out_broadcast) {
    if (out_broadcast) *out_broadcast = false;
    if (!p) return false;
    p->retail_done = true;
    if (p->retail_write_failed) {
        p->retail_confirmed = false;
        return false;
    }
    if (p->retail_patched && p->retail_single_verified) {
        p->retail_confirmed = true;
        p->retail_unverified = false;
    } else {
        p->retail_confirmed = false;
        p->retail_unverified = true;
    }
    if (out_broadcast) *out_broadcast = true;
    return p->retail_confirmed;
}

static retail_evt_t retail_apply_scan_result(
    tracked_proc_t *p,
    retail_plan_t plan,
    const cnwow_retail_scan_t *stats,
    uint64_t done_ms,
    bool *out_broadcast
) {
    if (out_broadcast) *out_broadcast = false;
    if (!p || !stats) return RETAIL_EVT_NONE;

    p->last_retail_scan_end_ms = done_ms;
    if (plan == RETAIL_PLAN_SCAN_NEAR_T2) {
        p->last_retail_near_scan_end_ms = done_ms;
    } else if (plan == RETAIL_PLAN_SCAN_INITIAL) {
        p->last_retail_full_scan_ms = done_ms;
    }
    bool was_raw_seen = p->retail_raw_seen;
    if (stats->raw_matched > 0) {
        p->retail_raw_seen = true;
    }
    merge_retail_t2_addrs(p, stats, done_ms);

    int parsed_writes = retail_stats_parsed_patched(stats);
    int raw_writes = retail_stats_raw_patched(stats);

    uint64_t since_first = (p->retail_first_parsed_ms > 0 && done_ms >= p->retail_first_parsed_ms)
                               ? (done_ms - p->retail_first_parsed_ms)
                               : 0;

    if (stats->parsed_write_failed > 0) {
        bool was_wf = p->retail_write_failed;
        p->retail_write_failed = true;
        p->retail_confirmed = false;
        p->retail_single_verified = false;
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
        if (stats->parsed_matched > p->retail_parsed_peak) {
            p->retail_parsed_peak = stats->parsed_matched;
        }
        bool missing_copies = (stats->parsed_matched == 0 || stats->parsed_matched < p->retail_parsed_peak);
        bool still_writing = (parsed_writes > 0);
        if (missing_copies || still_writing) {
            p->retail_confirmed = false;
            if (since_first < RETAIL_COMPLETION_LIMIT_MS) {
                if (p->retail_write_failed && !missing_copies) {
                    p->retail_write_failed = false;
                    if (out_broadcast) *out_broadcast = true;
                }
                p->parsed_confirm_at_ms = done_ms + RETAIL_CONFIRM_DELAY_MS;
                return still_writing ? RETAIL_EVT_CONFIRM_REARMED : RETAIL_EVT_NONE;
            }
            p->retail_unverified = true;
            p->retail_done = true;
            if (out_broadcast) *out_broadcast = true;
            return RETAIL_EVT_CONFIRM_UNVERIFIED;
        }

        /* All previously observed parsed tables (>= retail_parsed_peak) are present and clean (parsed_writes == 0). */
        p->retail_write_failed = false;
        p->retail_unverified = false;
        p->retail_confirmed = true;
        p->retail_done = true;
        if (out_broadcast) *out_broadcast = true;
        return RETAIL_EVT_CONFIRM_DONE;
    }

    if (stats->parsed_matched > 0) {
        bool was_patched = p->retail_patched;
        bool was_wf = p->retail_write_failed;
        p->retail_patched = true;
        p->retail_write_failed = false;
        p->retail_confirmed = false;
        if (p->retail_first_parsed_ms == 0) p->retail_first_parsed_ms = done_ms;
        if (stats->parsed_matched > p->retail_parsed_peak) {
            p->retail_parsed_peak = stats->parsed_matched;
        }
        if (parsed_writes > 0) {
            p->retail_last_write_ms = done_ms;
            p->retail_single_verified = false;
        } else if (was_patched && stats->parsed_matched >= p->retail_parsed_peak) {
            uint64_t stable_since = p->retail_last_write_ms ? p->retail_last_write_ms : p->retail_first_parsed_ms;
            if (stable_since > 0 && done_ms >= stable_since &&
                (done_ms - stable_since) >= RETAIL_CONFIRM_DELAY_MS) {
                p->retail_single_verified = true;
            }
        } else {
            p->retail_single_verified = false;
        }
        if (p->retail_parsed_peak >= RETAIL_EXPECTED_PARSED) {
            p->parsed_confirm_at_ms = done_ms + RETAIL_CONFIRM_DELAY_MS;
        }
        if (!was_patched) {
            if (out_broadcast) *out_broadcast = true;
            return RETAIL_EVT_FIRST_PARSED;
        }
        if (was_wf && out_broadcast) *out_broadcast = true;
        return (parsed_writes > 0) ? RETAIL_EVT_EXTRA_PARSED : RETAIL_EVT_NONE;
    }

    /* Do not clear an already-verified 1-copy proof if the login table is later unloaded on entering world;
     * any actual overwrite (parsed_writes > 0) or write failure resets retail_single_verified above. */
    if (!p->retail_patched && stats->raw_matched > 0 && (!was_raw_seen || raw_writes > 0)) {
        return RETAIL_EVT_RAW_ONLY;
    }
    return RETAIL_EVT_NONE;
}

static bool retail_proc_eligible_locked(const tracked_proc_t *p) {
    return (p &&
            p->flavor == CNWOW_FLAVOR_RETAIL &&
            p->bin_id_state == BIN_ID_VERIFIED &&
            !p->paused_launch &&
            !p->need_restart &&
            !p->calibrating &&
            !p->non_cn_skipped &&
            !p->region_perm_denied &&
            !p->region_unknown &&
            !p->retail_done &&
            !p->retail_gave_up);
}

typedef struct {
    bool (*verify_instance)(pid_t pid, uint64_t expected_start_us);
    bool (*verify_bin_id)(pid_t pid, uint64_t expected_start_us);
    int (*patch_full)(pid_t pid, uint64_t expected_start_us, int target_expansion, cnwow_retail_scan_t *out_stats);
    int (*patch_near)(pid_t pid, uint64_t expected_start_us, int target_expansion,
                      const uint64_t *centers, int center_count, uint64_t radius,
                      cnwow_retail_scan_t *out_stats);
} retail_patch_ops_t;

static const retail_patch_ops_t k_real_retail_ops = {
    .verify_instance = cnwow_verify_proc_start_us,
    .verify_bin_id   = is_tracked_bin_id_verified,
    .patch_full      = cnwow_patch_retail_locale_ex,
    .patch_near      = cnwow_patch_retail_locale_near_ex,
};

/*
 * Confirm live (pid, expected_start_us) AND shared binary-identity state (BIN_ID_VERIFIED) BEFORE
 * performing any Retail memory scan/patch. Returns false with zero patch callbacks if the process
 * exited, PID was reused, or binary identity is still pending / was rejected.
 */
static bool retail_execute_todo_item(
    pid_t pid,
    uint64_t expected_start_us,
    retail_plan_t plan,
    const uint64_t *t2_addrs,
    int t2_count,
    const retail_patch_ops_t *ops,
    cnwow_retail_scan_t *out_stats
) {
    if (out_stats) memset(out_stats, 0, sizeof(*out_stats));
    if (!ops || !ops->verify_instance || !ops->verify_bin_id || expected_start_us == 0) return false;
    if (!ops->verify_instance(pid, expected_start_us)) return false;
    if (!ops->verify_bin_id(pid, expected_start_us)) return false;

    if (plan == RETAIL_PLAN_SCAN_NEAR_T2) {
        if (!ops->patch_near) return false;
        ops->patch_near(pid, expected_start_us, RETAIL_TARGET_EXP,
                        t2_addrs, t2_count, CNWOW_RETAIL_NEAR_RADIUS, out_stats);
    } else {
        if (!ops->patch_full) return false;
        ops->patch_full(pid, expected_start_us, RETAIL_TARGET_EXP, out_stats);
    }
    return true;
}

static void retail_format_give_up_log(
    pid_t pid,
    bool raw_seen,
    bool parsed_write_failed,
    char *buf,
    size_t cap
) {
    if (!buf || cap == 0) return;
    if (parsed_write_failed && raw_seen) {
        snprintf(buf, cap,
                 "正式服载入界面 (PID %d): 2分钟内未完成运行时解析表写入（曾检测到原始信标且运行时表写入失败），已停止扫描",
                 pid);
    } else if (parsed_write_failed) {
        snprintf(buf, cap,
                 "正式服载入界面 (PID %d): 2分钟内运行时解析表写入失败且未能恢复，已停止扫描",
                 pid);
    } else if (raw_seen) {
        snprintf(buf, cap,
                 "正式服载入界面 (PID %d): 2分钟内未检测到运行时解析表（曾检测到原始信标），已停止扫描",
                 pid);
    } else {
        snprintf(buf, cap,
                 "正式服载入界面 (PID %d): 2分钟内未匹配到 DB2 特征（反和谐不受影响），已停止扫描",
                 pid);
    }
}

static void *retail_thread(void *arg) {
    (void)arg;
    bool cur_urgent_qos = false;
    while (helper_is_running()) {
        pid_t todo_pid[MAX_PROCS];
        uint64_t todo_start[MAX_PROCS];
        retail_plan_t todo_plan[MAX_PROCS];
        uint64_t todo_t2_addrs[MAX_PROCS][CNWOW_RETAIL_MAX_RAW_ADDRS];
        int todo_t2_count[MAX_PROCS];
        int ntodo = 0;

        pid_t gave_up_pids[MAX_PROCS];
        bool gave_up_raw_seen[MAX_PROCS];
        bool gave_up_write_failed[MAX_PROCS];
        int ngave = 0;

        pid_t single_done_pids[MAX_PROCS];
        int single_done_peak[MAX_PROCS];
        bool single_done_wf[MAX_PROCS];
        bool single_done_confirmed[MAX_PROCS];
        bool single_need_broadcast = false;
        int nsingle = 0;

        bool any_urgent = false;
        bool any_near_t2 = false;
        bool immediate_rescan = false;
        uint64_t now_ms = helper_monotonic_ms();
        uint64_t rseq = 0;

        pthread_mutex_lock(&g_lock);
        rseq = g_retail_wake_seq;
        if (g_uncensor_enabled) {
            for (int i = 0; i < g_proc_count; i++) {
                if (!retail_proc_eligible_locked(&g_procs[i])) {
                    continue;
                }
                retail_plan_t plan = retail_plan_next(&g_procs[i], now_ms, &any_urgent, &any_near_t2);
                if (plan == RETAIL_PLAN_GIVE_UP) {
                    g_procs[i].retail_gave_up = true;
                    g_procs[i].retail_done = true;
                    gave_up_pids[ngave] = g_procs[i].pid;
                    gave_up_raw_seen[ngave] = g_procs[i].retail_raw_seen;
                    gave_up_write_failed[ngave] = g_procs[i].retail_write_failed;
                    ngave++;
                } else if (plan == RETAIL_PLAN_DONE_SINGLE) {
                    bool bcast_one = false;
                    bool confirmed = retail_finish_single_copy(&g_procs[i], &bcast_one);
                    if (bcast_one) single_need_broadcast = true;
                    single_done_pids[nsingle] = g_procs[i].pid;
                    single_done_peak[nsingle] = g_procs[i].retail_parsed_peak;
                    single_done_wf[nsingle] = g_procs[i].retail_write_failed;
                    single_done_confirmed[nsingle] = confirmed;
                    nsingle++;
                } else if (plan == RETAIL_PLAN_SCAN_INITIAL ||
                           plan == RETAIL_PLAN_SCAN_CONFIRM ||
                           plan == RETAIL_PLAN_SCAN_NEAR_T2) {
                    if (plan != RETAIL_PLAN_SCAN_NEAR_T2) {
                        g_procs[i].last_retail_scan_ms = now_ms;
                    }
                    todo_pid[ntodo] = g_procs[i].pid;
                    todo_start[ntodo] = g_procs[i].start_time_us;
                    todo_plan[ntodo] = plan;
                    todo_t2_count[ntodo] = 0;
                    if (plan == RETAIL_PLAN_SCAN_NEAR_T2) {
                        int n = g_procs[i].retail_t2_count;
                        if (n > CNWOW_RETAIL_MAX_RAW_ADDRS) n = CNWOW_RETAIL_MAX_RAW_ADDRS;
                        for (int k = 0; k < n; k++) todo_t2_addrs[ntodo][k] = g_procs[i].retail_t2_addrs[k];
                        todo_t2_count[ntodo] = n;
                    }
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
                char msg[256];
                retail_format_give_up_log(gave_up_pids[i], gave_up_raw_seen[i],
                                          gave_up_write_failed[i], msg, sizeof(msg));
                emit_log("%s", msg);
            }
            broadcast_state();
        }
        for (int i = 0; i < nsingle; i++) {
            if (single_done_wf[i]) {
                emit_log("正式服载入界面 (PID %d): 已监听 25 秒，仍存在写入失败（运行时=%d 处），已停止扫描",
                         single_done_pids[i], single_done_peak[i]);
            } else if (single_done_confirmed[i]) {
                emit_log("正式服载入界面 (PID %d): 已持续监听 25 秒（运行时=%d 处，无新增副本且复核稳定），扫描完成",
                         single_done_pids[i], single_done_peak[i]);
            } else {
                emit_log("正式服载入界面 (PID %d): 已监听 25 秒，但未能确认单副本稳定（运行时峰值=%d 处），已停止扫描",
                         single_done_pids[i], single_done_peak[i]);
            }
        }
        if (single_need_broadcast) {
            broadcast_state();
        }

        const int disp_ver = RETAIL_TARGET_EXP + 1;
        for (int i = 0; i < ntodo && helper_is_running(); i++) {
            uint64_t scan_t0 = helper_monotonic_ms();
            cnwow_retail_scan_t stats;
            if (!retail_execute_todo_item(todo_pid[i], todo_start[i], todo_plan[i],
                                          todo_t2_addrs[i], todo_t2_count[i],
                                          &k_real_retail_ops, &stats)) {
                continue;
            }
            uint64_t done_ms = helper_monotonic_ms();
            uint64_t scan_ms = (done_ms >= scan_t0) ? (done_ms - scan_t0) : 0;

            bool found = false;
            bool need_broadcast = false;
            bool is_done_now = false;
            int peak_now = 0;
            int t2_count_now = 0;
            retail_evt_t evt = RETAIL_EVT_NONE;

            pthread_mutex_lock(&g_lock);
            for (int j = 0; j < g_proc_count; j++) {
                if (g_procs[j].pid == todo_pid[i] && g_procs[j].start_time_us == todo_start[i]) {
                    found = true;
                    evt = retail_apply_scan_result(&g_procs[j], todo_plan[i], &stats, done_ms,
                                                   &need_broadcast);
                    is_done_now = g_procs[j].retail_done;
                    peak_now = g_procs[j].retail_parsed_peak;
                    t2_count_now = g_procs[j].retail_t2_count;
                    if (retail_in_t2_burst(&g_procs[j], done_ms)) {
                        any_urgent = true;
                        any_near_t2 = true;
                        if (todo_plan[i] == RETAIL_PLAN_SCAN_INITIAL &&
                            (g_procs[j].last_retail_near_scan_end_ms == 0 ||
                             (done_ms >= g_procs[j].last_retail_near_scan_end_ms &&
                              (done_ms - g_procs[j].last_retail_near_scan_end_ms) >= RETAIL_NEAR_T2_INTERVAL_MS))) {
                            immediate_rescan = true;
                        }
                    }
                    break;
                }
            }
            pthread_mutex_unlock(&g_lock);

            if (!found) continue;

            const char *scan_label = (todo_plan[i] == RETAIL_PLAN_SCAN_NEAR_T2) ? "邻近快扫" : "单次扫描";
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
                        emit_log("正式服载入界面 (PID %d): 已修改 %d 处 → %d.0 (原始=%d, 运行时=%d, %s %llums，%s)",
                                 todo_pid[i], stats.patched, disp_ver,
                                 stats.raw_matched, stats.parsed_matched, scan_label,
                                 (unsigned long long)scan_ms, tail);
                    } else {
                        emit_log("正式服载入界面 (PID %d): 已确认运行时表即为 %d.0 (原始=%d, 运行时=%d, 无需修改，%s %llums，%s)",
                                 todo_pid[i], disp_ver,
                                 stats.raw_matched, stats.parsed_matched, scan_label,
                                 (unsigned long long)scan_ms, tail);
                    }
                    break;
                }

                case RETAIL_EVT_EXTRA_PARSED: {
                    const char *tail = (peak_now >= RETAIL_EXPECTED_PARSED) ? "即将复核…" : "继续监听补充副本…";
                    emit_log("正式服载入界面 (PID %d): 补充修改 %d 处 → %d.0 (原始=%d, 运行时=%d, 耗时 %llums，%s)",
                             todo_pid[i], stats.patched, disp_ver,
                             stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms, tail);
                    break;
                }

                case RETAIL_EVT_CONFIRM_REARMED:
                    emit_log("正式服载入界面 (PID %d): 复核补修 %d 处 → %d.0 (原始=%d, 运行时=%d, 耗时 %llums，继续复核…)",
                             todo_pid[i], retail_stats_parsed_patched(&stats), disp_ver,
                             stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms);
                    break;

                case RETAIL_EVT_CONFIRM_DONE:
                    emit_log("正式服载入界面 (PID %d): 复核稳定 (原始=%d, 运行时=%d, 耗时 %llums，扫描完成)",
                             todo_pid[i], stats.raw_matched, stats.parsed_matched, (unsigned long long)scan_ms);
                    break;

                case RETAIL_EVT_CONFIRM_UNVERIFIED:
                    emit_log("正式服载入界面 (PID %d): 末轮复核未能确认全部稳定 (运行时=%d/峰值=%d, 补写=%d, 耗时 %llums)，已停止扫描",
                             todo_pid[i], stats.parsed_matched, peak_now,
                             retail_stats_parsed_patched(&stats), (unsigned long long)scan_ms);
                    break;

                case RETAIL_EVT_RAW_ONLY:
                    emit_log("正式服载入界面 (PID %d): 检测到原始副本 %d 处 (耗时 %llums，%s)",
                             todo_pid[i], stats.raw_matched, (unsigned long long)scan_ms,
                             t2_count_now > 0 ? "已启动邻近高频扫描等待运行时表…" : "等待运行时表…");
                    break;

                case RETAIL_EVT_NONE:
                default:
                    break;
            }

            if (need_broadcast) broadcast_state();
        }

        if (immediate_rescan) continue;

        long sleep_ns = any_near_t2 ? 15000000L : (any_urgent ? 40000000L : 500000000L);
        struct timespec rel = { 0, sleep_ns };
        pthread_mutex_lock(&g_lock);
        if (helper_is_running() && g_retail_wake_seq == rseq) {
            pthread_cond_timedwait_relative_np(&g_watch_cond, &g_lock, &rel);
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void handle_client_cmd(int fd, const char *line) {
    if (strcmp(line, "ENABLED\t0") == 0 || strcmp(line, "ENABLED\t1") == 0) {
        bool next = (line[8] == '1');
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
    } else if (strcmp(line, "WAKE") == 0) {
        pthread_mutex_lock(&g_lock);
        g_wake_until = time(NULL) + 15;
        g_fast_gear = g_uncensor_enabled;
        g_watch_wake_seq++;
        pthread_cond_broadcast(&g_watch_cond);
        pthread_mutex_unlock(&g_lock);
        broadcast_state();
    } else if (strcmp(line, "PING") == 0 || strcmp(line, "STATUS") == 0) {
        char st[512];
        pthread_mutex_lock(&g_lock);
        build_state_line_locked(st, sizeof(st));
        send_line_to_fd_locked(fd, st);
        pthread_mutex_unlock(&g_lock);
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

/* Allow root (0) and interactive macOS user accounts (UID >= 500, including enterprise AD/LDAP high UIDs),
 * while explicitly rejecting reserved unprivileged/invalid sentinel UIDs (nobody = 65534 / -2, invalid = -1). */
static bool is_permitted_client_uid(uid_t euid) {
    if (euid == 0) return true;
    if (euid < 500) return false;
    if (euid == (uid_t)65534 || euid == (uid_t)-2 || euid == (uid_t)-1) return false;
    return true;
}

#ifndef CNWOW_HELPER_TEST
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;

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
        pthread_mutex_unlock(&g_lock);
        emit_log("后台服务 v%s 已启动 (常驻服务，已加载 %d 条版本偏移)",
                 HELPER_VER, noff);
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
    chmod(SOCK_PATH, 0666);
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
        helper_request_stop();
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

    while (helper_is_running()) {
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
                    permit = is_permitted_client_uid(euid);
                }
                if (!permit) {
                    close(cfd);
                } else {
                    fcntl(cfd, F_SETFL, O_NONBLOCK);
                    char ready[256], st[512];
                    int sip_ipc = encode_sip_ipc_status(cnwow_check_sip_debug_allowed());
                    bool accepted = false;
                    pthread_mutex_lock(&g_lock);
                    snprintf(ready, sizeof(ready),
                             "READY\tpid=%d\tsip=%d\tdaemon=1\tver=%s\tenabled=%d\n",
                             (int)getpid(), sip_ipc, HELPER_VER,
                             g_uncensor_enabled ? 1 : 0);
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
