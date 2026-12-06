# CN-WoW Patcher for macOS

国服《魔兽世界》**macOS（Apple Silicon `arm64`）** 原生修复工具：解除模型和谐、恢复正式服 12.0 载入界面。采用 Swift / AppKit 原生界面 + 纯 C Mach VM 核心引擎，零第三方依赖，只改运行内存、绝不修改或重签名暴雪官方客户端文件。参考自 Windows 原版 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher)。

## 已适配客户端

| 客户端 | 已实测版本 | 目录 | 产品 ID | 支持功能 |
|---|---|---|---|---|
| 正式服 | `12.1.7.71319` | `_retail_` | `wow` | 反和谐 + 12.0 载入界面修复（含混乱模式） |
| 无限服（魔兽 Forever） | `1.60.1.71309` | `_forever_` | `wowf` | 反和谐 |

* **暂未适配 / 未实测**：经典旧世（`_classic_era_`）、周年服（`_anniversary_`）、时光服（`_classic_titan_`）、熊猫人怀旧（`_classic_`）——目前仅针对并实测了**正式服与无限服**，其余怀旧系客户端未在 Mac 真机验证，暂不保证可用。
* **硬件与系统**：仅支持 Apple Silicon Mac（M1 / M2 / M3 / M4 / M5 及后续全系 `arm64`，**macOS 14.0+**；不支持 Intel Mac）。
* **区域判定**：当前版本和谐与否**只按登录的服务器决定，与客户端语言（简中 / 繁中 / 英文）无关**。本工具统一按 `WTF/Config.wtf` 的 `SET portal "CN"` 识别国服：登国服（无论任何语言）完整处理；登美/欧/台服等外服（无论任何语言）全部跳过、绝不附加外服进程。

---

## 更新日志

* **v1.12.3**：增强自动校准与目录发现兼容性——新增 ARM64 寄存器传递追踪（兼容未来编译器把 `this`/默认值转存至 callee-saved 寄存器的 `CVarBool` 构造形态，含 `RET` 边界与 `WZR` 防误匹配保护，保留原规则回退）、新版本首次校准解密等待放宽至 30 秒；客户端自动发现补充扫描 `/Applications/<子目录>`（方便独立文件夹存放正式服/无限服）；开发探针 `cnwow-probe` 新增只读 `refdump` 诊断指令。
* **v1.12.2**：精简区域门控，统一按登录服务器（`SET portal "CN"`）判定、移除冗余的 `textLocale` 语言分支——无论简/繁/英客户端，登国服统一完整处理，登外服全部跳过且绝不附加外服进程。
* **v1.12.1**：正式服载入界面扫描升级为 ARM64 NEON SIMD + 4 核任务窃取分片池（单次 ~143ms 抢跑登录首屏，扫完 `munmap` 立即释放内存，常驻 RSS 降至 ~2.5 MB）；新增 2 分钟零系统调用登录续护、内置正式服 `12.1.7.71319` 偏移、后台 50 条内存环形日志回放、IPC 跨线程安全与界面状态同步修复。
* **v1.12.0**：macOS 原生化大升级——单次 `sysctl` 低功耗监控、LaunchServices + `Battle.net.config` 全盘/外置 SSD 客户端发现、固定 `/Library/PrivilegedHelperTools` 免密服务与版本更新检测、一键暂停开关与隐藏 Dock 仅菜单栏模式。

<details>
<summary>查看早期版本记录（v1.11.0 ～ v1.11.2）</summary>

* **v1.11.2**：改用 `NSWorkspace.shared.openApplication`（LaunchServices）以独立应用身份启动 `World of Warcraft.app`，修复点击 App 内「进入游戏」约 11 秒后触发 macOS TCC 崩溃 `SIGABRT` 的问题。
* **v1.11.1**：核心引擎升级为 `mach_vm_remap` 共享物理内存直写 + `CVar*` 双重拦截 + `Interactive` 调度优先级（连续压测 10/10 = 100% 命中）；加入单实例 PID 锁防止重复守护进程。
* **v1.11.0**：首个 macOS Apple Silicon 原生版本，功能对齐上游 `v1.11.0`。

</details>

---

## 快速上手（3 步完成安装与设置）

### 第 1 步：放开 macOS SIP 调试限制（仅需做一次，约 2 分钟）

暴雪官方 `World of Warcraft.app` 启用了 Hardened Runtime，macOS 默认会阻止任何外部程序（包括 `root`）读写其运行内存。使用前需在恢复模式**仅放开调试限制**（文件系统保护、内核扩展保护、系统签名卷等其余全部 SIP 防护均保持开启，随时可一键还原）：

