import Foundation

// MARK: - Shared App & Helper Constants
let kAppVersion           = "v2.4.6"
let kExpectedHelperVer    = "2.4.6"
let kSockPath             = "/var/run/cnwow-patcher.sock"
// Note: helper's flock lockfile (/var/run/cnwow-patcher.pid) is intentionally NOT unlinked on exit or uninstall
// so concurrent starters always contend on the same inode (macOS clears /var/run on reboot).
let kLaunchDaemonLabel    = "com.cnwow.patcher.helper"
let kLaunchDaemonPlist    = "/Library/LaunchDaemons/com.cnwow.patcher.helper.plist"
let kPrivilegedHelperDir  = "/Library/PrivilegedHelperTools"
let kPrivilegedHelperPath = "/Library/PrivilegedHelperTools/com.cnwow.patcher.helper"
let kMaintLockDir         = "/var/run/cnwow-patcher-maint.lock"
let kHideDockKey          = "CNWoWHideDockIcon"

// MARK: - Typed Connection & Display State
enum ConnectionPhase: Equatable {
    case disconnected
    case handshaking
    case ready
}

enum StatusTone: Equatable {
    case green
    case orange
    case red
    case gray
}

enum TrayMode: Equatable {
    case ready
    case active
    case paused
}

enum SIPDebugStatus: Equatable {
    case unknown
    case allowed
    case restricted
}

struct HelperState: Equatable {
    var phase: ConnectionPhase = .disconnected
    var daemonMode = false
    var helperVersion = ""
    var sipStatus: SIPDebugStatus = .unknown
    var bnetRunning = false
    var gameRunning = false
    var hasForever = false
    var hasRetail = false
    var procCount = 0
    var uncensorState = "idle"
    var foreverState = ""
    var retailState = ""
    var enabled = true
    var fastGear = false
    var retailPatchState = 0   // 0=scanning, 1=confirmed_stable, 2=gave_up, 3=write_failed, 4=partial, 5=confirm_unverified, 6=written_verifying
    var anyPermDenied = false  // true if any running proc hit EPERM/EACCES even when another proc outranks it

    var sipOK: Bool {
        get { sipStatus == .allowed }
        set { sipStatus = newValue ? .allowed : .restricted }
    }

    var isConnected: Bool { phase == .ready }
    var isDaemonOutdated: Bool {
        phase == .ready && (!daemonMode || helperVersion != kExpectedHelperVer)
    }
    var hasPermDenied: Bool {
        phase == .ready && gameRunning &&
        (anyPermDenied || uncensorState == "perm_denied" || foreverState == "perm_denied" || retailState == "perm_denied")
    }
}

struct DisplayStatus: Equatable {
    let text: String
    let tone: StatusTone
    let trayMode: TrayMode
    let menuTitle: String
}

enum HintTone: Equatable {
    case orange
    case gold
    case muted
}

struct BottomHint: Equatable {
    let text: String
    let tone: HintTone
}

