#include "../core/mach_patcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <mach/mach_error.h>

static volatile sig_atomic_t g_stop = 0;
static void on_sigint(int sig) { (void)sig; g_stop = 1; }

static void print_binary_info(const char *label, const char *path) {
    cnwow_binary_info_t info;
    char err[256] = {0};
    printf("  [%s] %s\n", label, path);
    if (access(path, R_OK) != 0) {
        printf("    未安装或不可读\n");
        return;
    }
    if (!cnwow_inspect_binary(path, &info, err, sizeof(err))) {
        printf("    解析失败: %s\n", err);
        return;
    }
    printf("    UUID:            %s\n", info.uuid_str);
    printf("    __TEXT vmaddr:   0x%llX (vmsize 0x%llX)\n",
           (unsigned long long)info.text_vmaddr, (unsigned long long)info.text_vmsize);
    printf("    __TEXT,__text:   RVA 0x%llX .. 0x%llX (%.1f MB)\n",
           (unsigned long long)info.text_sect_rva,
           (unsigned long long)(info.text_sect_rva + info.text_sect_size),
           (double)info.text_sect_size / (1024.0 * 1024.0));
    printf("    __DATA 写保护界: RVA 0x%llX .. 0x%llX (%.1f MB)\n",
           (unsigned long long)info.data_rva_start,
           (unsigned long long)info.data_rva_end,
           (double)(info.data_rva_end - info.data_rva_start) / (1024.0 * 1024.0));
    if (info.has_override_str) {
        printf("    overrideArchive: RVA 0x%llX (已定位)\n",
               (unsigned long long)info.override_str_rva);
    } else {
        printf("    overrideArchive: 未在 __cstring 中找到\n");
    }
}

static int cmd_status(void) {
    printf("=== CN-WoW Patcher (macOS) 环境检查 ===\n");
    int sip = cnwow_check_sip_debug_allowed();
    if (sip == 0) {
        printf("SIP 调试限制:   已放行 (CSR_ALLOW_TASK_FOR_PID = OK)\n");
    } else if (sip == 1) {
        printf("SIP 调试限制:   已启用 (阻止 task_for_pid，需在恢复模式执行 csrutil enable --without debug)\n");
    } else {
        printf("SIP 调试限制:   未知\n");
    }
    printf("当前运行 UID:   %d (%s)\n", (int)geteuid(), geteuid() == 0 ? "root" : "普通用户");
    printf("战网运行状态:   %s\n", cnwow_is_bnet_running() ? "运行中" : "未运行");

    cnwow_proc_t procs[16];
    int n = cnwow_find_wow_procs(procs, 16);
    if (n < 0) {
        printf("运行中 WoW 进程: 读取失败\n");
    } else {
        printf("运行中 WoW 进程: %d 个\n", n);
        for (int i = 0; i < n; i++) {
            printf("  - PID %-6d [%s] %s\n", procs[i].pid, cnwow_flavor_name(procs[i].flavor), procs[i].path);
        }
    }

    printf("\n本机已安装客户端静态分析 (arm64):\n");
    print_binary_info("_forever_", "/Applications/World of Warcraft/_forever_/World of Warcraft.app/Contents/MacOS/World of Warcraft");
    print_binary_info("_retail_",  "/Applications/World of Warcraft/_retail_/World of Warcraft.app/Contents/MacOS/World of Warcraft");
    return 0;
}

static void format_default_byte_str(const cnwow_calibration_t *cal, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (!cal || !cal->cur_default_readable) {
        snprintf(buf, cap, "不可读");
    } else {
        snprintf(buf, cap, "%u", (unsigned)cal->cur_default_val);
    }
}

