#include "mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdatomic.h>
#include <sys/sysctl.h>
#include <sys/mman.h>
#include <libproc.h>
#include <libkern/OSByteOrder.h>
#include <mach/mach_vm.h>
#include <mach/mach_error.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach-o/dyld_images.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* Private libSystem symbol for checking SIP CSR flags (read-only query) */
extern int csr_check(uint32_t mask);
#define CNWOW_CSR_ALLOW_TASK_FOR_PID (1u << 2)

static uint64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

int cnwow_check_sip_debug_allowed(void) {
    errno = 0;
    int r = csr_check(CNWOW_CSR_ALLOW_TASK_FOR_PID);
    if (r == 0) return 0; /* allowed (debugging restrictions disabled) */
    if (errno == EPERM) return 1; /* restricted (SIP debug enabled) */
    return -1;
}

static bool ends_with(const char *str, const char *suffix) {
    size_t slen = strlen(str);
    size_t suflen = strlen(suffix);
    if (slen < suflen) return false;
    return strcmp(str + slen - suflen, suffix) == 0;
}

static const char *find_last_wow_app_marker(const char *path, bool require_trailing_slash) {
    if (!path) return NULL;
    const char *needle = "/World of Warcraft.app";
    size_t nlen = strlen(needle);
    const char *app_marker = NULL;
    for (const char *p = path; (p = strstr(p, needle)) != NULL; p++) {
        char after = p[nlen];
        if (after == '/' || (!require_trailing_slash && after == '\0')) {
            app_marker = p;
        }
    }
    return app_marker;
}

cnwow_flavor_t cnwow_flavor_from_path(const char *path) {
    if (!path) return CNWOW_FLAVOR_UNKNOWN;
    /* Inspect ONLY the direct parent directory of the last World of Warcraft.app so ancestor names
     * like /Volumes/_retail_/WoW/_classic_/World of Warcraft.app cannot spoof flavor. */
    const char *app_marker = find_last_wow_app_marker(path, false);
    if (!app_marker || app_marker == path) return CNWOW_FLAVOR_OTHER;

    const char *dir_end = app_marker;
    const char *dir_start = dir_end;
    while (dir_start > path && dir_start[-1] != '/') {
        dir_start--;
    }
    size_t dlen = (size_t)(dir_end - dir_start);
    if (dlen == 9  && strncasecmp(dir_start, "_forever_", 9) == 0)        return CNWOW_FLAVOR_FOREVER;
    if (dlen == 8  && strncasecmp(dir_start, "_retail_", 8) == 0)         return CNWOW_FLAVOR_RETAIL;
    if (dlen == 13 && strncasecmp(dir_start, "_classic_era_", 13) == 0)   return CNWOW_FLAVOR_CLASSIC_ERA;
    if (dlen == 15 && strncasecmp(dir_start, "_classic_titan_", 15) == 0) return CNWOW_FLAVOR_CLASSIC_TITAN;
    if (dlen == 13 && strncasecmp(dir_start, "_anniversary_", 13) == 0)   return CNWOW_FLAVOR_ANNIVERSARY;
    if (dlen == 9  && strncasecmp(dir_start, "_classic_", 9) == 0)        return CNWOW_FLAVOR_CLASSIC;
    return CNWOW_FLAVOR_OTHER;
}

const char *cnwow_flavor_name(cnwow_flavor_t flavor) {
    switch (flavor) {
        case CNWOW_FLAVOR_RETAIL:        return "正式服 (_retail_)";
        case CNWOW_FLAVOR_FOREVER:       return "魔兽 Forever (_forever_)";
        case CNWOW_FLAVOR_CLASSIC:       return "怀旧服 (_classic_)";
        case CNWOW_FLAVOR_CLASSIC_ERA:   return "经典旧世 (_classic_era_)";
        case CNWOW_FLAVOR_CLASSIC_TITAN: return "泰坦重铸 (_classic_titan_)";
        case CNWOW_FLAVOR_ANNIVERSARY:   return "周年服 (_anniversary_)";
        case CNWOW_FLAVOR_OTHER:         return "其他版本";
        default:                         return "未知";
    }
}

typedef struct {
    FILE *fp;
    int buf[3];
    int len;
    int pos;
    bool eof;
    bool io_err;
    int io_errno;
} wtf_stream_t;

static int wtf_getc(wtf_stream_t *s) {
    if (s->pos < s->len) return s->buf[s->pos++];
    if (s->eof) return EOF;
    errno = 0;
    int ch = fgetc(s->fp);
    if (ch == EOF) {
        s->eof = true;
        if (ferror(s->fp)) {
            s->io_err = true;
            s->io_errno = errno;
        }
    }
    return ch;
}

static void wtf_skip_bom(wtf_stream_t *s) {
    int b0 = wtf_getc(s);
    if (b0 == EOF) return;
    if (b0 != 0xEF) {
        s->buf[0] = b0;
        s->len = 1;
        s->pos = 0;
        return;
    }
    int b1 = wtf_getc(s);
    if (b1 != 0xBB) {
        s->buf[0] = b0;
        s->len = 1;
        if (b1 != EOF) s->buf[s->len++] = b1;
        s->pos = 0;
        return;
    }
    int b2 = wtf_getc(s);
    if (b2 != 0xBF) {
        s->buf[0] = b0;
        s->buf[1] = b1;
        s->len = 2;
        if (b2 != EOF) s->buf[s->len++] = b2;
        s->pos = 0;
        return;
    }
}

static void wtf_drain_line(wtf_stream_t *s, int ch) {
    while (ch != EOF && ch != '\n') {
        ch = wtf_getc(s);
    }
}

cnwow_wtf_status_t cnwow_read_wtf_value_fp(FILE *fp, const char *key, char *out, size_t cap) {
    if (!fp || !key || !key[0] || !out || cap == 0) return CNWOW_WTF_NOT_FOUND;
    out[0] = '\0';

    size_t key_len = strlen(key);
    if (key_len >= 128) return CNWOW_WTF_NOT_FOUND;

    wtf_stream_t st;
    memset(&st, 0, sizeof(st));
    st.fp = fp;
    wtf_skip_bom(&st);

    bool found = false;
    while (!st.eof || st.pos < st.len) {
        /* 1. Skip arbitrary leading horizontal whitespace (' ' / '\t') in O(1) memory */
        int ch = wtf_getc(&st);
        while (ch == ' ' || ch == '\t') ch = wtf_getc(&st);
        if (ch == EOF) break;
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r') wtf_drain_line(&st, ch);
            continue;
        }

        /* 2. Read directive token; non-SET lines (of any length) are drained cleanly */
        char tok1[8];
        size_t t1len = 0;
        bool t1_over = false;
        while (ch != EOF && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            if (ch == '\0' || t1len + 1 >= sizeof(tok1)) t1_over = true;
            else tok1[t1len++] = (char)ch;
            ch = wtf_getc(&st);
        }
        tok1[t1len] = '\0';
        if (t1_over || strcasecmp(tok1, "SET") != 0 || (ch != ' ' && ch != '\t')) {
            wtf_drain_line(&st, ch);
            continue;
        }

        /* 3. Skip arbitrary horizontal whitespace between SET and key */
        while (ch == ' ' || ch == '\t') ch = wtf_getc(&st);
        if (ch == EOF || ch == '\r' || ch == '\n') {
            wtf_drain_line(&st, ch);
            continue;
        }

        /* 4. Read key token; unrelated SET lines (of any length) are drained cleanly */
        char tok2[128];
        size_t t2len = 0;
        bool t2_over = false;
        while (ch != EOF && ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            if (ch == '\0' || t2len + 1 >= sizeof(tok2)) t2_over = true;
            else tok2[t2len++] = (char)ch;
            ch = wtf_getc(&st);
        }
        tok2[t2len] = '\0';
        if (t2_over || strcasecmp(tok2, key) != 0) {
            wtf_drain_line(&st, ch);
            continue;
        }

        /* 5. Target key matched: any missing, empty, unterminated, NUL-bearing, overlong, or trailing-token value fails closed */
        char val[128];
        size_t vlen = 0;
        bool valid_syntax = false;
        if (ch == ' ' || ch == '\t') {
            while (ch == ' ' || ch == '\t') ch = wtf_getc(&st);
            if (ch == '"') {
                ch = wtf_getc(&st);
                bool val_over = false;
                while (ch != EOF && ch != '"' && ch != '\r' && ch != '\n') {
                    if (ch == '\0' || vlen + 1 >= sizeof(val)) val_over = true;
                    else val[vlen++] = (char)ch;
                    ch = wtf_getc(&st);
                }
                if (ch == '"' && !val_over && vlen > 0) {
                    ch = wtf_getc(&st);
                    while (ch == ' ' || ch == '\t') ch = wtf_getc(&st);
                    if (ch == EOF || ch == '\r' || ch == '\n') {
                        valid_syntax = true;
                    }
                }
            } else if (ch != EOF && ch != '\r' && ch != '\n') {
                bool val_over = false;
                while (ch != EOF && !isspace((unsigned char)ch)) {
                    if (ch == '\0' || vlen + 1 >= sizeof(val)) val_over = true;
                    else val[vlen++] = (char)ch;
                    ch = wtf_getc(&st);
                }
                if (!val_over && vlen > 0) {
                    while (ch == ' ' || ch == '\t') ch = wtf_getc(&st);
                    if (ch == EOF || ch == '\r' || ch == '\n') {
                        valid_syntax = true;
                    }
                }
            }
        }
        wtf_drain_line(&st, ch);

        val[vlen] = '\0';
        if (valid_syntax && vlen < cap) {
            memcpy(out, val, vlen + 1);
            found = true;
        } else {
            /* Fail-closed: an empty, malformed, or overlong last occurrence invalidates earlier entries */
            out[0] = '\0';
            found = false;
        }
    }

    if (st.io_err || ferror(fp) != 0) {
        out[0] = '\0';
        if (st.io_errno == EPERM || st.io_errno == EACCES) {
            return CNWOW_WTF_PERM_DENIED;
        }
        return CNWOW_WTF_NOT_FOUND;
    }
    return found ? CNWOW_WTF_OK : CNWOW_WTF_NOT_FOUND;
}

cnwow_wtf_status_t cnwow_read_wtf_value_ex(const char *exec_path, const char *key, char *out, size_t cap) {
    if (!exec_path || !key || !key[0] || !out || cap == 0) return CNWOW_WTF_NOT_FOUND;
    out[0] = '\0';

    const char *app_marker = find_last_wow_app_marker(exec_path, true);
    if (!app_marker || app_marker == exec_path) return CNWOW_WTF_NOT_FOUND;

    size_t dir_len = (size_t)(app_marker - exec_path);
    char wtf_path[4096];
    if (dir_len + 16 >= sizeof(wtf_path)) return CNWOW_WTF_NOT_FOUND;
    memcpy(wtf_path, exec_path, dir_len);
    snprintf(wtf_path + dir_len, sizeof(wtf_path) - dir_len, "/WTF/Config.wtf");

    errno = 0;
    FILE *fp = fopen(wtf_path, "r");
    if (!fp) {
        return (errno == EPERM || errno == EACCES) ? CNWOW_WTF_PERM_DENIED : CNWOW_WTF_NOT_FOUND;
    }

    cnwow_wtf_status_t res = cnwow_read_wtf_value_fp(fp, key, out, cap);
    fclose(fp);
    return res;
}

bool cnwow_read_wtf_value(const char *exec_path, const char *key, char *out, size_t cap) {
    return cnwow_read_wtf_value_ex(exec_path, key, out, cap) == CNWOW_WTF_OK;
}

static pthread_mutex_t g_kproc_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kinfo_proc *g_kproc_buf = NULL;
static size_t g_kproc_cap = 0;

static int real_proc_pidpath(pid_t pid, void *buf, uint32_t bufsize) {
    return proc_pidpath((int)pid, buf, bufsize);
}

static inline void collect_one_proc_candidate(
    pid_t pid,
    uid_t proc_uid,
    uint64_t start_time_us,
    const char *comm,
    cnwow_pidpath_fn_t pidpath_fn,
    cnwow_proc_t *out,
    int max_count,
    int *found_io,
    bool *out_bnet_running,
    bool filter_uid,
    uid_t target_uid,
    bool include_path_unknown
) {
    static const char wow_suffix[]  = "/World of Warcraft.app/Contents/MacOS/World of Warcraft";
    static const char bnet_suffix[] = "/Battle.net.app/Contents/MacOS/Battle.net";

    if (pid <= 0 || !comm) return;
    if (filter_uid && proc_uid != target_uid) return;

    bool maybe_wow  = (strncmp(comm, "World of War", 12) == 0 || strcmp(comm, "Wow") == 0);
    bool maybe_bnet = (out_bnet_running && !(*out_bnet_running) && strcmp(comm, "Battle.net") == 0);
    if (!maybe_wow && !maybe_bnet) return;

    char pathbuf[PROC_PIDPATHINFO_MAXSIZE];
    pathbuf[0] = '\0';
    int plen = pidpath_fn ? pidpath_fn(pid, pathbuf, (uint32_t)sizeof(pathbuf)) : -1;
    if (plen <= 0) {
        if (maybe_wow && include_path_unknown && out && found_io && *found_io < max_count) {
            cnwow_proc_t *dst = &out[(*found_io)++];
            dst->pid = pid;
            dst->uid = proc_uid;
            dst->start_time_us = start_time_us;
            dst->flavor = CNWOW_FLAVOR_UNKNOWN;
            dst->path_unknown = true;
            dst->path[0] = '\0';
        }
        return;
    }
    size_t term = ((size_t)plen < sizeof(pathbuf)) ? (size_t)plen : (sizeof(pathbuf) - 1u);
    pathbuf[term] = '\0';

    if (maybe_wow && out && found_io && *found_io < max_count && ends_with(pathbuf, wow_suffix)) {
        cnwow_proc_t *dst = &out[(*found_io)++];
        dst->pid = pid;
        dst->uid = proc_uid;
        dst->start_time_us = start_time_us;
        dst->flavor = cnwow_flavor_from_path(pathbuf);
        dst->path_unknown = false;
        snprintf(dst->path, sizeof(dst->path), "%s", pathbuf);
    } else if (maybe_bnet && ends_with(pathbuf, bnet_suffix)) {
        *out_bnet_running = true;
    }
}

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
) {
    if (out_bnet_running) *out_bnet_running = false;
    if (!entries || entry_count <= 0) return 0;
    int found = 0;
    for (int i = 0; i < entry_count; i++) {
        collect_one_proc_candidate(
            entries[i].pid,
            entries[i].uid,
            entries[i].start_time_us,
            entries[i].comm,
            pidpath_fn,
            out,
            max_count,
            &found,
            out_bnet_running,
            filter_uid,
            target_uid,
            include_path_unknown
        );
    }
    return found;
}