// MARK: - Pure UI Status Formatter (Fully Unit-Testable)
enum StatusFormatter {
    static func format(_ st: HelperState) -> DisplayStatus {
        if st.phase == .handshaking {
            let text = "正在与后台服务握手验证…"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · 握手中…")
        }
        if st.phase != .ready {
            let text = "后台服务未连接，请点击右下角「安装后台服务」"
            return DisplayStatus(text: text, tone: .orange, trayMode: .paused, menuTitle: "CN-WoW Patcher · \(text)")
        }
        switch st.sipStatus {
        case .restricted:
            let text = "SIP 调试限制未放行，无法读写游戏内存"
            return DisplayStatus(text: text, tone: .red, trayMode: .paused, menuTitle: "CN-WoW Patcher · \(text)")
        case .unknown:
            let text = "SIP 状态检测失败，无法确认调试限制是否放行"
            return DisplayStatus(text: text, tone: .orange, trayMode: .paused, menuTitle: "CN-WoW Patcher · \(text)")
        case .allowed:
            break
        }
        if !st.gameRunning {
            let text = st.enabled ? "等待游戏启动…" : "反和谐已暂停（新开游戏将保持原版）"
            let tone: StatusTone = st.enabled ? .gray : .orange
            let tray: TrayMode = st.enabled ? .ready : .paused
            return DisplayStatus(text: text, tone: tone, trayMode: tray, menuTitle: "CN-WoW Patcher · \(text)")
        }

        let retailSuffix: String
        let retailCompact: String
        switch st.retailPatchState {
        case 1:
            retailSuffix = "载入界面 → 12.0"
            retailCompact = "12.0"
        case 2:
            retailSuffix = "载入界面未匹配"
            retailCompact = "界面未匹配"
        case 3:
            retailSuffix = "载入界面写入失败"
            retailCompact = "界面写入失败"
        case 4:
            retailSuffix = "部分载入界面生效"
            retailCompact = "部分界面生效"
        case 5:
            retailSuffix = "载入界面已写入（末轮复核未验证）"
            retailCompact = "12.0未复核"
        case 6:
            retailSuffix = "载入界面 → 12.0"
            retailCompact = "12.0"
        default:
            retailSuffix = "载入界面扫描中…"
            retailCompact = "界面扫描中"
        }

        let fState = st.foreverState.isEmpty ? st.uncensorState : st.foreverState
        let rState = st.retailState.isEmpty ? st.uncensorState : st.retailState

        if st.hasForever && st.hasRetail && fState != rState {
            func shortBadge(_ s: String, isRetail: Bool) -> String {
                switch s {
                case "active":         return isRetail ? "已生效(\(retailCompact))" : "已验证"
                case "locked":         return "已锁定(未验证)"
                case "partial":        return "部分生效"
                case "perm_denied":    return "磁盘权限受限"
                case "region_unknown": return "区服未知"
                case "pinning":        return "锁定中…"
                case "calibrating":    return "校准中…"
                case "need_restart":   return "需重启"
                case "failed":         return "未命中"
                case "paused":         return "已暂停"
                case "non_cn":         return "外服跳过"
                default:               return "运行中"
                }
            }
            let text = "无限服：\(shortBadge(fState, isRetail: false)) · 正式服：\(shortBadge(rState, isRetail: true))"
            let tone: StatusTone
            let tray: TrayMode
            if fState == "failed" || rState == "failed" || (rState == "active" && st.retailPatchState == 3) {
                tone = .red
                tray = .ready
            } else if (fState == "active" || fState == "non_cn") && (rState == "active" || rState == "non_cn") {
                let retailDone = (rState != "active" || st.retailPatchState == 1 || st.retailPatchState == 6)
                let retailProblem = (rState == "active" && (st.retailPatchState == 2 || st.retailPatchState == 4 || st.retailPatchState == 5))
                tone = retailProblem ? .orange : .green
                tray = retailDone ? .active : .ready
            } else {
                tone = .orange
                tray = .ready
            }
            return DisplayStatus(text: text, tone: tone, trayMode: tray, menuTitle: "CN-WoW Patcher · \(text)")
        }

        let effState = st.hasForever ? fState : (st.hasRetail ? rState : st.uncensorState)
        switch effState {
        case "paused":
            let text = "游戏运行中（反和谐已暂停，保持原版）"
            return DisplayStatus(text: text, tone: .orange, trayMode: .paused, menuTitle: "CN-WoW Patcher · \(text)")
        case "calibrating":
            let text = "发现新版本，正在自动校准反和谐偏移…"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "pinning":
            let text = "已捕获游戏启动 · 共享内存直写锁定中…"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "need_restart":
            let text = "请重启一次游戏（反和谐需在游戏启动前开启）"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "failed":
            let text = "反和谐未命中，请重启游戏重试（查看日志）"
            return DisplayStatus(text: text, tone: .red, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "perm_denied":
            let text = "外置盘/目录被系统拦截（需开启完全磁盘访问权限）"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "region_unknown":
            let text = "未检测到区服配置，已安全跳过（登录国服后重启生效）"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "partial":
            let text = "部分生效 · 同端存在暂停进程（请查看日志）"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        case "non_cn":
            let text = "非国服客户端（无需处理，已自动跳过）"
            return DisplayStatus(text: text, tone: .green, trayMode: .active, menuTitle: "CN-WoW Patcher · \(text)")
        case "active", "locked":
            let isVerified = (effState == "active")
            let retailComplete = !st.hasRetail || st.retailPatchState == 1 || st.retailPatchState == 6
            let retailProblem = st.hasRetail && (st.retailPatchState == 2 || st.retailPatchState == 3 || st.retailPatchState == 4 || st.retailPatchState == 5)
            let allVerified = isVerified && retailComplete
            let tone: StatusTone = (isVerified && !retailProblem) ? .green : .orange
            let tray: TrayMode = allVerified ? .active : .ready
            let text: String
            if isVerified {
                if st.hasRetail && st.hasForever {
                    text = "已生效 · 魔兽 Forever + 正式服 (\(retailSuffix))"
                } else if st.hasRetail {
                    text = "已生效 · 正式服反和谐 + \(retailSuffix)"
                } else {
                    text = "已生效 · 反和谐已验证 (overrideArchive = 0)"
                }
            } else {
                if st.hasRetail && st.hasForever {
                    text = "已锁定（未读回 CVar） · Forever + 正式服 (\(retailSuffix))"
                } else if st.hasRetail {
                    text = "已锁定（未读回 CVar） · 正式服 + \(retailSuffix)"
                } else {
                    text = "已锁定 · 默认值已写入（未读回 CVar 验证）"
                }
            }
            let menuTitle = allVerified ? "已生效 · 反和谐运行中" : "CN-WoW Patcher · \(text)"
            return DisplayStatus(text: text, tone: tone, trayMode: tray, menuTitle: menuTitle)
        default:
            let text = "检测到运行中游戏 (\(st.procCount) 个进程)"
            return DisplayStatus(text: text, tone: .orange, trayMode: .ready, menuTitle: "CN-WoW Patcher · \(text)")
        }
    }

    static func daemonLabel(_ st: HelperState) -> String {
        if !st.enabled {
            return "后台常驻 · 已暂停"
        }
        if st.gameRunning {
            return "后台常驻 · 运行中"
        }
        return st.fastGear ? "后台常驻 · 待命" : "后台常驻 · 省电"
    }

    static func bottomHint(_ st: HelperState) -> BottomHint {
        if st.hasPermDenied {
            return BottomHint(
                text: "请勾选 \(kLaunchDaemonLabel) 放行外置盘，再重启游戏",
                tone: .orange
            )
        }
        if !st.enabled {
            return BottomHint(
                text: "当前已暂停反和谐，开启右侧开关后重新启动游戏即可恢复生效",
                tone: .muted
            )
        }
        if st.bnetRunning {
            return BottomHint(
                text: "从战网正常进入游戏即可自动生效 · 支持多开/重开独立处理",
                tone: .gold
            )
        }
        if st.gameRunning {
            return BottomHint(
                text: "游戏运行中（战网未运行，点上方按钮可重新打开战网）",
                tone: .muted
            )
        }
        if st.fastGear {
            return BottomHint(
                text: "后台已待命，正在等待战网启动",
                tone: .gold
            )
        }
        return BottomHint(
            text: "战网未运行，后台已进入低功耗省电待机（点上方按钮可打开战网）",
            tone: .muted
        )
    }
}
