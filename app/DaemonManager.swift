import Foundation
#if canImport(AppKit)
import AppKit
#endif

enum DaemonTrayMenuRole: Equatable {
    case toggleEnable
    case maintenancePrimary
    case maintenanceUninstall
    case alwaysEnabled
}

enum DaemonInstallOutcome: Equatable {
    case deployedPendingHandshake(warning: String?)
    case rolledBack(message: String)
    case incompleteRecovery(message: String)
    case failedBeforeCommit(message: String)
}

enum DaemonUninstallOutcome: Equatable {
    case uninstalledClean
    case uninstalledCleanupFailed(warning: String)
    case failed(message: String)
}

struct DaemonUninstallCompletionPlan: Equatable {
    let outcome: DaemonUninstallOutcome
    let shouldDisconnectAndClearState: Bool
    let logs: [String]
}

struct DaemonInstallCompletionPlan: Equatable {
    let outcome: DaemonInstallOutcome
    let logs: [String]
    let shouldVerifyHandshake: Bool
    let verifyGen: UInt64
    let shouldReconnectOnly: Bool
}

struct DaemonReadyPlan: Equatable {
    let logs: [String]
    let shouldOpenBattleNet: Bool
}

enum DaemonPrimaryAction: Equatable {
    case busy
    case install
    case update
    case reinstall
    case uninstall
}

struct DaemonControlsState: Equatable {
    let primaryAction: DaemonPrimaryAction
    let buttonTitle: String
    let buttonEnabled: Bool
    let menuDaemonTitle: String
    let menuDaemonEnabled: Bool
    let menuUninstallHidden: Bool
    let menuUninstallEnabled: Bool
}

struct DaemonDisconnectedIndicatorsState: Equatable {
    let sipText: String
    let sipTone: StatusTone
    let needsSIPProbe: Bool
    let statusText: String
    let statusTone: StatusTone
    let helperText: String
    let menuInfoTitle: String
}

/// Reference-type UI host protocol ensuring DaemonLifecycleSession mutations always finish
/// (releasing Swift exclusivity access on the class stored property) before any log or UI rendering reads back state.
protocol DaemonMaintenanceHost: AnyObject {
    var daemonSession: DaemonLifecycleSession { get set }
    var isHelperSocketOpen: Bool { get }
    func isDaemonInstalled() -> Bool
    func appendMaintenanceLog(_ message: String)
    func applyDaemonControls(_ controls: DaemonControlsState)
    func renderDisconnectedLocalIndicators()
}

extension DaemonMaintenanceHost {
    func refreshDaemonUI() {
        let installed = isDaemonInstalled()
        let controls = daemonSession.controlsState(installed: installed)
        applyDaemonControls(controls)
        guard !isHelperSocketOpen else { return }
        renderDisconnectedLocalIndicators()
    }

    @discardableResult
    func handleScheduledVerifyTimeout(expectedGen: UInt64) -> Bool {
        let msg = daemonSession.handleVerifyTimeout(expectedGen: expectedGen)
        guard let warning = msg else { return false }
        appendMaintenanceLog(warning)
        refreshDaemonUI()
        return true
    }

    func isTrayMenuRoleEnabled(_ role: DaemonTrayMenuRole) -> Bool {
        switch role {
        case .toggleEnable:
            return daemonSession.latestState.isConnected
        case .maintenancePrimary:
            return daemonSession.controlsState(installed: isDaemonInstalled()).menuDaemonEnabled
        case .maintenanceUninstall:
            let ctl = daemonSession.controlsState(installed: isDaemonInstalled())
            return !ctl.menuUninstallHidden && ctl.menuUninstallEnabled
        case .alwaysEnabled:
            return true
        }
    }

    #if canImport(AppKit)
    func validateTrayMenuItem(
        _ menuItem: NSMenuItem,
        enableItem: NSMenuItem?,
        daemonItem: NSMenuItem?,
        uninstallItem: NSMenuItem?
    ) -> Bool {
        if let enableItem = enableItem, menuItem === enableItem {
            return isTrayMenuRoleEnabled(.toggleEnable)
        }
        if let daemonItem = daemonItem, menuItem === daemonItem {
            let ctl = daemonSession.controlsState(installed: isDaemonInstalled())
            menuItem.title = ctl.menuDaemonTitle
            return ctl.menuDaemonEnabled
        }
        if let uninstallItem = uninstallItem, menuItem === uninstallItem {
            let ctl = daemonSession.controlsState(installed: isDaemonInstalled())
            menuItem.isHidden = ctl.menuUninstallHidden
            return !ctl.menuUninstallHidden && ctl.menuUninstallEnabled
        }
        return isTrayMenuRoleEnabled(.alwaysEnabled)
    }
    #endif
}

struct DaemonLifecycleSession {
    var latestState = HelperState()
    var daemonOpInProgress = false
    var pendingDaemonVerify = false
    private var requestedBattleNetForInstall = false
    private var armedBattleNetVerifyGen: UInt64? = nil
    var pendingOpenBattleNet: Bool {
        requestedBattleNetForInstall || armedBattleNetVerifyGen != nil
    }
    var daemonVerifyGen: UInt64 = 0
    var daemonHandshakeTimedOut = false

    /// Unified busy predicate shared by UI controls, install entry, and uninstall entry.
    var isMaintenanceBusy: Bool {
        daemonOpInProgress || pendingDaemonVerify
    }

    mutating func beginInstall(openBattleNetOnReady: Bool) -> Bool {
        guard !isMaintenanceBusy else { return false }
        daemonOpInProgress = true
        pendingDaemonVerify = false
        requestedBattleNetForInstall = openBattleNetOnReady
        armedBattleNetVerifyGen = nil
        daemonVerifyGen &+= 1
        daemonHandshakeTimedOut = false
        return true
    }