int cnwow_scan_processes_ex(cnwow_proc_t *out, int max_count, bool *out_bnet_running,
                            bool filter_uid, uid_t target_uid, bool include_path_unknown) {
    if (out_bnet_running) *out_bnet_running = false;

    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
    size_t buf_sz = 0;
    bool sysctl_ok = false;

    pthread_mutex_lock(&g_kproc_lock);

    if (!g_kproc_buf || g_kproc_cap == 0) {
        size_t need = 0;
        if (sysctl(mib, 4, NULL, &need, NULL, 0) != 0 || need == 0) {
            pthread_mutex_unlock(&g_kproc_lock);
            return -1;
        }
        need += sizeof(struct kinfo_proc) * 64;
        struct kinfo_proc *nbuf = (struct kinfo_proc *)malloc(need);
        if (!nbuf) {
            pthread_mutex_unlock(&g_kproc_lock);
            return -1;
        }
        g_kproc_buf = nbuf;
        g_kproc_cap = need;
    }

    for (int attempt = 0; attempt < 3; attempt++) {
        buf_sz = g_kproc_cap;
        if (sysctl(mib, 4, g_kproc_buf, &buf_sz, NULL, 0) == 0) {
            sysctl_ok = true;
            break;
        }
        if (errno != ENOMEM) {
            pthread_mutex_unlock(&g_kproc_lock);
            return -1;
        }
        size_t need = 0;
        if (sysctl(mib, 4, NULL, &need, NULL, 0) != 0 || need == 0) {
            need = g_kproc_cap * 2;
        } else {
            need += sizeof(struct kinfo_proc) * 64;
        }
        if (need <= g_kproc_cap) need = g_kproc_cap + sizeof(struct kinfo_proc) * 64;
        struct kinfo_proc *nbuf = (struct kinfo_proc *)realloc(g_kproc_buf, need);
        if (!nbuf) {
            pthread_mutex_unlock(&g_kproc_lock);
            return -1;
        }
        g_kproc_buf = nbuf;
        g_kproc_cap = need;
    }

    if (!sysctl_ok) {
        pthread_mutex_unlock(&g_kproc_lock);
        return -1;
    }

    int count = (int)(buf_sz / sizeof(struct kinfo_proc));
    int found = 0;

    for (int i = 0; i < count; i++) {
        uint64_t start_us = (uint64_t)g_kproc_buf[i].kp_proc.p_starttime.tv_sec * 1000000ULL +
                            (uint64_t)g_kproc_buf[i].kp_proc.p_starttime.tv_usec;
        collect_one_proc_candidate(
            g_kproc_buf[i].kp_proc.p_pid,
            g_kproc_buf[i].kp_eproc.e_ucred.cr_uid,
            start_us,
            g_kproc_buf[i].kp_proc.p_comm,
            real_proc_pidpath,
            out,
            max_count,
            &found,
            out_bnet_running,
            filter_uid,
            target_uid,
            include_path_unknown
        );
    }

    pthread_mutex_unlock(&g_kproc_lock);
    return found;
}

int cnwow_scan_processes_for_uid(cnwow_proc_t *out, int max_count, bool *out_bnet_running,
                                 bool filter_uid, uid_t target_uid) {
    return cnwow_scan_processes_ex(out, max_count, out_bnet_running, filter_uid, target_uid, false);
}

int cnwow_scan_processes(cnwow_proc_t *out, int max_count, bool *out_bnet_running) {
    return cnwow_scan_processes_for_uid(out, max_count, out_bnet_running, false, 0);
}

int cnwow_find_wow_procs(cnwow_proc_t *out, int max_count) {
    return cnwow_scan_processes(out, max_count, NULL);
}

bool cnwow_is_bnet_running(void) {
    bool bnet = false;
    cnwow_scan_processes(NULL, 0, &bnet);
    return bnet;
}

static bool find_bytes(const uint8_t *hay, size_t hay_len, const uint8_t *needle, size_t needle_len, size_t *out_off) {
    if (needle_len == 0 || hay_len < needle_len) return false;
    for (size_t i = 0; i + needle_len <= hay_len; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, needle_len) == 0) {
            *out_off = i;
            return true;
        }
    }
    return false;
}

typedef struct {
    uint64_t cstring_fileoff;
    uint64_t cstring_vmaddr;
    uint64_t cstring_size;
} macho_cstring_info_t;

static bool parse_macho_load_commands(
    const struct mach_header_64 *mh,
    const uint8_t *cmds,
    cnwow_binary_info_t *out,
    macho_cstring_info_t *cs_out,
    char *errbuf,
    size_t errcap
) {
    memset(cs_out, 0, sizeof(*cs_out));
    bool have_text = false;
    bool have_data = false;
    uint64_t text_sect_vmaddr = 0;
    uint64_t data_vmaddr = 0, data_vmsize = 0;
    uint64_t dconst_vmaddr = 0, dconst_vmsize = 0;

    size_t pos = 0;
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        if (pos + sizeof(struct load_command) > mh->sizeofcmds) {
            if (errbuf) snprintf(errbuf, errcap, "Mach-O Load Commands 截断");
            return false;
        }
        const struct load_command *lc = (const struct load_command *)(cmds + pos);
        if (lc->cmdsize < sizeof(struct load_command) ||
            (lc->cmdsize & 7u) != 0 ||
            lc->cmdsize > mh->sizeofcmds - pos) {
            if (errbuf) snprintf(errbuf, errcap, "Mach-O Load Command 长度或对齐异常");
            return false;
        }

        if (lc->cmd == LC_UUID && lc->cmdsize >= sizeof(struct uuid_command)) {
            const struct uuid_command *uc = (const struct uuid_command *)lc;
            const uint8_t *u = uc->uuid;
            snprintf(out->uuid_str, sizeof(out->uuid_str),
                     "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                     u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
                     u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
        } else if (lc->cmd == LC_SEGMENT_64 && lc->cmdsize >= sizeof(struct segment_command_64)) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (strncmp(seg->segname, "__TEXT", 16) == 0) {
                out->text_vmaddr = seg->vmaddr;
                out->text_vmsize = seg->vmsize;
                have_text = true;
                const struct section_64 *sects = (const struct section_64 *)(seg + 1);
                uint32_t max_sects = (uint32_t)((lc->cmdsize - sizeof(*seg)) / sizeof(*sects));
                uint32_t nsects = seg->nsects < max_sects ? seg->nsects : max_sects;
                for (uint32_t s = 0; s < nsects; s++) {
                    if (strncmp(sects[s].sectname, "__text", 16) == 0) {
                        text_sect_vmaddr = sects[s].addr;
                        out->text_sect_size = sects[s].size;
                    } else if (strncmp(sects[s].sectname, "__cstring", 16) == 0) {
                        cs_out->cstring_vmaddr = sects[s].addr;
                        cs_out->cstring_fileoff = sects[s].offset;
                        cs_out->cstring_size = sects[s].size;
                    }
                }
            } else if (strncmp(seg->segname, "__DATA", 16) == 0) {
                data_vmaddr = seg->vmaddr;
                data_vmsize = seg->vmsize;
                have_data = true;
            } else if (strncmp(seg->segname, "__DATA_CONST", 16) == 0) {
                dconst_vmaddr = seg->vmaddr;
                dconst_vmsize = seg->vmsize;
            }
        }
        pos += lc->cmdsize;
    }

    if (!have_text || !have_data || out->text_sect_size == 0 || out->uuid_str[0] == '\0' ||
        text_sect_vmaddr < out->text_vmaddr || data_vmaddr < out->text_vmaddr) {
        if (errbuf) snprintf(errbuf, errcap, "缺少 __TEXT / __text / __DATA 段或 LC_UUID 信息");
        return false;
    }
    uint64_t text_rva = text_sect_vmaddr - out->text_vmaddr;
    if (text_rva > out->text_vmsize || out->text_sect_size > out->text_vmsize - text_rva ||
        data_vmsize > UINT64_MAX - (data_vmaddr - out->text_vmaddr)) {
        if (errbuf) snprintf(errbuf, errcap, "Mach-O 段地址边界异常");
        return false;
    }

    out->text_sect_rva  = text_rva;
    out->data_rva_start = data_vmaddr - out->text_vmaddr;
    out->data_rva_end   = out->data_rva_start + data_vmsize;
    if (dconst_vmsize > 0 && dconst_vmaddr >= out->text_vmaddr &&
        dconst_vmsize <= UINT64_MAX - (dconst_vmaddr - out->text_vmaddr)) {
        out->data_const_start = dconst_vmaddr - out->text_vmaddr;
        out->data_const_end   = out->data_const_start + dconst_vmsize;
    }
    return true;
}

static void find_override_archive_in_cstring(
    const uint8_t *cbuf,
    size_t cstring_size,
    uint64_t cstring_rva,
    cnwow_binary_info_t *out
) {
    const char full_sig[] = "overrideArchive\0Whether or not the client loads alternate data";
    const char short_sig[] = "overrideArchive";
    size_t match_off = 0;
    if (find_bytes(cbuf, cstring_size, (const uint8_t *)full_sig, sizeof(full_sig) - 1, &match_off) ||
        find_bytes(cbuf, cstring_size, (const uint8_t *)short_sig, sizeof(short_sig), &match_off)) {
        out->override_str_rva = cstring_rva + match_off;
        out->has_override_str = true;
    }
}

bool cnwow_inspect_binary_ex(const char *binary_path, bool scan_strings, cnwow_binary_info_t *out, char *errbuf, size_t errcap) {
    memset(out, 0, sizeof(*out));
    if (errbuf && errcap > 0) errbuf[0] = '\0';

    FILE *fp = fopen(binary_path, "rb");
    if (!fp) {
        if (errbuf) snprintf(errbuf, errcap, "无法打开文件 %s: %s", binary_path, strerror(errno));
        return false;
    }

    uint32_t magic = 0;
    if (fread(&magic, sizeof(magic), 1, fp) != 1) {
        if (errbuf) snprintf(errbuf, errcap, "读取 Mach-O 魔数失败");
        fclose(fp);
        return false;
    }

    uint64_t slice_off = 0;
    uint64_t slice_size = 0;
    bool found_arm64 = false;

    if (magic == FAT_MAGIC || magic == FAT_CIGAM) {
        bool swap = (magic == FAT_CIGAM);
        uint32_t nfat = 0;
        if (fread(&nfat, sizeof(nfat), 1, fp) != 1) {
            if (errbuf) snprintf(errbuf, errcap, "读取 Fat Header 失败");
            fclose(fp);
            return false;
        }
        if (swap) nfat = OSSwapInt32(nfat);
        for (uint32_t i = 0; i < nfat; i++) {
            struct fat_arch arch;
            if (fread(&arch, sizeof(arch), 1, fp) != 1) break;
            uint32_t cputype = swap ? OSSwapInt32(arch.cputype) : (uint32_t)arch.cputype;
            uint32_t off     = swap ? OSSwapInt32(arch.offset)  : arch.offset;
            uint32_t sz      = swap ? OSSwapInt32(arch.size)    : arch.size;
            if (cputype == (uint32_t)CPU_TYPE_ARM64) {
                slice_off = off;
                slice_size = sz;
                found_arm64 = true;
                break;
            }
        }
        if (!found_arm64) {
            if (errbuf) snprintf(errbuf, errcap, "通用二进制中未找到 arm64 切片");
            fclose(fp);
            return false;
        }
    } else if (magic == FAT_MAGIC_64 || magic == FAT_CIGAM_64) {
        bool swap = (magic == FAT_CIGAM_64);
        uint32_t nfat = 0;
        if (fread(&nfat, sizeof(nfat), 1, fp) != 1) {
            if (errbuf) snprintf(errbuf, errcap, "读取 Fat64 Header 失败");
            fclose(fp);
            return false;
        }
        if (swap) nfat = OSSwapInt32(nfat);
        for (uint32_t i = 0; i < nfat; i++) {
            struct fat_arch_64 arch;
            if (fread(&arch, sizeof(arch), 1, fp) != 1) break;
            uint32_t cputype = swap ? OSSwapInt32(arch.cputype) : (uint32_t)arch.cputype;
            uint64_t off     = swap ? OSSwapInt64(arch.offset)  : arch.offset;
            uint64_t sz      = swap ? OSSwapInt64(arch.size)    : arch.size;
            if (cputype == (uint32_t)CPU_TYPE_ARM64) {
                slice_off = off;
                slice_size = sz;
                found_arm64 = true;
                break;
            }
        }
        if (!found_arm64) {
            if (errbuf) snprintf(errbuf, errcap, "Fat64 二进制中未找到 arm64 切片");
            fclose(fp);
            return false;
        }
    } else if (magic == MH_MAGIC_64) {
        off_t end_off = -1;
        if (fseeko(fp, 0, SEEK_END) != 0 || (end_off = ftello(fp)) < 0) {
            if (errbuf) snprintf(errbuf, errcap, "读取 Mach-O 文件长度失败");
            fclose(fp);
            return false;
        }
        slice_size = (uint64_t)end_off;
        slice_off = 0;
    } else {
        if (errbuf) snprintf(errbuf, errcap, "不支持的 Mach-O 格式 (magic=0x%08x)", magic);
        fclose(fp);
        return false;
    }

    if (fseeko(fp, (off_t)slice_off, SEEK_SET) != 0) {
        if (errbuf) snprintf(errbuf, errcap, "定位 arm64 切片失败");
        fclose(fp);
        return false;
    }

    struct mach_header_64 mh;
    if (fread(&mh, sizeof(mh), 1, fp) != 1 || mh.magic != MH_MAGIC_64 || mh.cputype != CPU_TYPE_ARM64 ||
        mh.sizeofcmds == 0 || mh.sizeofcmds > 1024u * 1024u ||
        sizeof(mh) + (uint64_t)mh.sizeofcmds > slice_size) {
        if (errbuf) snprintf(errbuf, errcap, "arm64 Mach-O Header 校验失败");
        fclose(fp);
        return false;
    }

    uint8_t *cmds = (uint8_t *)malloc(mh.sizeofcmds);
    if (!cmds) {
        fclose(fp);
        return false;
    }
    if (fread(cmds, 1, mh.sizeofcmds, fp) != mh.sizeofcmds) {
        free(cmds);
        fclose(fp);
        if (errbuf) snprintf(errbuf, errcap, "读取 Load Commands 失败");
        return false;
    }

    macho_cstring_info_t cs;
    bool parsed = parse_macho_load_commands(&mh, cmds, out, &cs, errbuf, errcap);
    free(cmds);
    if (!parsed) {
        fclose(fp);
        return false;
    }

    /* Search __TEXT,__cstring for overrideArchive only when requested (skipped on cached launches) */
    if (scan_strings && cs.cstring_size > 0 && cs.cstring_size <= 32ULL * 1024ULL * 1024ULL &&
        cs.cstring_vmaddr >= out->text_vmaddr &&
        cs.cstring_fileoff <= slice_size && cs.cstring_size <= slice_size - cs.cstring_fileoff) {
        uint64_t cs_rva = cs.cstring_vmaddr - out->text_vmaddr;
        if (cs_rva <= out->text_vmsize && cs.cstring_size <= out->text_vmsize - cs_rva) {
            uint8_t *cbuf = (uint8_t *)malloc((size_t)cs.cstring_size);
            if (cbuf) {
                if (fseeko(fp, (off_t)(slice_off + cs.cstring_fileoff), SEEK_SET) == 0 &&
                    fread(cbuf, 1, (size_t)cs.cstring_size, fp) == (size_t)cs.cstring_size) {
                    find_override_archive_in_cstring(cbuf, (size_t)cs.cstring_size, cs_rva, out);
                }
                free(cbuf);
            }
        }
    }

    fclose(fp);
    snprintf(out->binary_path, sizeof(out->binary_path), "%s", binary_path);
    out->valid = true;
    return true;
}