static int cmd_calibrate(void) {
    printf("=== 闸门 1 & 闸门 2：附加验证 + 自动定位 overrideArchive ===\n");
    if (geteuid() != 0) {
        printf("错误: 请使用 sudo 运行 calibrate (当前 UID=%d)\n", (int)geteuid());
        return 1;
    }
    int sip = cnwow_check_sip_debug_allowed();
    printf("SIP 调试状态: %s\n", sip == 0 ? "已放行 (OK)" : "未放行 (预计会失败)");

    cnwow_proc_t procs[16];
    int n = cnwow_find_wow_procs(procs, 16);
    if (n <= 0) {
        printf("未检测到运行中的 World of Warcraft 进程。请先启动游戏到登录/选人界面后再运行。\n");
        return 1;
    }

    cnwow_proc_t *p = &procs[0];
    printf("目标进程: PID=%d [%s]\n  路径: %s\n", p->pid, cnwow_flavor_name(p->flavor), p->path);

    cnwow_binary_info_t bin;
    char err[256] = {0};
    if (!cnwow_inspect_binary(p->path, &bin, err, sizeof(err))) {
        printf("二进制静态分析失败: %s\n", err);
        return 1;
    }
    printf("UUID: %s | overrideArchive 字符串 RVA: 0x%llX\n",
           bin.uuid_str, (unsigned long long)bin.override_str_rva);

    /* Gate 1: task_for_pid + read ASLR base */
    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = cnwow_attach_task(p->pid, &task);
    if (kr != KERN_SUCCESS || task == MACH_PORT_NULL) {
        printf("[闸门 1 失败] task_for_pid(%d) 返回 kr=%d (%s)\n",
               p->pid, kr, mach_error_string(kr));
        return 2;
    }
    printf("[闸门 1 通过] task_for_pid(%d) 成功! task=0x%x\n", p->pid, task);

    uint64_t base = 0;
    char method[64] = {0};
    if (!cnwow_get_main_base(task, &base, method, sizeof(method))) {
        printf("[失败] 无法解析进程 __TEXT ASLR 基址\n");
        mach_port_deallocate(mach_task_self(), task);
        return 3;
    }
    printf("[基址获取] __TEXT base = 0x%llX (via %s)\n", (unsigned long long)base, method);

    /* Verify overrideArchive string in target process memory */
    char str_check[64] = {0};
    if (cnwow_vm_read(task, base + bin.override_str_rva, str_check, sizeof(str_check) - 1)) {
        printf("[内存读验] base+0x%llX 处字符串 = \"%s\"\n",
               (unsigned long long)bin.override_str_rva, str_check);
    } else {
        printf("[警告] 读取目标字符串内存失败\n");
    }

    /* Gate 2: auto-calibrate overrideArchive default-value RVA */
    printf("\n正在自动校准 overrideArchive 默认值偏移 (扫描 %.1f MB 解密代码段)...\n",
           (double)bin.text_sect_size / (1024.0 * 1024.0));
    cnwow_calibration_t cal;
    if (cnwow_auto_calibrate(task, base, &bin, &cal)) {
        printf("[闸门 2 自动校准成功!]\n");
        printf("  ARM64 RET 计数:     %u (__text 已解密)\n", cal.ret_count);
        printf("  字符串引用 RVA:     0x%llX\n", (unsigned long long)cal.str_ref_rva);
        printf("  __cxa_guard RVA:    0x%llX\n", (unsigned long long)cal.guard_rva);
        printf("  CVarBool 对象 RVA:  0x%llX\n", (unsigned long long)cal.obj_rva);
        printf("  构造函数 RVA:       0x%llX (field offset = +0x%X)\n",
               (unsigned long long)cal.ctor_rva, cal.field_offset);
        printf("  >>> 反和谐目标 RVA: 0x%llX <<<\n", (unsigned long long)cal.uncensor_rva);
        printf("  CVar* 指针 RVA:     0x%llX\n", (unsigned long long)cal.cvar_ptr_rva);
        char def_byte_str[32] = {0};
        format_default_byte_str(&cal, def_byte_str, sizeof(def_byte_str));
        printf("  当前默认值字节:     %s\n", def_byte_str);
        printf("  当前 CVar 运行值:   %d\n", cal.cur_cvar_val);
        mach_port_deallocate(mach_task_self(), task);
        return 0;
    }

    printf("[自动校准未命中] %s\n", cal.error);
    mach_port_deallocate(mach_task_self(), task);
    return 4;
}

typedef struct {
    pid_t pid;
    uint64_t start_time_us;
} pin_seen_t;

typedef struct {
    pin_seen_t entries[32];
    int count;
} pin_tracker_t;

static void pin_tracker_prune(pin_tracker_t *tr, const cnwow_proc_t *cur, int n) {
    if (!tr || n < 0) return; /* preserve tracker on transient sysctl failure */
    int w = 0;
    for (int i = 0; i < tr->count; i++) {
        bool alive = false;
        for (int j = 0; j < n; j++) {
            if (tr->entries[i].pid == cur[j].pid &&
                tr->entries[i].start_time_us == cur[j].start_time_us) {
                alive = true;
                break;
            }
        }
        if (alive) {
            if (w != i) tr->entries[w] = tr->entries[i];
            w++;
        }
    }
    tr->count = w;
}