    mutating func applyInstallCompletion(ok: Bool, stderr: String) -> DaemonInstallCompletionPlan {
        daemonOpInProgress = false
        let outcome = DaemonManager.classifyInstallResult(ok: ok, stderr: stderr)
        switch outcome {
        case .deployedPendingHandshake(let warning):
            daemonVerifyGen &+= 1
            let expectedGen = daemonVerifyGen
            pendingDaemonVerify = true
            armedBattleNetVerifyGen = requestedBattleNetForInstall ? expectedGen : nil
            requestedBattleNetForInstall = false
            var logs: [String] = []
            if let w = warning, !w.isEmpty {
                logs.append("[警告] \(w)")
            }
            logs.append("[系统] 后台文件已部署至 \(kPrivilegedHelperPath)，正在等待 v\(kExpectedHelperVer) 握手校验…")
            return DaemonInstallCompletionPlan(
                outcome: outcome,
                logs: logs,
                shouldVerifyHandshake: true,
                verifyGen: expectedGen,
                shouldReconnectOnly: false
            )
        case .rolledBack(let msg):
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
            var logs: [String] = []
            if !msg.isEmpty {
                logs.append("[错误] 安装或更新后台服务失败（已回滚）: \(msg)")
            }
            return DaemonInstallCompletionPlan(
                outcome: outcome,
                logs: logs,
                shouldVerifyHandshake: false,
                verifyGen: daemonVerifyGen,
                shouldReconnectOnly: msg.contains("已自动回滚并恢复旧版服务") || msg.contains("旧版服务已恢复注册")
            )
        case .incompleteRecovery(let msg):
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
            latestState = HelperState()
            let detail = msg.isEmpty ? "请点击「重装后台服务」或卸载后重装" : msg
            return DaemonInstallCompletionPlan(
                outcome: outcome,
                logs: ["[错误] 后台服务恢复不完整: \(detail)"],
                shouldVerifyHandshake: false,
                verifyGen: daemonVerifyGen,
                shouldReconnectOnly: false
            )
        case .failedBeforeCommit(let msg):
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
            var logs: [String] = []
            if !msg.isEmpty {
                logs.append("[错误] 安装或更新后台服务失败: \(msg)")
            }
            return DaemonInstallCompletionPlan(
                outcome: outcome,
                logs: logs,
                shouldVerifyHandshake: false,
                verifyGen: daemonVerifyGen,
                shouldReconnectOnly: true
            )
        }
    }

    mutating func handleVerifyTimeout(expectedGen: UInt64) -> String? {
        guard pendingDaemonVerify, daemonVerifyGen == expectedGen else { return nil }
        pendingDaemonVerify = false
        requestedBattleNetForInstall = false
        armedBattleNetVerifyGen = nil
        daemonHandshakeTimedOut = true
        return "[警告] 后台服务已注册但 5 秒内未返回握手（服务未就绪），请查看日志后重试「重装后台服务」或卸载"
    }

    mutating func applyReadyState(_ st: HelperState) -> DaemonReadyPlan {
        latestState = st
        guard st.phase == .ready else {
            return DaemonReadyPlan(logs: [], shouldOpenBattleNet: false)
        }
        daemonHandshakeTimedOut = false
        var logs: [String] = []
        var openBnet = false
        if pendingDaemonVerify {
            let verifiedGen = daemonVerifyGen
            pendingDaemonVerify = false
            daemonVerifyGen &+= 1
            let wantOpen = (armedBattleNetVerifyGen == verifiedGen)
            armedBattleNetVerifyGen = nil
            if st.daemonMode && st.helperVersion == kExpectedHelperVer {
                logs.append("[系统] 后台服务 v\(st.helperVersion) 握手校验通过并正常运行")
                if wantOpen && st.sipOK {
                    openBnet = true
                }
            } else {
                let actual = st.daemonMode ? (st.helperVersion.isEmpty ? "未知版本" : st.helperVersion) : "旧按需模式"
                logs.append("[警告] 后台服务版本校验未通过（期望 \(kExpectedHelperVer)，实际 \(actual)），请重试更新")
            }
        }
        return DaemonReadyPlan(logs: logs, shouldOpenBattleNet: openBnet)
    }

    mutating func beginUninstall() -> Bool {
        guard !isMaintenanceBusy else { return false }
        daemonOpInProgress = true
        pendingDaemonVerify = false
        requestedBattleNetForInstall = false
        armedBattleNetVerifyGen = nil
        daemonVerifyGen &+= 1
        daemonHandshakeTimedOut = false
        return true
    }

    mutating func finishUninstall(ok: Bool) {
        _ = applyUninstallCompletion(ok: ok, stderr: "")
    }

    mutating func applyUninstallCompletion(ok: Bool, stderr: String) -> DaemonUninstallCompletionPlan {
        daemonOpInProgress = false
        let outcome = DaemonManager.classifyUninstallResult(ok: ok, stderr: stderr)
        switch outcome {
        case .uninstalledClean:
            pendingDaemonVerify = false
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
            daemonVerifyGen &+= 1
            latestState = HelperState()
            return DaemonUninstallCompletionPlan(
                outcome: outcome,
                shouldDisconnectAndClearState: true,
                logs: ["[系统] 已卸载后台服务与特权助手文件（已按设计保留锁文件与版本缓存）"]
            )
        case .uninstalledCleanupFailed(let warning):
            pendingDaemonVerify = false
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
            daemonVerifyGen &+= 1
            latestState = HelperState()
            return DaemonUninstallCompletionPlan(
                outcome: outcome,
                shouldDisconnectAndClearState: true,
                logs: [
                    "[系统] 已卸载后台服务与特权助手文件（已按设计保留锁文件与版本缓存）",
                    "[警告] \(warning)"
                ]
            )
        case .failed(let msg):
            let logs = msg.isEmpty ? [] : ["[错误] 卸载失败: \(msg)"]
            return DaemonUninstallCompletionPlan(
                outcome: outcome,
                shouldDisconnectAndClearState: false,
                logs: logs
            )
        }
    }

    mutating func handleDisconnect() {
        latestState.phase = .disconnected
        if !daemonOpInProgress && !pendingDaemonVerify {
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
        }
    }

    mutating func handleReconnectAttemptFailed() {
        if latestState.phase != .disconnected {
            latestState.phase = .disconnected
        }
        if !daemonOpInProgress && !pendingDaemonVerify {
            requestedBattleNetForInstall = false
            armedBattleNetVerifyGen = nil
        }
    }