bool cnwow_inspect_binary(const char *binary_path, cnwow_binary_info_t *out, char *errbuf, size_t errcap) {
    return cnwow_inspect_binary_ex(binary_path, true, out, errbuf, errcap);
}

bool cnwow_inspect_binary_from_task(
    mach_port_t task,
    uint64_t base,
    const char *path_hint,
    bool scan_strings,
    cnwow_binary_info_t *out,
    char *errbuf,
    size_t errcap
) {
    memset(out, 0, sizeof(*out));
    if (errbuf && errcap > 0) errbuf[0] = '\0';
    if (task == MACH_PORT_NULL || base == 0) {
        if (errbuf) snprintf(errbuf, errcap, "无效的目标任务或镜像基址");
        return false;
    }

    struct mach_header_64 mh;
    if (!cnwow_vm_read(task, base, &mh, sizeof(mh)) ||
        mh.magic != MH_MAGIC_64 || mh.cputype != CPU_TYPE_ARM64 ||
        mh.sizeofcmds == 0 || mh.sizeofcmds > 1024u * 1024u) {
        if (errbuf) snprintf(errbuf, errcap, "内存 arm64 Mach-O Header 校验失败");
        return false;
    }

    uint8_t *cmds = (uint8_t *)malloc(mh.sizeofcmds);
    if (!cmds) {
        if (errbuf) snprintf(errbuf, errcap, "内存不足");
        return false;
    }
    if (!cnwow_vm_read(task, base + sizeof(mh), cmds, mh.sizeofcmds)) {
        free(cmds);
        if (errbuf) snprintf(errbuf, errcap, "从进程内存读取 Load Commands 失败");
        return false;
    }

    macho_cstring_info_t cs;
    bool parsed = parse_macho_load_commands(&mh, cmds, out, &cs, errbuf, errcap);
    free(cmds);
    if (!parsed) return false;

    if (scan_strings && cs.cstring_size > 0 && cs.cstring_size <= 32ULL * 1024ULL * 1024ULL &&
        cs.cstring_vmaddr >= out->text_vmaddr) {
        uint64_t cs_rva = cs.cstring_vmaddr - out->text_vmaddr;
        if (cs_rva <= out->text_vmsize && cs.cstring_size <= out->text_vmsize - cs_rva) {
            uint8_t *cbuf = (uint8_t *)malloc((size_t)cs.cstring_size);
            if (cbuf) {
                if (cnwow_vm_read(task, base + cs_rva, cbuf, (size_t)cs.cstring_size)) {
                    find_override_archive_in_cstring(cbuf, (size_t)cs.cstring_size, cs_rva, out);
                }
                free(cbuf);
            }
        }
    }

    if (path_hint) snprintf(out->binary_path, sizeof(out->binary_path), "%s", path_hint);
    out->valid = true;
    return true;
}

bool cnwow_verify_running_binary_identity(
    const cnwow_binary_info_t *expected_bin,
    const cnwow_binary_info_t *running_bin,
    char *errbuf,
    size_t errcap
) {
    if (errbuf && errcap > 0) errbuf[0] = '\0';
    if (!expected_bin || !running_bin || !expected_bin->valid || !running_bin->valid ||
        !expected_bin->uuid_str[0] || !running_bin->uuid_str[0]) {
        if (errbuf) snprintf(errbuf, errcap, "缺少有效的客户端镜像 UUID，已拒绝操作");
        return false;
    }
    if (strcasecmp(expected_bin->uuid_str, running_bin->uuid_str) != 0) {
        if (errbuf) {
            snprintf(errbuf, errcap,
                     "运行中客户端镜像 UUID (%s) 与目标二进制 UUID (%s) 不一致，已安全中止",
                     running_bin->uuid_str, expected_bin->uuid_str);
        }
        return false;
    }
    if (expected_bin->text_vmaddr != running_bin->text_vmaddr ||
        expected_bin->text_vmsize != running_bin->text_vmsize ||
        expected_bin->text_sect_rva != running_bin->text_sect_rva ||
        expected_bin->text_sect_size != running_bin->text_sect_size ||
        expected_bin->data_rva_start != running_bin->data_rva_start ||
        expected_bin->data_rva_end != running_bin->data_rva_end) {
        if (errbuf) snprintf(errbuf, errcap, "运行中客户端镜像段布局与目标二进制不一致，已安全中止");
        return false;
    }
    return true;
}

bool cnwow_verify_proc_start_us(pid_t pid, uint64_t expected_start_us) {
    if (pid <= 1 || expected_start_us == 0) return false;
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
    struct kinfo_proc kp;
    size_t sz = sizeof(kp);
    memset(&kp, 0, sizeof(kp));
    if (sysctl(mib, 4, &kp, &sz, NULL, 0) != 0 || sz < sizeof(kp)) return false;
    if (kp.kp_proc.p_pid != pid) return false;
    uint64_t actual_us = (uint64_t)kp.kp_proc.p_starttime.tv_sec * 1000000ULL +
                         (uint64_t)kp.kp_proc.p_starttime.tv_usec;
    return (actual_us > 0 && actual_us == expected_start_us);
}

kern_return_t cnwow_attach_task(pid_t pid, mach_port_t *out_task) {
    *out_task = MACH_PORT_NULL;
    return task_for_pid(mach_task_self(), pid, out_task);
}

bool cnwow_vm_read(mach_port_t task, uint64_t addr, void *buf, size_t len) {
    mach_vm_size_t out_size = 0;
    kern_return_t kr = mach_vm_read_overwrite(
        task,
        (mach_vm_address_t)addr,
        (mach_vm_size_t)len,
        (mach_vm_address_t)(uintptr_t)buf,
        &out_size
    );
    return (kr == KERN_SUCCESS && out_size == (mach_vm_size_t)len);
}

bool cnwow_vm_write_byte(mach_port_t task, uint64_t addr, uint8_t val, kern_return_t *out_kr) {
    kern_return_t kr = mach_vm_write(
        task,
        (mach_vm_address_t)addr,
        (vm_offset_t)(uintptr_t)&val,
        1
    );
    if (out_kr) *out_kr = kr;
    return (kr == KERN_SUCCESS);
}

static bool is_arm64_main_exec_header(mach_port_t task, uint64_t addr) {
    struct mach_header_64 mh;
    if (!cnwow_vm_read(task, addr, &mh, sizeof(mh))) return false;
    return (mh.magic == MH_MAGIC_64 &&
            mh.cputype == CPU_TYPE_ARM64 &&
            mh.filetype == MH_EXECUTE);
}

bool cnwow_get_main_base(mach_port_t task, uint64_t *out_base, char *method_buf, size_t method_cap) {
    *out_base = 0;

    /* Primary: TASK_DYLD_INFO -> dyld_all_image_infos -> infoArray[0] */
    task_dyld_info_data_t dyld_info;
    mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
    if (task_info(task, TASK_DYLD_INFO, (task_info_t)&dyld_info, &count) == KERN_SUCCESS &&
        dyld_info.all_image_info_addr != 0) {
        struct dyld_all_image_infos infos;
        memset(&infos, 0, sizeof(infos));
        if (cnwow_vm_read(task, dyld_info.all_image_info_addr, &infos, sizeof(infos))) {
            if (infos.infoArrayCount > 0 && infos.infoArray != NULL) {
                struct dyld_image_info img0;
                if (cnwow_vm_read(task, (uint64_t)(uintptr_t)infos.infoArray, &img0, sizeof(img0))) {
                    uint64_t load_addr = (uint64_t)(uintptr_t)img0.imageLoadAddress;
                    if (load_addr != 0 && is_arm64_main_exec_header(task, load_addr)) {
                        *out_base = load_addr;
                        if (method_buf) snprintf(method_buf, method_cap, "TASK_DYLD_INFO");
                        return true;
                    }
                }
            }
        }
    }

    /* Fallback: walk mach_vm_region_64 looking for MH_EXECUTE arm64 header */
    mach_vm_address_t addr = 0;
    mach_vm_size_t size = 0;
    while (true) {
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t info_cnt = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t obj_name = MACH_PORT_NULL;
        kern_return_t kr = mach_vm_region(
            task, &addr, &size, VM_REGION_BASIC_INFO_64,
            (vm_region_info_t)&info, &info_cnt, &obj_name
        );
        if (obj_name != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj_name);
        if (kr != KERN_SUCCESS) break;

        if ((info.protection & (VM_PROT_READ | VM_PROT_EXECUTE)) == (VM_PROT_READ | VM_PROT_EXECUTE) &&
            size >= sizeof(struct mach_header_64)) {
            if (is_arm64_main_exec_header(task, addr)) {
                *out_base = (uint64_t)addr;
                if (method_buf) snprintf(method_buf, method_cap, "mach_vm_region_64");
                return true;
            }
        }
        if (addr + size <= addr) break;
        addr += size;
    }

    return false;
}

static bool decode_adrp(uint32_t insn, uint64_t pc_rva, int *out_rd, uint64_t *out_page_rva) {
    if ((insn & 0x9f000000u) != 0x90000000u) return false;
    int rd = (int)(insn & 0x1fu);
    uint32_t immlo = (insn >> 29) & 0x3u;
    uint32_t immhi = (insn >> 5) & 0x7ffffu;
    int32_t imm21 = (int32_t)((immhi << 2) | immlo);
    if (imm21 & 0x100000) imm21 |= (int32_t)0xffe00000u;
    uint64_t page = (pc_rva & ~0xFFFULL) + ((uint64_t)(int64_t)imm21 << 12);
    *out_rd = rd;
    *out_page_rva = page;
    return true;
}

int cnwow_find_override_archive_refs(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_str_ref_t *out_refs,
    int max_refs,
    uint32_t *out_ret_count
) {
    if (out_ret_count) *out_ret_count = 0;
    if (!bin->valid || !bin->has_override_str) return 0;

    uint64_t target_rva = bin->override_str_rva;
    uint64_t target_page = target_rva & ~0xFFFULL;
    uint32_t target_poff = (uint32_t)(target_rva & 0xFFFULL);

    const size_t CHUNK_BYTES = 4 * 1024 * 1024;
    const size_t OVERLAP_BYTES = 64; /* 16 instructions overlap across chunks */
    uint8_t *buf = (uint8_t *)malloc(CHUNK_BYTES + OVERLAP_BYTES);
    if (!buf) return 0;

    int found = 0;
    uint32_t ret_cnt = 0;

    for (uint64_t off = 0; off < bin->text_sect_size; off += CHUNK_BYTES) {
        size_t chunk = (size_t)((bin->text_sect_size - off < CHUNK_BYTES) ? (bin->text_sect_size - off) : CHUNK_BYTES);
        size_t read_len = (size_t)((bin->text_sect_size - off < CHUNK_BYTES + OVERLAP_BYTES) ? (bin->text_sect_size - off) : (CHUNK_BYTES + OVERLAP_BYTES));

        /* Read page-by-page fallback if a full chunk read fails due to guard pages */
        if (!cnwow_vm_read(task, base + bin->text_sect_rva + off, buf, read_len)) {
            memset(buf, 0, read_len);
            for (size_t p = 0; p < read_len; p += 0x4000) {
                size_t plen = (read_len - p < 0x4000) ? (read_len - p) : 0x4000;
                cnwow_vm_read(task, base + bin->text_sect_rva + off + p, buf + p, plen);
            }
        }

        const uint32_t *insns = (const uint32_t *)buf;
        size_t n_limit = chunk / 4;
        size_t n_total = read_len / 4;

        for (size_t i = 0; i < n_limit; i++) {
            uint32_t insn = insns[i];
            if (insn == 0xd65f03c0u) ret_cnt++; /* standard ARM64 RET */

            int rd = 0;
            uint64_t page = 0;
            uint64_t pc_rva = bin->text_sect_rva + off + (uint64_t)i * 4;
            if (!decode_adrp(insn, pc_rva, &rd, &page)) continue;
            if (page != target_page) continue;

            /* Look ahead up to 12 instructions for ADD Xd, Xrd, #target_poff */
            size_t max_k = (i + 12 < n_total) ? (i + 12) : n_total;
            for (size_t k = i + 1; k < max_k; k++) {
                uint32_t next = insns[k];
                /* ADD (immediate) 64-bit: 1001 0001 sh(1) imm12(12) rn(5) rd(5) */
                if ((next & 0xffc00000u) == 0x91000000u) {
                    int rn = (int)((next >> 5) & 0x1fu);
                    uint32_t imm12 = (next >> 10) & 0xfffu;
                    if (rn == rd && imm12 == target_poff) {
                        if (found < max_refs) {
                            out_refs[found].ref_rva = pc_rva;
                            out_refs[found].add_rva = bin->text_sect_rva + off + (uint64_t)k * 4;
                            out_refs[found].reg = (int)(next & 0x1fu);
                            found++;
                        }
                        break;
                    }
                }
            }
        }
    }

    free(buf);
    if (out_ret_count) *out_ret_count = ret_cnt;
    return found;
}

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
) {
    uint64_t start_rva = (center_rva > (uint64_t)before_insns * 4) ? (center_rva - (uint64_t)before_insns * 4) : bin->text_sect_rva;
    if (start_rva < bin->text_sect_rva) start_rva = bin->text_sect_rva;
    int total_insns = before_insns + after_insns;
    if (total_insns > max_raw_insns) total_insns = max_raw_insns;
    if (out_window_start_rva) *out_window_start_rva = start_rva;

    if (!cnwow_vm_read(task, base + start_rva, out_raw_insns, (size_t)total_insns * 4)) {
        return 0;
    }

    int ncands = 0;
    uint64_t data_page_lo = bin->data_rva_start & ~0xFFFULL;
    uint64_t data_page_hi = (bin->data_rva_end + 0xFFFULL) & ~0xFFFULL;

    for (int i = 0; i < total_insns; i++) {
        int rd = 0;
        uint64_t page = 0;
        uint64_t pc_rva = start_rva + (uint64_t)i * 4;
        if (!decode_adrp(out_raw_insns[i], pc_rva, &rd, &page)) continue;
        if (page < data_page_lo || page >= data_page_hi) continue;

        int max_k = (i + 16 < total_insns) ? (i + 16) : total_insns;
        for (int k = i + 1; k < max_k; k++) {
            uint32_t next = out_raw_insns[k];
            uint64_t off = 0;
            const char *op = NULL;

            if ((next & 0xffc00000u) == 0x91000000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = (next >> 10) & 0xfffu;
                op = "adrp+add";
            } else if ((next & 0xffc00000u) == 0x39000000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = (next >> 10) & 0xfffu;
                op = "adrp+strb";
            } else if ((next & 0xffc00000u) == 0x39400000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = (next >> 10) & 0xfffu;
                op = "adrp+ldrb";
            } else if ((next & 0xffc00000u) == 0xb9000000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = ((next >> 10) & 0xfffu) * 4ULL;
                op = "adrp+str32";
            } else if ((next & 0xffc00000u) == 0xb9400000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = ((next >> 10) & 0xfffu) * 4ULL;
                op = "adrp+ldr32";
            } else if ((next & 0xffc00000u) == 0xf9000000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = ((next >> 10) & 0xfffu) * 8ULL;
                op = "adrp+str64";
            } else if ((next & 0xffc00000u) == 0xf9400000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                off = ((next >> 10) & 0xfffu) * 8ULL;
                op = "adrp+ldr64";
            }

            if (op) {
                uint64_t target_rva = page + off;
                if (target_rva >= bin->data_rva_start && target_rva < bin->data_rva_end && ncands < max_cands) {
                    cnwow_data_candidate_t *c = &out_cands[ncands++];
                    c->insn_rva = pc_rva;
                    c->target_rva = target_rva;
                    snprintf(c->op_desc, sizeof(c->op_desc), "%s", op);
                    c->cur_byte = 0;
                    c->cur_u32 = 0;
                    c->read_ok = cnwow_vm_read(task, base + target_rva, &c->cur_u32, sizeof(c->cur_u32));
                    if (c->read_ok) c->cur_byte = (uint8_t)(c->cur_u32 & 0xFFu);
                }
                break;
            }

            /* Stop if another ADRP clobbers rd */
            int rd2 = 0;
            uint64_t p2 = 0;
            if (decode_adrp(next, start_rva + (uint64_t)k * 4, &rd2, &p2) && rd2 == rd) break;
        }
    }

    return ncands;
}