static bool pin_tracker_contains(const pin_tracker_t *tr, pid_t pid, uint64_t start_time_us) {
    for (int i = 0; i < tr->count; i++) {
        if (tr->entries[i].pid == pid && tr->entries[i].start_time_us == start_time_us) {
            return true;
        }
    }
    return false;
}

static void pin_tracker_record(pin_tracker_t *tr, pid_t pid, uint64_t start_time_us) {
    if (pin_tracker_contains(tr, pid, start_time_us)) return;
    if (tr->count < 32) {
        tr->entries[tr->count].pid = pid;
        tr->entries[tr->count].start_time_us = start_time_us;
        tr->count++;
    }
}

static bool pin_tracker_seed_initial(pin_tracker_t *tr, const cnwow_proc_t *initial, int n_init) {
    if (!tr || n_init < 0) return false;
    memset(tr, 0, sizeof(*tr));
    for (int i = 0; i < n_init; i++) {
        pin_tracker_record(tr, initial[i].pid, initial[i].start_time_us);
    }
    return true;
}

static int cmd_pin(const char *rva_str, uint64_t cvar_ptr_rva, uint32_t duration_ms, bool once) {
    if (geteuid() != 0) {
        printf("错误: 请使用 sudo 运行 pin\n");
        return 1;
    }
    uint64_t rva = strtoull(rva_str, NULL, 16);
    if (rva == 0) {
        printf("错误: 无效的十六进制 RVA: %s\n", rva_str);
        return 1;
    }

    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);

    /* Record already-running PIDs (with start_time_us) so we wait for a fresh game launch */
    cnwow_proc_t initial[16];
    int n_init = cnwow_find_wow_procs(initial, 16);
    pin_tracker_t tracker;
    if (!pin_tracker_seed_initial(&tracker, initial, n_init)) {
        printf("错误: 初始进程枚举失败，无法确认已运行 WoW 进程，已安全退出\n");
        return 2;
    }
    if (n_init > 0) {
        printf("注意: 当前已有 %d 个运行中的 WoW 进程，将忽略旧进程，等待新启动的游戏进程...\n", n_init);
    }

    printf("=== 反和谐盲写监视已启动 ===\n");
    printf("目标 RVA: 0x%llX | 校验 CVar* RVA: 0x%llX | 持续窗口: %u ms\n",
           (unsigned long long)rva, (unsigned long long)cvar_ptr_rva, duration_ms);
    printf("等待新游戏进程启动...\n");
    fflush(stdout);

    while (!g_stop) {
        cnwow_proc_t cur[16];
        int n = cnwow_find_wow_procs(cur, 16);
        if (n < 0) {
            usleep(5000);
            continue;
        }
        pin_tracker_prune(&tracker, cur, n);
        for (int i = 0; i < n; i++) {
            if (!pin_tracker_contains(&tracker, cur[i].pid, cur[i].start_time_us)) {
                pin_tracker_record(&tracker, cur[i].pid, cur[i].start_time_us);
                printf("\n[捕获新进程] PID=%d [%s] %s\n",
                       cur[i].pid, cnwow_flavor_name(cur[i].flavor), cur[i].path);
                fflush(stdout);

                cnwow_binary_info_t bin;
                char err[256] = {0};
                if (!cnwow_inspect_binary(cur[i].path, &bin, err, sizeof(err))) {
                    printf("  [错误] 二进制解析失败: %s\n", err);
                    continue;
                }
                cnwow_pin_report_t rep;
                if (cnwow_pin_uncensor(cur[i].pid, &bin, rva, cvar_ptr_rva, duration_ms, &rep)) {
                    printf("  [成功] mode=%s base=0x%llX target=0x%llX\n",
                           rep.used_remap ? "mach_vm_remap共享直写" : "mach_vm_write回退",
                           (unsigned long long)rep.base, (unsigned long long)rep.target_addr);
                    printf("         拦截非零=%llu 次, CVar就绪=%llu ms, 总耗时=%llu ms, 写操作=%llu 次\n",
                           (unsigned long long)rep.saw_nonzero_cnt,
                           (unsigned long long)rep.cvar_init_ms,
                           (unsigned long long)rep.elapsed_ms,
                           (unsigned long long)rep.writes_ok);
                    printf("         初始值=%u, 结束默认值=%u, 结束后 CVar 运行值=%d\n",
                           (unsigned)rep.first_seen_val,
                           (unsigned)rep.last_seen_val,
                           rep.cvar_val_after);
                } else {
                    printf("  [失败] %s\n", rep.error);
                }
                fflush(stdout);
                if (once) return rep.ok ? 0 : 2;
            }
        }
        usleep(5000); /* 5ms poll */
    }
    printf("\n已退出监视。\n");
    return 0;
}

