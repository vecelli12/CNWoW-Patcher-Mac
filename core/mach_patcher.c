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

cnwow_flavor_t cnwow_flavor_from_path(const char *path) {
    if (!path) return CNWOW_FLAVOR_UNKNOWN;
    /* Inspect ONLY the direct parent directory of World of Warcraft.app so ancestor names
     * like /Volumes/_retail_/WoW/_classic_/World of Warcraft.app cannot spoof flavor. */
    const char *needle = "/World of Warcraft.app";
    const char *app_marker = NULL;
    for (const char *p = path; (p = strstr(p, needle)) != NULL; p++) {
        char after = p[strlen(needle)];
        if (after == '/' || after == '\0') {
            app_marker = p;
        }
    }
    if (!app_marker || app_marker == path) return CNWOW_FLAVOR_OTHER;

    const char *dir_end = app_marker;
    const char *dir_start = dir_end;
    while (dir_start > path && dir_start[-1] != '/') {
        dir_start--;
    }
    size_t dlen = (size_t)(dir_end - dir_start);
    if (dlen == 9  && memcmp(dir_start, "_forever_", 9) == 0)        return CNWOW_FLAVOR_FOREVER;
    if (dlen == 8  && memcmp(dir_start, "_retail_", 8) == 0)         return CNWOW_FLAVOR_RETAIL;
    if (dlen == 13 && memcmp(dir_start, "_classic_era_", 13) == 0)   return CNWOW_FLAVOR_CLASSIC_ERA;
    if (dlen == 15 && memcmp(dir_start, "_classic_titan_", 15) == 0) return CNWOW_FLAVOR_CLASSIC_TITAN;
    if (dlen == 13 && memcmp(dir_start, "_anniversary_", 13) == 0)   return CNWOW_FLAVOR_ANNIVERSARY;
    if (dlen == 9  && memcmp(dir_start, "_classic_", 9) == 0)        return CNWOW_FLAVOR_CLASSIC;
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

bool cnwow_read_wtf_value(const char *exec_path, const char *key, char *out, size_t cap) {
    if (!exec_path || !key || !key[0] || !out || cap == 0) return false;
    out[0] = '\0';

    const char *app_marker = strstr(exec_path, "/World of Warcraft.app/");
    if (!app_marker || app_marker == exec_path) return false;

    size_t dir_len = (size_t)(app_marker - exec_path);
    char wtf_path[4096];
    if (dir_len + 16 >= sizeof(wtf_path)) return false;
    memcpy(wtf_path, exec_path, dir_len);
    snprintf(wtf_path + dir_len, sizeof(wtf_path) - dir_len, "/WTF/Config.wtf");

    FILE *fp = fopen(wtf_path, "r");
    if (!fp) return false;

    size_t key_len = strlen(key);
    char line[512];
    bool found = false;
    bool first_line = true;

    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        if (first_line) {
            first_line = false;
            if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
                p += 3;
            }
        }
        while (*p == ' ' || *p == '\t') p++;
        if (strncasecmp(p, "SET", 3) != 0) continue;
        p += 3;
        if (*p != ' ' && *p != '\t') continue;
        while (*p == ' ' || *p == '\t') p++;
        if (strncasecmp(p, key, key_len) != 0) continue;
        p += key_len;
        if (*p != ' ' && *p != '\t') continue;
        while (*p == ' ' || *p == '\t') p++;

        char val[128];
        size_t vlen = 0;
        bool valid_syntax = true;
        if (*p == '"') {
            p++;
            while (*p && *p != '"' && *p != '\r' && *p != '\n' && vlen + 1 < sizeof(val)) {
                val[vlen++] = *p++;
            }
            if (*p != '"') {
                /* Unterminated quoted value or truncated line: treat as invalid */
                valid_syntax = false;
            }
        } else {
            while (*p && !isspace((unsigned char)*p) && vlen + 1 < sizeof(val)) {
                val[vlen++] = *p++;
            }
        }
        val[vlen] = '\0';
        if (valid_syntax && vlen > 0) {
            snprintf(out, cap, "%s", val);
            found = true;
        } else {
            /* Fail-closed: an empty or malformed last occurrence invalidates earlier entries */
            out[0] = '\0';
            found = false;
        }
    }

    fclose(fp);
    return found;
}