static bool is_valid_user_ptr(uint64_t ptr) {
    return (ptr >= 0x10000ULL && ptr < 0x0001000000000000ULL && (ptr & 7ULL) == 0ULL);
}

static size_t read_cvar_prefix(mach_port_t task, uint64_t addr, uint8_t *buf, size_t cap) {
    if (!is_valid_user_ptr(addr) || cap == 0) return 0;
    if (cnwow_vm_read(task, addr, buf, cap)) return cap;
    /* Fallback: if [addr, addr + cap) crosses into an unmapped next page, read up to page end */
    uint64_t page_sz = (uint64_t)vm_page_size;
    if (page_sz == 0) page_sz = 16384ULL;
    uint64_t page_rem = page_sz - (addr & (page_sz - 1ULL));
    if (page_rem < cap && page_rem >= 0x20ULL) {
        if (cnwow_vm_read(task, addr, buf, (size_t)page_rem)) {
            return (size_t)page_rem;
        }
    }
    return 0;
}

static bool is_ident_byte(uint8_t b) {
    return (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') ||
           (b >= '0' && b <= '9') || b == '_';
}

/*
 * Verify that `cptr` actually points to the `overrideArchive` Console::CVar object
 * before reading/writing its fields: checks both inline ASCII name inside cptr[0..0x400)
 * (Retail/Forever inline SSO/char buffer, e.g. +0x88) and out-of-line `const char *`
 * pointers inside cptr[0..0x200).
 */
static bool cvar_obj_is_override_archive(mach_port_t task, uint64_t cptr) {
    if (!is_valid_user_ptr(cptr)) return false;

    uint8_t buf[0x400];
    size_t got = read_cvar_prefix(task, cptr, buf, sizeof(buf));
    if (got < 0x18) return false;

    static const char kName[] = "overrideArchive";
    const size_t kNameLen = sizeof(kName) - 1; /* 15 */
    for (size_t i = 0; i + kNameLen <= got; i++) {
        if (buf[i] == 'o' &&
            (i == 0 || !is_ident_byte(buf[i - 1])) &&
            memcmp(buf + i, kName, kNameLen) == 0 &&
            (i + kNameLen == got || buf[i + kNameLen] == '\0')) {
            return true;
        }
    }

    size_t ptr_end = (got < 0x200) ? got : 0x200;
    ptr_end &= ~(size_t)7;
    for (size_t off = 0; off < ptr_end; off += 8) {
        uint64_t p = 0;
        memcpy(&p, buf + off, sizeof(p));
        /* Valid 64-bit macOS user-space addresses always lie above the 4 GB __PAGEZERO */
        if (p < 0x100000000ULL || p >= 0x0001000000000000ULL) continue;
        bool dup = false;
        for (size_t prev = 0; prev < off; prev += 8) {
            uint64_t q = 0;
            memcpy(&q, buf + prev, sizeof(q));
            if (q == p) { dup = true; break; }
        }
        if (dup) continue;
        char sbuf[16];
        if (cnwow_vm_read(task, p, sbuf, sizeof(sbuf)) &&
            memcmp(sbuf, "overrideArchive\0", 16) == 0) {
            return true;
        }
    }

    return false;
}

/*
 * Retail 12.x / Forever 1.60.x Console::CVar stores:
 *   +0x10: float value (0.0f = 0x00000000 or 1.0f = 0x3F800000)
 *   +0x14: int32 value (0 or 1)
 * Validating +0x10 alongside +0x14 is critical on macOS ARM64 because 64-bit Mach-O
 * pointers (0x00000001_xxxxxxxx) also have upper 32-bit word == 1; refusing writes
 * whenever +0x10/+0x14 does not match a boolean CVar pair prevents startup crashes if
 * a future WoW build changes the Console::CVar struct layout.
 */
static bool is_valid_cvar_bool_pair(uint32_t fbits, uint32_t ival) {
    if (ival > 1u) return false;
    return (fbits == 0x00000000u || fbits == 0x3F800000u);
}

typedef enum {
    CVAR_GUARD_UNVERIFIED = 0, /* cptr is not yet a verified overrideArchive CVar */
    CVAR_GUARD_ALREADY_0  = 1, /* verified CVar, [cptr+0x14] is already 0 (skip write) */
    CVAR_GUARD_ZEROED     = 2, /* verified CVar, validated 1 -> wrote 0 */
    CVAR_GUARD_MISMATCH   = 3, /* verified CVar, but +0x10/+0x14 unexpected (refused write) */
} cvar_guard_res_t;

static cvar_guard_res_t try_zero_cvar_val(
    mach_port_t task,
    uint64_t cptr,
    uint64_t *verified_cptr
) {
    if (!is_valid_user_ptr(cptr)) {
        return CVAR_GUARD_UNVERIFIED;
    }
    if (!verified_cptr || *verified_cptr != cptr) {
        if (!cvar_obj_is_override_archive(task, cptr)) {
            return CVAR_GUARD_UNVERIFIED;
        }
        if (verified_cptr) *verified_cptr = cptr;
    }

    uint32_t pair[2] = {0, 0};
    if (!cnwow_vm_read(task, cptr + 0x10ULL, pair, sizeof(pair))) {
        return CVAR_GUARD_MISMATCH;
    }
    if (!is_valid_cvar_bool_pair(pair[0], pair[1])) {
        return CVAR_GUARD_MISMATCH;
    }
    if (pair[1] == 0u) {
        return CVAR_GUARD_ALREADY_0;
    }

    uint32_t zero32 = 0;
    if (mach_vm_write(task, (mach_vm_address_t)(cptr + 0x14ULL),
                      (vm_offset_t)(uintptr_t)&zero32, sizeof(zero32)) == KERN_SUCCESS) {
        return CVAR_GUARD_ZEROED;
    }
    return CVAR_GUARD_MISMATCH;
}

uint64_t cnwow_resolve_cvar_slot_addr(uint64_t base, const cnwow_binary_info_t *bin, uint64_t cvar_ptr_rva) {
    /* 0 represents an omitted optional CVar* slot (e.g. legacy 2-column offsets.tsv cache) */
    if (!bin || !bin->valid || base == 0 || cvar_ptr_rva == 0) return 0;
    /* 64-bit natural alignment required for both remapped _Atomic uint64_t loads and VM reads */
    if ((cvar_ptr_rva & 7ULL) != 0 || (base & 7ULL) != 0) return 0;
    /* Overflow-free __DATA bounds and address representability check */
    if (bin->data_rva_end < bin->data_rva_start ||
        (bin->data_rva_end - bin->data_rva_start) < 8ULL) {
        return 0;
    }
    if (cvar_ptr_rva < bin->data_rva_start || cvar_ptr_rva > bin->data_rva_end - 8ULL) {
        return 0;
    }
    if (UINT64_MAX - base < cvar_ptr_rva || UINT64_MAX - (base + cvar_ptr_rva) < 8ULL) {
        return 0;
    }
    return base + cvar_ptr_rva;
}

static int32_t read_cvar_int_value_at_slot(mach_port_t task, uint64_t cvar_slot_addr) {
    if (cvar_slot_addr == 0) return -1;
    uint64_t ptr = 0;
    if (!cnwow_vm_read(task, cvar_slot_addr, &ptr, sizeof(ptr))) {
        return -1;
    }
    if (!cvar_obj_is_override_archive(task, ptr)) {
        return -1;
    }
    uint32_t pair[2] = {0, 0};
    if (!cnwow_vm_read(task, ptr + 0x10ULL, pair, sizeof(pair))) {
        return -1;
    }
    if (!is_valid_cvar_bool_pair(pair[0], pair[1])) {
        return -1;
    }
    return (int32_t)pair[1];
}

static bool is_arm64_ret(uint32_t insn) {
    /* RET (0xd65f03c0), RETAA (0xd65f0bff), RETAB (0xd65f0fff) */
    return (insn == 0xd65f03c0u || insn == 0xd65f0bffu || insn == 0xd65f0fffu);
}

static bool is_arm64_call(uint32_t insn) {
    /* Direct BL, indirect BLR, or PAC BLRAA/BLRAB/BLRAAZ/BLRABZ */
    return ((insn & 0xfc000000u) == 0x94000000u ||
            (insn & 0xfffffc1fu) == 0xd63f0000u ||
            (insn & 0xffbffc1fu) == 0xd63f081fu ||
            (insn & 0xffbffc00u) == 0xd73f0800u);
}

static bool is_arm64_indirect_br(uint32_t insn) {
    /* Indirect BR or PAC BRAA/BRAB/BRAAZ/BRABZ */
    return ((insn & 0xfffffc1fu) == 0xd61f0000u ||
            (insn & 0xffbffc1fu) == 0xd61f081fu ||
            (insn & 0xffbffc00u) == 0xd71f0800u);
}

static bool decode_arm64_mov64(uint32_t insn, int *out_dst, int *out_src) {
    /* 64-bit MOV Xd, Xm (ORR Xd, XZR, Xm, LSL #0) */
    if ((insn & 0xffe0ffe0u) != 0xaa0003e0u) return false;
    int dst = (int)(insn & 0x1fu);
    int src = (int)((insn >> 16) & 0x1fu);
    if (dst >= 31 || src >= 31) return false;
    *out_dst = dst;
    *out_src = src;
    return true;
}

static bool arm64_decode_branch_target(uint32_t insn, int idx, int64_t *out_target, bool *out_is_bne) {
    if (out_is_bne) *out_is_bne = false;
    /* Unconditional B imm26 */
    if ((insn & 0xfc000000u) == 0x14000000u) {
        int32_t imm26 = (int32_t)(insn & 0x03ffffffu);
        if (imm26 & 0x02000000) imm26 |= (int32_t)0xfc000000u;
        *out_target = (int64_t)idx + (int64_t)imm26;
        return true;
    }
    /* Conditional B.cond imm19 */
    if ((insn & 0xff000010u) == 0x54000000u) {
        int32_t imm19 = (int32_t)((insn >> 5) & 0x7ffffu);
        if (imm19 & 0x40000) imm19 |= (int32_t)0xfff80000u;
        *out_target = (int64_t)idx + (int64_t)imm19;
        if (out_is_bne) *out_is_bne = ((insn & 0xfu) == 1u);
        return true;
    }
    /* CBZ / CBNZ imm19 */
    if ((insn & 0x7e000000u) == 0x34000000u) {
        int32_t imm19 = (int32_t)((insn >> 5) & 0x7ffffu);
        if (imm19 & 0x40000) imm19 |= (int32_t)0xfff80000u;
        *out_target = (int64_t)idx + (int64_t)imm19;
        return true;
    }
    /* TBZ / TBNZ imm14 */
    if ((insn & 0x7e000000u) == 0x36000000u) {
        int32_t imm14 = (int32_t)((insn >> 5) & 0x3fffu);
        if (imm14 & 0x2000) imm14 |= (int32_t)0xffffc000u;
        *out_target = (int64_t)idx + (int64_t)imm14;
        return true;
    }
    return false;
}

/*
 * Return a conservative bitmask of GPRs X0..X30 (bits 0..30) that `insn` may modify.
 * Any unrecognized/unmodeled instruction fails closed by returning 0x7fffffffu (all GPRs clobbered).
 */
static uint32_t arm64_written_gpr_mask(uint32_t insn) {
    if (is_arm64_ret(insn)) return 0u;

    /* 1. Data Processing — Immediate (op0 = 100x): only writes Rd */
    if ((insn & 0x1c000000u) == 0x10000000u) {
        int rd = (int)(insn & 0x1fu);
        return (rd < 31) ? (1u << rd) : 0u;
    }

    /* 2. Branches, Exception Generating & System Instructions (op0 = 101x) */
    if ((insn & 0x1c000000u) == 0x14000000u) {
        if ((insn & 0xfc000000u) == 0x14000000u ||
            (insn & 0xff000010u) == 0x54000000u ||
            (insn & 0x7e000000u) == 0x34000000u ||
            (insn & 0x7e000000u) == 0x36000000u) {
            return 0u;
        }
        if (is_arm64_call(insn)) {
            /* AAPCS64: caller-saved X0..X18 and LR(X30) clobbered; callee-saved X19..X28 preserved */
            return 0x4007ffffu;
        }
        if ((insn & 0xfff00000u) == 0xd5300000u || (insn & 0xfff80000u) == 0xd5280000u) {
            /* MRS / SYSL writes Rt */
            int rt = (int)(insn & 0x1fu);
            return (rt < 31) ? (1u << rt) : 0u;
        }
        if ((insn & 0xfffff000u) == 0xd5032000u) {
            /* Hints (NOP/BTI/YIELD/PACIASP/AUTIASP): PAC hints may sign/auth LR (X30) only */
            return 0x40000000u;
        }
        if ((insn & 0xfffff000u) == 0xd5033000u ||
            (insn & 0xfff00000u) == 0xd5100000u ||
            (insn & 0xfff8f01fu) == 0xd500401fu) {
            /* Barriers (DMB/DSB/ISB/CLREX) & MSR write no GPR */
            return 0u;
        }
        return 0x7fffffffu; /* fail-closed on BR, SVC/BRK/HLT, ERET, SYS, etc. */
    }

    /* 3. Data Processing — Register (op0 = x101): CCMP/CCMN write NZCV only; others write Rd */
    if ((insn & 0x0e000000u) == 0x0a000000u) {
        if ((insn & 0x1fe00400u) == 0x1a400000u) return 0u;
        int rd = (int)(insn & 0x1fu);
        return (rd < 31) ? (1u << rd) : 0u;
    }

    /* 4. Loads and Stores (op0 = x1x0) */
    if ((insn & 0x0a000000u) == 0x08000000u) {
        /* Load/Store Pair (LDP/STP/LDNP/STNP) */
        if ((insn & 0x3a000000u) == 0x28000000u) {
            bool is_load = ((insn & (1u << 22)) != 0);
            bool is_simd = ((insn & (1u << 26)) != 0);
            uint32_t addr_mode = (insn >> 23) & 3u;
            uint32_t m = 0u;
            if (is_load && !is_simd) {
                int rt  = (int)(insn & 0x1fu);
                int rt2 = (int)((insn >> 10) & 0x1fu);
                if (rt < 31)  m |= (1u << rt);
                if (rt2 < 31) m |= (1u << rt2);
            }
            if (addr_mode == 1u || addr_mode == 3u) {
                int rn = (int)((insn >> 5) & 0x1fu);
                if (rn < 31) m |= (1u << rn);
            }
            return m;
        }

        /* Single-register Load/Store, Atomic Memory Ops (LDADD/SWP/etc.), and PAC LDRAA/LDRAB */
        if ((insn & 0x3a000000u) == 0x38000000u) {
            bool is_simd = ((insn & (1u << 26)) != 0);
            bool bit24   = ((insn & (1u << 24)) != 0);
            bool bit21   = ((insn & (1u << 21)) != 0);
            if (!is_simd && !bit24 && bit21) {
                uint32_t low2 = (insn >> 10) & 3u;
                if (low2 == 0u) {
                    /* Atomic memory op (LDADD/LDCLR/LDEOR/LDSET/SWP): writes Rt even when opc==0 */
                    int rt = (int)(insn & 0x1fu);
                    return (rt < 31) ? (1u << rt) : 0u;
                }
                if ((low2 & 1u) != 0u) {
                    /* PAC LDRAA/LDRAB: writes Rt, and Rn when writeback bit 11 is set */
                    int rt = (int)(insn & 0x1fu);
                    uint32_t m = (rt < 31) ? (1u << rt) : 0u;
                    if ((insn & (1u << 11)) != 0) {
                        int rn = (int)((insn >> 5) & 0x1fu);
                        if (rn < 31) m |= (1u << rn);
                    }
                    return m;
                }
                /* Register-offset LDR/STR (low2 == 2) */
                uint32_t opc = (insn >> 22) & 3u;
                int rt = (int)(insn & 0x1fu);
                return (opc != 0u && rt < 31) ? (1u << rt) : 0u;
            }
            uint32_t opc = (insn >> 22) & 3u;
            uint32_t m = 0u;
            if (!is_simd && opc != 0u) {
                int rt = (int)(insn & 0x1fu);
                if (rt < 31) m |= (1u << rt);
            }
            if (!bit24 && !bit21) {
                uint32_t idx_mode = (insn >> 10) & 3u;
                if (idx_mode == 1u || idx_mode == 3u) {
                    int rn = (int)((insn >> 5) & 0x1fu);
                    if (rn < 31) m |= (1u << rn);
                }
            }
            return m;
        }

        /* CAS / CASB / CASH / CASA / CASL / CASAL: writes Rs ONLY (Rt & Rn are read-only) */
        if ((insn & 0x3fa07c00u) == 0x08a07c00u) {
            int rs = (int)((insn >> 16) & 0x1fu);
            return (rs < 31) ? (1u << rs) : 0u;
        }

        /* CASP / CASPA / CASPL / CASPAL: writes Rs and Rs+1 ONLY */
        if ((insn & 0xbfa07c00u) == 0x08207c00u) {
            int rs = (int)((insn >> 16) & 0x1fu);
            uint32_t m = 0u;
            if (rs < 31)     m |= (1u << rs);
            if (rs + 1 < 31) m |= (1u << (rs + 1));
            return m;
        }

        /* Load/Store Exclusive & Ordered (LDXR/STXR/LDAR/STLR/LDXP/STXP) */
        if ((insn & 0x3f000000u) == 0x08000000u) {
            bool is_load = ((insn & (1u << 22)) != 0);
            uint32_t m = 0u;
            if (is_load) {
                int rt = (int)(insn & 0x1fu);
                if (rt < 31) m |= (1u << rt);
                if ((insn & (1u << 21)) != 0 && (insn & (1u << 23)) == 0) {
                    int rt2 = (int)((insn >> 10) & 0x1fu);
                    if (rt2 < 31) m |= (1u << rt2);
                }
            } else if ((insn & (1u << 23)) == 0) {
                int rs = (int)((insn >> 16) & 0x1fu);
                if (rs < 31) m |= (1u << rs);
            }
            return m;
        }

        /* LDR (literal) */
        if ((insn & 0x3b000000u) == 0x18000000u) {
            bool is_simd = ((insn & (1u << 26)) != 0);
            int rt = (int)(insn & 0x1fu);
            return (!is_simd && rt < 31) ? (1u << rt) : 0u;
        }

        /* LDAPUR / STLUR */
        if ((insn & 0x3b200c00u) == 0x19000000u) {
            uint32_t opc = (insn >> 22) & 3u;
            int rt = (int)(insn & 0x1fu);
            return (opc != 0u && rt < 31) ? (1u << rt) : 0u;
        }

        /* Advanced SIMD LD1..LD4 / ST1..ST4: only writes Rn if post-indexed (bit 23) */
        if ((insn & 0xbe000000u) == 0x0c000000u) {
            if ((insn & (1u << 23)) != 0) {
                int rn = (int)((insn >> 5) & 0x1fu);
                return (rn < 31) ? (1u << rn) : 0u;
            }
            return 0u;
        }

        return 0x7fffffffu; /* fail-closed on unknown load/store encoding */
    }

    /* 5. Scalar FP / Advanced SIMD (op0 = x111): FP-to-GPR & UMOV/SMOV write Rd; others touch V regs only */
    if ((insn & 0x0e000000u) == 0x0e000000u) {
        if ((insn & 0x5f200000u) == 0x1e200000u || (insn & 0xbf20ec00u) == 0x0e002c00u) {
            int rd = (int)(insn & 0x1fu);
            return (rd < 31) ? (1u << rd) : 0u;
        }
        return 0u;
    }

    return 0x7fffffffu; /* fail-closed on UDF / SVE / SME / reserved */
}

typedef enum {
    CANARY_REG_NONE      = 0,
    CANARY_REG_PAGE      = 1, /* ADRP page */
    CANARY_REG_GOT_PTR   = 2, /* LDR [page, #got_off] */
    CANARY_REG_GUARD_VAL = 3, /* LDR [got_ptr, #0] == *GOT[page + got_off] */
    CANARY_REG_SLOT_VAL  = 4, /* LDR/LDUR [SP/X29, #slot_off] */
} canary_reg_kind_t;

typedef struct {
    canary_reg_kind_t kind;
    uint64_t page;
    uint32_t got_off;
    int      slot_base;
    int32_t  slot_off;
    int      slot_load_idx;
} canary_reg_state_t;

static bool decode_stack_canary_slot(
    uint32_t insn,
    bool expect_load,
    int *out_reg,
    int *out_base,
    int32_t *out_off
) {
    uint32_t uimm_op = expect_load ? 0xf9400000u : 0xf9000000u;
    if ((insn & 0xffc00000u) == uimm_op) {
        int rt = (int)(insn & 0x1fu);
        int rn = (int)((insn >> 5) & 0x1fu);
        if (rt < 31 && (rn == 31 || rn == 29)) {
            *out_reg = rt;
            *out_base = rn;
            *out_off = (int32_t)(((insn >> 10) & 0xfffu) * 8u);
            return true;
        }
    }
    uint32_t unscaled_op = expect_load ? 0xf8400000u : 0xf8000000u;
    if ((insn & 0xffe00c00u) == unscaled_op) {
        int rt = (int)(insn & 0x1fu);
        int rn = (int)((insn >> 5) & 0x1fu);
        if (rt < 31 && rn == 29) {
            int32_t simm9 = (int32_t)((insn >> 12) & 0x1ffu);
            if (simm9 & 0x100) simm9 |= (int32_t)0xfffffe00u;
            *out_reg = rt;
            *out_base = 29;
            *out_off = simm9;
            return true;
        }
    }
    return false;
}

static bool arm64_modifies_stack_base(uint32_t insn, int base_reg) {
    uint32_t wmask = arm64_written_gpr_mask(insn);
    if (wmask == 0x7fffffffu) return true; /* fail-closed on unmodeled instructions */
    if (base_reg == 29) {
        return (wmask & (1u << 29)) != 0;
    }
    if (base_reg != 31) return true;

    /* SP (reg 31) modifications: non-flag-setting ADD/SUB/logical (imm) or ADD/SUB (extended reg) to SP,
     * pre/post-indexed LDP/STP/LDR/STR, PAC LDRAA/LDRAB writeback, and post-indexed SIMD LD/ST with Rn == SP. */
    if ((insn & 0x1f000000u) == 0x11000000u && (insn & 0x20000000u) == 0u && (insn & 0x1fu) == 31u) {
        return true; /* ADD/SUB (immediate) -> SP (includes MOV SP, Xn) */
    }
    if ((insn & 0x1f800000u) == 0x12000000u && (insn & 0x60000000u) != 0x60000000u && (insn & 0x1fu) == 31u) {
        return true; /* AND/ORR/EOR (immediate) -> SP (e.g. AND SP, Xn, #-16) */
    }
    if ((insn & 0x1fe00000u) == 0x0b200000u && (insn & 0x20000000u) == 0u && (insn & 0x1fu) == 31u) {
        return true; /* ADD/SUB (extended register) -> SP */
    }
    if ((insn & 0x3a000000u) == 0x28000000u) {
        uint32_t addr_mode = (insn >> 23) & 3u;
        if ((addr_mode == 1u || addr_mode == 3u) && ((insn >> 5) & 0x1fu) == 31u) return true;
    }
    if ((insn & 0x3a000000u) == 0x38000000u && (insn & (1u << 24)) == 0u) {
        if ((insn & (1u << 21)) == 0u) {
            uint32_t idx_mode = (insn >> 10) & 3u;
            if ((idx_mode == 1u || idx_mode == 3u) && ((insn >> 5) & 0x1fu) == 31u) return true;
        } else if ((insn & (1u << 26)) == 0u && (((insn >> 10) & 1u) != 0u) &&
                   (insn & (1u << 11)) != 0u && ((insn >> 5) & 0x1fu) == 31u) {
            return true; /* PAC LDRAA/LDRAB writeback with Rn == SP */
        }
    }
    if ((insn & 0xbe000000u) == 0x0c000000u && (insn & (1u << 23)) != 0u && ((insn >> 5) & 0x1fu) == 31u) {
        return true; /* Post-indexed SIMD LD1..LD4 / ST1..ST4 with Rn == SP */
    }
    return false;
}

static void step_canary_reg_state(
    uint32_t insn,
    uint64_t pc_rva,
    int insn_idx,
    canary_reg_state_t regs[31],
    bool track_slot_load
) {
    int rd = -1, src = -1;
    uint64_t page = 0;
    if (decode_adrp(insn, pc_rva, &rd, &page)) {
        if (rd < 31) {
            memset(&regs[rd], 0, sizeof(regs[rd]));
            regs[rd].kind = CANARY_REG_PAGE;
            regs[rd].page = page;
        }
        return;
    }
    if (decode_arm64_mov64(insn, &rd, &src)) {
        regs[rd] = regs[src];
        return;
    }
    if ((insn & 0xffc00000u) == 0xf9400000u) {
        int rt = (int)(insn & 0x1fu);
        int rn = (int)((insn >> 5) & 0x1fu);
        uint32_t uimm = (insn >> 10) & 0xfffu;
        if (rt >= 31) return;
        canary_reg_state_t next;
        memset(&next, 0, sizeof(next));
        if (rn < 31 && regs[rn].kind == CANARY_REG_PAGE) {
            next.kind = CANARY_REG_GOT_PTR;
            next.page = regs[rn].page;
            next.got_off = uimm * 8u;
        } else if (rn < 31 && regs[rn].kind == CANARY_REG_GOT_PTR && uimm == 0u) {
            next.kind = CANARY_REG_GUARD_VAL;
            next.page = regs[rn].page;
            next.got_off = regs[rn].got_off;
        } else if (track_slot_load && (rn == 31 || rn == 29)) {
            next.kind = CANARY_REG_SLOT_VAL;
            next.slot_base = rn;
            next.slot_off = (int32_t)(uimm * 8u);
            next.slot_load_idx = insn_idx;
        }
        regs[rt] = next;
        return;
    }
    if (track_slot_load) {
        int rt = -1, base = -1;
        int32_t off = 0;
        if (decode_stack_canary_slot(insn, true, &rt, &base, &off)) {
            memset(&regs[rt], 0, sizeof(regs[rt]));
            regs[rt].kind = CANARY_REG_SLOT_VAL;
            regs[rt].slot_base = base;
            regs[rt].slot_off = off;
            regs[rt].slot_load_idx = insn_idx;
            return;
        }
    }
    uint32_t wmask = arm64_written_gpr_mask(insn);
    for (int r = 0; r < 31; r++) {
        if ((wmask & (1u << r)) != 0) {
            regs[r].kind = CANARY_REG_NONE;
        }
    }
}

static bool is_arm64_trap(uint32_t insn) {
    /* Hardware trap: BRK #imm16 (0xd4200000) or UDF #imm16 (0x0000xxxx) */
    return ((insn & 0xffe0001fu) == 0xd4200000u ||
            (insn & 0xffff0000u) == 0x00000000u);
}

bool cnwow_insn_block_is_noreturn_trap(const uint32_t *insns, int n) {
    if (!insns || n <= 0) return false;
    for (int i = 0; i < n; i++) {
        uint32_t insn = insns[i];
        if (is_arm64_trap(insn)) {
            return true; /* Straight-line path unconditionally terminates in BRK / UDF */
        }
        if (is_arm64_ret(insn) || is_arm64_indirect_br(insn)) {
            return false;
        }
        int64_t tgt = 0;
        if (arm64_decode_branch_target(insn, i, &tgt, NULL)) {
            return false; /* Reject B, B.cond, CBZ/CBNZ, TBZ/TBNZ before trap */
        }
        bool is_direct_bl = ((insn & 0xfc000000u) == 0x94000000u);
        if (is_arm64_call(insn) && !is_direct_bl) {
            return false; /* Reject indirect BLR / BLRAA */
        }
        if (!is_direct_bl && arm64_written_gpr_mask(insn) == 0x7fffffffu) {
            return false; /* Fail closed on unknown / exception encodings */
        }
    }
    return false;
}

/*
 * Verify Apple Clang's standard arm64 stack-protector epilogue check (resilient to Clang instruction
 * scheduling interleaving unrelated non-clobbering instructions within the same linear basic block):
 *  - Single-entry linear epilogue block before CMP+B.NE loads the stack canary slot [SP/X29+#off] and
 *    *GOT[guard] without intervening clobbers or incoming branches, compares them with CMP, and branches
 *    via B.NE to ret_idx + 1.
 *  - Linear prologue (before first branch/call/incoming target) loads the exact same *GOT[guard] and
 *    stores it to the exact same [SP/X29+#off], with neither the prologue slot overwritten nor the stack
 *    base register (SP/X29) modified between the prologue store and the epilogue check.
 *  - insns[ret_idx + 1] is EITHER a hardware trap (BRK / UDF) OR a direct BL whose target block
 *    (`cold_target_insns`) is independently proven noreturn via cnwow_insn_block_is_noreturn_trap().
 */
static bool is_stack_canary_epilogue_guard(
    const uint32_t *insns,
    int n,
    uint64_t callee_rva,
    int bne_idx,
    int ret_idx,
    const uint32_t *cold_target_insns,
    int cold_target_n,
    uint64_t *out_cold_target_rva
) {
    if (bne_idx < 5 || ret_idx + 1 >= n) return false;

    /* insns[bne_idx - 1]: 64-bit CMP Xn, Xm (SUBS XZR, Xn, Xm, LSL #0) */
    int cmp_idx = bne_idx - 1;
    uint32_t cmp = insns[cmp_idx];
    if ((cmp & 0xffe0fc1fu) != 0xeb00001fu) return false;
    int cmp_rn = (int)((cmp >> 5) & 0x1fu);
    int cmp_rm = (int)((cmp >> 16) & 0x1fu);
    if (cmp_rn >= 31 || cmp_rm >= 31 || cmp_rn == cmp_rm) return false;

    /* Determine single-entry straight-line epilogue block [epi_start .. cmp_idx) (max 24 insns) */
    int min_epi = (cmp_idx > 24) ? (cmp_idx - 24) : 0;
    int epi_start = cmp_idx;
    while (epi_start > min_epi) {
        int prev = epi_start - 1;
        int64_t tgt = 0;
        if (arm64_decode_branch_target(insns[prev], prev, &tgt, NULL) ||
            is_arm64_call(insns[prev]) ||
            is_arm64_indirect_br(insns[prev])) {
            break;
        }
        epi_start = prev;
    }
    for (int j = 0; j < ret_idx; j++) {
        int64_t tgt = 0;
        if (arm64_decode_branch_target(insns[j], j, &tgt, NULL)) {
            if (tgt > (int64_t)epi_start && tgt <= (int64_t)cmp_idx) {
                epi_start = (int)tgt;
            }
        }
    }

    canary_reg_state_t epi_regs[31];
    memset(epi_regs, 0, sizeof(epi_regs));
    for (int i = epi_start; i < cmp_idx; i++) {
        step_canary_reg_state(insns[i], callee_rva + (uint64_t)i * 4ULL, i, epi_regs, true);
    }

    int epi_base = -1;
    int32_t epi_off = 0;
    int epi_slot_load_idx = -1;
    uint64_t epi_page = 0;
    uint32_t epi_got_off = 0;
    if (epi_regs[cmp_rn].kind == CANARY_REG_SLOT_VAL &&
        epi_regs[cmp_rm].kind == CANARY_REG_GUARD_VAL) {
        epi_base          = epi_regs[cmp_rn].slot_base;
        epi_off           = epi_regs[cmp_rn].slot_off;
        epi_slot_load_idx = epi_regs[cmp_rn].slot_load_idx;
        epi_page          = epi_regs[cmp_rm].page;
        epi_got_off       = epi_regs[cmp_rm].got_off;
    } else if (epi_regs[cmp_rm].kind == CANARY_REG_SLOT_VAL &&
               epi_regs[cmp_rn].kind == CANARY_REG_GUARD_VAL) {
        epi_base          = epi_regs[cmp_rm].slot_base;
        epi_off           = epi_regs[cmp_rm].slot_off;
        epi_slot_load_idx = epi_regs[cmp_rm].slot_load_idx;
        epi_page          = epi_regs[cmp_rn].page;
        epi_got_off       = epi_regs[cmp_rn].got_off;
    } else {
        return false;
    }

    /* Confirm matching canary save in the single-entry linear prologue [0 .. linear_end)
     * strictly before the epilogue slot reload (supports both multi-block and short straight-line leaf callees). */
    int linear_end = epi_slot_load_idx;
    if (linear_end <= 0) return false;
    for (int i = 0; i < linear_end; i++) {
        int64_t tgt = 0;
        if (arm64_decode_branch_target(insns[i], i, &tgt, NULL) ||
            is_arm64_call(insns[i]) ||
            is_arm64_indirect_br(insns[i])) {
            linear_end = i;
            break;
        }
    }
    for (int j = 0; j < ret_idx; j++) {
        int64_t tgt = 0;
        if (arm64_decode_branch_target(insns[j], j, &tgt, NULL)) {
            if (tgt >= 0 && tgt < (int64_t)linear_end) {
                linear_end = (int)tgt;
            }
        }
    }

    canary_reg_state_t pro_regs[31];
    memset(pro_regs, 0, sizeof(pro_regs));
    bool prologue_matched = false;
    int pro_store_idx = -1;
    for (int p = 0; p < linear_end; p++) {
        int st_reg = -1, st_base = -1;
        int32_t st_off = 0;
        if (decode_stack_canary_slot(insns[p], false, &st_reg, &st_base, &st_off) &&
            st_base == epi_base && st_off == epi_off) {
            prologue_matched = (pro_regs[st_reg].kind == CANARY_REG_GUARD_VAL &&
                                pro_regs[st_reg].page == epi_page &&
                                pro_regs[st_reg].got_off == epi_got_off);
            pro_store_idx = p;
        }
        step_canary_reg_state(insns[p], callee_rva + (uint64_t)p * 4ULL, p, pro_regs, false);
    }
    if (!prologue_matched || pro_store_idx < 0) return false;

    /* Ensure the stack base register (SP or X29) is never modified between prologue store and CMP */
    for (int i = pro_store_idx + 1; i < cmp_idx; i++) {
        if (arm64_modifies_stack_base(insns[i], epi_base)) {
            return false;
        }
    }

    /* Independently prove insns[ret_idx + 1] cannot return to a second epilogue */
    uint32_t cold = insns[ret_idx + 1];
    if (is_arm64_trap(cold)) {
        return true;
    }
    if ((cold & 0xfc000000u) == 0x94000000u) {
        int32_t imm26 = (int32_t)(cold & 0x03ffffffu);
        if (imm26 & 0x02000000) imm26 |= (int32_t)0xfc000000u;
        uint64_t cold_pc = callee_rva + (uint64_t)(ret_idx + 1) * 4ULL;
        uint64_t target_rva = cold_pc + ((uint64_t)(int64_t)imm26 << 2);
        if (out_cold_target_rva) *out_cold_target_rva = target_rva;
        return (cold_target_insns != NULL && cold_target_n > 0 &&
                cnwow_insn_block_is_noreturn_trap(cold_target_insns, cold_target_n));
    }
    return false;
}

bool cnwow_callee_returns_arg0_ex(
    const uint32_t *insns,
    int n,
    uint64_t callee_rva,
    const uint32_t *cold_target_insns,
    int cold_target_n,
    uint64_t *out_cold_target_rva
) {
    if (out_cold_target_rva) *out_cold_target_rva = 0;
    if (!insns || n <= 0) return false;

    /* 1. Locate first RET within [0 .. n) */
    int ret_idx = -1;
    for (int i = 0; i < n; i++) {
        if (is_arm64_ret(insns[i])) {
            ret_idx = i;
            break;
        }
    }
    if (ret_idx < 0) return false;

    /* Reject any indirect jump BR/BRAA/BRAB inside [0 .. ret_idx) */
    for (int i = 0; i < ret_idx; i++) {
        if (is_arm64_indirect_br(insns[i])) return false;
    }

    /* 2. Case A: Leaf passthrough — zero calls, zero writes to X0 before RET, and all branches
     *    stay inside [0 .. ret_idx] (or verified noreturn stack-canary guard -> ret_idx + 1). */
    bool has_call = false;
    bool writes_x0 = false;
    for (int i = 0; i < ret_idx; i++) {
        if (is_arm64_call(insns[i])) {
            has_call = true;
            break;
        }
        if ((arm64_written_gpr_mask(insns[i]) & 1u) != 0) {
            writes_x0 = true;
            break;
        }
    }
    if (!has_call && !writes_x0) {
        bool all_branches_ok = true;
        for (int i = 0; i < ret_idx; i++) {
            int64_t target = 0;
            bool is_bne = false;
            if (!arm64_decode_branch_target(insns[i], i, &target, &is_bne)) continue;
            if (target >= 0 && target <= (int64_t)ret_idx) continue;
            if (is_bne && target == (int64_t)ret_idx + 1 &&
                is_stack_canary_epilogue_guard(insns, n, callee_rva, i, ret_idx,
                                               cold_target_insns, cold_target_n, out_cold_target_rva)) {
                continue;
            }
            all_branches_ok = false;
            break;
        }
        if (all_branches_ok) return true;
    }

    /* 3. Case B: Callee-saved passthrough (e.g. Base::Base saving X0 -> X19..X28 in linear prologue
     *    and restoring MOV X0, Xk in a non-bypassable epilogue before RET). */
    int save_idx_by_reg[31];
    for (int r = 0; r < 31; r++) save_idx_by_reg[r] = -1;

    for (int i = 0; i < ret_idx; i++) {
        uint32_t insn = insns[i];
        int64_t target = 0;
        if (arm64_decode_branch_target(insn, i, &target, NULL) || is_arm64_call(insn)) {
            break;
        }
        int dst = -1, src = -1;
        if (decode_arm64_mov64(insn, &dst, &src) && src == 0 && dst >= 19 && dst <= 28) {
            save_idx_by_reg[dst] = i;
            continue;
        }
        uint32_t wmask = arm64_written_gpr_mask(insn);
        for (int r = 19; r <= 28; r++) {
            if ((wmask & (1u << r)) != 0) save_idx_by_reg[r] = -1;
        }
        if ((wmask & 1u) != 0) {
            break;
        }
    }

    /* 4. Walk linear epilogue backwards from ret_idx - 1 to find 64-bit MOV X0, Xk */
    int mov_x0_idx = -1;
    int save_reg = -1;
    for (int i = ret_idx - 1; i >= 0; i--) {
        uint32_t insn = insns[i];
        int64_t target = 0;
        if (arm64_decode_branch_target(insn, i, &target, NULL) || is_arm64_call(insn)) {
            break;
        }
        int dst = -1, src = -1;
        if (decode_arm64_mov64(insn, &dst, &src) && dst == 0) {
            if (src >= 19 && src <= 28 && save_idx_by_reg[src] >= 0 && save_idx_by_reg[src] < i) {
                mov_x0_idx = i;
                save_reg = src;
            }
            break;
        }
        if ((arm64_written_gpr_mask(insn) & 1u) != 0) {
            break;
        }
    }
    if (mov_x0_idx < 0 || save_reg < 0) return false;
    int save_idx = save_idx_by_reg[save_reg];

    /* 5. Verify callee-saved register Xk is NEVER modified anywhere in (save_idx .. mov_x0_idx) */
    uint32_t save_bit = 1u << save_reg;
    for (int i = save_idx + 1; i < mov_x0_idx; i++) {
        if ((arm64_written_gpr_mask(insns[i]) & save_bit) != 0) {
            return false;
        }
    }

    /* 6. Verify every branch in [0 .. ret_idx) lies inside (save_idx .. mov_x0_idx) and targets
     *    strictly inside (save_idx .. mov_x0_idx], so save_idx runs once and mov_x0_idx cannot
     *    be bypassed — with the single verified exception of a proven-noreturn stack-canary guard. */
    for (int i = 0; i < ret_idx; i++) {
        int64_t target = 0;
        bool is_bne = false;
        if (!arm64_decode_branch_target(insns[i], i, &target, &is_bne)) continue;
        if (i <= save_idx || i >= mov_x0_idx) return false;
        if (target > (int64_t)save_idx && target <= (int64_t)mov_x0_idx) continue;
        if (is_bne && target == (int64_t)ret_idx + 1 && mov_x0_idx - i <= 8) {
            bool straight_to_mov = true;
            for (int k = i + 1; k < mov_x0_idx; k++) {
                int64_t kt = 0;
                if (arm64_decode_branch_target(insns[k], k, &kt, NULL) ||
                    is_arm64_call(insns[k]) ||
                    is_arm64_indirect_br(insns[k])) {
                    straight_to_mov = false;
                    break;
                }
            }
            if (straight_to_mov &&
                is_stack_canary_epilogue_guard(insns, n, callee_rva, i, ret_idx,
                                               cold_target_insns, cold_target_n, out_cold_target_rva)) {
                continue;
            }
        }
        return false;
    }

    return true;
}

bool cnwow_callee_returns_arg0(const uint32_t *insns, int n, uint64_t callee_rva) {
    return cnwow_callee_returns_arg0_ex(insns, n, callee_rva, NULL, 0, NULL);
}

static void record_ctor_off(uint32_t *slot, bool *ambig, uint32_t off) {
    if (*slot == 0) {
        *slot = off;
    } else if (*slot != off) {
        *ambig = true;
    }
}

/*
 * Locate the byte-offset of the default-value field written inside CVarBool::CVarBool:
 * requires a complete, strictly straight-line basic block ending at RET or unconditional tail B
 * (any conditional branch B.cond/CBZ/CBNZ/TBZ/TBNZ, indirect BR, or missing terminator fails closed
 * and returns 0, guaranteeing a single unambiguous path for every register). Tracks live register
 * provenance of proven `this` (X0 & callee-saved copies), primary `defaultVal` (W2), and alternate
 * ABI arguments (W1, W3..W7) across every ARM64 instruction (failing closed on unknown opcodes).
 * Post-BL X0 is NEVER trusted unless `first_bl_returns_this` has been independently proven via
 * cnwow_callee_returns_arg0_ex() on the exact first direct BL invoked with proven X0 == this.
 */
uint32_t cnwow_ctor_find_default_field_ex(
    const uint32_t *insns,
    int n,
    bool first_bl_returns_this,
    int *out_first_bl_idx
) {
    if (out_first_bl_idx) *out_first_bl_idx = -1;
    if (!insns || n <= 0) return 0;

    uint32_t this_regs = 1u << 0; /* proven `this` */
    uint32_t def_regs  = 1u << 2; /* w2 holds primary bool default */
    uint32_t arg_regs  = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7);

    bool first_call_seen = false;
    bool saw_term        = false;

    uint32_t def_off = 0, arg_off = 0;
    bool def_ambig   = false, arg_ambig = false;

    for (int i = 0; i < n; i++) {
        uint32_t insn = insns[i];
        if (is_arm64_ret(insn) || (insn & 0xfc000000u) == 0x14000000u) {
            /* Clean end of strictly straight-line constructor block (RET or unconditional tail B) */
            saw_term = true;
            break;
        }
        /* Reject any indirect jump BR or conditional branch (B.cond / CBZ / CBNZ / TBZ / TBNZ):
         * multi-path caller control flow can bypass register restores/clobbers and is not accepted. */
        if (is_arm64_indirect_br(insn) ||
            (insn & 0xff000010u) == 0x54000000u ||
            (insn & 0x7e000000u) == 0x34000000u ||
            (insn & 0x7e000000u) == 0x36000000u) {
            if (out_first_bl_idx) *out_first_bl_idx = -1;
            return 0;
        }

        /* STRB Wt, [Xn, #imm12] (unsigned offset) */
        if ((insn & 0xffc00000u) == 0x39000000u) {
            int rt = (int)(insn & 0x1fu);
            int rn = (int)((insn >> 5) & 0x1fu);
            uint32_t imm12 = (insn >> 10) & 0xfffu;
            if (rn < 31 && rt < 31 && imm12 >= 0x20 && imm12 <= 0x400 &&
                (this_regs & (1u << rn)) != 0) {
                if (def_regs & (1u << rt)) {
                    record_ctor_off(&def_off, &def_ambig, imm12);
                } else if (arg_regs & (1u << rt)) {
                    record_ctor_off(&arg_off, &arg_ambig, imm12);
                }
            }
            continue;
        }

        /* MOV Xd, Xm / MOV Wd, Wm (ORR Rd, ZR, Rm, LSL #0) */
        if ((insn & 0x7fe0ffe0u) == 0x2a0003e0u) {
            int rd = (int)(insn & 0x1fu);
            int rm = (int)((insn >> 16) & 0x1fu);
            if (rd >= 31) continue;
            bool is_64   = ((insn & 0x80000000u) != 0);
            bool is_this = (rm < 31) && ((this_regs >> rm) & 1u) && is_64;
            bool is_def  = (rm < 31) && ((def_regs >> rm) & 1u);
            bool is_arg  = (rm < 31) && ((arg_regs >> rm) & 1u);
            uint32_t clr = ~(1u << rd);
            this_regs &= clr;
            def_regs  &= clr;
            arg_regs  &= clr;
            if (is_this) this_regs |= (1u << rd);
            if (is_def)  def_regs  |= (1u << rd);
            if (is_arg)  arg_regs  |= (1u << rd);
            continue;
        }

        /* Bool normalization: AND Wd, Wn, #1 (0x12000000) or UXTB/UBFX Wd, Wn, #0, #1..8 (0x53000000) */
        if ((insn & 0xfffffc00u) == 0x12000000u ||
            ((insn & 0xffc00000u) == 0x53000000u &&
             (((insn >> 16) & 0x3fu) == 0u) &&
             (((insn >> 10) & 0x3fu) <= 7u))) {
            int rd = (int)(insn & 0x1fu);
            int rn = (int)((insn >> 5) & 0x1fu);
            if (rd >= 31) continue;
            bool is_def = (rn < 31) && ((def_regs >> rn) & 1u);
            bool is_arg = (rn < 31) && ((arg_regs >> rn) & 1u);
            uint32_t clr = ~(1u << rd);
            this_regs &= clr;
            def_regs  &= clr;
            arg_regs  &= clr;
            if (is_def) def_regs |= (1u << rd);
            if (is_arg) arg_regs |= (1u << rd);
            continue;
        }

        /* BL / BLR: caller-saved X0..X18 clobbered; callee-saved X19..X28 preserved.
         * Only the first direct BL invoked with proven X0 == this may preserve X0, and ONLY when
         * the caller has independently proven via cnwow_callee_returns_arg0_ex() that callee returns arg0. */
        if (is_arm64_call(insn)) {
            bool is_direct_bl = ((insn & 0xfc000000u) == 0x94000000u);
            bool preserve_x0 = false;
            if (!first_call_seen) {
                first_call_seen = true;
                if (is_direct_bl && (this_regs & 1u) != 0) {
                    if (out_first_bl_idx) *out_first_bl_idx = i;
                    if (first_bl_returns_this) preserve_x0 = true;
                }
            }
            this_regs &= 0x1ff80000u;
            if (preserve_x0) this_regs |= 1u;
            def_regs  &= 0x1ff80000u;
            arg_regs  &= 0x1ff80000u;
            continue;
        }

        /* All other instructions: clear any GPRs that may be written (fail-closed on unknown opcodes) */
        uint32_t wmask = arm64_written_gpr_mask(insn);
        this_regs &= ~wmask;
        def_regs  &= ~wmask;
        arg_regs  &= ~wmask;
    }

    if (!saw_term) {
        if (out_first_bl_idx) *out_first_bl_idx = -1;
        return 0;
    }
    if (def_ambig) return 0;
    if (def_off != 0) return def_off;
    if (arg_ambig) return 0;
    return arg_off;
}