1. 点击屏幕左上角苹果菜单 `` → **关机**（请彻底关机，不要选重启）。
2. 等屏幕完全黑屏后，**长按电源键 / Touch ID 键不松手**（约 5～10 秒），直到屏幕下方出现 **「正在载入启动选项」** 再松开。
3. 点击 **「选项」** → **「继续」**，选择你的管理员账号并输入开机密码。
4. 在顶部菜单栏点击 **「实用工具」→「终端」**，输入以下命令并回车：
   ```bash
   csrutil enable --without debug
   ```
5. 按提示输入 `y` 并输入管理员密码确认；执行完成后输入 `reboot` 回车重启回到系统。
6. **验证是否成功**：回到桌面后打开 macOS「终端」执行 `csrutil status`，看到 **`Debugging Restrictions: disabled`** 即表示设置成功。

---

### 第 2 步：下载、安装与放行 App

1. 前往本仓库 **[Releases](https://github.com/vecelli12/CNWoW-Patcher-Mac/releases/latest)** 页面，下载最新的 `CN-WoW-Patcher-Mac-v*-arm64.zip` 并双击解压。
2. 将解压出的 **`CN-WoW Patcher.app`** 拖入 **「应用程序（`/Applications`）」** 文件夹。
3. **如首次打开提示「已损坏，无法打开」或「无法验证开发者」**（个人开源编译未使用付费 Apple 开发者公证证书，macOS 会默认拦截浏览器下载的应用），打开「终端」执行以下两行命令即可放行：
   ```bash
   xattr -cr "/Applications/CN-WoW Patcher.app"
   codesign --force --deep --sign - "/Applications/CN-WoW Patcher.app"
   ```

---

### 第 3 步：启动授权与进入游戏

双击打开 `/Applications/CN-WoW Patcher.app`，确认左上角显示 **「SIP 调试：已放行」**（绿灯），随后任选以下一种运行方式：

* **方式 A（推荐）：安装免密后台服务**
  * 点击主界面右下角 **「安装免密服务」** 并输入一次 Mac 管理员密码。
  * 安装后开机自动在后台静默省电待命，**以后玩游戏甚至无需打开本 App 窗口**，直接从战网点「进入游戏」即可自动生效。
  * 后台服务固定安装于系统标准目录，之后移动或整理 `.app` 不影响运行。
* **方式 B：按需临时授权**
  * 不安装后台服务，每次打开 App 点击右上角 **「授权启动」** 输入密码，保持 App 运行即可（关闭主窗口会自动最小化到顶部菜单栏 `12` 图标继续工作，彻底退出时后台进程自动退出）。

**进入游戏（顺序很关键）**：
* 确保本工具（或免密后台服务）**已经在运行**，然后再从**战网**点击「进入游戏」，或直接点击 App 内的 **「▶ 进入游戏」**（两种方式效果完全一致，支持多开及外置硬盘/自定义安装目录）。
* 主界面状态变绿并显示 **`已生效`** 即成功；点击右下角 **「日志」** 可随时查看最近 50 条详细生效记录。

---

## 常见问题（FAQ）

* **Q1：日志显示反和谐已生效，为什么正式服我的亡灵角色还是没骨头？**
  * 正式服从 9.0 起为亡灵新增了外观选项 **「皮肤类型」（完整 / 腐朽 / 露骨）**，原本已建好的亡灵角色默认可能是「完整」皮肤。反和谐生效后，前往主城**理发店**或在**创建新角色**界面将「皮肤类型」切为 **「露骨」** 即可显示完整骨骼（无限服生效后会自动露骨）。
* **Q2：我已经开着游戏才打开本工具，为什么没有生效？**
  * 反和谐必须在客户端启动瞬间拦截 `overrideArchive` 注册，若游戏已在运行，退出并重新启动一次游戏即可。
* **Q3：正式服或无限服小版本更新后失效了怎么办？**
  * 无需手动修改配置文件。游戏更新后正常启动一次，后台会自动扫描解密后的内存并推导新版本偏移写入缓存，待日志提示校准成功后**重启一次游戏**即恢复零延迟生效。
* **Q4：以后发布新版 Patcher 时如何升级？**
  * 下载新版 `.app` 覆盖到 `/Applications` 并打开；如果之前装过免密服务，界面会自动提示 **「后台服务待更新」**，点击右下角 **「更新后台服务」** 输一次密码即可一键同步升级。
* **Q5：如何临时暂停、彻底卸载或还原 SIP？**
  * **临时暂停**：关闭主界面或顶部菜单栏里的 **「反和谐」开关**，后续新启动的游戏将保持原版，无需卸载服务。
  * **彻底卸载**：先在 App 内点击 **「卸载免密服务」** 清理后台守护进程，再将 `/Applications/CN-WoW Patcher.app` 拖入废纸篓即可。
  * **还原出厂 SIP**：按第 1 步方式进入恢复模式终端，执行 `csrutil enable` 后输入 `reboot` 重启即可 100% 恢复。

---

## 核心特性与实现原理

* **零竞速反和谐 + 2 分钟登录续护**
  * 客户端启动约 759ms 时会强制将 `overrideArchive` 默认值写为 `1`。本工具通过三档自适应低功耗进程监控（战网未开 `500ms` 省电 / 战网运行 `40ms` 待命 / 点击启动 `15ms` 突发，单次 `sysctl` 复用缓冲区零分配）在启动瞬间捕获进程，利用 **`mach_vm_remap` 共享物理内存直写 + `QOS_CLASS_USER_INTERACTIVE` P 核调度 + `CVar*` 双重拦截**，约 `0.8s` 内完成锁定并实读 `CVar` 运行值验证为 `0`。
  * 启动报绿后自动降级至 E 核 `QOS_CLASS_UTILITY`，以零系统调用方式每 `50ms` 轻守护至进程启动满 2 分钟（覆盖部分账号登录阶段重新注册 `overrideArchive` 的情况），满 2 分钟或游戏退出即刻释放所有映射与句柄。
* **正式服 12.0 载入界面修复（ARM64 NEON 加速，无限服自动跳过）**
  * 采用 **ARM64 NEON 16 字节 SIMD 向量过滤 + 4 核任务窃取分片池**（实测单次全堆扫描 ~143ms），修改 DB2 `Locale` 的 `ClientDisplayExpansion`（`6 → 11`），启动前 10 秒以 `150ms` 节奏抢跑登录首屏；运行时解析表就绪并复核补齐后即彻底停手，扫描缓冲使用 `mmap`/`munmap` 扫完即刻归还系统内存（常驻内存约 `2.5 MB`）。
  * 支持 **混乱模式**（每次启动随机 1.0–12.0 历代登录界面；右键复选框可固定任意版本，自动记忆配置）。
* **全自动偏移校准 + UUID 缓存**
  * 已内置正式服 `12.1.7.71319`（`RVA 0x63656B8`）与无限服 `1.60.1.71309`（`RVA 0x6326BD8`）的 `arm64` 实测偏移；命中 UUID 缓存时跳过 4MB `__cstring` 磁盘扫描。
  * 遇到新版本（新 Mach-O `LC_UUID`）时，自动扫描运行时解密后的 ARM64 `__TEXT,__text`，通过 `"overrideArchive"` 的 `ADRP + ADD` 引用与 `CVarBool` 构造函数自动推导偏移并缓存至 `root:wheel (0644)` 的 `/Library/Application Support/CN-WoW Patcher/offsets.tsv`。
  * **安全护栏**：写入前严格校验目标 RVA 必须位于 `__DATA` 可写段内，绝不触碰 `__TEXT` 代码段。
* **原生 macOS 体验**
  * 通过 macOS LaunchServices + `Battle.net.config` 自动发现任意目录及外置 SSD 上的客户端路径。
  * 顶部菜单栏常驻图标，支持直接「进入游戏」、一键暂停/启用开关、**「隐藏 Dock 图标（仅菜单栏运行）」**，以及**后台最近 50 条内存环形日志缓存**（不写磁盘，随时打开「日志」即可回看）。

---

## 从源码本地编译

需要已安装 Xcode Command Line Tools（`xcode-select --install`）：

```bash
git clone https://github.com/vecelli12/CNWoW-Patcher-Mac.git
cd CNWoW-Patcher-Mac
make app
rm -rf "/Applications/CN-WoW Patcher.app"
ditto "build/CN-WoW Patcher.app" "/Applications/CN-WoW Patcher.app"
```

---

## 项目结构

```text
CNWoW-Patcher-Mac/
├── core/
│   ├── mach_patcher.h        # Mach VM 核心引擎公共接口
│   └── mach_patcher.c        # 进程发现、Mach-O 解析、ARM64 自动校准、共享内存直写与登录续护、NEON 载入界面扫描
├── helper/
│   └── cnwow_helper.c        # root 权限常驻/按需守护进程（Unix Socket IPC、50 条环形日志、UUID 偏移缓存）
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

* **致谢**：
  * 核心反和谐思路、载入界面 DB2 内存签名与界面风格均参考自 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher)。
  * 感谢社区开发者 [@TaiyuanHot](https://github.com/TaiyuanHot) 在 [PR #1](https://github.com/vecelli12/CNWoW-Patcher-Mac/pull/1) 中分享的新版 ARM64 `CVarBool` 构造特征、`/Applications` 子目录场景与 `refdump` 诊断思路（本仓库定位仅维护正式服与无限服，本项目采用 MIT 协议，欢迎社区基于源码维护怀旧服等其他分支）。
* **免责声明**：本工具仅修改游戏进程数据段/堆区中的显示配置，不修改代码段与磁盘文件，也不提供任何影响游戏平衡的功能；但修改运行中游戏内存仍存在触发暴雪反作弊检测（Warden）的理论风险，请自行评估并承担使用风险。