static pthread_mutex_t g_kproc_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kinfo_proc *g_kproc_buf = NULL;
static size_t g_kproc_cap = 0;

int cnwow_scan_processes_for_uid(cnwow_proc_t *out, int max_count, bool *out_bnet_running,
                                 bool filter_uid, uid_t target_uid) {
    if (out_bnet_running) *out_bnet_running = false;
    const char *wow_suffix  = "/World of Warcraft.app/Contents/MacOS/World of Warcraft";
    const char *bnet_suffix = "/Battle.net.app/Contents/MacOS/Battle.net";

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
        pid_t pid = g_kproc_buf[i].kp_proc.p_pid;
        if (pid <= 0) continue;
        uid_t proc_uid = g_kproc_buf[i].kp_eproc.e_ucred.cr_uid;
        if (filter_uid && proc_uid != target_uid) continue;
        const char *comm = g_kproc_buf[i].kp_proc.p_comm;

        bool maybe_wow  = (strncmp(comm, "World of War", 12) == 0 || strcmp(comm, "Wow") == 0);
        bool maybe_bnet = (out_bnet_running && !(*out_bnet_running) && strcmp(comm, "Battle.net") == 0);
        if (!maybe_wow && !maybe_bnet) continue;

        char pathbuf[PROC_PIDPATHINFO_MAXSIZE];
        int plen = proc_pidpath(pid, pathbuf, sizeof(pathbuf));
        if (plen <= 0) continue;

        if (maybe_wow && out && found < max_count && ends_with(pathbuf, wow_suffix)) {
            out[found].pid = pid;
            out[found].uid = proc_uid;
            out[found].start_time_us = (uint64_t)g_kproc_buf[i].kp_proc.p_starttime.tv_sec * 1000000ULL +
                                       (uint64_t)g_kproc_buf[i].kp_proc.p_starttime.tv_usec;
            out[found].flavor = cnwow_flavor_from_path(pathbuf);
            snprintf(out[found].path, sizeof(out[found].path), "%s", pathbuf);
            found++;
        } else if (maybe_bnet && ends_with(pathbuf, bnet_suffix)) {
            *out_bnet_running = true;
        }
    }

    pthread_mutex_unlock(&g_kproc_lock);
    return found;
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
        fseeko(fp, 0, SEEK_END);
        slice_size = (uint64_t)ftello(fp);
        slice_off = 0;
        found_arm64 = true;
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
    if (fread(&mh, sizeof(mh), 1, fp) != 1 || mh.magic != MH_MAGIC_64 || mh.cputype != CPU_TYPE_ARM64) {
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

    bool have_text = false;
    bool have_data = false;
    uint64_t cstring_fileoff = 0;
    uint64_t cstring_size = 0;
    uint64_t cstring_vmaddr = 0;
    uint64_t text_sect_vmaddr = 0;
    uint64_t data_vmaddr = 0, data_vmsize = 0;
    uint64_t dconst_vmaddr = 0, dconst_vmsize = 0;

    size_t pos = 0;
    for (uint32_t i = 0; i < mh.ncmds && pos + sizeof(struct load_command) <= mh.sizeofcmds; i++) {
        const struct load_command *lc = (const struct load_command *)(cmds + pos);
        if (lc->cmdsize < sizeof(struct load_command) || pos + lc->cmdsize > mh.sizeofcmds) break;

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
                        cstring_vmaddr = sects[s].addr;
                        cstring_fileoff = sects[s].offset;
                        cstring_size = sects[s].size;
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
    free(cmds);

    if (!have_text || !have_data || out->text_sect_size == 0) {
        if (errbuf) snprintf(errbuf, errcap, "缺少 __TEXT / __text / __DATA 段信息");
        fclose(fp);
        return false;
    }

    out->text_sect_rva = text_sect_vmaddr - out->text_vmaddr;
    out->data_rva_start = data_vmaddr - out->text_vmaddr;
    out->data_rva_end   = out->data_rva_start + data_vmsize;
    if (dconst_vmsize > 0) {
        out->data_const_start = dconst_vmaddr - out->text_vmaddr;
        out->data_const_end   = out->data_const_start + dconst_vmsize;
    }

    /* Search __TEXT,__cstring for overrideArchive only when requested (skipped on cached launches) */
    if (scan_strings && cstring_size > 0 && cstring_fileoff + cstring_size <= slice_size) {
        uint8_t *cbuf = (uint8_t *)malloc((size_t)cstring_size);
        if (cbuf) {
            if (fseeko(fp, (off_t)(slice_off + cstring_fileoff), SEEK_SET) == 0 &&
                fread(cbuf, 1, (size_t)cstring_size, fp) == (size_t)cstring_size) {
                const char full_sig[] = "overrideArchive\0Whether or not the client loads alternate data";
                const char short_sig[] = "overrideArchive";
                size_t match_off = 0;
                if (find_bytes(cbuf, (size_t)cstring_size, (const uint8_t *)full_sig, sizeof(full_sig) - 1, &match_off) ||
                    find_bytes(cbuf, (size_t)cstring_size, (const uint8_t *)short_sig, sizeof(short_sig), &match_off)) {
                    out->override_str_rva = (cstring_vmaddr - out->text_vmaddr) + match_off;
                    out->has_override_str = true;
                }
            }
            free(cbuf);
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
    uint64_t page = (pc_rva & ~0xFFFULL) + (uint64_t)((int64_t)imm21 << 12);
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

static int32_t read_cvar_int_value(mach_port_t task, uint64_t base, uint64_t cvar_ptr_rva) {
    if (cvar_ptr_rva == 0) return -1;
    uint64_t ptr = 0;
    if (!cnwow_vm_read(task, base + cvar_ptr_rva, &ptr, sizeof(ptr)) || ptr < 0x10000ULL) {
        return -1;
    }
    uint32_t val = 0;
    if (!cnwow_vm_read(task, ptr + 0x14ULL, &val, sizeof(val))) {
        return -1;
    }
    return (int32_t)val;
}

static bool is_arm64_ret(uint32_t insn) {
    /* RET (0xd65f03c0), RETAA (0xd65f0bff), RETAB (0xd65f0fff) */
    return (insn == 0xd65f03c0u || insn == 0xd65f0bffu || insn == 0xd65f0fffu);
}

/*
 * Locate the byte-offset of the default-value field written inside CVarBool::CVarBool:
 * tracks register copies of `this` (x0) and `defaultVal` (w2) across MOV/BL/load/arith,
 * stops at function RET, ignores XZR/WZR (reg 31), and falls back to direct STRB Wt, [X0, #imm].
 */
uint32_t cnwow_ctor_find_default_field(const uint32_t *insns, int n) {
    if (!insns || n <= 0) return 0;

    uint32_t this_regs = 1u << 0; /* x0 holds `this` */
    uint32_t def_regs  = 1u << 2; /* w2 holds bool default */
    int limit = n;

    for (int i = 0; i < n; i++) {
        uint32_t insn = insns[i];
        if (is_arm64_ret(insn)) {
            limit = i;
            break;
        }
        /* STRB Wt, [Xn, #imm12] (unsigned offset) */
        if ((insn & 0xffc00000u) == 0x39000000u) {
            int rt = (int)(insn & 0x1fu);
            int rn = (int)((insn >> 5) & 0x1fu);
            uint32_t imm12 = (insn >> 10) & 0xfffu;
            if (rn < 31 && rt < 31 &&
                (this_regs & (1u << rn)) && (def_regs & (1u << rt)) &&
                imm12 >= 0x20 && imm12 <= 0x400) {
                return imm12;
            }
            continue;
        }
        /* MOV Xd, Xm / MOV Wd, Wm (ORR Rd, ZR, Rm, LSL #0) */
        if ((insn & 0x7fe0ffe0u) == 0x2a0003e0u) {
            int rd = (int)(insn & 0x1fu);
            int rm = (int)((insn >> 16) & 0x1fu);
            if (rd >= 31) continue;
            bool is_this = (rm < 31) && ((this_regs >> rm) & 1u) && ((insn & 0x80000000u) != 0);
            bool is_def  = (rm < 31) && ((def_regs >> rm) & 1u);
            this_regs &= ~(1u << rd);
            def_regs  &= ~(1u << rd);
            if (is_this) this_regs |= (1u << rd);
            if (is_def)  def_regs  |= (1u << rd);
            continue;
        }
        /* BL: caller-saved x0..x18 clobbered; callee-saved x19..x28 preserved */
        if ((insn & 0xfc000000u) == 0x94000000u) {
            this_regs &= 0x1ff80000u;
            def_regs  &= 0x1ff80000u;
            continue;
        }
        /* Clobber tracking: ADRP, ADD/SUB (imm), LDR (32/64-bit unsigned), MOVZ/MOVN/MOVK */
        if ((insn & 0x9f000000u) == 0x90000000u ||
            (insn & 0x1f000000u) == 0x11000000u ||
            (insn & 0xffc00000u) == 0xf9400000u ||
            (insn & 0xffc00000u) == 0xb9400000u ||
            (insn & 0x1f800000u) == 0x12800000u) {
            int rd = (int)(insn & 0x1fu);
            if (rd < 31) {
                this_regs &= ~(1u << rd);
                def_regs  &= ~(1u << rd);
            }
        }
    }

    /* Fallback: original direct STRB Wt, [X0, #imm12] (ignoring WZR rt == 31) */
    for (int i = 0; i < limit; i++) {
        uint32_t insn = insns[i];
        if ((insn & 0xffc003e0u) == 0x39000000u) {
            int rt = (int)(insn & 0x1fu);
            uint32_t imm12 = (insn >> 10) & 0xfffu;
            if (rt < 31 && imm12 >= 0x20 && imm12 <= 0x400) {
                return imm12;
            }
        }
    }
    return 0;
}

bool cnwow_auto_calibrate(
    mach_port_t task,
    uint64_t base,
    const cnwow_binary_info_t *bin,
    cnwow_calibration_t *out
) {
    memset(out, 0, sizeof(*out));
    out->cur_cvar_val = -1;

    if (!bin || !bin->valid || !bin->has_override_str) {
        snprintf(out->error, sizeof(out->error), "二进制信息无效或未找到 overrideArchive 字符串");
        return false;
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

    for (int r = 0; r < nrefs; r++) {
        uint64_t ref_rva = refs[r].ref_rva;
        const int BEFORE = 24;
        const int AFTER  = 24;
        uint32_t insns[48];
        uint64_t win_start = (ref_rva > (uint64_t)BEFORE * 4) ? (ref_rva - (uint64_t)BEFORE * 4) : bin->text_sect_rva;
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
                ctor_rva = pc + (uint64_t)((int64_t)imm26 << 2);
                break;
            }
        }
        if (ctor_rva == 0) continue;

        /* 4. Read first 32 instructions of ctor to locate default-value byte offset */
        uint32_t ctor_insns[32];
        if (!cnwow_vm_read(task, base + ctor_rva, ctor_insns, sizeof(ctor_insns))) continue;

        uint32_t field_off = cnwow_ctor_find_default_field(ctor_insns, 32);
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
        out->cvar_ptr_rva = obj_rva + 0x10ULL;
        cnwow_vm_read(task, base + uncensor_rva, &out->cur_default_val, 1);
        out->cur_cvar_val = read_cvar_int_value(task, base, out->cvar_ptr_rva);
        return true;
    }

    snprintf(out->error, sizeof(out->error), "找到 %d 处引用，但未能匹配预期的 CVarBool 构造模式", nrefs);
    return false;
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
    memset(report, 0, sizeof(*report));
    report->cvar_val_after = -1;

    /* Elevate this worker thread to P-core interactive QoS so launchd daemon throttling never stalls us */
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    /* Hard safety guardrail: NEVER write outside __DATA */
    if (!bin || !bin->valid) {
        snprintf(report->error, sizeof(report->error), "无效的二进制段信息，拒绝写入");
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

    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = cnwow_attach_task(pid, &task);
    if (kr != KERN_SUCCESS || task == MACH_PORT_NULL) {
        report->last_kr = kr;
        snprintf(report->error, sizeof(report->error),
                 "task_for_pid(%d) 失败: %s (kr=%d)", pid, mach_error_string(kr), kr);
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }

    uint64_t base = 0;
    char method[64] = {0};
    uint64_t wait_end = monotonic_ms() + 5000ULL;
    while (!base && monotonic_ms() < wait_end && (!running_flag || *running_flag)) {
        if (cnwow_get_main_base(task, &base, method, sizeof(method))) break;
        usleep(1000);
    }

    if (!base) {
        mach_port_deallocate(mach_task_self(), task);
        snprintf(report->error, sizeof(report->error), "等待 5 秒仍未获取到进程 %d 的 __TEXT 基址", pid);
        if (on_phase1) on_phase1(report, cb_ctx);
        return false;
    }

    uint64_t target_addr = base + rva;
    uint64_t cvar_slot_addr = (cvar_ptr_rva >= bin->data_rva_start && cvar_ptr_rva + 8 <= bin->data_rva_end)
                                  ? (base + cvar_ptr_rva)
                                  : 0;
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
    uint32_t zero32 = 0;

    if (remapped) {
        /*
         * Phase 1 — Startup Nanosecond Pin (Layer 1 + Layer 2):
         * - Polls WoW's physical __DATA page directly (~2 ns/iter)
         * - Immediately zeroes default_ptr whenever WoW flips it to 1
         * - Detects when CVar* (cvar_slot_ptr) becomes non-NULL and also pins [CVar* + 0x14] = 0
         *   for 350ms post-init to guarantee StartupService reads 0.
         */
        default_ptr = (_Atomic uint8_t *)(uintptr_t)(local_addr + (target_addr - map_start));
        cvar_slot_ptr = cvar_slot_addr
            ? (_Atomic uint64_t *)(uintptr_t)(local_addr + (cvar_slot_addr - map_start))
            : NULL;

        atomic_store_explicit(default_ptr, 0, memory_order_release);

        bool saw_cvar = false;
        uint64_t post_cvar_end_ms = hard_end_ms;
        uint64_t iters = 0;
        uint64_t last_cvar_write_iter = 0;

        while (!running_flag || *running_flag) {
            uint8_t v = atomic_load_explicit(default_ptr, memory_order_acquire);
            if (v != 0) {
                atomic_store_explicit(default_ptr, 0, memory_order_release);
                report->saw_nonzero_cnt++;
                report->writes_ok++;
            }

            if (cvar_slot_ptr) {
                uint64_t cptr = atomic_load_explicit(cvar_slot_ptr, memory_order_acquire);
                if (cptr >= 0x10000ULL && (cptr & 0x7ULL) == 0) {
                    if (!saw_cvar) {
                        saw_cvar = true;
                        uint64_t now = monotonic_ms();
                        report->cvar_init_ms = now - start_ms;
                        /* Stay active 350ms past CVar creation so StartupService completes */
                        post_cvar_end_ms = now + 350ULL;
                        if (post_cvar_end_ms > hard_end_ms) post_cvar_end_ms = hard_end_ms;
                    }
                    if ((iters - last_cvar_write_iter) >= 64ULL || last_cvar_write_iter == 0) {
                        last_cvar_write_iter = iters;
                        if (mach_vm_write(task, (mach_vm_address_t)(cptr + 0x14ULL),
                                          (vm_offset_t)(uintptr_t)&zero32, sizeof(zero32)) == KERN_SUCCESS) {
                            report->writes_ok++;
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
        while (!running_flag || *running_flag) {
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
    report->cvar_val_after = read_cvar_int_value(task, base, cvar_ptr_rva);
    report->ok = (report->writes_ok > 0);
    if (!report->ok) {
        snprintf(report->error, sizeof(report->error),
                 "mach_vm_write 全部失败 (last kr=%d: %s)", report->last_kr, mach_error_string(report->last_kr));
    }

    /* Immediately report Phase 1 completion so UI turns green in <1s */
    if (on_phase1) on_phase1(report, cb_ctx);

    /*
     * Phase 2 — Low-Power Login Re-Registration Guard (up to guard_total_ms, e.g. 120s):
     * Drops to E-core UTILITY QoS and checks shared physical RAM once every 50ms (~0.00% CPU,
     * zero syscalls unless WoW re-registers overrideArchive=1 during login). Releases task port
     * and mapping immediately on window end or target exit.
     */
    if (report->ok && guard_total_ms > 0 && (!running_flag || *running_flag)) {
        pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
        uint64_t guard_end_ms = start_ms + (uint64_t)guard_total_ms;
        uint32_t ticks = 0;
        while (monotonic_ms() < guard_end_ms && (!running_flag || *running_flag)) {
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
                        if (cptr >= 0x10000ULL && (cptr & 0x7ULL) == 0) {
                            mach_vm_write(task, (mach_vm_address_t)(cptr + 0x14ULL),
                                          (vm_offset_t)(uintptr_t)&zero32, sizeof(zero32));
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
static const uint8_t RAW_CDE[24] = {
    0x06,0,0,0, 0x06,0,0,0, 0x09,0,0,0, 0x01,0,0,0,
    0x10,0,0,0, 0x01,0,0,0
};
static const uint8_t PAIR_65[8]  = { 0x06,0,0,0, 0x05,0,0,0 };
static const uint8_t PAIR_84[8]  = { 0x08,0,0,0, 0x04,0,0,0 };
static const uint8_t SENTINEL[4] = { 0xFE,0xFF,0xFF,0xFF };

static bool contains_bytes(const uint8_t *hay, size_t haylen, const uint8_t *needle, size_t nlen) {
    if (nlen == 0 || haylen < nlen) return false;
    for (size_t i = 0; i + nlen <= haylen; i++) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) return true;
    }
    return false;
}

static inline void check_retail_at(
    mach_port_t task,
    const uint8_t *buf,
    size_t size,
    uint64_t base_addr,
    int target,
    size_t i,
    int *patched,
    int *raw_matched,
    int *parsed_matched,
    int *write_failed,
    int *parsed_write_failed
) {
    uint8_t b0 = buf[i];
    if (b0 == 0x64) {
        /* <= 12.1.5: 5-byte Locale record (direct UI read -> counts as parsed_matched) */
        if (i + 5 <= size && buf[i+1] == 0x62 && buf[i+2] == 0x96 && buf[i+4] == 0x01) {
            (*parsed_matched)++;
            uint8_t want = (uint8_t)(0x40 + target * 2);
            if (buf[i+3] != want) {
                if (mach_vm_write(task, base_addr + i + 3, (vm_offset_t)(uintptr_t)&want, 1) == KERN_SUCCESS) {
                    (*patched)++;
                } else {
                    (*write_failed)++;
                    (*parsed_write_failed)++;
                }
            }
        }
        return;
    }
    if (b0 == 0x06 && i + 12 <= size && buf[i+1] == 0 && buf[i+2] == 0 && buf[i+3] == 0) {
        /* 12.1.7+: raw common_data copy */
        if (i + 24 <= size && memcmp(buf + i + 8, RAW_CDE + 8, 16) == 0) {
            (*raw_matched)++;
            uint32_t want = (uint32_t)target;
            uint32_t cur = 0;
            memcpy(&cur, buf + i + 4, 4);
            if (cur != want) {
                if (mach_vm_write(task, base_addr + i + 4, (vm_offset_t)(uintptr_t)&want, 4) == KERN_SUCCESS) {
                    (*patched)++;
                } else {
                    (*write_failed)++;
                }
            }
        }
        /* 12.1.7+: parsed runtime map entry for record 6 (directly read by UI) */
        if (memcmp(buf + i + 8, SENTINEL, 4) == 0) {
            size_t lo = i > 0x100 ? i - 0x100 : 0;
            size_t hi = i + 0x100;
            if (hi > size) hi = size;
            if (contains_bytes(buf + lo, hi - lo, PAIR_65, 8) &&
                contains_bytes(buf + lo, hi - lo, PAIR_84, 8)) {
                (*parsed_matched)++;
                uint32_t want = (uint32_t)target;
                uint32_t cur = 0;
                memcpy(&cur, buf + i + 4, 4);
                if (cur != want) {
                    if (mach_vm_write(task, base_addr + i + 4, (vm_offset_t)(uintptr_t)&want, 4) == KERN_SUCCESS) {
                        (*patched)++;
                    } else {
                        (*write_failed)++;
                        (*parsed_write_failed)++;
                    }
                }
            }
        }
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
    int *out_parsed_write_failed
) {
    int patched = 0;
    int raw_matched = 0;
    int parsed_matched = 0;
    int write_failed = 0;
    int parsed_write_failed = 0;
    if (scan_end > size) scan_end = size;
    size_t i = scan_start;

#if defined(__aarch64__)
    /* ARM64 NEON 16-byte SIMD fast filter: skips 99.95% of heap in 4 instructions per 16 bytes.
     * Every valid signature starts with either (0x06, 0x00) or (0x64, 0x62). */
    const uint8x16_t v06 = vdupq_n_u8(0x06);
    const uint8x16_t v00 = vdupq_n_u8(0x00);
    const uint8x16_t v64 = vdupq_n_u8(0x64);
    const uint8x16_t v62 = vdupq_n_u8(0x62);
    while (i + 16 <= scan_end && i + 17 <= size) {
        uint8x16_t a = vld1q_u8(buf + i);
        uint8x16_t b = vld1q_u8(buf + i + 1);
        uint8x16_t m1 = vandq_u8(vceqq_u8(a, v06), vceqq_u8(b, v00));
        uint8x16_t m2 = vandq_u8(vceqq_u8(a, v64), vceqq_u8(b, v62));
        if (vmaxvq_u8(vorrq_u8(m1, m2)) != 0) {
            for (size_t k = i; k < i + 16; k++) {
                check_retail_at(task, buf, size, base_addr, target, k,
                                &patched, &raw_matched, &parsed_matched,
                                &write_failed, &parsed_write_failed);
            }
        }
        i += 16;
    }
#endif

    for (; i < scan_end && i + 5 <= size; i++) {
        check_retail_at(task, buf, size, base_addr, target, i,
                        &patched, &raw_matched, &parsed_matched,
                        &write_failed, &parsed_write_failed);
    }
    if (out_raw_matched) *out_raw_matched += raw_matched;
    if (out_parsed_matched) *out_parsed_matched += parsed_matched;
    if (out_write_failed) *out_write_failed += write_failed;
    if (out_parsed_write_failed) *out_parsed_write_failed += parsed_write_failed;
    return patched;
}

#define RETAIL_CHUNK_BYTES (4u * 1024u * 1024u)
#define RETAIL_BACK_OVL    0x100u
#define RETAIL_FWD_OVL     0x220u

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
    int patched;
    int raw_matched;
    int parsed_matched;
    int write_failed;
    int parsed_write_failed;
} retail_worker_ctx_t;

static void *retail_pool_worker(void *arg) {
    retail_worker_ctx_t *ctx = (retail_worker_ctx_t *)arg;
    retail_pool_t *pool = ctx->pool;
    ctx->patched = 0;
    ctx->raw_matched = 0;
    ctx->parsed_matched = 0;
    ctx->write_failed = 0;
    ctx->parsed_write_failed = 0;

    /* One mmap buffer per worker thread (4 total per scan, instead of hundreds),
     * returned immediately to macOS via munmap when scan finishes. */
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
            ctx->patched += scan_retail_chunk(
                pool->task, buf, (size_t)got, sl->read_addr,
                pool->target, sl->scan_start, sl->scan_end,
                &ctx->raw_matched, &ctx->parsed_matched,
                &ctx->write_failed, &ctx->parsed_write_failed
            );
        }
    }

    munmap(raw, buf_cap);
    return NULL;
}

int cnwow_patch_retail_locale(pid_t pid, int target_expansion, cnwow_retail_scan_t *out_stats) {
    if (out_stats) memset(out_stats, 0, sizeof(*out_stats));
    mach_port_t task = MACH_PORT_NULL;
    if (cnwow_attach_task(pid, &task) != KERN_SUCCESS || task == MACH_PORT_NULL) return 0;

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
            /* Slice each region into 4MB work-stealing chunks so all 4 cores balance even huge heaps */
            for (uint64_t off = 0; off < (uint64_t)size; off += RETAIL_CHUNK_BYTES) {
                if (ns == cap) {
                    cap *= 2;
                    retail_slice_t *nsl = (retail_slice_t *)realloc(slices, sizeof(retail_slice_t) * (size_t)cap);
                    if (!nsl) goto done_enum;
                    slices = nsl;
                }
                size_t chunk_len = ((uint64_t)size - off < RETAIL_CHUNK_BYTES)
                                       ? (size_t)((uint64_t)size - off)
                                       : RETAIL_CHUNK_BYTES;
                size_t back = (off >= RETAIL_BACK_OVL) ? RETAIL_BACK_OVL : (size_t)off;
                uint64_t rem_after = (uint64_t)size - (off + chunk_len);
                size_t fwd = (rem_after >= RETAIL_FWD_OVL) ? RETAIL_FWD_OVL : (size_t)rem_after;
                slices[ns].read_addr  = (uint64_t)addr + (off - back);
                slices[ns].want       = back + chunk_len + fwd;
                slices[ns].scan_start = back;
                slices[ns].scan_end   = back + chunk_len;
                ns++;
            }
        }
        if (addr + size <= addr) break;
        addr += size;
    }

done_enum:
    if (ns == 0) {
        free(slices);
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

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

    for (int t = 0; t < nworkers; t++) {
        wctx[t].pool = &pool;
        if (pthread_create(&th[t], NULL, retail_pool_worker, &wctx[t]) == 0) {
            spawned[t] = true;
        } else {
            retail_pool_worker(&wctx[t]);
        }
    }

    int total = 0, total_raw = 0, total_parsed = 0, total_wfail = 0, total_pwfail = 0;
    for (int t = 0; t < nworkers; t++) {
        if (spawned[t]) pthread_join(th[t], NULL);
        total += wctx[t].patched;
        total_raw += wctx[t].raw_matched;
        total_parsed += wctx[t].parsed_matched;
        total_wfail += wctx[t].write_failed;
        total_pwfail += wctx[t].parsed_write_failed;
    }

    free(slices);
    mach_port_deallocate(mach_task_self(), task);
    if (out_stats) {
        out_stats->patched = total;
        out_stats->raw_matched = total_raw;
        out_stats->parsed_matched = total_parsed;
        out_stats->write_failed = total_wfail;
        out_stats->parsed_write_failed = total_pwfail;
    }
    return total;
}