    func controlsState(installed: Bool) -> DaemonControlsState {
        if isMaintenanceBusy {
            let btnTitle = daemonOpInProgress ? "处理中…" : "握手校验中…"
            let menuTitle = daemonOpInProgress ? "后台服务维护进行中…" : "后台服务握手校验中…"
            return DaemonControlsState(
                primaryAction: .busy,
                buttonTitle: btnTitle,
                buttonEnabled: false,
                menuDaemonTitle: menuTitle,
                menuDaemonEnabled: false,
                menuUninstallHidden: true,
                menuUninstallEnabled: false
            )
        }
        if latestState.isDaemonOutdated {
            if installed {
                return DaemonControlsState(
                    primaryAction: .update,
                    buttonTitle: "更新后台服务",
                    buttonEnabled: true,
                    menuDaemonTitle: "更新后台服务到 \(kAppVersion)",
                    menuDaemonEnabled: true,
                    menuUninstallHidden: false,
                    menuUninstallEnabled: true
                )
            } else {
                return DaemonControlsState(
                    primaryAction: .install,
                    buttonTitle: "安装后台服务",
                    buttonEnabled: true,
                    menuDaemonTitle: "安装后台服务（一次授权，后续免密）",
                    menuDaemonEnabled: true,
                    menuUninstallHidden: true,
                    menuUninstallEnabled: true
                )
            }
        }
        if installed && !latestState.isConnected {
            return DaemonControlsState(
                primaryAction: .reinstall,
                buttonTitle: "重装后台服务",
                buttonEnabled: true,
                menuDaemonTitle: "重装后台服务 (\(kAppVersion))",
                menuDaemonEnabled: true,
                menuUninstallHidden: false,
                menuUninstallEnabled: true
            )
        }
        if installed {
            return DaemonControlsState(
                primaryAction: .uninstall,
                buttonTitle: "卸载后台服务",
                buttonEnabled: true,
                menuDaemonTitle: "卸载后台服务",
                menuDaemonEnabled: true,
                menuUninstallHidden: true,
                menuUninstallEnabled: true
            )
        }
        return DaemonControlsState(
            primaryAction: .install,
            buttonTitle: "安装后台服务",
            buttonEnabled: true,
            menuDaemonTitle: "安装后台服务（一次授权，后续免密）",
            menuDaemonEnabled: true,
            menuUninstallHidden: true,
            menuUninstallEnabled: true
        )
    }

    func disconnectedIndicatorsState(cachedLocalSIP: SIPDebugStatus?, installed: Bool) -> DaemonDisconnectedIndicatorsState {
        let sipText: String
        let sipTone: StatusTone
        let needsSIPProbe: Bool
        let statusText: String
        var statusTone: StatusTone = .orange

        if let sipStatus = cachedLocalSIP {
            needsSIPProbe = false
            switch sipStatus {
            case .allowed:
                sipText = "SIP 调试：已放行"
                sipTone = .green
                if daemonOpInProgress {
                    statusText = "正在维护后台服务，请稍候…"
                } else if pendingDaemonVerify {
                    statusText = "正在连接并校验后台服务，请稍候…"
                } else if daemonHandshakeTimedOut && installed {
                    statusText = "后台服务已注册但未就绪，请点击「重装后台服务」或从菜单栏卸载"
                } else if installed {
                    statusText = "检测到旧版或未运行的后台服务，请点击「重装后台服务」"
                } else {
                    statusText = "请点击右下角「安装后台服务」（仅需输入一次密码）"
                }
            case .restricted:
                sipText = "SIP 调试：未放行"
                sipTone = .red
                statusText = "请先在恢复模式执行 csrutil enable --without debug"
                statusTone = .red
            case .unknown:
                sipText = "SIP 状态：检测失败"
                sipTone = .orange
                if daemonOpInProgress {
                    statusText = "正在维护后台服务，请稍候…"
                } else if pendingDaemonVerify {
                    statusText = "正在连接并校验后台服务，请稍候…"
                } else {
                    statusText = "SIP 状态检测失败，无法确认调试限制（可先安装后台服务复检）"
                }
            }
        } else {
            needsSIPProbe = true
            sipText = "SIP：检测中…"
            sipTone = .gray
            if daemonOpInProgress {
                statusText = "正在维护后台服务，请稍候…"
            } else if pendingDaemonVerify {
                statusText = "正在连接并校验后台服务，请稍候…"
            } else {
                statusText = "正在检测系统环境…"
            }
        }

        let helperText: String
        let menuInfoTitle: String
        if daemonOpInProgress {
            helperText = "后台服务：维护中…"
            menuInfoTitle = "CN-WoW Patcher · 维护中…"
        } else if pendingDaemonVerify {
            helperText = "后台服务：等待握手…"
            menuInfoTitle = "CN-WoW Patcher · 等待握手…"
        } else {
            helperText = "后台服务：未连接"
            menuInfoTitle = "CN-WoW Patcher · 未连接"
        }

        return DaemonDisconnectedIndicatorsState(
            sipText: sipText,
            sipTone: sipTone,
            needsSIPProbe: needsSIPProbe,
            statusText: statusText,
            statusTone: statusTone,
            helperText: helperText,
            menuInfoTitle: menuInfoTitle
        )
    }
}