uint32_t cnwow_ctor_find_default_field_with_callee_ex(
    const uint32_t *ctor_insns,
    int ctor_n,
    const uint32_t *callee_insns,
    int callee_n,
    uint64_t callee_rva,
    const uint32_t *cold_target_insns,
    int cold_target_n
) {
    int first_bl_idx = -1;
    uint32_t direct_off = cnwow_ctor_find_default_field_ex(ctor_insns, ctor_n, false, &first_bl_idx);
    if (first_bl_idx >= 0 && callee_insns && callee_n > 0 &&
        cnwow_callee_returns_arg0_ex(callee_insns, callee_n, callee_rva,
                                     cold_target_insns, cold_target_n, NULL)) {
        return cnwow_ctor_find_default_field_ex(ctor_insns, ctor_n, true, NULL);
    }
    return direct_off;
}

uint32_t cnwow_ctor_find_default_field_with_callee(
    const uint32_t *ctor_insns,
    int ctor_n,
    const uint32_t *callee_insns,
    int callee_n,
    uint64_t callee_rva
) {
    return cnwow_ctor_find_default_field_with_callee_ex(
        ctor_insns, ctor_n, callee_insns, callee_n, callee_rva, NULL, 0
    );
}

uint32_t cnwow_ctor_find_default_field(const uint32_t *insns, int n) {
    return cnwow_ctor_find_default_field_ex(insns, n, false, NULL);
}

