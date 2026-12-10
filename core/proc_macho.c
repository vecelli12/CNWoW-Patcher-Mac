#include "mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>
#include <pthread.h>
#include <sys/sysctl.h>
#include <libproc.h>
#include <libkern/OSByteOrder.h>
#include <mach/mach_vm.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <mach-o/dyld_images.h>

/* Private libSystem symbol for checking SIP CSR flags (read-only query) */
extern int csr_check(uint32_t mask);
#define CNWOW_CSR_ALLOW_TASK_FOR_PID (1u << 2)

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