enum DaemonManager {
    static func shellSingleQuote(_ s: String) -> String {
        return "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    /// Parse local `csrutil status` exit code & stdout/stderr into tri-state SIPDebugStatus.
    /// Command failure or unrecognized output yields `.unknown` instead of falsely claiming `.restricted`.
    static func parseLocalSIPStatus(exitCode: Int32, output: String) -> SIPDebugStatus {
        guard exitCode == 0 else { return .unknown }
        if output.contains("Debugging Restrictions: disabled") {
            return .allowed
        }
        if output.contains("Debugging Restrictions: enabled") {
            return .restricted
        }
        if output.contains("status: disabled") {
            return .allowed
        }
        if output.contains("status: enabled") {
            return .restricted
        }
        return .unknown
    }

    private static func pathExistsIncludingBrokenSymlink(_ path: String) -> Bool {
        var st = stat()
        return lstat(path, &st) == 0
    }

    /// True if ANY owned LaunchDaemon runtime or transaction artifact exists on disk
    /// (plist, privileged helper, socket, .new, .bak, or .bak.tx.*), so partial uninstalls
    /// keep retry-uninstall / reinstall accessible until cleanup completes.
    /// Intentionally ignores /var/run/cnwow-patcher.pid and offsets.tsv.
    static func hasInstalledDaemonArtifacts(
        dstPlist: String = kLaunchDaemonPlist,
        dstBin: String = kPrivilegedHelperPath,
        sockPath: String = kSockPath
    ) -> Bool {
        let fixedPaths = [
            dstPlist, dstBin, sockPath,
            dstPlist + ".new", dstPlist + ".bak",
            dstBin + ".new", dstBin + ".bak"
        ]
        for p in fixedPaths {
            if pathExistsIncludingBrokenSymlink(p) {
                return true
            }
        }
        for base in [dstPlist, dstBin] {
            let url = URL(fileURLWithPath: base)
            let dirPath = url.deletingLastPathComponent().path
            let txPrefix = url.lastPathComponent + ".bak.tx."
            if let entries = try? FileManager.default.contentsOfDirectory(atPath: dirPath) {
                for name in entries where name.hasPrefix(txPrefix) {
                    if pathExistsIncludingBrokenSymlink((dirPath as NSString).appendingPathComponent(name)) {
                        return true
                    }
                }
            }
        }
        return false
    }

    static var isLaunchDaemonInstalled: Bool {
        hasInstalledDaemonArtifacts()
    }

    static func classifyUninstallResult(ok: Bool, stderr: String) -> DaemonUninstallOutcome {
        let trimmed = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
        if ok {
            return .uninstalledClean
        }
        if trimmed.contains("后台服务文件已卸载") {
            return .uninstalledCleanupFailed(warning: trimmed)
        }
        return .failed(message: trimmed)
    }

    static func classifyInstallResult(ok: Bool, stderr: String) -> DaemonInstallOutcome {
        let trimmed = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
        if ok {
            return .deployedPendingHandshake(warning: trimmed.isEmpty ? nil : trimmed)
        }
        if trimmed.contains("新版后台服务已部署") {
            return .deployedPendingHandshake(warning: trimmed)
        }
        if trimmed.contains("未能完整还原")
            || trimmed.contains("未能自动拉起旧服务")
            || trimmed.contains("未能自动恢复")
            || trimmed.contains("未能清理") {
            return .incompleteRecovery(message: trimmed)
        }
        if trimmed.contains("已自动回滚并恢复旧版服务")
            || trimmed.contains("旧版服务已恢复注册")
            || trimmed.contains("已自动回滚并还原原有后台文件")
            || trimmed.contains("已自动回滚并还原原有残余后台文件")
            || trimmed.contains("已清理未完成的安装文件") {
            return .rolledBack(message: trimmed)
        }
        return .failedBeforeCommit(message: trimmed)
    }

    /// Diagnose an unacquired maintenance lock directory, distinguishing an active owner PID from
    /// a determinably stale leftover lock (never auto-breaking or touching the helper PID lockfile).
    private static func makeMaintLockBusySnippet(qLock: String, qLockOwner: String) -> String {
        return """
        owner_pid=""; \
        if [ -f \(qLockOwner) ]; then owner_pid="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
        if [ -z "$owner_pid" ]; then \
            sleep 0.1; \
            if [ -f \(qLockOwner) ]; then owner_pid="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
        fi; \
        case "$owner_pid" in \
            ''|*[!0-9]*) owner_is_num=0 ;; \
            *) owner_is_num=1 ;; \
        esac; \
        if [ "$owner_is_num" -eq 1 ]; then \
            if kill -0 "$owner_pid" 2>/dev/null || ps -p "$owner_pid" >/dev/null 2>&1; then \
                echo "另一项后台服务维护操作正在进行中，请稍后重试" >&2; \
            else \
                printf '检测到上次维护异常中断遗留的过期维护锁（原进程 PID %s 已不存在），请手动清理维护锁目录后重试：%s\\n' "$owner_pid" \(qLock) >&2; \
            fi; \
        else \
            printf '检测到异常或遗留的维护锁目录（缺少有效所有者记录），请确认无维护操作在运行后手动清理维护锁目录并重试：%s\\n' \(qLock) >&2; \
        fi; \
        exit 1
        """
    }

    static func makeStopHelpersSnippet(label: String = kLaunchDaemonLabel) -> String {
        let qLabel = shellSingleQuote("system/\(label)")
        return """
        launchctl bootout \(qLabel) 2>/dev/null || true; \
        i=0; \
        while [ $i -lt 30 ]; do \
            if ! launchctl print \(qLabel) >/dev/null 2>&1 \
                && ! pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                && ! pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then break; fi; \
            if [ $i -eq 4 ]; then \
                launchctl bootout \(qLabel) 2>/dev/null || true; \
                pkill -u 0 -x com.cnwow.patcher.helper 2>/dev/null || true; \
                pkill -u 0 -x cnwow-helper 2>/dev/null || true; \
            elif [ $i -eq 12 ]; then \
                launchctl bootout \(qLabel) 2>/dev/null || true; \
                pkill -9 -u 0 -x com.cnwow.patcher.helper 2>/dev/null || true; \
                pkill -9 -u 0 -x cnwow-helper 2>/dev/null || true; \
            fi; \
            sleep 0.1; \
            i=$((i + 1)); \
        done; \
        if launchctl print \(qLabel) >/dev/null 2>&1 \
            || pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
            || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then \
            echo "旧后台服务未能停止，已中止操作" >&2; exit 1; \
        fi
        """
    }

    /// Strict set -e uninstall script with atomic maintenance lock; guards lock acquisition against INT/TERM,
    /// stops service, verifies removal, verifies own lock release without false-failing on handoff,
    /// and NEVER unlinks /var/run/cnwow-patcher.pid.
    static func makeUninstallScript(
        dstBin: String = kPrivilegedHelperPath,
        dstPlist: String = kLaunchDaemonPlist,
        sockPath: String = kSockPath,
        label: String = kLaunchDaemonLabel,
        maintLock: String = kMaintLockDir
    ) -> String {
        let stop         = makeStopHelpersSnippet(label: label)
        let qDstBin      = shellSingleQuote(dstBin)
        let qStagedBin   = shellSingleQuote(dstBin + ".new")
        let qBakBin      = shellSingleQuote(dstBin + ".bak")
        let qPlist       = shellSingleQuote(dstPlist)
        let qStagedPlist = shellSingleQuote(dstPlist + ".new")
        let qBakPlist    = shellSingleQuote(dstPlist + ".bak")
        let qSock        = shellSingleQuote(sockPath)
        let qLock        = shellSingleQuote(maintLock)
        let qLockOwner   = shellSingleQuote(maintLock + "/owner")
        let lockBusy     = makeMaintLockBusySnippet(qLock: qLock, qLockOwner: qLockOwner)
        return """
        set -e; \
        lock_held=0; \
        wrote_owner=0; \
        acquiring_lock=1; \
        pending_sig_rc=0; \
        uninstalled=0; \
        cleanup_exit() { \
            exit_rc=$?; \
            set +e; \
            trap '' INT TERM; \
            lock_err=0; \
            if [ "$lock_held" -eq 1 ]; then \
                pre_owner=""; \
                if [ -f \(qLockOwner) ]; then pre_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                if [ "$wrote_owner" -eq 1 ] && [ -n "$pre_owner" ] && [ "$pre_owner" != "$$" ]; then \
                    :; \
                elif ! rm -rf \(qLock); then \
                    if [ -e \(qLock) ] || [ -L \(qLock) ]; then \
                        cur_owner=""; \
                        if [ -f \(qLockOwner) ]; then cur_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                        if [ -z "$cur_owner" ] || [ "$cur_owner" = "$$" ]; then lock_err=1; fi; \
                    fi; \
                elif [ -e \(qLock) ] || [ -L \(qLock) ]; then \
                    cur_owner=""; \
                    if [ -f \(qLockOwner) ]; then cur_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                    if [ "$wrote_owner" -eq 1 ] && [ "$cur_owner" = "$$" ]; then lock_err=1; fi; \
                fi; \
            fi; \
            if [ "$lock_err" -ne 0 ]; then \
                if [ "$uninstalled" -eq 1 ]; then \
                    printf '%s%s\\n' "后台服务文件已卸载，但释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                else \
                    printf '%s%s\\n' "释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                fi; \
                if [ "$exit_rc" -eq 0 ]; then exit 1; fi; \
            fi; \
            exit "$exit_rc"; \
        }; \
        on_signal() { \
            sig_rc=$1; \
            prev_rc=${2:-0}; \
            if [ "$acquiring_lock" -eq 1 ]; then \
                pending_sig_rc=$sig_rc; \
                return "$prev_rc"; \
            fi; \
            trap '' INT TERM; \
            exit "$sig_rc"; \
        }; \
        trap cleanup_exit EXIT; \
        trap 'on_signal 130 $?' INT; \
        trap 'on_signal 143 $?' TERM; \
        set +e; \
        if [ "$pending_sig_rc" -eq 0 ] && (trap '' INT TERM; exec mkdir \(qLock) 2>/dev/null); then \
            lock_held=1; \
            if printf '%s\\n' "$$" > \(qLockOwner) 2>/dev/null; then wrote_owner=1; fi; \
        fi; \
        acquiring_lock=0; \
        set -e; \
        if [ "$pending_sig_rc" -ne 0 ]; then \
            exit "$pending_sig_rc"; \
        fi; \
        if [ "$lock_held" -eq 0 ]; then \
            \(lockBusy); \
        fi; \
        \(stop); \
        rm -f \(qPlist) \(qDstBin) \(qSock) \(qStagedPlist) \(qBakPlist) \(qStagedBin) \(qBakBin) 2>/dev/null || true; \
        for tx_f in \(qBakPlist).tx.* \(qBakBin).tx.*; do \
            if [ -e "$tx_f" ] || [ -L "$tx_f" ]; then rm -f "$tx_f" 2>/dev/null || true; fi; \
        done; \
        rem_err=0; \
        if [ -e \(qPlist) ] || [ -L \(qPlist) ] || [ -e \(qDstBin) ] || [ -L \(qDstBin) ] || [ -e \(qSock) ] || [ -L \(qSock) ] \
            || [ -e \(qStagedPlist) ] || [ -L \(qStagedPlist) ] || [ -e \(qBakPlist) ] || [ -L \(qBakPlist) ] \
            || [ -e \(qStagedBin) ] || [ -L \(qStagedBin) ] || [ -e \(qBakBin) ] || [ -L \(qBakBin) ]; then \
            rem_err=1; \
        fi; \
        for tx_f in \(qBakPlist).tx.* \(qBakBin).tx.*; do \
            if [ -e "$tx_f" ] || [ -L "$tx_f" ]; then rem_err=1; fi; \
        done; \
        if [ "$rem_err" -ne 0 ]; then \
            echo "部分后台服务文件未能删除，卸载未完成" >&2; exit 1; \
        fi; \
        uninstalled=1
        """
    }

    /// Transactional install/upgrade script:
    ///   0. Register EXIT/INT/TERM handlers before acquiring atomic root maintenance lock with PID owner stamp.
    ///   1. Preserve any prior .bak recovery copy from an earlier incomplete rollback; use per-tx backup paths if needed.
    ///   2. Copy helper into root-owned dir & verify embedded SHA-256 + codesign (no blind re-signing);
    ///      write fixed LaunchDaemon plist directly into root-owned /Library/LaunchDaemons (no /tmp plist!).
    ///   3. Backup existing binary + plist when upgrading, stop old service, swap files, and launchctl bootstrap.
    ///   4. On failure/signal before commit: idempotently roll back without deleting prior .bak; on exit cleanup,
    ///      verify own lock release without false-failing on legitimate handoff; NEVER unlink PID lockfile.
    static func makeInstallScript(
        srcBin: String,
        expectedSHA256: String = kExpectedHelperSHA256,
        plistXML: String = DaemonManager.makeLaunchDaemonPlistXML(),
        dstDir: String = kPrivilegedHelperDir,
        dstBin: String = kPrivilegedHelperPath,
        dstPlist: String = kLaunchDaemonPlist,
        label: String = kLaunchDaemonLabel,
        maintLock: String = kMaintLockDir
    ) -> String {
        let qSrcBin      = shellSingleQuote(srcBin)
        let qSha         = shellSingleQuote(expectedSHA256)
        let qPlistB64    = shellSingleQuote(Data(plistXML.utf8).base64EncodedString())
        let qLabel       = shellSingleQuote("system/\(label)")
        let qDstDir      = shellSingleQuote(dstDir)
        let qDstBin      = shellSingleQuote(dstBin)
        let qStagedBin   = shellSingleQuote(dstBin + ".new")
        let qBakBin      = shellSingleQuote(dstBin + ".bak")
        let qPlist       = shellSingleQuote(dstPlist)
        let qStagedPlist = shellSingleQuote(dstPlist + ".new")
        let qBakPlist    = shellSingleQuote(dstPlist + ".bak")
        let qLock        = shellSingleQuote(maintLock)
        let qLockOwner   = shellSingleQuote(maintLock + "/owner")
        let lockBusy     = makeMaintLockBusySnippet(qLock: qLock, qLockOwner: qLockOwner)
        return """
        set -e; \
        lock_held=0; \
        wrote_owner=0; \
        acquiring_lock=1; \
        pending_sig_rc=0; \
        in_critical=0; \
        in_recover_old=0; \
        in_bootstrap=0; \
        committed=0; \
        rolling_back=0; \
        had_old_bin=0; \
        had_old_plist=0; \
        had_old_svc=0; \
        prev_bak_bin=0; \
        prev_bak_plist=0; \
        own_bak_bin=0; \
        own_bak_plist=0; \
        cur_bak_bin=\(qBakBin); \
        cur_bak_plist=\(qBakPlist); \
        cleanup_staged() { rm -f \(qStagedBin) \(qStagedPlist) || true; }; \
        cleanup_exit() { \
            exit_rc=$?; \
            set +e; \
            trap '' INT TERM; \
            clean_err=0; \
            lock_err=0; \
            if [ "$lock_held" -eq 1 ]; then \
                if ! rm -f \(qStagedBin) \(qStagedPlist); then clean_err=1; fi; \
                if [ "$committed" -eq 1 ]; then \
                    if ! rm -f \(qBakBin) \(qBakPlist); then clean_err=1; fi; \
                    for tx_bak in \(qBakBin).tx.* \(qBakPlist).tx.*; do \
                        if [ -e "$tx_bak" ] || [ -L "$tx_bak" ]; then \
                            if ! rm -f "$tx_bak"; then clean_err=1; fi; \
                        fi; \
                    done; \
                elif [ "$rolling_back" -eq 0 ]; then \
                    if [ "$own_bak_bin" -eq 1 ] && ! rm -f "$cur_bak_bin"; then clean_err=1; fi; \
                    if [ "$own_bak_plist" -eq 1 ] && ! rm -f "$cur_bak_plist"; then clean_err=1; fi; \
                fi; \
                pre_owner=""; \
                if [ -f \(qLockOwner) ]; then pre_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                if [ "$wrote_owner" -eq 1 ] && [ -n "$pre_owner" ] && [ "$pre_owner" != "$$" ]; then \
                    :; \
                elif ! rm -rf \(qLock); then \
                    if [ -e \(qLock) ] || [ -L \(qLock) ]; then \
                        cur_owner=""; \
                        if [ -f \(qLockOwner) ]; then cur_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                        if [ -z "$cur_owner" ] || [ "$cur_owner" = "$$" ]; then lock_err=1; fi; \
                    fi; \
                elif [ -e \(qLock) ] || [ -L \(qLock) ]; then \
                    cur_owner=""; \
                    if [ -f \(qLockOwner) ]; then cur_owner="$(cat \(qLockOwner) 2>/dev/null || true)"; fi; \
                    if [ "$wrote_owner" -eq 1 ] && [ "$cur_owner" = "$$" ]; then lock_err=1; fi; \
                fi; \
            fi; \
            if [ "$clean_err" -ne 0 ] && [ "$lock_err" -ne 0 ]; then \
                if [ "$committed" -eq 1 ]; then \
                    printf '%s%s\\n' "新版后台服务已部署，但清理临时或备份文件及释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                else \
                    printf '%s%s\\n' "清理临时或备份文件及释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                fi; \
            elif [ "$lock_err" -ne 0 ]; then \
                if [ "$committed" -eq 1 ]; then \
                    printf '%s%s\\n' "新版后台服务已部署，但释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                else \
                    printf '%s%s\\n' "释放维护锁失败，请手动清理维护锁目录后重试维护：" \(qLock) >&2; \
                fi; \
            elif [ "$clean_err" -ne 0 ]; then \
                if [ "$committed" -eq 1 ]; then \
                    echo "新版后台服务已部署，但清理临时或备份文件失败（维护锁已释放）" >&2; \
                else \
                    echo "清理临时或备份文件失败（维护锁已释放）" >&2; \
                fi; \
            fi; \
            if [ "$exit_rc" -eq 0 ] && { [ "$clean_err" -ne 0 ] || [ "$lock_err" -ne 0 ]; }; then exit 1; fi; \
            exit "$exit_rc"; \
        }; \
        rollback_and_fail() { \
            rb_rc=${1:-1}; \
            rb_prefix=${2:-"新版后台启动失败，"}; \
            set +e; \
            trap '' INT TERM; \
            if [ "$rolling_back" -eq 1 ]; then exit "$rb_rc"; fi; \
            rolling_back=1; \
            in_critical=0; \
            in_bootstrap=0; \
            rm -f \(qStagedBin) \(qStagedPlist); \
            if [ "$had_old_bin" -eq 1 ] && [ "$had_old_plist" -eq 1 ]; then \
                if [ -f "$cur_bak_bin" ] && [ -f "$cur_bak_plist" ] && mv -f "$cur_bak_bin" \(qDstBin) 2>/dev/null && mv -f "$cur_bak_plist" \(qPlist) 2>/dev/null; then \
                    if [ "$had_old_svc" -eq 1 ]; then \
                        if launchctl print \(qLabel) >/dev/null 2>&1; then \
                            echo "${rb_prefix}已自动回滚并恢复旧版服务" >&2; \
                        elif pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then \
                            echo "${rb_prefix}已还原旧版文件，但旧后台进程仍在退出中故未能自动恢复服务注册，请点击「重装后台服务」或卸载后重装" >&2; \
                        elif launchctl bootstrap system \(qPlist) >/dev/null 2>&1 && launchctl print \(qLabel) >/dev/null 2>&1; then \
                            echo "${rb_prefix}已自动回滚并恢复旧版服务" >&2; \
                        else \
                            echo "${rb_prefix}已还原旧版文件但未能自动拉起旧服务" >&2; \
                        fi; \
                    else \
                        echo "${rb_prefix}已自动回滚并还原原有后台文件（原服务在操作前未运行）" >&2; \
                    fi; \
                else \
                    echo "${rb_prefix}且旧版文件未能完整还原，请点击「重装后台服务」或卸载后重装" >&2; \
                fi; \
            elif [ "$had_old_bin" -eq 1 ] || [ "$had_old_plist" -eq 1 ]; then \
                rb_ok=1; \
                if [ "$had_old_bin" -eq 1 ]; then mv -f "$cur_bak_bin" \(qDstBin) 2>/dev/null || rb_ok=0; else rm -f \(qDstBin) 2>/dev/null || rb_ok=0; fi; \
                if [ "$had_old_plist" -eq 1 ]; then mv -f "$cur_bak_plist" \(qPlist) 2>/dev/null || rb_ok=0; else rm -f \(qPlist) 2>/dev/null || rb_ok=0; fi; \
                if [ "$rb_ok" -eq 1 ]; then \
                    echo "${rb_prefix}已自动回滚并还原原有残余后台文件（原服务在操作前不完整）" >&2; \
                else \
                    echo "${rb_prefix}且原有残余后台文件未能完整还原，请点击「重装后台服务」或卸载后重装" >&2; \
                fi; \
            else \
                rm -f \(qDstBin) \(qPlist) 2>/dev/null || true; \
                if [ -e \(qDstBin) ] || [ -e \(qPlist) ]; then \
                    echo "${rb_prefix}且部分安装文件未能清理，请手动检查或点击卸载" >&2; \
                else \
                    echo "${rb_prefix}已清理未完成的安装文件" >&2; \
                fi; \
            fi; \
            exit "$rb_rc"; \
        }; \
        on_signal() { \
            sig_rc=$1; \
            prev_rc=${2:-0}; \
            if [ "$acquiring_lock" -eq 1 ]; then \
                pending_sig_rc=$sig_rc; \
                return "$prev_rc"; \
            fi; \
            trap '' INT TERM; \
            if [ "$committed" -eq 1 ]; then \
                echo "新版后台服务已部署，收尾阶段收到中断信号，请等待版本握手校验" >&2; \
                exit "$sig_rc"; \
            fi; \
            if [ "$in_bootstrap" -eq 1 ] && launchctl print \(qLabel) >/dev/null 2>&1; then \
                committed=1; \
                in_critical=0; \
                in_bootstrap=0; \
                echo "新版后台服务已部署，收尾阶段收到中断信号，请等待版本握手校验" >&2; \
                exit "$sig_rc"; \
            fi; \
            if [ "$in_recover_old" -eq 1 ]; then \
                in_recover_old=0; \
                in_critical=0; \
                if launchctl print \(qLabel) >/dev/null 2>&1; then \
                    echo "旧后台服务停止超时，恢复过程中收到中断信号，但旧版服务已恢复注册" >&2; \
                else \
                    echo "旧后台服务停止超时，恢复旧版服务注册过程中被中断而未能自动恢复，请点击「重装后台服务」或卸载后重装" >&2; \
                fi; \
                exit "$sig_rc"; \
            fi; \
            if [ "$in_critical" -eq 1 ]; then \
                rollback_and_fail "$sig_rc" "安装/更新过程被中断，"; \
            fi; \
            exit "$sig_rc"; \
        }; \
        trap cleanup_exit EXIT; \
        trap 'on_signal 130 $?' INT; \
        trap 'on_signal 143 $?' TERM; \
        set +e; \
        if [ "$pending_sig_rc" -eq 0 ] && (trap '' INT TERM; exec mkdir \(qLock) 2>/dev/null); then \
            lock_held=1; \
            if printf '%s\\n' "$$" > \(qLockOwner) 2>/dev/null; then wrote_owner=1; fi; \
        fi; \
        acquiring_lock=0; \
        set -e; \
        if [ "$pending_sig_rc" -ne 0 ]; then \
            exit "$pending_sig_rc"; \
        fi; \
        if [ "$lock_held" -eq 0 ]; then \
            \(lockBusy); \
        fi; \
        if [ -e \(qBakBin) ] || [ -L \(qBakBin) ]; then prev_bak_bin=1; fi; \
        if [ -e \(qBakPlist) ] || [ -L \(qBakPlist) ]; then prev_bak_plist=1; fi; \
        if [ "$prev_bak_bin" -eq 1 ]; then cur_bak_bin=\(qBakBin).tx.$$; else cur_bak_bin=\(qBakBin); fi; \
        if [ "$prev_bak_plist" -eq 1 ]; then cur_bak_plist=\(qBakPlist).tx.$$; else cur_bak_plist=\(qBakPlist); fi; \
        mkdir -p \(qDstDir); \
        rm -f \(qStagedBin) \(qStagedPlist); \
        if ! (cp \(qSrcBin) \(qStagedBin) && chown root:wheel \(qStagedBin) && chmod 755 \(qStagedBin)); then \
            cleanup_staged; \
            echo "复制新版后台组件失败（请先将 CN-WoW Patcher.app 拖入「应用程序」文件夹，勿在下载/桌面目录直接运行；原服务未受影响）" >&2; \
            exit 1; \
        fi; \
        if [ -z \(qSha) ] || [ "$(shasum -a 256 \(qStagedBin) | awk '{print $1}')" != \(qSha) ]; then \
            cleanup_staged; \
            echo "后台组件 SHA-256 校验不匹配（若曾执行过带 --deep 的 codesign 放行命令，请重新解压覆盖 .app 后仅运行不带 --deep 的放行命令；原服务未受影响）" >&2; \
            exit 1; \
        fi; \
        if ! codesign --verify --strict \(qStagedBin) >/dev/null 2>&1; then \
            cleanup_staged; \
            echo "后台组件代码签名校验失败，请重新下载官方安装包（原服务未受影响）" >&2; \
            exit 1; \
        fi; \
        if ! (printf '%s' \(qPlistB64) | base64 -d > \(qStagedPlist) && chown root:wheel \(qStagedPlist) && chmod 644 \(qStagedPlist) && plutil -lint \(qStagedPlist) >/dev/null 2>&1); then \
            cleanup_staged; \
            echo "后台服务配置生成校验失败，已中止（原服务未受影响）" >&2; \
            exit 1; \
        fi; \
        if [ -f \(qDstBin) ]; then \
            own_bak_bin=1; \
            if ! cp -p \(qDstBin) "$cur_bak_bin"; then \
                echo "备份旧版后台组件失败，已中止（原服务未受影响）" >&2; \
                exit 1; \
            fi; \
            had_old_bin=1; \
        fi; \
        if [ -f \(qPlist) ]; then \
            own_bak_plist=1; \
            if ! cp -p \(qPlist) "$cur_bak_plist"; then \
                echo "备份旧版后台配置失败，已中止（原服务未受影响）" >&2; \
                exit 1; \
            fi; \
            had_old_plist=1; \
        fi; \
        try_stop_helpers() { \
            launchctl bootout \(qLabel) 2>/dev/null || true; \
            i=0; \
            while [ $i -lt 30 ]; do \
                if ! launchctl print \(qLabel) >/dev/null 2>&1 \
                    && ! pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                    && ! pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then return 0; fi; \
                if [ $i -eq 4 ]; then \
                    launchctl bootout \(qLabel) 2>/dev/null || true; \
                    pkill -u 0 -x com.cnwow.patcher.helper 2>/dev/null || true; \
                    pkill -u 0 -x cnwow-helper 2>/dev/null || true; \
                elif [ $i -eq 12 ]; then \
                    launchctl bootout \(qLabel) 2>/dev/null || true; \
                    pkill -9 -u 0 -x com.cnwow.patcher.helper 2>/dev/null || true; \
                    pkill -9 -u 0 -x cnwow-helper 2>/dev/null || true; \
                fi; \
                sleep 0.1; \
                i=$((i + 1)); \
            done; \
            if launchctl print \(qLabel) >/dev/null 2>&1 \
                || pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then \
                return 1; \
            fi; \
            return 0; \
        }; \
        if launchctl print \(qLabel) >/dev/null 2>&1; then had_old_svc=1; fi; \
        in_critical=1; \
        if ! try_stop_helpers; then \
            svc_still_reg=0; \
            proc_still_alive=0; \
            if launchctl print \(qLabel) >/dev/null 2>&1; then svc_still_reg=1; fi; \
            if pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then proc_still_alive=1; fi; \
            if [ "$had_old_svc" -eq 1 ] && [ "$svc_still_reg" -eq 0 ] && [ "$proc_still_alive" -eq 1 ]; then \
                sleep 0.2; \
                proc_still_alive=0; \
                if pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                    || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then proc_still_alive=1; fi; \
            fi; \
            if [ "$had_old_svc" -eq 1 ] && [ "$svc_still_reg" -eq 0 ]; then \
                in_recover_old=1; \
                in_critical=0; \
                if [ "$proc_still_alive" -eq 0 ] && [ "$had_old_bin" -eq 1 ] && [ "$had_old_plist" -eq 1 ]; then \
                    if launchctl bootstrap system \(qPlist) >/dev/null 2>&1 \
                        && launchctl print \(qLabel) >/dev/null 2>&1; then \
                        trap '' INT TERM; \
                        in_recover_old=0; \
                        echo "旧后台服务停止超时，已自动回滚并恢复旧版服务" >&2; \
                    else \
                        trap '' INT TERM; \
                        in_recover_old=0; \
                        echo "旧后台服务停止超时，且原服务注册已注销后未能自动恢复，请点击「重装后台服务」或卸载后重装" >&2; \
                    fi; \
                else \
                    trap '' INT TERM; \
                    in_recover_old=0; \
                    echo "旧后台服务进程未能停止，且原服务注册已注销而未能自动恢复，请待旧进程退出后点击「重装后台服务」或卸载后重装" >&2; \
                fi; \
            elif [ "$svc_still_reg" -eq 1 ]; then \
                trap '' INT TERM; \
                in_critical=0; \
                echo "旧后台服务未能停止，已中止操作（原服务注册未丢失）" >&2; \
            else \
                trap '' INT TERM; \
                in_critical=0; \
                echo "旧后台服务进程未能停止，已中止操作" >&2; \
            fi; \
            exit 1; \
        fi; \
        if ! mv -f \(qStagedBin) \(qDstBin); then \
            rollback_and_fail 1; \
        fi; \
        if ! mv -f \(qStagedPlist) \(qPlist); then \
            rollback_and_fail 1; \
        fi; \
        in_bootstrap=1; \
        if ! launchctl bootstrap system \(qPlist); then \
            in_bootstrap=0; \
            rollback_and_fail 1; \
        fi; \
        committed=1; \
        in_bootstrap=0; \
        in_critical=0
        """
    }

    static func makeLaunchDaemonPlistXML() -> String {
        return """
        <?xml version="1.0" encoding="UTF-8"?>
        <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
        <plist version="1.0">
        <dict>
            <key>Label</key>
            <string>\(kLaunchDaemonLabel)</string>
            <key>ProgramArguments</key>
            <array>
                <string>\(kPrivilegedHelperPath)</string>
                <string>--daemon</string>
            </array>
            <key>RunAtLoad</key>
            <true/>
            <key>KeepAlive</key>
            <true/>
            <key>ProcessType</key>
            <string>Interactive</string>
            <key>AssociatedBundleIdentifiers</key>
            <array>
                <string>com.cnwow.patcher.mac</string>
            </array>
        </dict>
        </plist>
        """
    }

    static func runAdminScript(_ shellCmd: String, completion: @escaping (Bool, String) -> Void) {
        let escaped = shellCmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
        let script = "do shell script \"\(escaped)\" with administrator privileges"
        DispatchQueue.global(qos: .userInitiated).async {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
            p.arguments = ["-e", script]
            let errPipe = Pipe()
            p.standardError = errPipe
            do {
                try p.run()
                let errData = errPipe.fileHandleForReading.readDataToEndOfFile()
                p.waitUntilExit()
                let err = String(data: errData, encoding: .utf8)?
                    .trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                DispatchQueue.main.async { completion(p.terminationStatus == 0, err) }
            } catch {
                DispatchQueue.main.async { completion(false, error.localizedDescription) }
            }
        }
    }
}
