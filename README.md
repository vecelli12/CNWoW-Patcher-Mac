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

* **战网启动自动区分版本，暂不支持 / 自动跳过（4 个怀旧系客户端及外服）**：经典旧世（`_classic_era_`）、周年服（`_anniversary_`）、时光服（`_classic_titan_`）、熊猫人怀旧（`_classic_`）——后台服务仅处理国服正式服与无限服，游玩怀旧系/外服客户端时自动安全跳过、绝不附加进程。暂不适配怀旧服是因为各怀旧分支底层 `CVar` 内存布局与正式服/无限服不一致且缺乏全分支持续真机验证环境，强行适配易引发启动闪退或共享 `Data/` 校验异常（本项目采用 MIT 协议，欢迎有测试环境的开发者基于源码维护怀旧服分支）。
* **硬件与系统要求**：仅支持 **Apple Silicon（M 芯片）Mac** 且 **macOS 14.0 及以上**，不支持 Intel Mac。
  * *不确定自己的芯片？* 点击屏幕左上角苹果菜单 ` → 关于本机`，看到芯片为 `Apple M1 / M2 / M3 / M4 / M5…` 即可使用；若显示 `Intel` 则不支持。

> [!CAUTION]
> ### 外接硬盘 / 移动 SSD（或桌面、文稿、下载目录）权限拦截说明与解除流程
>
> **遇到什么问题**：如果魔兽客户端安装在外接硬盘 / 移动 SSD（`/Volumes/...`）或「桌面 / 文稿 / 下载」目录下，macOS 隐私保护（TCC）会默认拦截后台服务读取游戏目录中的 `WTF/Config.wtf`，此时反和谐客户端主界面会亮**橙灯**提示 **「外置盘/目录被系统拦截（需开启完全磁盘访问权限）」**，反和谐将无法生效。
>
> **解除操作流程（约 10 秒）**：
> 1. 看到主界面橙色提示后，直接点击反和谐客户端右下方的 **「打开权限设置」** 按钮（顶部菜单栏 `W` 图标里也有「打开完全磁盘访问权限设置…」入口），系统会自动跳转到 **「系统设置 → 隐私与安全性 → 完全磁盘访问权限」**。
> 2. 在列表中找到 **`com.cnwow.patcher.helper`**（若使用「按需授权」模式则为 **`cnwow-helper`**），将右侧开关拨至**开启**并按提示输入 Mac 开机密码。
>    * *如果列表里未自动出现*：点击列表左下角的 **`+`** 号，在弹出的文件窗口中按 **`Command + Shift + G`**，粘贴 `/Library/PrivilegedHelperTools/com.cnwow.patcher.helper`（按需模式为 `/Applications/CN-WoW Patcher.app/Contents/Helpers/cnwow-helper`）后回车添加并开启开关。
> 3. **无需重启本工具或后台服务**，直接完全退出魔兽并从战网重新启动一次游戏即可立即生效。
> 4. **升级新版后的注意点**：由于免费开源版本采用本地自签名（无付费开发者证书），每次升级或重装后台服务到新版本后，macOS 会因程序签名哈希变化自动将该开关重置为关闭；升级后若再次弹出橙色权限提示，按步骤 1～3 重新打开一次开关即可（安装在 Mac 内置硬盘 `/Applications` 下的客户端完全不受影响）。

---

## 更新日志

### v2.2.5

#### 1. 外置硬盘与受保护目录权限支持（修复 [#3](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/issues/3)）
* 精准区分 macOS 隐私权限拦截（`EPERM` / `EACCES`）与区服文件缺失，不再将外置硬盘（`/Volumes/...`）或桌面/文稿/下载目录的权限拦截误报为「未检测到区服配置」。
* 触发系统拦截时，主界面会亮橙灯明确提示「外置盘/目录被系统拦截（需开启完全磁盘访问权限）」，并自动显示一键 **「打开权限设置」** 按钮（顶部菜单栏同步提供入口），直达「系统设置 → 隐私与安全性 → 完全磁盘访问权限」。
* 为后台助手内嵌 `Info.plist` 并在 LaunchDaemon 配置中声明 `AssociatedBundleIdentifiers`，消除系统 `tccd` 识别告警；同步新增纯内存 Mach-O 读取兜底与 APFS 目录名大小写不敏感匹配。