bool cnwow_auto_calibrate(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    memset(out, 0, sizeof(*out));
    out->cur_cvar_val = -1;

    if (!bin || !bin->valid || !bin->has_override_str || !bin->uuid_str[0]) {
        snprintf(out->error, sizeof(out->error), "二进制信息无效或未找到 overrideArchive 字符串");
        return false;
    }
    {
        cnwow_binary_info_t live_bin;
        char id_err[192] = {0};
        if (!cnwow_inspect_binary_from_task(task, base, bin->binary_path, false, &live_bin, id_err, sizeof(id_err)) ||
            !cnwow_verify_running_binary_identity(bin, &live_bin, id_err, sizeof(id_err))) {
            snprintf(out->error, sizeof(out->error), "%s",
                     id_err[0] ? id_err : "无法确认运行中客户端镜像身份，已拒绝校准");
            return false;
        }
    }

    cnwow_str_ref_t refs[16];
    int nrefs = cnwow_find_override_archive_refs(task, base, bin, refs, 16, &out->ret_count);
    if (nrefs <= 0) {
        snprintf(out->error, sizeof(out->error),
                 "未找到 overrideArchive 的 ARM64 指令引用 (RET 计数=%u, 可能代码尚未解密)", out->ret_count);
        return false;
    }

    uint64_t data_page_lo = bin->data_rva_start & ~0xFFFULL;
    uint64_t data_page_hi = (bin->data_rva_end + 0xFFFULL) & ~0xFFFULL;
    uint64_t text_end     = bin->text_sect_rva + bin->text_sect_size;
    uint64_t last_obj_rva = 0;
    uint64_t last_ctor_rva = 0;
    uint64_t last_callee_rva = 0;

    for (int r = 0; r < nrefs; r++) {
        uint64_t ref_rva = refs[r].ref_rva;
        const int BEFORE = 24;
        const int AFTER  = 24;
        uint32_t insns[48];
        uint64_t win_start = (ref_rva > (uint64_t)BEFORE * 4) ? (ref_rva - (uint64_t)BEFORE * 4) : bin->text_sect_rva;
        if (win_start < bin->text_sect_rva) win_start = bin->text_sect_rva;
        if (!cnwow_vm_read(task, base + win_start, insns, sizeof(insns))) continue;

        int center = (int)((ref_rva - win_start) / 4);

        /* 1. Walk backwards from ref_rva to find ADRP+ADD into __DATA (guard/object base) */
        uint64_t guard_rva = 0;
        int guard_reg = -1;
        int guard_add_idx = -1;
        for (int i = center - 1; i >= 0; i--) {
            int rd = 0;
            uint64_t page = 0;
            uint64_t pc = win_start + (uint64_t)i * 4;
            if (!decode_adrp(insns[i], pc, &rd, &page)) continue;
            if (page < data_page_lo || page >= data_page_hi) continue;
            int max_k = (i + 6 < center) ? (i + 6) : center;
            for (int k = i + 1; k < max_k; k++) {
                uint32_t next = insns[k];
                if ((next & 0xffc00000u) == 0x91000000u && ((int)((next >> 5) & 0x1fu) == rd)) {
                    uint64_t off = (next >> 10) & 0xfffu;
                    uint64_t cand = page + off;
                    if (cand >= bin->data_rva_start && cand < bin->data_rva_end) {
                        guard_rva = cand;
                        guard_reg = (int)(next & 0x1fu);
                        guard_add_idx = k;
                        break;
                    }
                }
            }
            if (guard_rva != 0) break;
        }
        if (guard_rva == 0) continue;

        /* 2. Check for ADD xObj, xGuard, #obj_off between guard_add_idx and center+8 */
        uint64_t obj_rva = guard_rva;
        int obj_search_end = (center + 8 < BEFORE + AFTER) ? (center + 8) : (BEFORE + AFTER);
        for (int i = guard_add_idx + 1; i < obj_search_end; i++) {
            uint32_t insn = insns[i];
            if ((insn & 0xffc00000u) == 0x91000000u) {
                int rn = (int)((insn >> 5) & 0x1fu);
                uint32_t imm12 = (insn >> 10) & 0xfffu;
                if (rn == guard_reg && imm12 > 0 && imm12 <= 0x200) {
                    obj_rva = guard_rva + imm12;
                    break;
                }
            }
        }

        /* 3. Walk forwards from ref_rva to find BL <CVarBool::CVarBool> */
        uint64_t ctor_rva = 0;
        int bl_end = (center + 16 < BEFORE + AFTER) ? (center + 16) : (BEFORE + AFTER);
        for (int i = center + 1; i < bl_end; i++) {
            uint32_t insn = insns[i];
            if ((insn & 0xfc000000u) == 0x94000000u) {
                int32_t imm26 = (int32_t)(insn & 0x03ffffffu);
                if (imm26 & 0x02000000) imm26 |= (int32_t)0xfc000000u;
                uint64_t pc = win_start + (uint64_t)i * 4;
                ctor_rva = pc + ((uint64_t)(int64_t)imm26 << 2);
                break;
            }
        }
        if (ctor_rva == 0 || ctor_rva < bin->text_sect_rva || ctor_rva >= text_end || (ctor_rva & 3ULL) != 0) {
            continue;
        }
        last_obj_rva = obj_rva;
        last_ctor_rva = ctor_rva;
        last_callee_rva = 0;

        /* 4. Read up to 64 instructions of ctor; if it makes a direct first BL with proven X0 == this,
         *    read up to 512 instructions of that callee (and up to 32 instructions of any stack-canary
         *    cold BL target) to independently verify object identity & noreturn termination. */
        uint64_t ctor_avail = (text_end - ctor_rva) / 4ULL;
        int ctor_n = (ctor_avail > 64ULL) ? 64 : (int)ctor_avail;
        uint32_t ctor_insns[64];
        if (ctor_n <= 0 || UINT64_MAX - base < ctor_rva ||
            !cnwow_vm_read(task, base + ctor_rva, ctor_insns, (size_t)ctor_n * sizeof(uint32_t))) {
            continue;
        }

        int first_bl_idx = -1;
        uint32_t field_off = cnwow_ctor_find_default_field_ex(ctor_insns, ctor_n, false, &first_bl_idx);
        if (first_bl_idx >= 0 && first_bl_idx < ctor_n) {
            uint32_t bl_insn = ctor_insns[first_bl_idx];
            int32_t imm26 = (int32_t)(bl_insn & 0x03ffffffu);
            if (imm26 & 0x02000000) imm26 |= (int32_t)0xfc000000u;
            uint64_t bl_pc = ctor_rva + (uint64_t)first_bl_idx * 4ULL;
            uint64_t callee_rva = bl_pc + ((uint64_t)(int64_t)imm26 << 2);
            last_callee_rva = callee_rva;
            if (callee_rva >= bin->text_sect_rva && callee_rva < text_end &&
                (callee_rva & 3ULL) == 0 && UINT64_MAX - base >= callee_rva) {
                uint64_t callee_avail = (text_end - callee_rva) / 4ULL;
                int callee_n = (callee_avail > 512ULL) ? 512 : (int)callee_avail;
                uint32_t callee_insns[512];
                if (callee_n > 0 &&
                    cnwow_vm_read(task, base + callee_rva, callee_insns, (size_t)callee_n * sizeof(uint32_t))) {
                    uint64_t cold_target_rva = 0;
                    if (cnwow_callee_returns_arg0_ex(callee_insns, callee_n, callee_rva,
                                                     NULL, 0, &cold_target_rva)) {
                        field_off = cnwow_ctor_find_default_field_ex(ctor_insns, ctor_n, true, NULL);
                    } else if (cold_target_rva != 0 &&
                               cold_target_rva >= bin->text_sect_rva &&
                               cold_target_rva < text_end &&
                               (cold_target_rva & 3ULL) == 0 &&
                               UINT64_MAX - base >= cold_target_rva) {
                        uint64_t cold_avail = (text_end - cold_target_rva) / 4ULL;
                        int cold_n = (cold_avail > 32ULL) ? 32 : (int)cold_avail;
                        uint32_t cold_insns[32];
                        if (cold_n > 0 &&
                            cnwow_vm_read(task, base + cold_target_rva, cold_insns,
                                          (size_t)cold_n * sizeof(uint32_t))) {
                            field_off = cnwow_ctor_find_default_field_with_callee_ex(
                                ctor_insns, ctor_n, callee_insns, callee_n, callee_rva,
                                cold_insns, cold_n
                            );
                        }
                    }
                }
            }
        }
        if (field_off == 0) continue;

        uint64_t uncensor_rva = obj_rva + field_off;
        if (uncensor_rva < bin->data_rva_start || uncensor_rva >= bin->data_rva_end) continue;

        out->found = true;
        out->str_ref_rva = ref_rva;
        out->guard_rva = guard_rva;
        out->obj_rva = obj_rva;
        out->ctor_rva = ctor_rva;
        out->field_offset = field_off;
        out->uncensor_rva = uncensor_rva;
        uint64_t cand_cptr_rva = (UINT64_MAX - obj_rva >= 0x10ULL) ? (obj_rva + 0x10ULL) : 0ULL;
        uint64_t cvar_slot_addr = cnwow_resolve_cvar_slot_addr(base, bin, cand_cptr_rva);
        out->cvar_ptr_rva = (cvar_slot_addr != 0) ? cand_cptr_rva : 0ULL;
        cnwow_vm_read(task, base + uncensor_rva, &out->cur_default_val, 1);
        out->cur_cvar_val = read_cvar_int_value_at_slot(task, cvar_slot_addr);
        return true;
    }

    if (last_ctor_rva != 0) {
        snprintf(out->error, sizeof(out->error),
                 "找到 %d 处引用 (候选 obj=0x%llX, ctor=0x%llX, callee=0x%llX)，但未能证实构造函数默认字段的对象来源",
                 nrefs, (unsigned long long)last_obj_rva,
                 (unsigned long long)last_ctor_rva, (unsigned long long)last_callee_rva);
    } else {
        snprintf(out->error, sizeof(out->error), "找到 %d 处引用，但未能匹配预期的 CVarBool 构造模式", nrefs);
    }
    return false;
}