static int cmd_dump(int argc, char **argv) {
    if (geteuid() != 0) {
        printf("错误: 请使用 sudo 运行 dump\n");
        return 1;
    }
    cnwow_proc_t procs[16];
    int n = cnwow_find_wow_procs(procs, 16);
    if (n <= 0) {
        printf("未检测到运行中的 World of Warcraft 进程。\n");
        return 1;
    }
    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = cnwow_attach_task(procs[0].pid, &task);
    if (kr != KERN_SUCCESS || task == MACH_PORT_NULL) {
        printf("task_for_pid(%d) 失败: %s\n", procs[0].pid, mach_error_string(kr));
        return 2;
    }
    uint64_t base = 0;
    char method[64] = {0};
    if (!cnwow_get_main_base(task, &base, method, sizeof(method))) {
        printf("无法获取基址\n");
        mach_port_deallocate(mach_task_self(), task);
        return 3;
    }
    printf("PID=%d base=0x%llX\n", procs[0].pid, (unsigned long long)base);
    for (int a = 2; a < argc; a++) {
        char *colon = strchr(argv[a], ':');
        if (!colon) continue;
        uint64_t rva = strtoull(argv[a], NULL, 16);
        size_t len = (size_t)strtoull(colon + 1, NULL, 0);
        if (len == 0 || len > 4096) continue;
        uint8_t buf[4096];
        printf("\n=== DUMP RVA 0x%llX (%zu bytes) ===\n", (unsigned long long)rva, len);
        if (!cnwow_vm_read(task, base + rva, buf, len)) {
            printf("  读取失败\n");
            continue;
        }
        for (size_t i = 0; i < len; i += 16) {
            printf("  0x%08llX:", (unsigned long long)(rva + i));
            for (size_t j = 0; j < 16 && i + j < len; j += 4) {
                uint32_t w = 0;
                memcpy(&w, buf + i + j, (i + j + 4 <= len) ? 4 : (len - i - j));
                printf(" %08x", w);
            }
            printf("\n");
        }
    }
    mach_port_deallocate(mach_task_self(), task);
    return 0;
}

static void dump_insns(mach_port_t task, uint64_t base, uint64_t rva, int count, uint64_t mark_rva) {
    uint32_t buf[128];
    if (count > 128) count = 128;
    if (!cnwow_vm_read(task, base + rva, buf, (size_t)count * 4)) {
        printf("  读取 0x%llX 失败\n", (unsigned long long)rva);
        return;
    }
    for (int i = 0; i < count; i++) {
        uint64_t pc = rva + (uint64_t)i * 4;
        printf("  %s0x%08llX: %08x\n", pc == mark_rva ? ">>" : "  ", (unsigned long long)pc, buf[i]);
    }
}

