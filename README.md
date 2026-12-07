# CN WoW Uncensor Patch for macOS（魔兽反和谐补丁苹果版）

国服《魔兽世界》**Apple Silicon（M 芯片）Mac** 原生修复工具：解除模型和谐、恢复正式服 12.0 载入界面。采用 macOS 原生界面与纯 C 底层引擎，零第三方依赖，仅在运行内存中生效，**绝不修改或重签名暴雪官方客户端文件**。

## 致谢

* 核心反和谐思路、载入界面 DB2 内存签名与界面风格均参考自 Windows 原版 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher)。
* 感谢社区开发者 [@TaiyuanHot](https://github.com/TaiyuanHot) 在 [PR #1](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/pull/1) 中分享的新版 ARM64 `CVarBool` 构造特征、`/Applications` 子目录场景与 `refdump` 诊断思路（本仓库定位仅维护正式服与无限服，本项目采用 MIT 协议，欢迎社区基于源码维护怀旧服等其他分支）。

## 已适配客户端

| 客户端 | 已实测版本 | 目录 | 产品 ID | 支持功能 |
|---|---|---|---|---|
| 正式服 | `12.1.7.71319` | `_retail_` | `wow` | 反和谐 + 12.0 载入界面修复 |
| 无限服（魔兽 Forever） | `1.60.1.71309` | `_forever_` | `wowf` | 反和谐 |

* **暂未适配 / 自动跳过**：经典旧世（`_classic_era_`）、周年服（`_anniversary_`）、时光服（`_classic_titan_`）、熊猫人怀旧（`_classic_`）——本工具在界面发现与后台服务均采用显式白名单，**默认仅处理正式服（`_retail_`）与无限服（`_forever_`）**；同时游玩其他怀旧系客户端时会自动安全跳过、绝不附加其进程，也不影响主界面状态显示。
* **硬件与系统要求**：仅支持 **Apple Silicon（M 芯片）Mac** 且 **macOS 14.0 及以上**，不支持 Intel Mac。
  * *不确定自己的芯片？* 点击屏幕左上角苹果菜单 ` → 关于本机`，看到芯片为 `Apple M1 / M2 / M3 / M4 / M5…` 即可使用；若显示 `Intel` 则不支持。
* **国服 / 外服自动识别**：和谐与否**只按当前登录的服务器决定，与游戏语言（简中 / 繁中 / 英文）无关**。本工具严格按客户端 `WTF/Config.wtf` 中明确存在 `SET portal "CN"` 才介入处理：登国服（任何语言）自动生效；登美/欧/台服等外服自动跳过、绝不附加外服进程；若全新安装尚未生成 `Config.wtf`（区服未知）也会安全跳过，登录一次国服并重启游戏即可自动生效。
* **测试与实机验证边界**：云端 GitHub Actions CI（`macos-15`）负责运行全套自动化测试、签名与 `minos=14.0` 打包门禁；因云端测试机未安装魔兽客户端，静态实读暴雪游戏主程序的两项检查按设计自动跳过。每次正式发版前，均会在 Apple Silicon 实机上完成本地全量 `make test`（含实读正式服/无限服原版二进制）以及双端进游戏实测，具体实测记录附于对应 GitHub Release 页面的「验证记录」；`macOS 14.0` 最低支持版本目前通过编译参数与 `minos=14.0` 门禁约束，尚未在 macOS 14 实体机单独实测。

---

## 更新日志

* **v2.1.2**：本次为可靠性收尾小版本，进一步收紧事务式升级/回滚的极端异常处理（反和谐与正式服 12.0 载入界面核心逻辑与 v2.1.1 一致）。
* **v2.1.1**：精简架构与图标焕新——
  * **彻底移除混乱模式与键盘彩蛋**：正式服载入界面固定恢复至 `12.0`，连带移除全机 `prefs.ini` 持久化、前后端双向偏好对账状态机、`MODE` 协议指令与 `whosyourdaddy` 键盘监听；前后端彻底收敛为单向数据流（Helper 单一数据源 → GUI 纯展示），`READY` / `STATE` 协议同步瘦身且向下兼容从 `v2.0.0` 一键升级。
  * **图标焕新为 `W`**：App 桌面/Dock 大图标与顶部菜单栏三态托盘图标均由 `12` 更新为更清晰、跨版本通用的 `W`；主窗口底部布局同步精简。
* **v2.0.0**：底层安全边界、稳定性与工程架构大升级（核心功能保持专注正式服与无限服；**从 `v1.12.5` 及更早版本升级请打开新版后点击一次「重装免密服务」**）——
  * **通道收敛与单账号隔离**：后台通信 Socket 迁至 root 专属 `/var/run/cnwow-patcher.sock` 并执行双向 `getpeereid` 校验（客户端仅信任 `uid == 0` 服务端）；单实例锁新增 `O_NONBLOCK | O_NOFOLLOW` 防软链接与 FIFO 阻塞；**按需模式（方式 B）实现完整单账号隔离**（Socket 归属授权用户 `0600`、仅筛选处理该 UID 的游戏与战网进程、不读写全机 `prefs.ini`）；彻底移除旧版 `/tmp`、`/Users/Shared` 及旧协议兼容路径。
  * **双门禁 Fail-Closed**：前后端统一仅检查 `World of Warcraft.app` **直接父目录**（防止祖先目录名误判），严格启用版本白名单（仅处理正式服 `_retail_` 与无限服 `_forever_`，自动跳过怀旧系绝不附加也不污染状态灯）与区服门禁（必须显式存在有效的 `SET portal "CN"`，缺失 `Config.wtf`、末行空值或缺右引号一律判为 `region_unknown` 安全跳过）。
  * **正式服冷启动 12.0 修复与状态诚实度**：重构正式服载入界面扫描收手状态机，未凑齐 2 处运行时表前持续以低延迟监听补充副本（凑齐后再经 `1.5s` 稳定复核停手，并输出精确 `(原始=..., 运行时=...)` 日志），彻底修复首次冷启动偶发错过第 3 处副本而落回 7.0 界面的问题；细化正式服写入失败（`write_failed`）与多开部分生效（`partial`）状态；常驻后台原子持久化混乱模式偏好，统一 `READY` 键值握手协议与 `ConnectionPhase` 状态机消除偏好覆写竞态。
  * **事务式升级、SHA-256 核验与自动回滚**：移除 `/tmp` 临时 plist 文件，改为由 `root` 直接在系统目录生成固定配置并 `plutil -lint`；构建期预签 `cnwow-helper` 并将 SHA-256 摘要嵌入主程序，安装与按需启动前强制校验摘要与 `codesign --verify --strict`（不再盲目重签）；新增界面防重入锁与 `/var/run/cnwow-patcher-maint.lock` 原子互斥锁；服务注册启动阶段失败自动还原旧二进制/旧配置并拉起旧服务，已注册但 5 秒握手超时则主窗口明确提示「服务未就绪」并提供重装/卸载恢复入口；所有产物执行 `minos=14.0` 门禁。
  * **底层健壮性与交互打磨**：瞬时 `sysctl` 错误保留进程快照、检查所有 `pthread_create`、非阻塞 `outbuf` + `select(wfds)` 排空、过长行丢弃与 EOF 冲刷、单包超 16 条命令分批完整消费不丢指令；偏移/偏好文件全链路原子写盘与 64 条缓存淘汰保留内置项；首次打开不自动弹管理员密码框、离线禁用反和谐开关、同名安装目录自动消歧并按规范路径记忆、动态退出菜单文案、日志窗口智能自动滚动、按需启动错误 stderr 捕获、无支持客户端时诚实提示。
  * **模块化重构与 CI 测试防线**：`app/` 拆分为 5 个独立模块、`helper/` 抽离 `instance_lock.h/.c`；内置 `make test`（C Core + Retail `write_failed` + Helper Release/ASan+UBSan/TSan + Swift 状态机/脚本事务回滚单测 + Shell 故障注入）并接入 GitHub Actions CI 与 Release 发布门禁。
* **v1.12.5**：收尾单实例锁生命周期与双开分端状态展示——卸载/更新免密服务前先轮询确认 `launchd` 服务已卸载且无存活 `root` helper 进程（未停止则报错中止，绝不破坏正在运行的实例），全链路不再删除 `/var/run/cnwow-patcher.pid` 以严格保持 `flock` 同 inode 不变量；后台 `STATE` 协议新增无限服（`fstate`）与正式服（`rstate`）独立状态字段，双开混合状态（如一端已验证、另一端需重启/外服跳过）精准分端展示，不再张冠李戴。

<details>
<summary>查看早期版本记录（v1.11.0 ～ v1.12.4）</summary>

* **v1.12.4**：加固后台服务单实例锁与界面状态诚实度——将 PID 锁文件迁至 root 专属 `/var/run/cnwow-patcher.pid` 并启用内核 `flock` 独占锁与 `O_NOFOLLOW` 防软链接保护，发 `SIGTERM` 前严格校验 `root UID + 进程启动时间 + proc_pidpath`，杜绝 PID 复用误杀无关进程；后台状态细分为 `active`（实读 `overrideArchive = 0` 已验证）与 `locked`（默认值已写入但未读回 CVar），前端诚实区分绿灯已验证与橙灯未验证，多开场景不再隐藏异常状态。
* **v1.12.3**：增强自动校准与目录发现兼容性——新增 ARM64 寄存器传递追踪（兼容未来编译器把 `this`/默认值转存至 callee-saved 寄存器的 `CVarBool` 构造形态，含 `RET` 边界与 `WZR` 防误匹配保护，保留原规则回退）、新版本首次校准解密等待放宽至 30 秒；客户端自动发现补充扫描 `/Applications/<子目录>`（方便独立文件夹存放正式服/无限服）；开发探针 `cnwow-probe` 新增只读 `refdump` 诊断指令。
* **v1.12.2**：精简区域门控，统一按登录服务器（`SET portal "CN"`）判定、移除冗余的 `textLocale` 语言分支——无论简/繁/英客户端，登国服统一完整处理，登外服全部跳过且绝不附加外服进程。
* **v1.12.1**：正式服载入界面扫描升级为 ARM64 NEON SIMD + 4 核任务窃取分片池（单次 ~143ms 抢跑登录首屏，扫完 `munmap` 立即释放内存，常驻 RSS 降至 ~2.5 MB）；新增 2 分钟零系统调用登录续护、内置正式服 `12.1.7.71319` 偏移、后台 50 条内存环形日志回放、IPC 跨线程安全与界面状态同步修复。
* **v1.12.0**：macOS 原生化大升级——单次 `sysctl` 低功耗监控、LaunchServices + `Battle.net.config` 全盘/外置 SSD 客户端发现、固定 `/Library/PrivilegedHelperTools` 免密服务与版本更新检测、一键暂停开关与隐藏 Dock 仅菜单栏模式。
* **v1.11.2**：改用 `NSWorkspace.shared.openApplication`（LaunchServices）以独立应用身份启动 `World of Warcraft.app`，修复点击 App 内「进入游戏」约 11 秒后触发 macOS TCC 崩溃 `SIGABRT` 的问题。
* **v1.11.1**：核心引擎升级为 `mach_vm_remap` 共享物理内存直写 + `CVar*` 双重拦截 + `Interactive` 调度优先级（连续压测 10/10 = 100% 命中）；加入单实例 PID 锁防止重复守护进程。
* **v1.11.0**：首个 macOS Apple Silicon 原生版本，功能对齐上游 `v1.11.0`。

</details>

---

## 快速上手（3 步完成安装与设置）

### 第 1 步：放开 macOS SIP 调试限制（仅需做一次，约 2 分钟）

暴雪官方 `World of Warcraft.app` 启用了 Hardened Runtime，macOS 默认会阻止任何外部程序（包括管理员）读写其运行内存。使用前需在恢复模式**仅放开调试限制**（文件系统保护、内核扩展保护、系统签名卷等其余全部 SIP 防护均保持开启，且随时可一键还原）：

> **💡 提示**：下面步骤需要**彻底关机**，关机后无法查看网页，建议先用**手机拍下第 4～5 步的命令**再操作。

1. 点击屏幕左上角苹果菜单 `` → **关机**（请彻底关机，不要选「重新启动」）。
2. 等屏幕完全黑屏几秒后，**长按电源键不松手**（约 5～10 秒；笔记本为键盘右上角 Touch ID / 电源键，Mac mini / Mac Studio 为机身电源键），直到屏幕下方出现 **「正在载入启动选项」** 再松开。
3. 点击 **「选项」** → **「继续」**，选择你的管理员账号并输入 **Mac 开机密码**。
4. 在屏幕顶部菜单栏点击 **「实用工具」→「终端」**，输入以下命令并按 **回车**：
   ```bash
   csrutil enable --without debug
   ```
5. **按屏幕提示分步确认（每一步输完都要按回车）**：
   * 出现确认提示（如 `Are you sure you want to continue? [y/n]:`）时，**只输入 `y`**，按 **回车**。
   * 若提示输入用户名（`Enter user name:`），输入你的 Mac 管理员账号名并按 **回车**；随后出现 `Password:` 提示时，输入你的 **Mac 开机密码** 并按 **回车**。
   * **⚠️ 注意**：在终端里输入密码时，**屏幕上不会显示任何字符或 `*` 号，光标也不会动**，这是 macOS 的正常安全机制，直接盲打完密码按回车即可。
   * 等待屏幕提示设置成功并重新回到命令输入行后，输入 `reboot` 并按 **回车**，电脑会自动重启回到桌面。
6. **验证是否成功**：完成后直接进入第 2～3 步，打开 App 看到左上角绿灯显示 **「SIP 调试：已放行」** 即表示成功（也可在桌面按 `Command + 空格` 搜 `终端` 并运行 `csrutil status`，看到 `Debugging Restrictions: disabled` 即可）。

---

### 第 2 步：下载、安装与放行 App

1. 前往本仓库 **[Releases](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/releases/latest)** 页面，在 `Assets` 列表中点击下载 **`CN-WoW-Patcher-Mac-v*-arm64.zip`**（⚠️ **不要**下载下方的 `Source code` 源码压缩包），下载后双击解压。
2. **先将解压出的 `CN-WoW Patcher.app` 拖入「应用程序（`/Applications`）」文件夹**（如果以前下载过旧版，请确认文件夹里的名称是 `CN-WoW Patcher.app`，而不是被系统改名后的 `CN-WoW Patcher 2.app`）。
3. **如首次打开提示「已损坏，无法打开」或「无法验证开发者」**：
   * 这是因为个人开源编译未购买付费 Apple 开发者公证证书，macOS 会默认拦截浏览器下载的应用。
   * **确认已完成上一步（已拖入「应用程序」文件夹）后**，按键盘 **`Command + 空格`**，输入 **`终端`** 并回车打开终端窗口；将以下放行命令复制粘贴进终端，按 **回车** 即可：
     ```bash
     xattr -cr "/Applications/CN-WoW Patcher.app"
     codesign --force --sign - "/Applications/CN-WoW Patcher.app"
     ```

---

### 第 3 步：启动授权与进入游戏

双击打开「应用程序」中的 **`CN-WoW Patcher.app`**，确认左上角亮绿灯显示 **「SIP 调试：已放行」**，随后任选以下一种运行方式：

* **方式 A（推荐）：安装免密后台服务**
  * 点击主界面右下角 **「安装免密服务」**，在系统弹窗中输入一次 Mac 开机密码。
  * 安装完成后后台服务会自动连接并完成版本校验（**无需再点击右上角「授权启动」**），且以后每次开机都会在后台静默省电待命，**平时玩游戏甚至无需打开本 App 窗口**（关闭界面时后台继续在系统运行），直接从战网点「进入游戏」即可自动生效。
  * 后台服务固定安装于系统标准目录，之后移动或整理 `.app` 不影响运行；该服务为本机系统级常驻服务，**同一台 Mac 的不同系统账号共用开关与日志**（如需单账号隔离，请选择方式 B）。
* **方式 B：按需临时授权（单账号隔离）**
  * 不安装后台服务，每次想用时打开 App 点击右上角 **「授权启动」** 输入密码，保持 App 运行即可（关闭主窗口会自动最小化到顶部菜单栏 `W` 图标继续工作，选择「彻底退出」时后台进程一并退出）。
  * 按需模式严格绑定当前授权账号：仅允许该账号连接、仅筛选处理该账号名下的游戏进程（同一时刻本机仅运行一个按需实例）。

**进入游戏（顺序很关键）**：
* 确保本工具（或免密后台服务）**已经在运行**，然后再从**战网**点击「进入游戏」，或直接点击 App 内的 **「▶ 进入游戏」**（两种方式效果完全一致，支持多开及外置硬盘 / 自定义安装目录）。
* 游戏启动后，主界面亮**绿灯**并显示 **`已生效`** 表示已实读确认 `overrideArchive = 0`；若亮**橙灯**显示 **`已锁定（未读回 CVar）`** 表示默认值已写入但暂未读回 CVar 确认（可点右下角 **「日志」** 查看最近 50 条详细记录）。

---

## 常见问题（FAQ）

* **Q1：日志显示反和谐已生效，为什么正式服我的亡灵角色还是没骨头？**
  * 正式服从 9.0 起为亡灵新增了外观选项 **「皮肤类型」（完整 / 腐朽 / 露骨）**，原本已建好的亡灵角色默认可能是「完整」皮肤。反和谐生效后，前往主城**理发店**或在**创建新角色**界面将「皮肤类型」切为 **「露骨」** 即可显示完整骨骼（无限服生效后会自动露骨）。
* **Q2：我已经开着游戏才打开本工具，为什么没有生效？**
  * 反和谐必须在客户端启动瞬间拦截 `overrideArchive` 注册，若游戏已在运行，退出并重新启动一次游戏即可。
* **Q3：正式服或无限服小版本更新后失效了怎么办？**
  * 无需手动修改配置文件。游戏更新后正常启动一次，后台会自动扫描解密后的内存并推导新版本偏移写入缓存，待状态/日志提示校准成功后**重启一次游戏**即恢复零延迟生效。
* **Q4：以后发布新版 Patcher 时如何升级？**
  * 下载新版 `CN-WoW-Patcher-Mac-v*-arm64.zip` 解压，覆盖「应用程序」中的旧版 `.app`；因为是新下载的应用，**如果打开时再次提示「已损坏 / 无法验证开发者」，重新在终端执行一次第 2 步的那两行放行命令即可**。
  * 打开新版 App 后，如果之前装过免密服务，界面会自动提示 **「后台服务待更新」** 或 **「重装免密服务」**，点击右下角按钮输一次密码即可同步升级（升级采用先核验内嵌 SHA-256 摘要与配置、再备份切换机制；若服务注册启动阶段失败会自动回滚并恢复旧服务，若已注册但未返回握手则主界面会提示「服务未就绪」并提供重装/卸载恢复入口）。
  * **从 v1.12.5 及更早版本升级到 v2.0.0**：由于 `v2.0.0` 将后台通信通道迁至 `/var/run` 并统一了握手协议、不再兼容旧版 `/tmp` 通道，覆盖 `.app` 后打开新版并点击一次右下角 **「重装免密服务」**（或先卸载旧版再重新安装）即可完成切换。
* **Q5：如何临时暂停、彻底卸载或还原 SIP？**
  * **临时暂停**：关闭主界面或顶部菜单栏里的 **「反和谐」开关**，后续新启动的游戏将保持原版，无需卸载服务。
  * **卸载服务**：先在 App 内点击 **「卸载免密服务」**（或顶部菜单栏中的独立卸载项）移除后台守护进程与特权助手，再将 `/Applications/CN-WoW Patcher.app` 拖入废纸篓即可（卸载时刻意保留 0 字节单实例锁文件 `/var/run/cnwow-patcher.pid`（重启自动清除）以及 `/Library/Application Support/CN-WoW Patcher` 下的版本偏移缓存，如需连同缓存一并清理可手动删除该目录）。
  * **还原出厂 SIP**：按第 1 步方式进入恢复模式终端，输入 `csrutil enable` 回车，按屏幕提示分步输入 `y` 回车、输入开机密码回车，完成后输入 `reboot` 回车重启即可 100% 恢复。

---

## 核心特性与实现原理

* **零竞速反和谐 + 2 分钟登录续护**
  * 客户端启动约 759ms 时会强制将 `overrideArchive` 默认值写为 `1`。本工具通过三档自适应低功耗进程监控（战网未开 `500ms` 省电 / 战网运行 `40ms` 待命 / 点击启动 `15ms` 突发，单次 `sysctl` 复用缓冲区零分配）在启动瞬间捕获进程，利用 **`mach_vm_remap` 共享物理内存直写 + `QOS_CLASS_USER_INTERACTIVE` P 核调度 + `CVar*` 双重拦截**，约 `0.8s` 内完成锁定并实读 `CVar` 运行值验证为 `0`。
  * 启动报绿后自动降级至 E 核 `QOS_CLASS_UTILITY`，以零系统调用方式每 `50ms` 轻守护至进程启动满 2 分钟（覆盖部分账号登录阶段重新注册 `overrideArchive` 的情况），满 2 分钟或游戏退出即刻释放所有映射与句柄。
* **正式服 12.0 载入界面修复（ARM64 NEON 加速，无限服自动跳过）**
  * 采用 **ARM64 NEON 16 字节 SIMD 向量过滤 + 4 核任务窃取分片池**（实测单次全堆扫描 ~143ms），修改 DB2 `Locale` 的 `ClientDisplayExpansion`（`6 → 11`），启动前 10 秒以 `150ms` 节奏抢跑登录首屏；未凑齐 2 处运行时解析表前保持低延迟监听（覆盖冷启动延迟加载），凑齐并经 `1.5s` 稳定复核后即彻底停手，扫描缓冲使用 `mmap`/`munmap` 扫完即刻归还系统内存（常驻内存约 `2.7 MB`）。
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
git clone https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS.git
cd CN_WoW_Uncensor_Patch_macOS
make test
make app
rm -rf "/Applications/CN-WoW Patcher.app"
ditto "build/CN-WoW Patcher.app" "/Applications/CN-WoW Patcher.app"
```

---

## 项目结构

```text
CN_WoW_Uncensor_Patch_macOS/
├── core/
│   ├── mach_patcher.h        # Mach VM 核心引擎公共接口
│   └── mach_patcher.c        # 进程发现、Mach-O 解析、ARM64 自动校准、共享内存直写与登录续护、NEON 载入界面扫描
├── helper/
│   ├── instance_lock.h/.c    # root 单实例内核 flock + sysctl 启动时间 + proc_pidpath 四重校验锁
│   └── cnwow_helper.c        # root 常驻/按需守护进程（/var/run IPC 帧缓冲、环形日志与原子偏移缓存）
├── cli/
│   └── cnwow_probe.c         # 命令行诊断、校准与验证探针（status / calibrate / dump / refdump / pin）
├── app/
│   ├── StatusFormatter.swift # 纯值类型状态机（ConnectionPhase、单/双开状态文案）
│   ├── HelperClient.swift    # /var/run Socket 客户端（getpeereid root 校验、行帧重组与 READY/STATE 解析）
│   ├── ClientDiscovery.swift # LaunchServices + Battle.net.config 正式服/无限服白名单发现与同名路径消歧
│   ├── DaemonManager.swift   # LaunchDaemon 事务式安装/升级/自动回滚、SHA-256 摘要校验、互斥锁与按需启动
│   └── main.swift            # 原生 Swift / AppKit 暗色界面与菜单栏托盘
├── tests/
│   ├── test_core.c           # Core 引擎、Config.wtf 严谨解析、UID 过滤、NEON 扫堆、共享页与 ARM64 Ctor 回归测试
│   ├── test_retail_wfail.c   # 正式服载入界面写入失败与已匹配区分测试
│   ├── test_helper.c         # 单实例锁、Fail-Closed 区服/版本白名单、冷启动状态机、Socket 突发帧与原子缓存测试
│   ├── test_swift.swift      # Swift 状态机、协议兼容、白名单路径消歧与真实脚本事务升级/回滚单测
│   └── run_tests.sh          # 一键自动化测试脚本（Release + ASan/UBSan + TSan + Swift + Shell）
├── scripts/
│   ├── build_app.sh          # 编译、helper 预签与 SHA-256 嵌入、图标打包与 Mach-O minos=14.0 门禁校验
│   └── make_icon.swift       # 原生 CoreGraphics 图标生成器
├── .github/workflows/
│   ├── ci.yml                # push / PR 自动执行 make test + make app (macos-15)
│   └── release.yml           # tag 自动跑测试、编译打包并发布 Release (macos-15)
├── Makefile
├── LICENSE
└── README.md
```

---

## 免责声明

本工具仅修改游戏进程数据段/堆区中的显示配置，不修改代码段与磁盘文件，也不提供任何影响游戏平衡的功能；但修改运行中游戏内存仍存在触发暴雪反作弊检测（Warden）的理论风险，请自行评估并承担使用风险。