#### 2. 旧版后台服务升级清理加固（修复 [#2](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/issues/2)）
* 优化安装、升级与卸载流程的旧服务停服机制：将等待窗口放宽至 3 秒，并在优雅停止超时后自动升级为强杀兜底，彻底解决从 `v1.12.x` 等旧版本升级时偶发卡「旧后台服务未能停止」的问题。

#### 3. 安装预检错误拆分解读与双系统 CI 覆盖
* 将安装/升级与按需启动前的失败提示拆分为明确原因，一眼区分「未拖入应用程序文件夹」「误执行带 `--deep` 的 `codesign` 命令导致 SHA-256 不匹配」「签名损坏」及「配置校验失败」。
* 云端 GitHub Actions CI 升级为 `macos-15` + `macos-26` 双系统测试矩阵（Release 仍统一于 `macos-15` 构建以保持 `minos=14.0` 向下兼容）。

<details>
<summary>查看早期版本记录（v1.11.0 ～ v2.2.4）</summary>

### v2.2.4

#### 1. 正式服 12.0 载入界面核心重构（根治战网启动偶发回退 7.0）
* 重构 `Locale.db2` 运行时扫描引擎，升级为三层递进匹配（含跨堆距离无关的描述符表反查）、按地址精确去重与聚焦高频突发扫描，彻底解决战网启动时堆分配漂移导致的偶发漏匹与回退 7.0 问题（实测首轮 65–90ms 命中）。

#### 2. 启动流程改为「打开战网」引导与界面精简
* 取消了 App 内直接启动游戏与客户端下拉框，改为一键唤醒或打开暴雪战网。绕过战网直接拉起游戏本体容易忽略暴雪小版本更新与客户端校验，引发版本不匹配或登录错误；统一经由战网启动既能确保客户端及时更新，后台服务也会在启动瞬间自动区分正式服（`_retail_`）与无限服（`_forever_`）并按版本自动生效（原生支持双开/多开及外置硬盘/自定义安装目录，无需手动选路径）。
* 同步精简主界面与托盘文案，修复仅菜单栏模式下弹窗可能被遮挡及暂停态提示不同步的问题。

#### 3. 反和谐底层写前校验与低侵入加固
* 感谢 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher) 的经验，为 `CVar*` 写入与回读加入对象归属校验和数值合法性校验，避免未来暴雪调整结构体布局时误写指针引发启动闪退。
* 将启动后的后台守护窗口由 `120 秒` 保守收紧至 `20 秒`，覆盖登录与初始热修加载后立即释放游戏进程句柄与内存映射，进游戏世界后零附着。
* 同步加固后台跨线程退出标志的原子安全性。

#### 4. 客户端支持范围说明
* 本工具仅支持国服正式服（`_retail_`）与无限服（`_forever_`），自动安全跳过 4 个怀旧系客户端及所有外服进程，绝不附加其进程。

### v2.1.3

