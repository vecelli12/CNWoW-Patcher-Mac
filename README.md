# CN-WoW Patcher for macOS

《魔兽世界》国服客户端 **macOS (Apple Silicon `arm64`)** 原生反和谐与载入界面修复工具，灵感与功能完全对齐 Windows 原版 [adavak/CNWoW_Patcher v1.11.0](https://github.com/adavak/CNWoW_Patcher/tree/v1.11.0)。

采用 **Swift / AppKit 原生界面 + 纯 C Mach VM 核心引擎**双层分离架构，零第三方依赖，**绝不修改或重签名暴雪官方客户端文件**。

---

## 核心功能

* **反和谐（魔兽 Forever `_forever_` & 正式服 `_retail_`）**
  * 新版国服客户端启动约 759ms 时会把 `overrideArchive` 默认值字节强制写为 `1`（导致传统改 `Config.wtf` / `/console` 失效）。
  * 本工具在游戏进程启动瞬间（自适应 500ms 省电 / 15ms 高速轮询捕获）通过 **`mach_vm_remap` 共享物理内存直写 + `QOS_CLASS_USER_INTERACTIVE` P 核调度 + `CVar*` 双重拦截**，以纳秒级响应拦截游戏写入 `1` 的瞬间并立刻压回 `0`，同时实时读取 `CVar` 运行值验证生效（连续压测 100% 命中，单次锁定仅耗时 ~0.6～0.8 秒，冷启动最长支持 8 秒动态等待）。
* **更新日志**
  * **v1.12.2（服务器区域门控精简）**：
    * **统一按登录服务器判定，不再区分客户端语言**：移除了冗余的 `textLocale` 语言判断与外服简体分支——只要登录国服（`SET portal "CN"`），无论简中、繁中还是英文客户端均完整执行反和谐与正式服 12.0 载入界面修复；登录外服（美/欧/台服等，无论什么语言）全部跳过，彻底不附加也不扫描外服进程。
  * **v1.12.1（对齐原版 v1.17 核心策略 + 正式服深度优化与稳定性修复）**：
    * **2 分钟极低功耗登录续护**：反和谐在启动 0.8s 内完成共享内存直写锁定并立刻报绿生效后，继续以 `QOS_CLASS_UTILITY` 零系统调用方式每 50ms 轻守护至进程启动满 2 分钟，防止部分账号在登录阶段重新注册 `overrideArchive`；满 2 分钟或游戏退出即刻释放句柄与内存映射。
    * **区域门控**：自动读取客户端 `WTF/Config.wtf`，按 `SET portal "CN"` 识别国服客户端，避免误介入非国服进程。
    * **正式服载入界面扫描重构（ARM64 NEON 加速 + 抢跑登录首屏）**：扫描引擎升级为 ARM64 NEON 16 字节 SIMD 向量过滤 + 4 核任务窃取分片池，扫堆速度提升一个数量级，启动前 10 秒以 150ms 节奏抢在登录首屏选图前完成修正；区分「原始副本」与「运行时解析表」，就绪后复核一次即彻底停手（同时支持最长 2 分钟冷启动窗口）；修复混乱模式 `7.0` 无限扫堆、`7.0` 彩蛋与跨块边界问题；扫堆缓冲改用 `mmap`/`munmap` 扫完即归还系统内存（常驻内存从 ~16.5 MB 降至 ~2.6 MB）。
    * **内置正式服实测偏移 + 启动加速**：新增内置正式服 `12.1.7.71319`（`arm64`）实测偏移（`RVA 0x63656B8`），正式服与魔兽 Forever 双版本开箱零延迟生效；命中 UUID 缓存时跳过 4MB `__cstring` 磁盘扫描；进程追踪加入启动时间戳校验防止 PID 复用误判。
    * **待机功耗优化**：进程扫描复用缓冲区实现单次 `sysctl` 零分配查询，三档自适应轮询（点击启动 15ms 突发 / 战网运行 40ms / 战网关闭 500ms），战网常驻待机 CPU 降低一半以上。
    * **并发、日志回看与界面同步修复**：消除后台服务 IPC 跨线程 `close(fd)` 竞态与非阻塞 `recv(EAGAIN)` 误断连；后台新增最近 50 条内存环形日志缓存（不写磁盘，随时打开「日志」即可回看）；异步缓存本机 SIP 检测；持久化混乱模式选项并双向同步状态，正式服状态栏按真实扫描结果准确展示。
  * **v1.12.0（macOS 原生化大升级）**：
    * **极低功耗进程监控**：用单次 `sysctl(KERN_PROC_ALL)` 过滤取代全量 `proc_pidpath` 遍历（系统调用减少 99%+），并支持两档自适应频率（战网未运行时 500ms 省电待机，战网运行或点击启动时自动切 15ms 高速档）。
    * **全盘/全版本自动发现**：通过 macOS LaunchServices + `Battle.net.config` 自动识别装在任意目录或外置 SSD 上的魔兽客户端（`_forever_` / `_retail_` / `_classic_` / `_classic_era_` / `_classic_titan_` / `_anniversary_`），自动读取 `.flavor.info`。
    * **更安全的系统规范**：偏移缓存迁至 `root:wheel (0644)` 的 `/Library/Application Support/CN-WoW Patcher/offsets.tsv`；免密后台服务固定安装至 `/Library/PrivilegedHelperTools/com.cnwow.patcher.helper`，移动 `.app` 位置不再失效，且支持版本不一致检测与一键更新。
    * **Mac 原生交互**：新增主界面与菜单栏同步的**反和谐一键暂停/启用开关**（无需卸载后台服务），支持菜单栏直接「进入游戏」及**「隐藏 Dock 图标（仅菜单栏运行）」**模式。
  * **v1.11.2**：修复点击 App 内「进入游戏」按钮启动魔兽约 11 秒后触发 macOS 隐私框架（TCC 麦克风权限责任进程）崩溃 `SIGABRT` 的问题——改用 `NSWorkspace.shared.openApplication`（LaunchServices）以独立应用身份拉起 `World of Warcraft.app`，与战网启动行为完全一致。
  * **v1.11.1**：核心引擎升级为 `mach_vm_remap` 共享物理内存直写 + `CVar*` 双重拦截 + `Interactive` 调度优先级，解决后台服务偶发未命中问题（实测命中率 10/10 = 100%）；修复切换免密服务时可能出现双 `cnwow-helper` 实例的问题。
  * **v1.11.0**：首个 macOS Apple Silicon 原生版本，完整对齐上游 `v1.11.0`。
* **自动偏移校准 + UUID 缓存（兼容未来小更新）**
  * 已内置魔兽 Forever `1.60.1.71309`（`RVA 0x6326BD8`）与正式服 `12.1.7.71319`（`RVA 0x63656B8`）的 `arm64` 实测偏移，开箱零延迟生效。
  * 遇到新版本（新 Mach-O `LC_UUID`）时，自动扫描运行时解密后的 ARM64 `__TEXT,__text`，通过 `"overrideArchive"` 字符串的 `ADRP + ADD` 引用与 `CVarBool` 构造函数自动推导新版本偏移并缓存到 `/Library/Application Support/CN-WoW Patcher/offsets.tsv`。
  * **安全护栏**：写入前严格校验目标 RVA 必须位于 `__DATA` 可写段内，绝不触碰 `__TEXT` 代码段。
* **载入界面修复（仅正式服 `_retail_`，魔兽 Forever 自动跳过）**
  * 扫描私有可写堆内存修改 DB2 `Locale` 的 `ClientDisplayExpansion`（`6 → 11`，解除国服 7.0 军团载入界面锁定）。
  * 支持**混乱模式**（每次启动随机 1.0–12.0 历代登录界面；右键复选框可固定任意版本）。
* **原生 macOS 体验**
  * 顶部菜单栏常驻图标，关闭主窗口自动隐藏后台运行，支持多开独立处理。
  * 一键切换 **「免密后台服务」**（LaunchDaemon）：开启后双击 App 无需每次输密码，甚至不开主界面直接从战网进游戏也能后台自动生效。

---

## 系统前提（必读）

* **硬件与系统**：Apple Silicon Mac（M1 / M2 / M3 / M4 / M5 及后续全系 `arm64` 芯片，macOS 14.0+）。
* **SIP 调试限制**：暴雪官方 `World of Warcraft.app` 启用了 Hardened Runtime（无 `get-task-allow`），macOS 默认会阻止任何外部程序（包括 `root`）对其调用 `task_for_pid()`。因此使用前需在恢复模式**仅放开调试限制**（保留文件系统、内核扩展等其余全部 SIP 保护）：

### 恢复模式操作步骤（约 2 分钟）

1. 点左上角苹果菜单 → **关机**。
2. **长按电源键 / Touch ID 键不松手**，直到屏幕出现 **“正在载入启动选项”** 再松开。
3. 点击 **“选项”** → **“继续”** → 选择管理员账号并输入密码。
4. 顶部菜单栏点击 **“实用工具” → “终端”**，执行：
   ```bash
   csrutil enable --without debug
   ```
5. 执行完成后输入 `reboot` 回车重启回到系统。

> **如何随时还原出厂 SIP？** 再次进入恢复模式终端执行 `csrutil enable` 并重启即可 100% 恢复。

---

## 安装与使用

### 方式一：下载预编译版本（Releases）

1. 前往本仓库 **Releases** 页面下载 `CN-WoW-Patcher-Mac-*-arm64.zip` 并解压。
2. 将 `CN-WoW Patcher.app` 拖入「应用程序（`/Applications`）」文件夹。
3. **如遇“已损坏 / 无法验证开发者 / 双击打不开”**（由于未使用付费 Apple Developer 证书公证），在终端执行：
   ```bash
   xattr -cr "/Applications/CN-WoW Patcher.app"
   codesign --force --deep --sign - "/Applications/CN-WoW Patcher.app"
   ```
4. 双击打开 `CN-WoW Patcher.app`：
   * 首次打开会弹出系统密码框以启动底层核心服务（若希望以后免输密码，可点击右下角 **「安装免密服务」**）。
   * 保持程序运行（或已装免密后台服务），从**战网**或点击 App 内 **「▶ 进入游戏」** 启动游戏即可；状态栏变绿并显示 `已生效` 即成功。

### 方式二：从源码本地编译

需要已安装 Xcode Command Line Tools（`xcode-select --install`）：

```bash
git clone https://github.com/vecelli12/CNWoW-Patcher-Mac.git
cd CNWoW-Patcher-Mac
make app
cp -R "build/CN-WoW Patcher.app" "/Applications/CN-WoW Patcher.app"
```

---

## 项目结构

```text
CNWoW-Patcher-Mac/
├── core/
│   ├── mach_patcher.h        # Mach VM 核心引擎公共接口
│   └── mach_patcher.c        # 进程发现、Mach-O 解析、ARM64 自动偏移校准、反和谐盲写、正式服载入界面扫描
├── helper/
│   └── cnwow_helper.c        # root 权限常驻/按需守护进程（Unix Socket IPC + UUID 偏移缓存）
├── cli/
│   └── cnwow_probe.c         # 命令行诊断、校准与验证探针（status / calibrate / dump / pin）
├── app/
│   └── main.swift            # 原生 Swift / AppKit 暗色界面与菜单栏托盘
├── scripts/
│   ├── build_app.sh          # 编译、生成图标、打包 .app 与本地签名脚本
│   └── make_icon.swift       # 原生 CoreGraphics 图标生成器
├── .github/workflows/
│   └── release.yml           # Apple Silicon (macos-15) 自动编译与 Release 发布
├── Makefile
├── LICENSE
└── README.md
```

---

## 致谢与免责声明

* **致谢**：核心反和谐思路、载入界面 DB2 内存签名与界面风格均参考自 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher)。
* **免责声明**：本工具仅修改游戏进程数据段/堆区中的显示配置，不修改代码段与磁盘文件，也不提供任何影响游戏平衡的功能；但修改运行中游戏内存仍存在触发暴雪反作弊检测（Warden）的理论风险，请自行评估并承担使用风险。