static bool is_running_flag(const volatile sig_atomic_t *flag) {
    return !flag || __atomic_load_n(flag, __ATOMIC_RELAXED) != 0;
}

bool cnwow_pin_uncensor_inst_ex(
    pid_t pid,
    uint64_t expected_start_us,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    uint32_t duration_ms,
    uint32_t guard_total_ms,
    const volatile sig_atomic_t *running_flag,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *report
) {
    memset(report, 0, sizeof(*report));
    report->cvar_val_after = -1;

    /* Elevate this worker thread to P-core interactive QoS so launchd daemon throttling never stalls us */
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    /* Hard safety guardrail: NEVER write outside __DATA or without a valid image UUID */
    if (!bin || !bin->valid || !bin->uuid_str[0]) {
        snprintf(report->error, sizeof(report->error), "无效的二进制段或 UUID 信息，拒绝写入");
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }
    if (rva < bin->data_rva_start || rva >= bin->data_rva_end) {
        snprintf(report->error, sizeof(report->error),
                 "安全拦截: RVA 0x%llX 超出 __DATA 段范围 [0x%llX, 0x%llX)",
                 (unsigned long long)rva,
                 (unsigned long long)bin->data_rva_start,
                 (unsigned long long)bin->data_rva_end);
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        snprintf(report->error, sizeof(report->error), "目标进程实例已退出或 PID 已复用，已中止操作");
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }

    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = cnwow_attach_task(pid, &task);
    if (kr != KERN_SUCCESS || task == MACH_PORT_NULL) {
        report->last_kr = kr;
        snprintf(report->error, sizeof(report->error),
                 "task_for_pid(%d) 失败: %s (kr=%d)", pid, mach_error_string(kr), kr);
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }
    if (expected_start_us != 0 && !cnwow_verify_proc_start_us(pid, expected_start_us)) {
        mach_port_deallocate(mach_task_self(), task);
        snprintf(report->error, sizeof(report->error), "目标进程实例已退出或 PID 已复用，已中止操作");
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }

    uint64_t base = 0;
    char method[64] = {0};
    uint64_t wait_end = monotonic_ms() + 5000ULL;
    while (!base && monotonic_ms() < wait_end && is_running_flag(running_flag)) {
        if (cnwow_get_main_base(task, &base, method, sizeof(method))) break;
        usleep(1000);
    }

    if (!base) {
        mach_port_deallocate(mach_task_self(), task);
        snprintf(report->error, sizeof(report->error), "等待 5 秒仍未获取到进程 %d 的 __TEXT 基址", pid);
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }

    /* Confirm running in-memory Mach-O UUID & segment bounds match bin BEFORE any read/write/remap */
    {
        cnwow_binary_info_t live_bin;
        char id_err[192] = {0};
        if (!cnwow_inspect_binary_from_task(task, base, bin->binary_path, false, &live_bin, id_err, sizeof(id_err)) ||
            !cnwow_verify_running_binary_identity(bin, &live_bin, id_err, sizeof(id_err))) {
            mach_port_deallocate(mach_task_self(), task);
            snprintf(report->error, sizeof(report->error), "%s",
                     id_err[0] ? id_err : "无法确认运行中客户端镜像身份，已安全中止写入");
            if (on_phase1) on_phase1(report, cb_ctx);
            return false;
        }
    }

    if (UINT64_MAX - base < rva || UINT64_MAX - (base + rva) < 1ULL) {
        mach_port_deallocate(mach_task_self(), task);
        snprintf(report->error, sizeof(report->error), "目标地址越界溢出，已中止写入");
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }
    uint64_t target_addr = base + rva;
    uint64_t cvar_slot_addr = cnwow_resolve_cvar_slot_addr(base, bin, cvar_ptr_rva);
    report->base = base;
    report->target_addr = target_addr;

    uint8_t init_val = 0;
    if (cnwow_vm_read(task, target_addr, &init_val, 1)) {
        report->first_seen_val = init_val;
    }

    /*
     * Step 1: Fault in the target's private physical RAM page BEFORE remapping!
     * __common (S_ZEROFILL) starts on the shared zero page; a single mach_vm_write
     * materializes WoW's private writable physical page so mach_vm_remap(..., copy=FALSE)
     * shares the exact same physical RAM page with zero COW split.
     */
    uint8_t zero = 0;
    kern_return_t fkr = mach_vm_write(task, (mach_vm_address_t)target_addr, (vm_offset_t)(uintptr_t)&zero, 1);
    if (fkr == KERN_SUCCESS) report->writes_ok++;

    uint64_t page_mask = ~((uint64_t)vm_page_size - 1ULL);
    if (cvar_slot_addr && ((cvar_slot_addr & page_mask) != (target_addr & page_mask))) {
        uint64_t cvar_init_q = 0;
        if (cnwow_vm_read(task, cvar_slot_addr, &cvar_init_q, sizeof(cvar_init_q)) && cvar_init_q == 0) {
            mach_vm_write(task, (mach_vm_address_t)cvar_slot_addr, (vm_offset_t)(uintptr_t)&cvar_init_q, sizeof(cvar_init_q));
        }
    }
    uint64_t lo_addr = (cvar_slot_addr && cvar_slot_addr < target_addr) ? cvar_slot_addr : target_addr;
    uint64_t hi_addr = (cvar_slot_addr && (cvar_slot_addr + 8) > (target_addr + 1)) ? (cvar_slot_addr + 8) : (target_addr + 1);
    uint64_t map_start = lo_addr & page_mask;
    uint64_t map_end   = (hi_addr + (uint64_t)vm_page_size - 1ULL) & page_mask;
    uint64_t map_size  = map_end - map_start;

    mach_vm_address_t local_addr = 0;
    vm_prot_t cur_prot = 0, max_prot = 0;
    bool remapped = false;
    if (map_size > 0 && map_size <= 4 * (uint64_t)vm_page_size) {
        kern_return_t rkr = mach_vm_remap(
            mach_task_self(),
            &local_addr,
            (mach_vm_size_t)map_size,
            0,
            VM_FLAGS_ANYWHERE,
            task,
            (mach_vm_address_t)map_start,
            FALSE, /* shared physical memory, NOT a copy */
            &cur_prot,
            &max_prot,
            VM_INHERIT_NONE
        );
        if (rkr == KERN_SUCCESS &&
            local_addr != 0 &&
            (cur_prot & (VM_PROT_READ | VM_PROT_WRITE)) == (VM_PROT_READ | VM_PROT_WRITE)) {
            remapped = true;
            report->used_remap = true;
        } else if (local_addr != 0) {
            mach_vm_deallocate(mach_task_self(), local_addr, (mach_vm_size_t)map_size);
            local_addr = 0;
        }
    }

    uint64_t start_ms = monotonic_ms();
    uint64_t max_wait_ms = (duration_ms < 8000u) ? 8000ULL : (uint64_t)duration_ms;
    uint64_t hard_end_ms = start_ms + max_wait_ms;

    _Atomic uint8_t *default_ptr = NULL;
    _Atomic uint64_t *cvar_slot_ptr = NULL;
    uint64_t verified_cptr = 0;

    if (remapped) {
        /*
         * Phase 1 — Startup Nanosecond Pin (Layer 1 + Layer 2):
         * - Polls WoW's physical __DATA page directly (~2 ns/iter)
         * - Immediately zeroes default_ptr whenever WoW flips it to 1
         * - Detects when verified overrideArchive CVar* (cvar_slot_ptr) appears and safely
         *   zeroes [CVar* + 0x14] (only after verifying object ownership + 1 -> 0 bool pair)
         *   for 350ms post-init to guarantee StartupService reads 0.
         */
        default_ptr = (_Atomic uint8_t *)(uintptr_t)(local_addr + (target_addr - map_start));
        cvar_slot_ptr = cvar_slot_addr
            ? (_Atomic uint64_t *)(uintptr_t)(local_addr + (cvar_slot_addr - map_start))
            : NULL;

        atomic_store_explicit(default_ptr, 0, memory_order_release);

        bool saw_cvar = false;
        uint64_t last_unverified_cptr = 0;
        uint64_t next_cvar_verify_ms = 0;
        uint64_t post_cvar_end_ms = hard_end_ms;
        uint64_t iters = 0;
        uint64_t last_cvar_check_iter = 0;
        bool cvar_checked_once = false;

        while (is_running_flag(running_flag)) {
            uint8_t v = atomic_load_explicit(default_ptr, memory_order_acquire);
            if (v != 0) {
                atomic_store_explicit(default_ptr, 0, memory_order_release);
                report->saw_nonzero_cnt++;
                report->writes_ok++;
            }

            if (cvar_slot_ptr) {
                uint64_t cptr = atomic_load_explicit(cvar_slot_ptr, memory_order_acquire);
                if (is_valid_user_ptr(cptr)) {
                    bool do_check = false;
                    if (cptr == verified_cptr) {
                        if (!cvar_checked_once || (iters - last_cvar_check_iter) >= 512ULL) {
                            do_check = true;
                        }
                    } else if (cptr != last_unverified_cptr) {
                        /* Brand-new pointer: verify immediately */
                        do_check = true;
                    } else if ((iters & 4095ULL) == 0 && monotonic_ms() >= next_cvar_verify_ms) {
                        /* Retry same unverified pointer every 20ms without slowing Layer 1 */
                        do_check = true;
                    }

                    if (do_check) {
                        cvar_checked_once = true;
                        last_cvar_check_iter = iters;
                        cvar_guard_res_t gres = try_zero_cvar_val(task, cptr, &verified_cptr);
                        if (gres == CVAR_GUARD_UNVERIFIED) {
                            last_unverified_cptr = cptr;
                            next_cvar_verify_ms = monotonic_ms() + 20ULL;
                        } else {
                            last_unverified_cptr = 0;
                            if (!saw_cvar) {
                                saw_cvar = true;
                                uint64_t now = monotonic_ms();
                                report->cvar_init_ms = now - start_ms;
                                /* Stay active 350ms past CVar creation so StartupService completes */
                                post_cvar_end_ms = now + 350ULL;
                                if (post_cvar_end_ms > hard_end_ms) post_cvar_end_ms = hard_end_ms;
                            }
                            if (gres == CVAR_GUARD_ZEROED) {
                                report->writes_ok++;
                            }
                        }
                    }
                }
            }

            iters++;
            if ((iters & 4095ULL) == 0) {
                atomic_store_explicit(default_ptr, 0, memory_order_release);
                report->writes_ok++;
                uint64_t now = monotonic_ms();
                if (now >= post_cvar_end_ms || now >= hard_end_ms) break;
                if ((iters & 65535ULL) == 0) {
                    if (kill(pid, 0) != 0 && errno == ESRCH) {
                        break;
                    }
                }
            }
        }
    } else {
        /* Fallback: zero-sleep tight mach_vm_write loop */
        uint64_t end_ms = start_ms + (uint64_t)duration_ms;
        uint64_t iters = 0;
        while (is_running_flag(running_flag)) {
            if ((iters & 63ULL) == 0 && monotonic_ms() >= end_ms) break;
            iters++;

            kern_return_t wkr = mach_vm_write(task, (mach_vm_address_t)target_addr, (vm_offset_t)(uintptr_t)&zero, 1);
            if (wkr == KERN_SUCCESS) {
                report->writes_ok++;
            } else {
                report->writes_fail++;
                report->last_kr = wkr;
                if (wkr == MACH_SEND_INVALID_DEST || wkr == KERN_INVALID_TASK || wkr == KERN_TERMINATED) {
                    break;
                }
                usleep(500);
            }
        }
    }

    report->elapsed_ms = monotonic_ms() - start_ms;

    uint8_t after_val = 0;
    if (cnwow_vm_read(task, target_addr, &after_val, 1)) {
        report->last_seen_val = after_val;
    }
    report->cvar_val_after = read_cvar_int_value_at_slot(task, cvar_slot_addr);
    report->ok = (report->writes_ok > 0);
    if (!report->ok) {
        snprintf(report->error, sizeof(report->error),
                 "mach_vm_write 全部失败 (last kr=%d: %s)", report->last_kr, mach_error_string(report->last_kr));
    }

    /* Immediately report Phase 1 completion so UI turns green in <1s */
    if (on_phase1) on_phase1(report, cb_ctx);

    /*
     * Phase 2 — Low-Power Login/Hotfix Re-Registration Guard (up to guard_total_ms, e.g. 20s):
     * Drops to E-core UTILITY QoS and checks shared physical RAM once every 50ms (~0.00% CPU,
     * zero syscalls unless WoW re-registers overrideArchive=1 during login). Releases task port
     * and mapping immediately on window end or target exit.
     */
    if (report->ok && guard_total_ms > 0 && is_running_flag(running_flag)) {
        pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
        uint64_t guard_end_ms = start_ms + (uint64_t)guard_total_ms;
        uint32_t ticks = 0;
        while (monotonic_ms() < guard_end_ms && is_running_flag(running_flag)) {
            usleep(50000); /* 50ms */
            ticks++;
            if ((ticks % 20u) == 0) {
                if (kill(pid, 0) != 0 && errno == ESRCH) break;
            }
            if (remapped && default_ptr) {
                uint8_t v = atomic_load_explicit(default_ptr, memory_order_acquire);
                if (v != 0) {
                    atomic_store_explicit(default_ptr, 0, memory_order_release);
                    report->late_intercepts++;
                    report->writes_ok++;
                    if (cvar_slot_ptr) {
                        uint64_t cptr = atomic_load_explicit(cvar_slot_ptr, memory_order_acquire);
                        if (try_zero_cvar_val(task, cptr, &verified_cptr) == CVAR_GUARD_ZEROED) {
                            report->writes_ok++;
                        }
                    }
                }
            } else {
                uint8_t v = 0;
                if (!cnwow_vm_read(task, target_addr, &v, 1)) break;
                if (v != 0) {
                    if (mach_vm_write(task, (mach_vm_address_t)target_addr, (vm_offset_t)(uintptr_t)&zero, 1) == KERN_SUCCESS) {
                        report->late_intercepts++;
                        report->writes_ok++;
                        if (cvar_slot_addr != 0) {
                            uint64_t cptr = 0;
                            if (cnwow_vm_read(task, cvar_slot_addr, &cptr, sizeof(cptr)) &&
                                try_zero_cvar_val(task, cptr, &verified_cptr) == CVAR_GUARD_ZEROED) {
                                report->writes_ok++;
                            }
                        }
                    }
                }
            }
        }
    }

    if (remapped && local_addr != 0) {
        mach_vm_deallocate(mach_task_self(), local_addr, (mach_vm_size_t)map_size);
    }
    mach_port_deallocate(mach_task_self(), task);
    return report->ok;
}

bool cnwow_pin_uncensor_ex(
    pid_t pid,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    uint32_t duration_ms,
    uint32_t guard_total_ms,
    const volatile sig_atomic_t *running_flag,
    cnwow_pin_phase1_cb_t on_phase1,
    void *cb_ctx,
    cnwow_pin_report_t *report
) {
    return cnwow_pin_uncensor_inst_ex(
        pid, 0, bin, rva, cvar_ptr_rva, duration_ms, guard_total_ms,
        running_flag, on_phase1, cb_ctx, report
    );
}

bool cnwow_pin_uncensor(
    pid_t pid,
    const cnwow_binary_info_t *bin,
    uint64_t rva,
    uint64_t cvar_ptr_rva,
    uint32_t duration_ms,
    cnwow_pin_report_t *report
) {
    return cnwow_pin_uncensor_ex(pid, bin, rva, cvar_ptr_rva, duration_ms, 0, NULL, NULL, NULL, report);
}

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
    if (!is_valid_user_ptr(ptr0) || !is_valid_user_ptr(ptr1) || !is_valid_user_ptr(ptr2)) return;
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