参考上游 [adavak/CNWoW_Patcher](https://github.com/adavak/CNWoW_Patcher) 收紧正式服载入界面扫描安全边界——移除已过时的 12.1.5 宽松签名并新增 `0..11` 合法枚举校验，进一步防止堆扫描误写（反和谐与服务逻辑与 v2.1.2 一致）。

### v2.1.2

本次为可靠性收尾小版本，进一步收紧事务式升级/回滚的极端异常处理（反和谐与正式服 12.0 载入界面核心逻辑与 `v2.1.1` 一致）。

### v2.1.1

本版本聚焦「去冗余、单向数据流与视觉精简」，核心反和谐（正式服 + 无限服）与正式服 12.0 载入界面修复体验保持不变：

#### 1. 移除混乱模式与隐藏彩蛋，全面瘦身（净精简 ~290 行代码）
* 移除正式服「混乱模式」复选框、右键版本选择菜单、彩蛋日志及 `whosyourdaddy` 键盘监听，正式服载入界面统一固定恢复为 `12.0`。
* 连带移除 `/Library/Application Support/CN-WoW Patcher/prefs.ini` 全机偏好持久化、前后端双向偏好对账状态机（`ChaosPreferenceSync`）与 `MODE` 控制指令，前后端彻底收敛为**纯单向数据流**（Helper 单一数据源 → GUI 纯展示），系统数据目录仅保留纯程序派生的 `offsets.tsv` 偏移缓存。
* `READY` / `STATE` 通信协议同步精简，并保持对 `v2.0.0` 旧后台的键值兼容以支持一键更新检测。

#### 2. 图标与界面更新
* App 桌面/Dock 图标与顶部菜单栏三态托盘图标均由 `12` 更换为更清晰、跨版本通用的 **`W`**，同步更新提示文案与文档。
* 主窗口底部移除复选框后改为清晰的适用范围说明（`仅支持国服正式服与无限服`），布局更平衡清爽。

### v2.0.0

本版本为底层安全边界、稳定性与工程架构大升级，核心功能继续保持专注 **国服正式服（`_retail_`）与无限服（`_forever_`）**：

#### 1. 通道收敛与真正单账号隔离
* 后台通信 Socket 迁至 root 专属 `/var/run/cnwow-patcher.sock`，实行双向 `getpeereid` 核验（前端仅信任 `uid == 0` 服务端）。
* 单实例锁新增 `O_NONBLOCK | O_NOFOLLOW`，毫秒级拒绝软链接与 FIFO 阻塞攻击。
* **按需模式（方式 B）全面实现单账号隔离**：Socket 归属授权账号（`0600`）、仅扫描与处理该 UID 名下的游戏/战网进程、且不读写全机 `prefs.ini`（仅保存于当前用户的独立偏好）。
* 彻底移除旧版 `/tmp/cnwow-patcher.*`、`/Users/Shared/CN-WoW Patcher` 及旧协议兼容路径。

#### 2. 双门禁 Fail-Closed（客户端白名单 + 严谨区服解析）
* **版本白名单**：前后端统一仅检查 `World of Warcraft.app` **直接父目录**（防止上层祖先目录名误判），仅处理正式服（`_retail_`）与无限服（`_forever_`）；同时游玩怀旧系客户端时自动安全跳过，绝不附加进程也不污染主界面状态灯。
* **严谨区服门禁**：必须显式存在有效的 `SET portal "CN"` 才介入处理；缺失 `Config.wtf`、最后一条区服为空值或缺少右引号一律判为 `region_unknown` 安全跳过。

#### 3. 正式服冷启动 12.0 载入界面修复与状态诚实度
* 重构正式服载入界面扫描收手状态机：未凑齐 2 处运行时解析表前持续按低延迟监听补充副本，凑齐后再经 `1.5s` 稳定复核停手（日志同步输出 `(原始=..., 运行时=...)`），彻底修复首次冷启动偶发错过第 3 处副本而落回 7.0 界面的问题。
* 细化正式服 DB2 写入失败（`write_failed`）与多开部分生效（`partial`）状态上报，避免虚假报绿。
* 免密后台服务原子持久化混乱模式偏好（`/Library/Application Support/CN-WoW Patcher/prefs.ini`），统一 `READY` 键值握手协议与 `ConnectionPhase` 状态机，彻底消除握手期覆写偏好的竞态。

#### 4. 事务式安装/升级、SHA-256 核验与自动回滚
* 移除 `/tmp` 临时 plist 文件，改为由 `root` 直接在 `/Library/LaunchDaemons` 中生成固定配置并执行 `plutil -lint` 校验。
* 构建期预签 `cnwow-helper` 并将 SHA-256 摘要嵌入主程序；安装、升级与按需启动前强制校验摘要与 `codesign --verify --strict`（不再盲目重签），不匹配立即中止且原服务不受影响。
* 并发维护防重入：界面维护期间禁用重复触发，后台脚本使用 `/var/run/cnwow-patcher-maint.lock` 原子互斥锁防止并发争用。
* 升级失败自动回滚：先预检校验并备份 `.bak`，若服务注册启动阶段（`launchctl bootstrap`）失败自动还原旧二进制与旧配置并拉起旧服务；若已注册但 5 秒内未返回握手，主窗口明确提示「后台服务已注册但未就绪」并提供重装与卸载恢复入口。
* 全产物统一 `-mmacosx-version-min=14.0` 编译并通过构建后 `otool -l` `minos=14.0` 门禁。

#### 5. 底层健壮性、界面细节与工程化 CI
* 瞬时 `sysctl` 失败保留上次进程快照；检查所有 `pthread_create` 失败回退；Socket 改为非阻塞 `outbuf` + `select(wfds)` 排空、过长行丢弃、EOF 尾行冲刷，单包超 16 条命令分批消费绝不丢指令；偏移/偏好全链路原子写盘且 64 条缓存淘汰永久保留内置项。
* 界面体验：首次打开不自动弹管理员密码框；未连接后台禁用「反和谐」开关；同名多客户端目录自动附加上级路径消歧并按规范路径记忆；动态退出菜单文案；日志窗口智能跟随底部滚动；按需启动失败捕获 stderr 精准报错；无支持客户端时给出诚实说明。
* 模块化拆分为 `app/` 5 模块 + 独立 `helper/instance_lock`；内置 `make test`（C Core + Retail `write_failed` + Helper Release/ASan+UBSan/TSan + Swift 状态机与真实脚本事务回滚单测 + Shell 故障注入）并接入 GitHub Actions CI 与 Release 发布门禁。

### v1.12.5

* **守住 `flock` 单实例锁不变量（卸载/更新流程收尾）**：卸载和更新免密后台服务时，先执行 `launchctl bootout` 并轮询确认 **`launchctl print` 已卸载且无存活 `root` helper 进程**（若旧服务未停止则报错中止，绝不破坏运行中的实例）；全链路不再删除 `/var/run/cnwow-patcher.pid`，确保所有实例始终在同一个 inode 上竞争 `flock`；旧版 `/tmp/cnwow-patcher.pid` 仅在确认为 root 所有的非软链接普通文件时清理。
* **双开分端状态精准上报与展示**：后台 `STATE` 协议新增无限服（`fstate`）与正式服（`rstate`）独立状态字段（兼容旧 helper 回退），并将 `need_restart` 纳入高于 `active` 的异常优先级；单开与双开一致时保持简洁文案，双开出现混合状态（如一端已验证、另一端需重启/外服跳过）时前端按客户端分别展示（例如 `无限服：已验证 · 正式服：需重启`），不再张冠李戴。

### v1.12.4

* **加固后台服务单实例锁（杜绝 root 误杀无关进程）**：将 PID 锁文件迁至 root 专属 `/var/run/cnwow-patcher.pid`，启用内核 `flock` 独占锁与 `O_NOFOLLOW` 防软链接保护；仅在确实存在活着的锁持有者且四重校验（`root UID` + `sysctl` 进程启动时间 + `proc_pidpath` 可执行文件名严格匹配 + 合法 PID）全部通过后才发 `SIGTERM`，彻底杜绝异常退出后 PID 复用误停无关程序，并安全兼容清理旧版 `/tmp/cnwow-patcher.pid`。
* **界面状态诚实度升级（区分“已验证”与“未读回 CVar”）**：后台汇总细分为 `active`（实读 `overrideArchive = 0` 已验证）与 `locked`（默认值已写入但未读回 CVar），多开优先级调整为 `failed > locked > active`；前端相应区分绿灯已验证与橙灯未验证文案，不再替未读回的进程虚报“已验证”。
* **文档优化**：优化 README 新手三步上手流程、恢复模式 SIP 分步操作说明与常见问题。

### v1.12.3

* **ARM64 自动校准加固**：新增寄存器传递追踪（`cnwow_ctor_find_default_field`），兼容未来编译器将 `this`/`defaultVal` 转存至 callee-saved 寄存器的 `CVarBool` 构造形态，内置 `RET` 函数边界与 `WZR`/`XZR` 防误匹配保护并保留原有规则回退；新版本首次自动校准等待代码段解密上限放宽至 30 秒（目标进程退出即提前终止）。
* **目录发现增强**：补充扫描 `/Applications/<子目录>`，方便将正式服或无限服存放在独立子文件夹中的用户自动识别。
* **诊断工具增强**：命令行开发探针 `cnwow-probe` 新增只读 `refdump` 指令，便于后续大版本更新时快速导出 `overrideArchive` 附近指令。
* **致谢**：感谢 [@TaiyuanHot](https://github.com/TaiyuanHot) 在 [PR #1](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/pull/1) 中分享的新版 ARM64 构造特征、子目录场景与诊断思路（本仓库专注维护正式服与无限服，采用 MIT 协议，欢迎社区维护其他客户端分支）。

### v1.12.2

* **服务器区域门控精简**：统一按登录服务器（`SET portal "CN"`）判定，移除冗余的 `textLocale` 语言判断与外服简体分支——只要登录国服，无论简中、繁中还是英文客户端均完整执行反和谐与正式服 12.0 载入界面修复；登录美/欧/台服等非国服服务器（无论任何语言）全部跳过，彻底不附加也不扫描外服进程。
* 包含 `v1.12.1` 的全部核心升级：ARM64 NEON 4 核任务窃取正式服载入界面扫描（单次 ~143ms 抢跑登录首屏、扫完 `munmap` 立即释放内存）、2 分钟零系统调用登录续护、内置正式服 `12.1.7.71319` 与魔兽 Forever `1.60.1.71309` 双版本偏移、后台 50 条内存环形日志回放、IPC 并发修复与待机功耗优化。

### v1.12.1

* **正式服载入界面引擎重构（ARM64 NEON 加速）**：采用 ARM64 NEON 16 字节 SIMD 向量过滤 + 4 核任务窃取分片池（实测单次全堆扫描 ~143ms），启动前 10 秒 150ms 节奏抢跑登录首屏，运行时表就绪并复核补齐后即彻底停手（同时保留最长 2 分钟冷启动窗口）；修复混乱模式选中 `7.0`（或特征失效）时无限扫堆、`7.0` 彩蛋失效及跨块边界盲区；扫描缓冲改用 `mmap`/`munmap`，扫完立刻归还内存（常驻内存从 ~16.5 MB 降至 ~2.4 MB）。
* **2 分钟极低功耗登录续护**：反和谐在启动 ~0.8s 内完成共享内存直写并立刻报绿后，继续以 `QOS_CLASS_UTILITY` 零系统调用方式每 50ms 轻守护至满 2 分钟，防止登录阶段重新注册 `overrideArchive`；满 2 分钟或游戏退出即释放所有映射与句柄。
* **区域与语言智能门控**：自动读取客户端 `WTF/Config.wtf`——仅对国服（`SET portal "CN"`）执行反和谐（美/欧/台服自动跳过）；正式服载入界面仅对简体中文（`SET textLocale "zhCN"`）生效（外服简体客户端同样享受 12.0 载入界面修复）。
* **内置双版本实测偏移 + 启动与功耗优化**：新增内置正式服 `12.1.7.71319`（`RVA 0x63656B8`）偏移，与魔兽 Forever `1.60.1.71309`（`RVA 0x6326BD8`）双版本均已真机验证且开箱零延迟生效；命中缓存跳过 4MB `__cstring` 磁盘扫描；进程追踪加入启动时间戳防 PID 复用；进程轮询复用缓冲区实现单次 `sysctl` 零分配查询并采用 15ms/40ms/500ms 三档自适应，战网待机 CPU 明显下降。
* **并发安全、日志回看与界面同步修复**：后台新增最近 50 条内存环形日志缓存（不写磁盘，随时打开「日志」可回看且重连不重复）；消除 IPC 跨线程 `close(fd)` 竞态与非阻塞 `recv(EAGAIN)` 误断连；异步缓存本机 SIP 检测；持久化混乱模式配置并双向同步，正式服状态栏按真实扫描结果准确展示。

### v1.12.0

#### 性能与续航优化
* **极低功耗进程监控**：用单次 `sysctl(KERN_PROC_ALL)` 内存过滤取代全量进程 `proc_pidpath` 遍历，后台系统调用减少 99% 以上。
* **两档自适应轮询 + 条件变量即时唤醒**：战网未运行或反和谐暂停时自动进入 **500ms 省电待机**（MacBook 续航友好）；战网运行或从 App 启动游戏时 **< 1ms 即时唤醒**切入 **15ms 高速待命**，保持 100% 命中率（单次锁定约 0.7～0.8 秒）。

#### 兼容性、安全与稳定性
* **全盘 / 全版本客户端自动发现**：接入 macOS LaunchServices 与 `Battle.net.config`，自动识别任意目录及外置 SSD 上的魔兽客户端（支持 `_forever_` / `_retail_` / `_classic_` / `_classic_era_` / `_classic_titan_` / `_anniversary_`），自动读取 `.flavor.info`。
* **系统级规范路径与权限加固**：
  * 偏移缓存迁移至 `root:wheel (0644)` 保护的 `/Library/Application Support/CN-WoW Patcher/offsets.tsv`（自动迁移旧缓存并清理 `/Users/Shared`）；
  * 免密后台服务固定安装至 `/Library/PrivilegedHelperTools/com.cnwow.patcher.helper`，移动 `CN-WoW Patcher.app` 位置不再失效；
  * 新增后台服务版本检测，老版本（`v1.11.x`）升级后支持一键「更新后台服务」。
* **健壮性修复**：消除 GUI IPC 状态跨线程数据竞争，完善路径特殊字符转义与取消授权回退保护。

#### macOS 原生交互体验
* **反和谐一键开关**：主窗口与顶部菜单栏同步提供「启用 / 暂停反和谐」拨动开关，无需卸载后台服务即可随时切换回原版。
* **菜单栏优先模式**：支持直接从顶部菜单栏启动游戏，并新增 **「隐藏 Dock 图标（仅菜单栏运行）」** 选项。

### v1.11.2

* 改用 `NSWorkspace.shared.openApplication`（LaunchServices）以独立应用身份启动 `World of Warcraft.app`，修复点击 App 内「进入游戏」约 11 秒后触发 macOS TCC 崩溃 `SIGABRT` 的问题。

### v1.11.1

* 核心引擎升级为 `mach_vm_remap` 共享物理内存直写 + `CVar*` 双重拦截 + `Interactive` 调度优先级（连续压测 10/10 = 100% 命中）；加入单实例 PID 锁防止重复守护进程。

### v1.11.0

* 首个 macOS Apple Silicon 原生版本，功能对齐上游 `v1.11.0`。

</details>

---

## 快速上手（3 步完成安装与设置）

### 第 1 步：放开 macOS SIP 调试限制（仅需做一次，约 2 分钟）

暴雪官方 `World of Warcraft.app` 启用了 Hardened Runtime，macOS 默认会阻止任何外部程序（包括管理员）读写其运行内存。使用前需在恢复模式**仅放开调试限制**（其余全部 SIP 防护均保持开启，且随时可一键还原）：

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
   * **⚠️ 注意**：终端里输入密码时**不会显示任何字符或 `*` 号，光标也不会动**，这是 macOS 的正常安全机制，直接盲打完密码按回车即可。
   * 等待屏幕提示设置成功并回到命令输入行后，输入 `reboot` 并按 **回车**，电脑会自动重启回到桌面。
6. **如何确认这一步做成功了**：继续完成下面第 2～3 步，打开软件看到左上角亮绿灯显示 **「SIP 调试：已放行」** 即代表成功。

---

### 第 2 步：下载、安装与放行 App

1. 前往本仓库 **[Releases](https://github.com/vecelli12/CN_WoW_Uncensor_Patch_macOS/releases/latest)** 页面，在 `Assets` 列表中下载 **`CN-WoW-Patcher-Mac-v*-arm64.zip`**（⚠️ **不要**下载下方的 `Source code` 源码包），下载后双击解压。
2. **先将解压出的 `CN-WoW Patcher.app` 拖入「应用程序（`/Applications`）」文件夹**（不要直接留在「下载」或「桌面」里运行；如果之前装过旧版，直接选择「替换」，并确认文件名是 `CN-WoW Patcher.app` 而不是 `CN-WoW Patcher 2.app`）。
3. **首次打开若提示「已损坏，无法打开」或「无法验证开发者」**：
   * 这是因为开源个人编译未购买付费 Apple 开发者公证证书，macOS 默认会拦截从浏览器下载的应用。
   * **确认已拖入「应用程序」文件夹后**，按 **`Command + 空格`**，输入 **`终端`** 并回车打开终端；复制粘贴以下两行命令并按 **回车** 即可放行：
     ```bash
     xattr -cr "/Applications/CN-WoW Patcher.app"
     codesign --force --sign - "/Applications/CN-WoW Patcher.app"
     ```
   * **⚠️ 注意**：请直接复制上面两行，**切勿自行添加 `--deep` 参数**；`--deep` 会重签内置后台助手并改变其 SHA-256 摘要，导致后续安装后台服务时被完整性校验拦截。

---

### 第 3 步：启动授权与进入游戏

双击打开「应用程序」里的 **`CN-WoW Patcher.app`**，确认左上角亮绿灯显示 **「SIP 调试：已放行」**，再选一种运行方式：

* **方式 A（推荐）：安装免密后台服务**
  * 点击主界面右下角 **「安装免密服务」**，在系统弹窗中输入一次 Mac 开机密码。
  * 安装完成后右上角会亮绿灯显示 **「后台常驻 · 待命 / 省电」**，**无需再点右上角「授权启动」**；以后每次开机自动在后台低功耗待命，**平时玩游戏甚至无需打开本 App 窗口**（关闭主窗口后后台继续运行），直接从战网进游戏即可自动生效。
  * *如果是从旧版本升级*：覆盖新版 `.app` 打开后，右下角按钮会自动显示为 **「更新后台服务」** 或 **「重装免密服务」**，点一次输入密码即可完成后台升级。
* **方式 B：按需临时授权（单账号隔离）**
  * 不安装常驻服务，每次想用时打开 App 点击右上角 **「授权启动」** 输入密码并保持 App 运行即可（点左上角红叉关闭主窗口时会自动最小化到顶部菜单栏 **`W`** 图标继续工作；在菜单栏选「彻底退出」才会停止）。

**进入游戏（顺序很关键）**：
1. 确认上方核心服务已亮绿灯，且中间状态栏右侧的 **「反和谐」开关处于开启状态**。
2. 点击中间蓝色按钮 **「打开战网」**（或自行切回暴雪战网客户端），从战网正常点击 **「进入游戏」** 即可。
   * **注意**：如果你在启动本工具之前就已经开着魔兽，退出并重新从战网启动一次游戏即可生效。
   * **外接硬盘用户**：若启动游戏后反和谐客户端主界面亮橙灯提示被系统拦截，请按本页上方红色警示框里的步骤开启「完全磁盘访问权限」后再重启一次游戏。
   * **游戏小版本更新后**：正常启动一次游戏，后台会自动校准新版本偏移并写入缓存，待提示校准完成后重启一次游戏即可恢复。
3. 生效判断：游戏启动后，中间状态栏亮**绿灯**显示 **「已生效」**（正式服还会显示 `载入界面 → 12.0`）即表示反和谐已验证生效；如对过程有疑问，可随时点击右下角 **「日志」** 查看最近 50 条详细记录。
   * *正式服亡灵角色提示*：若日志已显示生效但旧亡灵角色仍未露骨，前往主城理发店将「皮肤类型」切换为 **「露骨」** 即可。

---

## 暂停使用、彻底卸载与还原 SIP

* **临时暂停**：关闭主界面或顶部菜单栏 **`W`** 图标里的 **「反和谐」开关**，后续新启动的游戏将保持原版，无需卸载服务。
* **⚠️ 彻底卸载（请先卸载服务，再删除 App，防止后台残留）**：
  如果你此前安装过「免密后台服务」，**切勿直接把 `CN-WoW Patcher.app` 拖进废纸篓了事**——直接删除 `.app` 只会移走界面程序，系统级的后台守护进程（`LaunchDaemon`）仍会留在系统中开机自启。
  1. **标准卸载步骤**：先打开 App 点击右下角 **「卸载免密服务」**（或顶部菜单栏中的「卸载免密后台服务」），输入一次密码移除后台守护进程与特权助手，再将 `/Applications/CN-WoW Patcher.app` 拖入废纸篓即可。
  2. **若已误删 `.app` 的终端清理命令**：打开「终端」执行以下两行即可彻底清除残留的后台服务：
     ```bash
     sudo launchctl bootout system/com.cnwow.patcher.helper 2>/dev/null || true
     sudo rm -f /Library/LaunchDaemons/com.cnwow.patcher.helper.plist /Library/PrivilegedHelperTools/com.cnwow.patcher.helper /var/run/cnwow-patcher.sock
     ```
     *(卸载时刻意保留 0 字节单实例锁文件 `/var/run/cnwow-patcher.pid`（重启自动清除）以及 `/Library/Application Support/CN-WoW Patcher` 下的版本偏移缓存，如需连同缓存一并清理可再执行 `sudo rm -rf "/Library/Application Support/CN-WoW Patcher"`。)*
* **还原出厂 SIP**：按第 1 步方式进入恢复模式终端，输入 `csrutil enable` 回车，按屏幕提示分步输入 `y` 回车、输入开机密码回车，完成后输入 `reboot` 回车重启即可 100% 恢复。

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
│   └── mach_patcher.c        # 进程发现、Mach-O 解析（含纯内存兜底）、ARM64 自动校准、共享内存直写/CVar 写前校验与 20s 续护、三层 NEON 载入界面扫描
├── helper/
│   ├── instance_lock.h/.c    # root 单实例内核 flock + sysctl 启动时间 + proc_pidpath 四重校验锁
│   └── cnwow_helper.c        # root 常驻/按需守护进程（/var/run IPC 帧缓冲、环形日志与原子偏移缓存）
├── cli/
│   └── cnwow_probe.c         # 命令行诊断、校准与验证探针（status / calibrate / dump / refdump / pin）
├── app/
│   ├── StatusFormatter.swift # 纯值类型状态机（ConnectionPhase、单/双开状态与权限受限文案）
│   ├── HelperClient.swift    # /var/run Socket 客户端（getpeereid root 校验、行帧重组与 READY/STATE 解析）
│   ├── BattleNetLauncher.swift # 暴雪战网（Battle.net.app）智能发现与单实例前台唤醒
│   ├── DaemonManager.swift   # LaunchDaemon 事务式安装/升级/自动回滚、SHA-256 摘要校验、互斥锁与按需启动
│   └── main.swift            # 原生 Swift / AppKit 暗色界面、外置盘权限一键跳转与菜单栏托盘
├── tests/
│   ├── test_core.c           # Core 引擎、Config.wtf 严谨解析与 EPERM 区分、纯内存 Mach-O、三层 NEON 扫堆、CVar 写前校验与 ARM64 Ctor 回归测试
│   ├── test_retail_wfail.c   # 正式服载入界面写入失败、自匹配拦截与合法边界测试
│   ├── test_helper.c         # 单实例锁、Fail-Closed 区服/权限/版本白名单、近 t2 突发状态机、Socket 突发帧与原子缓存测试
│   ├── test_swift.swift      # Swift 状态机、协议兼容、BattleNetLauncher 优先级与真实脚本事务升级/回滚单测
│   └── run_tests.sh          # 一键自动化测试脚本（Release + ASan/UBSan + TSan + Swift + Shell）
├── scripts/
│   ├── build_app.sh          # 编译、helper 内嵌 Info.plist 与预签/SHA-256 嵌入、图标打包与 Mach-O minos=14.0 门禁校验
│   └── make_icon.swift       # 原生 CoreGraphics 图标生成器
├── .github/workflows/
│   ├── ci.yml                # push / PR 自动执行 make test + make app (macos-15 + macos-26)
│   └── release.yml           # tag 自动跑测试、编译打包并发布 Release (macos-15)
├── Makefile
├── LICENSE
└── README.md
```

---

## 免责声明

本工具仅修改游戏进程数据段/堆区中的显示配置，不修改代码段与磁盘文件，也不提供任何影响游戏平衡的功能；但修改运行中游戏内存仍存在触发暴雪反作弊检测（Warden）的理论风险，请自行评估并承担使用风险。
