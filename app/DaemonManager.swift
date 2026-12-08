import Foundation

enum DaemonManager {
    static func shellSingleQuote(_ s: String) -> String {
        return "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    static var isLaunchDaemonInstalled: Bool {
        FileManager.default.fileExists(atPath: kLaunchDaemonPlist)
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

    /// Strict set -e uninstall script with atomic maintenance lock; stops service, verifies removal,
    /// NEVER unlinks /var/run/cnwow-patcher.pid.
    static func makeUninstallScript(
        dstBin: String = kPrivilegedHelperPath,
        dstPlist: String = kLaunchDaemonPlist,
        sockPath: String = kSockPath,
        label: String = kLaunchDaemonLabel,
        maintLock: String = kMaintLockDir
    ) -> String {
        let stop     = makeStopHelpersSnippet(label: label)
        let qDstBin  = shellSingleQuote(dstBin)
        let qPlist   = shellSingleQuote(dstPlist)
        let qSock    = shellSingleQuote(sockPath)
        let qLock    = shellSingleQuote(maintLock)
        let qTrapCmd = shellSingleQuote("rm -rf \(qLock)")
        return """
        set -e; \
        if ! mkdir \(qLock) 2>/dev/null; then \
            echo "另一项后台服务维护操作正在进行中，请稍后重试" >&2; exit 1; \
        fi; \
        trap \(qTrapCmd) EXIT INT TERM; \
        \(stop); \
        rm -f \(qPlist) \(qDstBin) \(qSock); \
        if [ -e \(qPlist) ] || [ -e \(qDstBin) ] || [ -e \(qSock) ]; then \
            echo "部分后台服务文件未能删除，卸载未完成" >&2; exit 1; \
        fi
        """
    }

    /// Transactional install/upgrade script:
    ///   0. Acquire atomic root maintenance lock (rejects concurrent window/menu/multi-account installs).
    ///   1. Copy helper into root-owned dir & verify embedded SHA-256 + codesign (no blind re-signing);
    ///      write fixed LaunchDaemon plist directly into root-owned /Library/LaunchDaemons (no /tmp plist!).
    ///   2. Backup existing binary + plist (.bak) when upgrading.
    ///   3. Stop old service, atomically swap files, and launchctl bootstrap.
    ///   4. On bootstrap failure: restore .bak & restart old service (or clean fresh files), NEVER unlinking PID lockfile.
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
        let stop         = makeStopHelpersSnippet(label: label)
        let qSrcBin      = shellSingleQuote(srcBin)
        let qSha         = shellSingleQuote(expectedSHA256)
        let qPlistB64    = shellSingleQuote(Data(plistXML.utf8).base64EncodedString())
        let qDstDir      = shellSingleQuote(dstDir)
        let qDstBin      = shellSingleQuote(dstBin)
        let qStagedBin   = shellSingleQuote(dstBin + ".new")
        let qBakBin      = shellSingleQuote(dstBin + ".bak")
        let qPlist       = shellSingleQuote(dstPlist)
        let qStagedPlist = shellSingleQuote(dstPlist + ".new")
        let qBakPlist    = shellSingleQuote(dstPlist + ".bak")
        let qLock        = shellSingleQuote(maintLock)
        let qTrapCmd     = shellSingleQuote("rm -rf \(qLock)")
        return """
        set -e; \
        if ! mkdir \(qLock) 2>/dev/null; then \
            echo "另一项后台服务维护操作正在进行中，请稍后重试" >&2; exit 1; \
        fi; \
        trap \(qTrapCmd) EXIT INT TERM; \
        mkdir -p \(qDstDir); \
        rm -f \(qStagedBin) \(qStagedPlist); \
        cleanup_staged() { rm -f \(qStagedBin) \(qStagedPlist); }; \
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
        had_old=0; \
        rm -f \(qBakBin) \(qBakPlist); \
        if [ -f \(qDstBin) ] && [ -f \(qPlist) ]; then \
            if ! (cp -p \(qDstBin) \(qBakBin) && cp -p \(qPlist) \(qBakPlist)); then \
                rm -f \(qBakBin) \(qBakPlist); \
                cleanup_staged; \
                echo "备份旧版后台文件失败，已中止（原服务未受影响）" >&2; \
                exit 1; \
            fi; \
            had_old=1; \
        fi; \
        if ! (\(stop)); then \
            rm -f \(qBakBin) \(qBakPlist); \
            cleanup_staged; \
            exit 1; \
        fi; \
        rollback_and_fail() { \
            rm -f \(qStagedBin) \(qStagedPlist); \
            if [ "$had_old" -eq 1 ]; then \
                if [ -f \(qBakBin) ] && [ -f \(qBakPlist) ] && mv -f \(qBakBin) \(qDstBin) 2>/dev/null && mv -f \(qBakPlist) \(qPlist) 2>/dev/null; then \
                    if launchctl bootstrap system \(qPlist) >/dev/null 2>&1; then \
                        echo "新版后台启动失败，已自动回滚并恢复旧版服务" >&2; \
                    else \
                        echo "新版后台启动失败，已还原旧版文件但未能自动拉起旧服务" >&2; \
                    fi; \
                else \
                    echo "新版后台启动失败，且旧版文件未能完整还原，请点击「重装免密服务」或卸载后重装" >&2; \
                fi; \
            else \
                rm -f \(qDstBin) \(qPlist); \
                if [ -e \(qDstBin) ] || [ -e \(qPlist) ]; then \
                    echo "后台服务启动失败，且部分安装文件未能清理，请手动检查或点击卸载" >&2; \
                else \
                    echo "后台服务启动失败，已清理未完成的安装文件" >&2; \
                fi; \
            fi; \
            exit 1; \
        }; \
        if ! (mv -f \(qStagedBin) \(qDstBin) && mv -f \(qStagedPlist) \(qPlist) && launchctl bootstrap system \(qPlist)); then \
            rollback_and_fail; \
        fi; \
        rm -f \(qBakBin) \(qBakPlist)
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
                p.waitUntilExit()
                let err = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8)?
                    .trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                DispatchQueue.main.async { completion(p.terminationStatus == 0, err) }
            } catch {
                DispatchQueue.main.async { completion(false, error.localizedDescription) }
            }
        }
    }

    /// Launch on-demand helper verifying SHA-256 + codesign before executing as root, capturing startup stderr cleanly.
    static func launchOnDemandHelper(
        bin: String,
        expectedSHA256: String = kExpectedHelperSHA256,
        connectFn: @escaping () -> Bool,
        onAuthorizedAndConnected: @escaping () -> Void,
        onFailure: @escaping (String, Bool) -> Void
    ) {
        let uid = getuid()
        let pid = ProcessInfo.processInfo.processIdentifier
        let errLogPath = (NSTemporaryDirectory() as NSString)
            .appendingPathComponent("cnwow-ondemand-\(UUID().uuidString).log")
        let qBin    = shellSingleQuote(bin)
        let qSha    = shellSingleQuote(expectedSHA256)
        let qErrLog = shellSingleQuote(errLogPath)
        let cmd = """
        if [ -z \(qSha) ] || [ "$(shasum -a 256 \(qBin) | awk '{print $1}')" != \(qSha) ]; then \
            echo "核心服务组件 SHA-256 校验不匹配（若曾执行过带 --deep 的 codesign 命令，请重新解压覆盖 .app 后运行不带 --deep 的放行命令）" >&2; exit 1; \
        fi; \
        if ! codesign --verify --strict \(qBin) >/dev/null 2>&1; then \
            echo "核心服务组件签名校验失败，已拒绝启动" >&2; exit 1; \
        fi; \
        \(qBin) --uid \(uid) --parent-pid \(pid) >\(qErrLog) 2>&1 &
        """
        let escaped = cmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
        let script = "do shell script \"\(escaped)\" with administrator privileges"

        DispatchQueue.global(qos: .userInitiated).async {
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
            proc.arguments = ["-e", script]
            let errPipe = Pipe()
            proc.standardError = errPipe
            do {
                try proc.run()
                proc.waitUntilExit()
            } catch {
                try? FileManager.default.removeItem(atPath: errLogPath)
                DispatchQueue.main.async { onFailure("拉起授权失败: \(error.localizedDescription)", false) }
                return
            }

            if proc.terminationStatus != 0 {
                let msg = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8)?
                    .trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                try? FileManager.default.removeItem(atPath: errLogPath)
                let isVerifyFail = msg.contains("校验失败")
                DispatchQueue.main.async {
                    onFailure(isVerifyFail ? msg : "未完成管理员授权: \(msg)", !isVerifyFail)
                }
                return
            }

            var connected = false
            for _ in 0..<30 {
                if connectFn() {
                    connected = true
                    break
                }
                usleep(100_000)
            }
            var helperErr = ""
            if !connected, let data = FileManager.default.contents(atPath: errLogPath),
               let txt = String(data: data, encoding: .utf8) {
                helperErr = txt.trimmingCharacters(in: .whitespacesAndNewlines)
                if helperErr.count > 400 { helperErr = String(helperErr.prefix(400)) + "…" }
            }
            try? FileManager.default.removeItem(atPath: errLogPath)

            DispatchQueue.main.async {
                if connected {
                    onAuthorizedAndConnected()
                } else if !helperErr.isEmpty {
                    onFailure("核心服务启动失败: \(helperErr)", false)
                } else {
                    onFailure("核心服务启动超时（未产生错误输出），请检查 SIP 与权限设置", false)
                }
            }
        }
    }
}