/* refdump: read-only dump of ARM64 instructions around overrideArchive references + nearby BL targets */
static int cmd_refdump(void) {
    if (geteuid() != 0) {
        printf("错误: 请使用 sudo 运行 refdump\n");
        return 1;
    }
    cnwow_proc_t procs[16];
    int n = cnwow_find_wow_procs(procs, 16);
    if (n <= 0) {
        printf("未检测到运行中的 World of Warcraft 进程。\n");
        return 1;
    }
    cnwow_proc_t *p = &procs[0];
    cnwow_binary_info_t bin;
    char err[256] = {0};
    if (!cnwow_inspect_binary(p->path, &bin, err, sizeof(err))) {
        printf("二进制静态分析失败: %s\n", err);
        return 1;
    }
    printf("PID=%d [%s] UUID=%s\n", p->pid, cnwow_flavor_name(p->flavor), bin.uuid_str);
    printf("str_rva=0x%llX text=0x%llX+0x%llX data=0x%llX-0x%llX\n",
           (unsigned long long)bin.override_str_rva,
           (unsigned long long)bin.text_sect_rva, (unsigned long long)bin.text_sect_size,
           (unsigned long long)bin.data_rva_start, (unsigned long long)bin.data_rva_end);

    mach_port_t task = MACH_PORT_NULL;
    kern_return_t kr = cnwow_attach_task(p->pid, &task);
    if (kr != KERN_SUCCESS || task == MACH_PORT_NULL) {
        printf("task_for_pid(%d) 失败: %s\n", p->pid, mach_error_string(kr));
        return 2;
    }
    uint64_t base = 0;
    char method[64] = {0};
    if (!cnwow_get_main_base(task, &base, method, sizeof(method))) {
        printf("无法获取基址\n");
        mach_port_deallocate(mach_task_self(), task);
        return 3;
    }
    printf("base=0x%llX (%s)\n", (unsigned long long)base, method);

    cnwow_str_ref_t refs[16];
    uint32_t rets = 0;
    int nrefs = cnwow_find_override_archive_refs(task, base, &bin, refs, 16, &rets);
    printf("RET=%u refs=%d\n", rets, nrefs);
    for (int r = 0; r < nrefs; r++) {
        uint64_t ref = refs[r].ref_rva;
        uint64_t start = (ref >= bin.text_sect_rva + 64 * 4) ? (ref - 64 * 4) : bin.text_sect_rva;
        printf("\n=== REF %d adrp=0x%llX add=0x%llX reg=x%d ===\n", r,
               (unsigned long long)ref, (unsigned long long)refs[r].add_rva, refs[r].reg);
        dump_insns(task, base, start, 128, ref);
        uint32_t win[128];
        if (!cnwow_vm_read(task, base + start, win, sizeof(win))) continue;
        int shown = 0;
        for (int i = 0; i < 128 && shown < 4; i++) {
            uint64_t pc = start + (uint64_t)i * 4;
            if (pc <= ref || (win[i] & 0xfc000000u) != 0x94000000u) continue;
            int32_t imm26 = (int32_t)(win[i] & 0x03ffffffu);
            if (imm26 & 0x02000000) imm26 |= (int32_t)0xfc000000u;
            uint64_t tgt = pc + ((uint64_t)(int64_t)imm26 << 2);
            printf("\n--- BL @0x%llX -> 0x%llX ---\n", (unsigned long long)pc, (unsigned long long)tgt);
            dump_insns(task, base, tgt, 48, 0);
            shown++;
        }
    }
    mach_port_deallocate(mach_task_self(), task);
    return 0;
}

#ifndef CNWOW_PROBE_TEST
int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        return cmd_status();
    }
    if (strcmp(argv[1], "calibrate") == 0) {
        return cmd_calibrate();
    }
    if (strcmp(argv[1], "refdump") == 0) {
        return cmd_refdump();
    }
    if (strcmp(argv[1], "dump") == 0) {
        return cmd_dump(argc, argv);
    }
    if (strcmp(argv[1], "pin") == 0 || strcmp(argv[1], "pin-once") == 0) {
        if (argc < 3) {
            printf("用法: sudo %s %s <rva_hex> [cvar_ptr_rva_hex] [duration_ms]\n", argv[0], argv[1]);
            return 1;
        }
        uint64_t cvar_ptr = (argc >= 4) ? strtoull(argv[3], NULL, 16) : 0;
        uint32_t dur = (argc >= 5) ? (uint32_t)strtoul(argv[4], NULL, 10) : 3000u;
        return cmd_pin(argv[2], cvar_ptr, dur, strcmp(argv[1], "pin-once") == 0);
    }
    printf("用法:\n");
    printf("  %s status                    检查 SIP、战网与本地游戏二进制信息\n", argv[0]);
    printf("  sudo %s calibrate            附加运行中 WoW，验证闸门 1 并定位 overrideArchive 偏移\n", argv[0]);
    printf("  sudo %s refdump              导出 overrideArchive 引用附近的 ARM64 指令（诊断用）\n", argv[0]);
    printf("  sudo %s dump <rva:len> ...   读取运行中 WoW 指定 RVA 内存 (十六进制)\n", argv[0]);
    printf("  sudo %s pin <rva_hex> [cvar_ptr_rva_hex] [ms] 监视新启动的 WoW 并执行反和谐盲写测试\n", argv[0]);
    return 1;
}
#endif /* CNWOW_PROBE_TEST */
