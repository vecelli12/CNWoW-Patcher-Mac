import Cocoa
import Foundation

// Test-only placeholder (production build generates build/HelperDigest.swift from real cnwow-helper)
let kExpectedHelperSHA256 = "0000000000000000000000000000000000000000000000000000000000000000"

func check(_ cond: @autoclosure () -> Bool, _ msg: String, file: String = #file, line: Int = #line) {
    if !cond() {
        fputs("FAIL (\(file):\(line)): \(msg)\n", stderr)
        exit(1)
    }
}

func testReadyAndUpgradeDetection() {
    var st = HelperState()
    // 1. Slim v2.4.7 READY parses cleanly
    let ev = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.7\tenabled=1",
        into: &st
    )
    check(ev != nil, "READY should parse")
    check(st.phase == .ready, "phase must become .ready")
    check(st.sipOK && st.daemonMode && st.helperVersion == "2.4.7" && !st.isDaemonOutdated, "current v2.4.7 metadata")

    // 2. Connecting to an older v2.4.6, v2.4.5, v2.4.4, v2.4.3, v2.4.2, v2.4.1, v2.3.2, v2.3.1, v2.3.0, v2.2.5, v2.1.3 or v2.0.0 daemon must mark isDaemonOutdated=true for 1-click upgrade
    var stPrev246 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.6\tenabled=1",
        into: &stPrev246
    )
    check(stPrev246.phase == .ready && stPrev246.helperVersion == "2.4.6" && stPrev246.isDaemonOutdated, "old v2.4.6 daemon detected as outdated")
    var stPrev245 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.5\tenabled=1",
        into: &stPrev245
    )
    check(stPrev245.phase == .ready && stPrev245.helperVersion == "2.4.5" && stPrev245.isDaemonOutdated, "old v2.4.5 daemon detected as outdated")
    var stPrev244 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.4\tenabled=1",
        into: &stPrev244
    )
    check(stPrev244.phase == .ready && stPrev244.helperVersion == "2.4.4" && stPrev244.isDaemonOutdated, "old v2.4.4 daemon detected as outdated")
    var stPrev243 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.3\tenabled=1",
        into: &stPrev243
    )
    check(stPrev243.phase == .ready && stPrev243.helperVersion == "2.4.3" && stPrev243.isDaemonOutdated, "old v2.4.3 daemon detected as outdated")
    var stPrev242 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.2\tenabled=1",
        into: &stPrev242
    )
    check(stPrev242.phase == .ready && stPrev242.helperVersion == "2.4.2" && stPrev242.isDaemonOutdated, "old v2.4.2 daemon detected as outdated")
    var stPrev241 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.4.1\tenabled=1",
        into: &stPrev241
    )
    check(stPrev241.phase == .ready && stPrev241.helperVersion == "2.4.1" && stPrev241.isDaemonOutdated, "old v2.4.1 daemon detected as outdated")
    var stPrev232 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.3.2\tenabled=1",
        into: &stPrev232
    )
    check(stPrev232.phase == .ready && stPrev232.helperVersion == "2.3.2" && stPrev232.isDaemonOutdated, "old v2.3.2 daemon detected as outdated")
    var stPrev231 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.3.1\tenabled=1",
        into: &stPrev231
    )
    check(stPrev231.phase == .ready && stPrev231.helperVersion == "2.3.1" && stPrev231.isDaemonOutdated, "old v2.3.1 daemon detected as outdated")

    var stPrev230 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.3.0\tenabled=1",
        into: &stPrev230
    )
    check(stPrev230.phase == .ready && stPrev230.helperVersion == "2.3.0" && stPrev230.isDaemonOutdated, "old v2.3.0 daemon detected as outdated")

    var stPrev225 = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.2.5\tenabled=1",
        into: &stPrev225
    )
    check(stPrev225.phase == .ready && stPrev225.helperVersion == "2.2.5" && stPrev225.isDaemonOutdated, "old v2.2.5 daemon detected as outdated")

    var stPrev = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.1.3\tenabled=1",
        into: &stPrev
    )
    check(stPrev.phase == .ready && stPrev.helperVersion == "2.1.3" && stPrev.isDaemonOutdated, "old v2.1.3 daemon detected as outdated")

    var stOld = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=1\tver=2.0.0\tenabled=1\tprefs=1\tchaos=1\tfixed=7",
        into: &stOld
    )
    check(stOld.phase == .ready && stOld.helperVersion == "2.0.0" && stOld.isDaemonOutdated, "old v2.0.0 daemon detected as outdated")

    // 3. Legacy on-demand helper (daemon=0) from prior versions must ALSO prompt installing permanent daemon
    var stLegacyOnDemand = HelperState()
    _ = HelperClient.parseProtocolLine(
        "READY\tpid=1234\tsip=1\tdaemon=0\tver=2.2.5\tenabled=1",
        into: &stLegacyOnDemand
    )
    check(stLegacyOnDemand.phase == .ready && !stLegacyOnDemand.daemonMode && stLegacyOnDemand.isDaemonOutdated, "legacy on-demand helper flagged for daemon install")

    print("  [OK] READY key-value parsing & backward-compatible outdated daemon detection")
}

func testStatusFormatterMatrix() {
    // Handshaking
    var st = HelperState()
    st.phase = .handshaking
    let dHandshake = StatusFormatter.format(st)
    check(dHandshake.tone == .orange && dHandshake.text.contains("握手"), "handshaking tone/text")

    // Disconnected (single-mode LaunchDaemon guidance only, zero on-demand prompt)
    st.phase = .disconnected
    let dDisc = StatusFormatter.format(st)
    check(dDisc.tone == .orange && dDisc.trayMode == .paused && dDisc.text.contains("安装后台服务") && !dDisc.text.contains("授权启动"), "disconnected tone/tray/text")

    // SIP blocked (confirmed restricted)
    st.phase = .ready
    st.sipOK = false
    let dSip = StatusFormatter.format(st)
    check(dSip.tone == .red && dSip.trayMode == .paused && dSip.text.contains("未放行"), "SIP blocked red")

    // R6 P3 #16: SIP unknown (detection failed) -> orange detection-failed text, NEVER red confirmed-restricted
    var stSipUnk = HelperState()
    _ = HelperClient.parseProtocolLine("READY\tpid=1\tsip=-1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1", into: &stSipUnk)
    check(stSipUnk.sipStatus == .unknown && !stSipUnk.sipOK, "IPC READY sip=-1 -> .unknown")
    _ = HelperClient.parseProtocolLine("STATE\tsip=-1\tbnet=0\tgame=0\tforever=0\tretail=0\tprocs=0\tuncensor=idle\tfstate=idle\trstate=idle\tenabled=1\tgear=idle\trpatch=0\tperm=0", into: &stSipUnk)
    check(stSipUnk.sipStatus == .unknown, "IPC STATE sip=-1 -> .unknown")
    let dSipUnk = StatusFormatter.format(stSipUnk)
    check(dSipUnk.tone == .orange && dSipUnk.trayMode == .paused && dSipUnk.text.contains("检测失败") && !dSipUnk.text.contains("未放行"),
          "SIP unknown orange detection-failed: \(dSipUnk.text)")

    // Local csrutil status parser: exit!=0 or unrecognized output -> .unknown (NOT .restricted)
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "System Integrity Protection status: disabled.\n") == .allowed, "csrutil disabled -> .allowed")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "System Integrity Protection status: unknown (Custom Configuration).\nConfiguration:\n\tDebugging Restrictions: disabled\n") == .allowed, "csrutil custom debug disabled -> .allowed")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "System Integrity Protection status: enabled.\n") == .restricted, "csrutil enabled -> .restricted")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "Configuration:\n\tDebugging Restrictions: enabled\n") == .restricted, "csrutil custom debug enabled -> .restricted")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 1, output: "System Integrity Protection status: enabled.\n") == .unknown, "csrutil non-zero exit -> .unknown")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "") == .unknown, "csrutil empty output -> .unknown")
    check(DaemonManager.parseLocalSIPStatus(exitCode: 0, output: "unexpected localized text\n") == .unknown, "csrutil unrecognized output -> .unknown")

    // Disconnected indicators distinguish .unknown (orange detection failed, no Recovery Mode claim) vs .restricted (red Recovery Mode)
    let tmpSess = DaemonLifecycleSession()
    let indUnk = tmpSess.disconnectedIndicatorsState(cachedLocalSIP: .unknown, installed: false)
    check(indUnk.sipTone == .orange && indUnk.sipText.contains("检测失败") &&
          indUnk.statusTone == .orange && indUnk.statusText.contains("检测失败") && !indUnk.statusText.contains("恢复模式"),
          "disconnected unknown SIP must not claim Recovery Mode: \(indUnk.statusText)")
    let indRest = tmpSess.disconnectedIndicatorsState(cachedLocalSIP: .restricted, installed: false)
    check(indRest.sipTone == .red && indRest.sipText.contains("未放行") &&
          indRest.statusTone == .red && indRest.statusText.contains("恢复模式"),
          "disconnected restricted SIP shows red Recovery Mode guidance")

    // Idle standby
    st.sipOK = true
    st.gameRunning = false
    let dIdle = StatusFormatter.format(st)
    check(dIdle.tone == .gray && dIdle.trayMode == .ready, "idle standby")

    // Single Forever verified
    st.gameRunning = true
    st.hasForever = true
    st.hasRetail = false
    st.uncensorState = "active"
    st.foreverState = "active"
    let dFAct = StatusFormatter.format(st)
    check(dFAct.tone == .green && dFAct.trayMode == .active && dFAct.text.contains("已验证"), "forever active")
    check(dFAct.menuTitle == "已生效 · 反和谐运行中", "forever active menu title")

    // Single Forever locked (unread CVar) -> MUST NOT be green or claim "已验证"
    st.uncensorState = "locked"
    st.foreverState = "locked"
    let dFLock = StatusFormatter.format(st)
    check(dFLock.tone == .orange && dFLock.trayMode == .ready, "forever locked orange/ready")
    check(!dFLock.text.contains("反和谐已验证"), "locked must not claim verified")
    check(dFLock.menuTitle != "已生效 · 反和谐运行中", "locked menu must not claim active")

    // Single Forever region_unknown -> fail-closed orange
    st.uncensorState = "region_unknown"
    st.foreverState = "region_unknown"
    let dFUnk = StatusFormatter.format(st)
    check(dFUnk.tone == .orange && dFUnk.text.contains("区服"), "region_unknown text")

    // Same-flavor partial
    st.uncensorState = "partial"
    st.foreverState = "partial"
    let dFPart = StatusFormatter.format(st)
    check(dFPart.tone == .orange && dFPart.text.contains("部分生效"), "partial text")

    // Dual-box: Forever active + Retail need_restart -> exact split, NOT green!
    st.hasForever = true
    st.hasRetail = true
    st.uncensorState = "need_restart"
    st.foreverState = "active"
    st.retailState = "need_restart"
    let dMix1 = StatusFormatter.format(st)
    check(dMix1.tone == .orange && dMix1.trayMode == .ready, "dual mix need_restart orange")
    check(dMix1.text == "无限服：已验证 · 正式服：需重启", "got: \(dMix1.text)")

    // Dual-box: Forever active + Retail non_cn -> green exact split
    st.uncensorState = "active"
    st.retailState = "non_cn"
    let dMix2 = StatusFormatter.format(st)
    check(dMix2.tone == .green && dMix2.trayMode == .active, "dual mix active+non_cn green")
    check(dMix2.text == "无限服：已验证 · 正式服：外服跳过", "got: \(dMix2.text)")

    // Dual-box: Forever active + Retail perm_denied -> orange exact split + hasPermDenied=true
    st.uncensorState = "perm_denied"
    st.retailState = "perm_denied"
    let dMixPerm = StatusFormatter.format(st)
    check(st.hasPermDenied && dMixPerm.tone == .orange && dMixPerm.text == "无限服：已验证 · 正式服：磁盘权限受限", "got: \(dMixPerm.text)")

    // Single Forever perm_denied -> orange explicit Full Disk Access hint
    var stPerm = st
    stPerm.hasForever = true
    stPerm.hasRetail = false
    stPerm.foreverState = "perm_denied"
    stPerm.retailState = "idle"
    let dPerm = StatusFormatter.format(stPerm)
    check(stPerm.hasPermDenied && dPerm.tone == .orange && dPerm.text.contains("完全磁盘访问权限"), "single perm_denied: \(dPerm.text)")

    // Dual-box: Forever active + Retail region_unknown -> orange exact split
    st.uncensorState = "region_unknown"
    st.retailState = "region_unknown"
    let dMix3 = StatusFormatter.format(st)
    check(!st.hasPermDenied && dMix3.tone == .orange && dMix3.text == "无限服：已验证 · 正式服：区服未知", "got: \(dMix3.text)")

    // Dual-box: Forever active + Retail failed -> red exact split
    st.uncensorState = "failed"
    st.retailState = "failed"
    let dMix4 = StatusFormatter.format(st)
    check(dMix4.tone == .red && dMix4.text == "无限服：已验证 · 正式服：未命中", "got: \(dMix4.text)")

    // Single Retail verified: verify all 5 retailPatchState values on BOTH main window & menu bar (#13)
    st.hasForever = false
    st.hasRetail = true
    st.uncensorState = "active"
    st.retailState = "active"

    st.retailPatchState = 0 // scanning -> tray .ready (not full green), menuTitle shows scanning
    let dRScan = StatusFormatter.format(st)
    check(dRScan.tone == .green && dRScan.trayMode == .ready && dRScan.menuTitle.contains("扫描中"), "retail scanning menu: \(dRScan.menuTitle)")

    st.retailPatchState = 2 // gave_up -> orange, tray .ready, menuTitle shows 未匹配
    let dRMiss = StatusFormatter.format(st)
    check(dRMiss.tone == .orange && dRMiss.trayMode == .ready && dRMiss.menuTitle.contains("未匹配"), "retail gave_up menu: \(dRMiss.menuTitle)")

    st.retailPatchState = 3 // write_failed -> orange, tray .ready, menuTitle shows 写入失败
    let dRWf = StatusFormatter.format(st)
    check(dRWf.tone == .orange && dRWf.trayMode == .ready && dRWf.text.contains("写入失败") && dRWf.menuTitle.contains("写入失败"), "retail write_failed")

    st.retailPatchState = 4 // partial -> orange, tray .ready, menuTitle shows 部分
    let dRPart = StatusFormatter.format(st)
    check(dRPart.tone == .orange && dRPart.trayMode == .ready && dRPart.menuTitle.contains("部分"), "retail partial menu: \(dRPart.menuTitle)")

    st.retailPatchState = 1 // 12.0 complete -> green + .active + active menuTitle
    let dROk = StatusFormatter.format(st)
    check(dROk.tone == .green && dROk.trayMode == .active && dROk.text.contains("12.0") && dROk.menuTitle == "已生效 · 反和谐运行中", "retail 12.0 green")

    // R6 P2 #7: rpatch=5 (CONFIRM_UNVERIFIED) parsed over IPC preserves early write observation while surfacing unverified confirm
    var stUnv = HelperState()
    _ = HelperClient.parseProtocolLine("READY\tpid=1\tsip=1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1", into: &stUnv)
    _ = HelperClient.parseProtocolLine("STATE\tsip=1\tbnet=1\tgame=1\tforever=0\tretail=1\tprocs=1\tuncensor=active\tfstate=idle\trstate=active\tenabled=1\tgear=fast\trpatch=5\tperm=0", into: &stUnv)
    check(stUnv.retailPatchState == 5, "IPC rpatch=5 parsed into retailPatchState")
    let dRUnv = StatusFormatter.format(stUnv)
    check(dRUnv.tone == .orange && dRUnv.trayMode == .ready, "rpatch=5 must be orange/.ready, not green/.active")
    check(dRUnv.text.contains("载入界面已写入（末轮复核未验证）"), "rpatch=5 preserves early write + unverified text: \(dRUnv.text)")
    check(dRUnv.menuTitle.contains("末轮复核未验证") && dRUnv.menuTitle != "已生效 · 反和谐运行中", "rpatch=5 menuTitle must never claim all active: \(dRUnv.menuTitle)")

    // Mixed dual-box (Forever non_cn + Retail active rpatch=5) -> also orange/.ready with 12.0未复核 badge
    var stMixUnv = stUnv
    stMixUnv.hasForever = true
    stMixUnv.foreverState = "non_cn"
    let dMixUnv = StatusFormatter.format(stMixUnv)
    check(dMixUnv.tone == .orange && dMixUnv.trayMode == .ready && dMixUnv.text.contains("12.0未复核"), "mixed dual-box rpatch=5: \(dMixUnv.text)")

    // rpatch=6 (written while background monitoring continues) shows 12.0 immediately without confusing "复核中";
    // any subsequent failure/unverified still transitions to rpatch=3/5 alerts above.
    var stVer = HelperState()
    _ = HelperClient.parseProtocolLine("READY\tpid=1\tsip=1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1", into: &stVer)
    _ = HelperClient.parseProtocolLine("STATE\tsip=1\tbnet=1\tgame=1\tforever=0\tretail=1\tprocs=1\tuncensor=active\tfstate=idle\trstate=active\tenabled=1\tgear=fast\trpatch=6\tperm=0", into: &stVer)
    check(stVer.retailPatchState == 6, "IPC rpatch=6 parsed into retailPatchState")
    let dRVer = StatusFormatter.format(stVer)
    check(dRVer.tone == .green && dRVer.trayMode == .active, "rpatch=6 displays green active 12.0 immediately")
    check(dRVer.text.contains("载入界面 → 12.0") && !dRVer.text.contains("复核中") && dRVer.menuTitle == "已生效 · 反和谐运行中",
          "rpatch=6 text/menu: \(dRVer.text) | \(dRVer.menuTitle)")
    var stMixVer = stVer
    stMixVer.hasForever = true
    stMixVer.foreverState = "non_cn"
    let dMixVer = StatusFormatter.format(stMixVer)
    check(dMixVer.trayMode == .active && dMixVer.text.contains("已生效(12.0)") && !dMixVer.text.contains("复核中"),
          "mixed dual-box rpatch=6: \(dMixVer.text)")

    // Top-right daemon lifecycle label & bottom hint consistency (Finding 05 full truth table)
    var stLbl = HelperState()
    stLbl.phase = .ready; stLbl.daemonMode = true; stLbl.helperVersion = kExpectedHelperVer; stLbl.enabled = true
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 省电", "idle daemon label")
    let hIdle = StatusFormatter.bottomHint(stLbl)
    check(hIdle.tone == .muted && hIdle.text.contains("低功耗省电待机"), "idle bottom hint: \(hIdle.text)")

    // Finding 05: early WAKE burst before Battle.net appears (fastGear=true, bnetRunning=false, gameRunning=false)
    stLbl.fastGear = true
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 待命", "early-wake daemon label")
    let hWake = StatusFormatter.bottomHint(stLbl)
    check(hWake.tone == .gold && hWake.text == "后台已待命，正在等待战网启动" && !hWake.text.contains("省电"),
          "early-wake bottom hint must align with 待命: \(hWake.text)")

    // Battle.net running (with or without game)
    stLbl.bnetRunning = true
    let hBnet = StatusFormatter.bottomHint(stLbl)
    check(hBnet.tone == .gold && hBnet.text.contains("从战网正常进入游戏"), "bnet running bottom hint: \(hBnet.text)")

    // Game running with Battle.net open
    stLbl.gameRunning = true
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 运行中", "in-game daemon label (bnet open)")
    let hGameBnet = StatusFormatter.bottomHint(stLbl)
    check(hGameBnet.tone == .gold && hGameBnet.text.contains("从战网正常进入游戏"), "in-game + bnet hint")

    // Game running after Battle.net exits (both fastGear=true during wake window and fastGear=false after)
    stLbl.bnetRunning = false
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 运行中", "in-game daemon label (bnet closed, wake)")
    let hGameNoBnetWake = StatusFormatter.bottomHint(stLbl)
    check(hGameNoBnetWake.tone == .muted && hGameNoBnetWake.text.contains("游戏运行中") && !hGameNoBnetWake.text.contains("省电待机"),
          "in-game without bnet (wake) must not claim standby: \(hGameNoBnetWake.text)")
    stLbl.fastGear = false
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 运行中", "in-game daemon label (bnet closed)")
    let hGameNoBnet = StatusFormatter.bottomHint(stLbl)
    check(hGameNoBnet.tone == .muted && hGameNoBnet.text.contains("游戏运行中") && !hGameNoBnet.text.contains("省电待机"),
          "in-game without bnet must not claim standby: \(hGameNoBnet.text)")

    // Paused overrides bnet/game/fastGear
    stLbl.enabled = false; stLbl.bnetRunning = true; stLbl.fastGear = true
    check(StatusFormatter.daemonLabel(stLbl) == "后台常驻 · 已暂停", "paused daemon label")
    let hPaused = StatusFormatter.bottomHint(stLbl)
    check(hPaused.tone == .muted && hPaused.text.contains("已暂停反和谐"), "paused hint overrides bnet/fastGear")

    // External-drive permission guidance retains highest priority even when paused / wake / bnet
    stLbl.anyPermDenied = true
    let hPerm = StatusFormatter.bottomHint(stLbl)
    check(hPerm.tone == .orange && hPerm.text.contains(kLaunchDaemonLabel), "perm_denied hint has highest priority")

    // Same-flavor dual-box: need_restart outranks perm_denied in uncensor/rstate, but perm=1 keeps hasPermDenied=true (#12)
    var stPermFlag = HelperState()
    _ = HelperClient.parseProtocolLine("READY\tpid=1\tsip=1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1", into: &stPermFlag)
    _ = HelperClient.parseProtocolLine("STATE\tsip=1\tbnet=1\tgame=1\tforever=0\tretail=1\tprocs=2\tuncensor=need_restart\tfstate=idle\trstate=need_restart\tenabled=1\tgear=fast\trpatch=0\tperm=1", into: &stPermFlag)
    check(stPermFlag.anyPermDenied && stPermFlag.hasPermDenied, "perm=1 preserves hasPermDenied even under need_restart")

    print("  [OK] 21 StatusFormatter single-box, dual-box & menu-bar state assertions passed")
}

func testBattleNetLauncher() {
    let validExecs: Set<String> = [
        "/Volumes/SSD/Apps/Battle.net.app/Contents/MacOS/Battle.net",
        "/Applications/Battle.net.app/Contents/MacOS/Battle.net",
        "/Users/tester/Applications/Battle.net.app/Contents/MacOS/Battle.net",
    ]
    let isExec: (String) -> Bool = { validExecs.contains($0) }

    // 1. Bundle name & executable checks
    check(BattleNetLauncher.isValidBundle(atPath: "/Applications/Battle.net.app", isExecutable: isExec), "valid default Battle.net.app")
    check(!BattleNetLauncher.isValidBundle(atPath: "/Applications/World of Warcraft.app", isExecutable: isExec), "reject non-Battle.net bundle")
    check(!BattleNetLauncher.isValidBundle(atPath: "/Applications/Missing/Battle.net.app", isExecutable: isExec), "reject missing executable")

    // 2. Running instance takes highest priority over /Applications default
    let pickedRunning = BattleNetLauncher.selectBundlePath(
        runningBundlePath: "/Volumes/SSD/Apps/Battle.net.app",
        launchServicesPaths: ["/Applications/Battle.net.app"],
        fallbackPaths: ["/Users/tester/Applications/Battle.net.app"],
        isExecutable: isExec
    )
    check(pickedRunning == "/Volumes/SSD/Apps/Battle.net.app", "running bundle takes top priority")

    // 3. When running bundle is nil/invalid, falls back to /Applications default
    let pickedDefault = BattleNetLauncher.selectBundlePath(
        runningBundlePath: "/Applications/Missing/Battle.net.app",
        launchServicesPaths: ["/Users/tester/Applications/Battle.net.app"],
        fallbackPaths: [],
        isExecutable: isExec
    )
    check(pickedDefault == "/Applications/Battle.net.app", "default /Applications path preferred when not running")

    // 4. When default is absent, falls back to LaunchServices / custom user folder
    let customExec: (String) -> Bool = { $0 == "/Users/tester/Applications/Battle.net.app/Contents/MacOS/Battle.net" }
    let pickedFallback = BattleNetLauncher.selectBundlePath(
        runningBundlePath: nil,
        launchServicesPaths: ["/Applications/Missing/Battle.net.app"],
        fallbackPaths: ["/Users/tester/Applications/Battle.net.app"],
        isExecutable: customExec
    )
    check(pickedFallback == "/Users/tester/Applications/Battle.net.app", "custom fallback path selected when default missing")

    // 5. Returns nil when no valid Battle.net.app exists
    let pickedNone = BattleNetLauncher.selectBundlePath(
        runningBundlePath: nil,
        launchServicesPaths: ["/Applications/Wrong.app"],
        fallbackPaths: ["/Applications/Missing/Battle.net.app"],
        isExecutable: { _ in false }
    )
    check(pickedNone == nil, "returns nil when Battle.net is not installed")

    print("  [OK] BattleNetLauncher bundle validation & priority resolution")
}

func sha256Hex(of path: String) -> String {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: "/usr/bin/shasum")
    p.arguments = ["-a", "256", path]
    let out = Pipe()
    p.standardOutput = out
    try! p.run()
    p.waitUntilExit()
    let str = String(data: out.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
    return String(str.split(separator: " ").first ?? "")
}

let posixTestShells: [(name: String, path: String, args: [String])] = [
    ("sh", "/bin/sh", []),
    ("bash-posix", "/bin/bash", ["--posix"])
]

func runShellWithMockPath(
    _ script: String,
    mockBinDir: String,
    shellPath: String = "/bin/sh",
    shellPrefixArgs: [String] = []
) -> (Int32, String) {
    let p = Process()
    p.executableURL = URL(fileURLWithPath: shellPath)
    p.arguments = shellPrefixArgs + ["-c", script]
    var env = ProcessInfo.processInfo.environment
    env["PATH"] = "\(mockBinDir):/usr/bin:/bin:/usr/sbin:/sbin"
    p.environment = env
    let errPipe = Pipe()
    p.standardError = errPipe
    p.standardOutput = Pipe()
    try! p.run()
    p.waitUntilExit()
    let err = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
    return (p.terminationStatus, err)
}

func testTransactionalUpgradeAndRollback() {
    let fm = FileManager.default
    let root = (NSTemporaryDirectory() as NSString).appendingPathComponent("cnwow-upgr-test-\(getpid())")
    try? fm.removeItem(atPath: root)
    let mockBin = root + "/mockbin"
    let dstDir  = root + "/dst"
    let dstBin  = dstDir + "/com.cnwow.patcher.helper"
    let dstPlist = root + "/com.cnwow.patcher.helper.plist"
    let srcBin  = root + "/new-helper"
    let maintLock = root + "/maint.lock"
    let stateFile = root + "/service.state"
    let bootoutLog = root + "/bootout.log"
    let failNewFlag = root + "/fail_new_bootstrap"
    let failRbBinFlag = root + "/fail_rb_bin"
    let failRbPlistFlag = root + "/fail_rb_plist"

    try! fm.createDirectory(atPath: mockBin, withIntermediateDirectories: true)
    try! fm.createDirectory(atPath: dstDir, withIntermediateDirectories: true)

    func writeExec(_ name: String, _ body: String) {
        let path = mockBin + "/" + name
        try! body.write(toFile: path, atomically: true, encoding: .utf8)
        chmod(path, 0o755)
    }

    // Mock privileged/system tools (keep real shasum, base64, awk, cp!)
    writeExec("chown", "#!/bin/sh\nexit 0\n")
    writeExec("codesign", "#!/bin/sh\nexit 0\n")
    writeExec("pgrep", "#!/bin/sh\nexit 1\n")
    writeExec("pkill", "#!/bin/sh\nexit 0\n")
    writeExec("plutil", "#!/bin/sh\ngrep -q '<plist' \"$2\"\n")
    writeExec("mv", """
    #!/bin/sh
    if [ -f "\(failRbBinFlag)" ] && [ "$2" = "\(dstBin).bak" ]; then
      exit 1
    fi
    if [ -f "\(failRbPlistFlag)" ] && [ "$2" = "\(dstPlist).bak" ]; then
      exit 1
    fi
    exec /bin/mv "$@"
    """)
    writeExec("launchctl", """
    #!/bin/sh
    sub="$1"
    case "$sub" in
      bootout)
        echo "bootout" >> "\(bootoutLog)"
        rm -f "\(stateFile)"
        exit 0
        ;;
      print)
        [ -f "\(stateFile)" ]
        exit $?
        ;;
      bootstrap)
        plist="$3"
        if [ -f "\(failNewFlag)" ] && grep -q "NEW_PLIST" "$plist"; then
          exit 1
        fi
        cat "$plist" > "\(stateFile)"
        exit 0
        ;;
    esac
    exit 0
    """)

    let oldPlistContent = "<plist>OLD_PLIST</plist>\n"
    let newPlistContent = "<plist>NEW_PLIST</plist>\n"
    try! "NEW_BIN".write(toFile: srcBin, atomically: true, encoding: .utf8)
    let validSHA = sha256Hex(of: srcBin)
    check(validSHA.count == 64, "computed real sha256")

    // Case 1: Missing srcBin (cp failure) BEFORE bootout -> old service NEVER stopped!
    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: bootoutLog)
    try? fm.removeItem(atPath: srcBin)

    let sGood = DaemonManager.makeInstallScript(
        srcBin: srcBin, expectedSHA256: validSHA, plistXML: newPlistContent,
        dstDir: dstDir, dstBin: dstBin, dstPlist: dstPlist, maintLock: maintLock
    )
    let (rc1, err1) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc1 != 0, "Case 1 cp failure must exit non-zero")
    check(!fm.fileExists(atPath: bootoutLog), "Case 1 MUST NOT stop old service on staging failure")
    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 1 old bin preserved")
    check((try? String(contentsOfFile: stateFile)) == oldPlistContent, "Case 1 old service still running")
    check(!fm.fileExists(atPath: maintLock), "Case 1 maintLock released via trap")
    check(err1.contains("原服务未受影响") && err1.contains("应用程序"), "Case 1 clear stderr: \(err1)")

    // Case 2: Tampered helper binary (SHA-256 mismatch) -> aborts BEFORE bootout with --deep guidance!
    try! "TAMPERED_BIN".write(toFile: srcBin, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: bootoutLog)
    let (rcTamper, errTamper) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rcTamper != 0, "Case 2 tampered helper must exit non-zero")
    check(errTamper.contains("SHA-256") && errTamper.contains("--deep") && errTamper.contains("原服务未受影响"), "Case 2 clear SHA-256 stderr: \(errTamper)")
    check(!fm.fileExists(atPath: bootoutLog), "Case 2 MUST NOT stop old service when SHA-256 mismatches")
    check(!fm.fileExists(atPath: dstBin + ".new"), "Case 2 staged tampered .new cleaned")
    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 2 old bin untouched")

    // Case 3: Empty expectedSHA256 -> fails closed BEFORE bootout!
    try! "NEW_BIN".write(toFile: srcBin, atomically: true, encoding: .utf8)
    let sEmptySha = DaemonManager.makeInstallScript(
        srcBin: srcBin, expectedSHA256: "", plistXML: newPlistContent,
        dstDir: dstDir, dstBin: dstBin, dstPlist: dstPlist, maintLock: maintLock
    )
    let (rcEmptySha, _) = runShellWithMockPath(sEmptySha, mockBinDir: mockBin)
    check(rcEmptySha != 0 && !fm.fileExists(atPath: bootoutLog), "Case 3 empty digest must fail closed")

    // Case 4: Invalid plist XML (plutil -lint failure) BEFORE bootout -> old service NEVER stopped!
    let sBadPlist = DaemonManager.makeInstallScript(
        srcBin: srcBin, expectedSHA256: validSHA, plistXML: "CORRUPT_NOT_PLIST",
        dstDir: dstDir, dstBin: dstBin, dstPlist: dstPlist, maintLock: maintLock
    )
    try? fm.removeItem(atPath: bootoutLog)
    let (rc2, _) = runShellWithMockPath(sBadPlist, mockBinDir: mockBin)
    check(rc2 != 0, "Case 4 plutil failure must exit non-zero")
    check(!fm.fileExists(atPath: bootoutLog), "Case 4 MUST NOT stop old service on invalid plist")
    check(!fm.fileExists(atPath: dstBin + ".new") && !fm.fileExists(atPath: dstPlist + ".new"), "Case 4 staged .new cleaned")

    // Case 5: Concurrent maintenance lock already held by live PID -> immediate clean rejection!
    try! fm.createDirectory(atPath: maintLock, withIntermediateDirectories: true)
    try! "\(getpid())\n".write(toFile: maintLock + "/owner", atomically: true, encoding: .utf8)
    let (rcBusy, errBusy) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rcBusy != 0 && errBusy.contains("正在进行中"), "Case 5 concurrent lock rejected cleanly: \(errBusy)")
    check(!fm.fileExists(atPath: bootoutLog), "Case 5 busy lock must not touch old service")
    // Case 5b (R6 P3 #11): Stale maintenance lock with dead PID -> explicit stale-lock guidance with path, never auto-deleted
    do {
        let dp = Process()
        dp.executableURL = URL(fileURLWithPath: "/usr/bin/true")
        try! dp.run()
        dp.waitUntilExit()
        let deadPid = dp.processIdentifier
        try! "\(deadPid)\n".write(toFile: maintLock + "/owner", atomically: true, encoding: .utf8)
        let (rcStale, errStale) = runShellWithMockPath(sGood, mockBinDir: mockBin)
        check(rcStale != 0 && errStale.contains("过期维护锁") && errStale.contains("\(deadPid)") && errStale.contains(maintLock),
              "Case 5b stale lock reports dead PID & lock path: \(errStale)")
        check(fm.fileExists(atPath: maintLock), "Case 5b stale lock must not be auto-deleted")
    }
    // Case 5c (R6 P3 #11): Lock directory without valid owner stamp -> explicit anomalous/leftover lock hint
    try? fm.removeItem(atPath: maintLock + "/owner")
    let (rcEmptyOwner, errEmptyOwner) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rcEmptyOwner != 0 && errEmptyOwner.contains("缺少有效所有者记录") && errEmptyOwner.contains(maintLock),
          "Case 5c missing owner lock reports explicit guidance: \(errEmptyOwner)")
    check(fm.fileExists(atPath: maintLock), "Case 5c empty-owner lock must not be auto-deleted")
    try! fm.removeItem(atPath: maintLock)

    // Case 6: launchctl bootstrap fails on NEW -> MUST auto-rollback old binary, old plist & restart old service!
    try! "1".write(toFile: failNewFlag, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: bootoutLog)
    let (rc3, err3) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc3 != 0, "Case 6 bootstrap failure must exit non-zero")
    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 6 old binary restored on rollback")
    check((try? String(contentsOfFile: dstPlist)) == oldPlistContent, "Case 6 old plist restored on rollback")
    check((try? String(contentsOfFile: stateFile)) == oldPlistContent, "Case 6 old service restarted after rollback")
    check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: dstBin + ".new"), "Case 6 temp files cleaned")
    check(!fm.fileExists(atPath: maintLock), "Case 6 maintLock released")
    check(err3.contains("已自动回滚并恢复旧版服务"), "Case 6 rollback message: \(err3)")

    // Case 6b: Partial rollback — bootstrap fails AND restoring old binary fails -> MUST NOT bootstrap hybrid or claim full recovery!
    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
    try! "1".write(toFile: failRbBinFlag, atomically: true, encoding: .utf8)
    let (rc6b, err6b) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    try? fm.removeItem(atPath: failRbBinFlag)
    check(rc6b != 0, "Case 6b partial rollback (bin fail) must exit non-zero")
    check(!fm.fileExists(atPath: stateFile), "Case 6b MUST NOT bootstrap mismatched NEW bin + OLD plist")
    check((try? String(contentsOfFile: dstPlist)) == newPlistContent, "Case 6b stopped before overwriting plist on bin restore failure")
    check(err6b.contains("未能完整还原") && !err6b.contains("已自动回滚并恢复旧版服务") && !err6b.contains("已还原旧版文件"),
          "Case 6b honest partial-rollback error: \(err6b)")
    check(!fm.fileExists(atPath: maintLock), "Case 6b maintLock released")
    try? fm.removeItem(atPath: dstBin + ".bak")
    try? fm.removeItem(atPath: dstPlist + ".bak")

    // Case 6c: Partial rollback — bootstrap fails, bin restores OK, restoring old plist fails -> MUST NOT bootstrap hybrid!
    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
    try! "1".write(toFile: failRbPlistFlag, atomically: true, encoding: .utf8)
    let (rc6c, err6c) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    try? fm.removeItem(atPath: failRbPlistFlag)
    check(rc6c != 0, "Case 6c partial rollback (plist fail) must exit non-zero")
    try? fm.removeItem(atPath: dstBin + ".bak")
    try? fm.removeItem(atPath: dstPlist + ".bak")
    check(!fm.fileExists(atPath: stateFile), "Case 6c MUST NOT bootstrap mismatched OLD bin + NEW plist")
    check(err6c.contains("未能完整还原") && !err6c.contains("已自动回滚并恢复旧版服务"),
          "Case 6c honest partial-rollback error: \(err6c)")
    check(!fm.fileExists(atPath: maintLock), "Case 6c maintLock released")

    // Case 7a: Only old binary exists (no old plist) + bootstrap failure -> MUST preserve old binary (#03)
    try! "ONLY_OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: dstPlist)
    try? fm.removeItem(atPath: stateFile)
    let (rc7a, err7a) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc7a != 0, "Case 7a partial-old-bin bootstrap fail must exit non-zero")
    check((try? String(contentsOfFile: dstBin)) == "ONLY_OLD_BIN", "Case 7a MUST preserve surviving old binary")
    check(!fm.fileExists(atPath: dstPlist), "Case 7a newly staged plist removed")
    check(!fm.fileExists(atPath: maintLock) && err7a.contains("已自动回滚并还原原有残余后台文件"), "Case 7a lock cleaned & clear msg: \(err7a)")
    do {
        var sess7a = DaemonLifecycleSession()
        _ = sess7a.beginInstall(openBattleNetOnReady: false)
        let p7a = sess7a.applyInstallCompletion(ok: false, stderr: err7a)
        if case .rolledBack = p7a.outcome { } else {
            check(false, "Case 7a clean restore of partial old files MUST classify as .rolledBack, got \(p7a.outcome)")
        }
        check(!p7a.shouldReconnectOnly, "Case 7a pre-incomplete state does not reconnect")
    }

    // Case 7a-fail: Only old binary exists, bootstrap fails AND restoring old binary fails -> honest error!
    try! "ONLY_OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: dstPlist)
    try! "1".write(toFile: failRbBinFlag, atomically: true, encoding: .utf8)
    let (rc7af, err7af) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    try? fm.removeItem(atPath: failRbBinFlag)
    check(rc7af != 0, "Case 7a-fail must exit non-zero")
    check(!fm.fileExists(atPath: dstPlist), "Case 7a-fail newly staged plist still cleaned")
    check(!fm.fileExists(atPath: maintLock) && err7af.contains("未能完整还原") && !err7af.contains("已还原原有残余后台文件"),
          "Case 7a-fail honest error: \(err7af)")
    check((try? String(contentsOfFile: dstBin + ".bak")) == "ONLY_OLD_BIN",
          "Case 7a-fail preserves last recoverable .bak copy")
    try? fm.removeItem(atPath: dstBin + ".bak")

    // Case 7b: Only old plist exists (no old binary) + bootstrap failure -> MUST preserve old plist (#03)
    try? fm.removeItem(atPath: dstBin)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    let (rc7b, err7b) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc7b != 0, "Case 7b partial-old-plist bootstrap fail must exit non-zero")
    check((try? String(contentsOfFile: dstPlist)) == oldPlistContent, "Case 7b MUST preserve surviving old plist")
    check(!fm.fileExists(atPath: dstBin), "Case 7b newly staged bin removed")
    check(!fm.fileExists(atPath: maintLock) && err7b.contains("残余后台文件"), "Case 7b lock cleaned & clear msg: \(err7b)")

    // Case 7c: Fresh install (no old files) bootstrap failure -> cleans up half-installed files
    try? fm.removeItem(atPath: dstBin)
    try? fm.removeItem(atPath: dstPlist)
    try? fm.removeItem(atPath: stateFile)
    let (rc4, _) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc4 != 0, "Case 7c fresh bootstrap failure must exit non-zero")
    check(!fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist), "Case 7c half-installed files cleaned")
    check(!fm.fileExists(atPath: maintLock), "Case 7c maintLock released")

    // Case 7d: SIGTERM during install MUST abort immediately without replacing files AND clean lock/staged (#02)
    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: failNewFlag)
    let slowMockBin = "\(root)/slow_mock_bin"
    try! fm.copyItem(atPath: mockBin, toPath: slowMockBin)
    let slowMarker = "\(root)/in_codesign"
    let slowRelease = "\(root)/codesign_release"
    try? fm.removeItem(atPath: slowMarker)
    try? fm.removeItem(atPath: slowRelease)
    try! """
    #!/bin/sh
    touch "\(slowMarker)"
    w=0
    while [ ! -f "\(slowRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
    exit 0
    """.write(toFile: "\(slowMockBin)/codesign", atomically: true, encoding: .utf8)
    try! fm.setAttributes([.posixPermissions: 0o755], ofItemAtPath: "\(slowMockBin)/codesign")
    let termProc = Process()
    termProc.executableURL = URL(fileURLWithPath: "/bin/sh")
    termProc.arguments = ["-c", sGood]
    var tenv = ProcessInfo.processInfo.environment
    tenv["PATH"] = "\(slowMockBin):/usr/bin:/bin:/usr/sbin:/sbin"
    termProc.environment = tenv
    try! termProc.run()
    let termWaitEnd = Date().addingTimeInterval(5.0)
    while !fm.fileExists(atPath: slowMarker) && Date() < termWaitEnd { usleep(10_000) }
    check(fm.fileExists(atPath: slowMarker), "Case 7d reached codesign stage")
    kill(termProc.processIdentifier, SIGTERM)
    try! "1".write(toFile: slowRelease, atomically: true, encoding: .utf8)
    termProc.waitUntilExit()
    check(termProc.terminationStatus != 0, "Case 7d SIGTERM must exit non-zero (got \(termProc.terminationStatus))")
    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 7d SIGTERM must NOT overwrite old binary")
    check(!fm.fileExists(atPath: maintLock), "Case 7d maintLock cleaned on SIGTERM")
    check(!fm.fileExists(atPath: dstBin + ".new") && !fm.fileExists(atPath: dstPlist + ".new"), "Case 7d staged .new cleaned on SIGTERM")

    // Case 7e..7l: Deterministic barrier SIGTERM/SIGINT rollback, commit boundary, double-signal,
    // partial rollback + direct retries preserving prior .bak, cleanup failure lock release & caller outcome checks
    do {
        let critMockBin = "\(root)/crit_mock_bin"
        try! fm.copyItem(atPath: mockBin, toPath: critMockBin)
        let phaseMarker     = "\(root)/phase_ready"
        let phaseRelease    = "\(root)/phase_release"
        let rbMarker        = "\(root)/rb_ready"
        let rbRelease       = "\(root)/rb_release"
        let trapModeFile    = "\(root)/trap_mode"
        let bootstrapLog    = "\(root)/bootstrap.log"
        let failRmNewFlag   = "\(root)/fail_rm_new"
        let failRmBakFlag   = "\(root)/fail_rm_bak"
        let failRmLockFlag  = "\(root)/fail_rm_lock"
        let failOldFlag     = "\(root)/fail_old_bootstrap"

        writeExec("../crit_mock_bin/mv", """
        #!/bin/sh
        mode=""
        [ -f "\(trapModeFile)" ] && mode="$(cat "\(trapModeFile)")"
        if [ -f "\(failRbBinFlag)" ]; then
          case "$2" in "\(dstBin).bak"|"\(dstBin).bak.tx."*) exit 1 ;; esac
        fi
        if [ -f "\(failRbPlistFlag)" ]; then
          case "$2" in "\(dstPlist).bak"|"\(dstPlist).bak.tx."*) exit 1 ;; esac
        fi
        if [ "$mode" = "before_first_mv" ] && [ "$2" = "\(dstBin).new" ]; then
          touch "\(phaseMarker)"
          w=0
          while [ ! -f "\(phaseRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          exit 1
        fi
        if [ "$mode" = "after_first_mv" ] && [ "$2" = "\(dstBin).new" ]; then
          /bin/mv "$@"
          touch "\(phaseMarker)"
          w=0
          while [ ! -f "\(phaseRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          exit 0
        fi
        if [ "$mode" = "double_sig_rb" ] && [ "$2" = "\(dstBin).new" ]; then
          /bin/mv "$@"
          touch "\(phaseMarker)"
          w=0
          while [ ! -f "\(phaseRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          exit 0
        fi
        if [ "$mode" = "double_sig_rb" ] && [ "$2" = "\(dstBin).bak" ]; then
          touch "\(rbMarker)"
          w=0
          while [ ! -f "\(rbRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          exec /bin/mv "$@"
        fi
        exec /bin/mv "$@"
        """)

        writeExec("../crit_mock_bin/launchctl", """
        #!/bin/sh
        sub="$1"
        mode=""
        [ -f "\(trapModeFile)" ] && mode="$(cat "\(trapModeFile)")"
        case "$sub" in
          bootout)
            echo "bootout" >> "\(bootoutLog)"
            rm -f "\(stateFile)"
            exit 0
            ;;
          print)
            [ -f "\(stateFile)" ]
            exit $?
            ;;
          bootstrap)
            plist="$3"
            echo "bootstrap:$plist" >> "\(bootstrapLog)"
            if [ -f "\(failNewFlag)" ] && grep -q "NEW_PLIST" "$plist"; then
              exit 1
            fi
            if [ -f "\(failOldFlag)" ] && grep -q "OLD_PLIST" "$plist"; then
              exit 1
            fi
            cat "$plist" > "\(stateFile)"
            if [ "$mode" = "after_bootstrap_commit" ] && grep -q "NEW_PLIST" "$plist"; then
              touch "\(phaseMarker)"
              w=0
              while [ ! -f "\(phaseRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
            fi
            exit 0
            ;;
        esac
        exit 0
        """)

        writeExec("../crit_mock_bin/rm", """
        #!/bin/sh
        mode=""
        [ -f "\(trapModeFile)" ] && mode="$(cat "\(trapModeFile)")"
        if [ "$mode" = "in_cleanup_exit" ]; then
          for a in "$@"; do
            case "$a" in *.bak)
              touch "\(phaseMarker)"
              w=0
              while [ ! -f "\(phaseRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
              exec /bin/rm "$@"
              ;;
            esac
          done
        fi
        if [ -f "\(failRmNewFlag)" ]; then
          for a in "$@"; do
            case "$a" in *.new) echo "mock rm failed on $a" >&2; exit 1 ;; esac
          done
        fi
        if [ -f "\(failRmBakFlag)" ]; then
          for a in "$@"; do
            case "$a" in *.bak|*.bak.tx.*) echo "mock rm failed on $a" >&2; exit 1 ;; esac
          done
        fi
        if [ -f "\(failRmLockFlag)" ]; then
          for a in "$@"; do
            if [ "$a" = "\(maintLock)" ]; then echo "mock rm failed on lock $a" >&2; exit 1; fi
          done
        fi
        exec /bin/rm "$@"
        """)

        func runInterruptedInstall(mode: String, sig: Int32, secondSigDuringRb: Int32? = nil, script: String = sGood) -> (Int32, String) {
            try? fm.removeItem(atPath: phaseMarker)
            try? fm.removeItem(atPath: phaseRelease)
            try? fm.removeItem(atPath: rbMarker)
            try? fm.removeItem(atPath: rbRelease)
            try? fm.removeItem(atPath: bootstrapLog)
            try! mode.write(toFile: trapModeFile, atomically: true, encoding: .utf8)

            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/bin/sh")
            proc.arguments = ["-c", script]
            var env = ProcessInfo.processInfo.environment
            env["PATH"] = "\(critMockBin):/usr/bin:/bin:/usr/sbin:/sbin"
            proc.environment = env
            let errPipe = Pipe()
            proc.standardError = errPipe
            proc.standardOutput = Pipe()
            try! proc.run()

            let dl = Date().addingTimeInterval(5.0)
            while !fm.fileExists(atPath: phaseMarker) && Date() < dl { usleep(5_000) }
            check(fm.fileExists(atPath: phaseMarker), "reached deterministic critical marker for \(mode)")
            kill(proc.processIdentifier, sig)
            try! "1".write(toFile: phaseRelease, atomically: true, encoding: .utf8)

            if let sig2 = secondSigDuringRb {
                let dl2 = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: rbMarker) && Date() < dl2 { usleep(5_000) }
                check(fm.fileExists(atPath: rbMarker), "reached deterministic rollback marker for \(mode)")
                kill(proc.processIdentifier, sig2)
                try! "1".write(toFile: rbRelease, atomically: true, encoding: .utf8)
            }

            let errData = errPipe.fileHandleForReading.readDataToEndOfFile()
            proc.waitUntilExit()
            try? fm.removeItem(atPath: trapModeFile)
            let errStr = String(data: errData, encoding: .utf8) ?? ""
            return (proc.terminationStatus, errStr)
        }

        // Case 7e: After stop, BEFORE 1st mv — both SIGTERM & SIGINT must roll back cleanly & allow retry
        for (sigName, sigNum, expRc) in [("SIGTERM", SIGTERM, Int32(143)), ("SIGINT", SIGINT, Int32(130))] {
            try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
            let (rc, err) = runInterruptedInstall(mode: "before_first_mv", sig: sigNum)
            check(rc == expRc, "Case 7e(\(sigName)) expected rc=\(expRc), got \(rc), err=\(err)")
            check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 7e(\(sigName)) old bin intact")
            check((try? String(contentsOfFile: dstPlist)) == oldPlistContent, "Case 7e(\(sigName)) old plist intact")
            check((try? String(contentsOfFile: stateFile)) == oldPlistContent, "Case 7e(\(sigName)) old service restarted")
            check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: dstPlist + ".bak"), "Case 7e(\(sigName)) backups cleaned")
            check(!fm.fileExists(atPath: dstBin + ".new") && !fm.fileExists(atPath: dstPlist + ".new"), "Case 7e(\(sigName)) staged cleaned")
            check(!fm.fileExists(atPath: maintLock), "Case 7e(\(sigName)) maintLock released")
            check(err.contains("被中断") && err.contains("已自动回滚并恢复旧版服务"), "Case 7e(\(sigName)) clear msg: \(err)")
        }

        // Case 7f: After 1st mv (ONLY dstBin replaced with NEW_BIN, plist still OLD) — both SIGTERM & SIGINT roll back
        for (sigName, sigNum, expRc) in [("SIGTERM", SIGTERM, Int32(143)), ("SIGINT", SIGINT, Int32(130))] {
            try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
            let (rc, err) = runInterruptedInstall(mode: "after_first_mv", sig: sigNum)
            check(rc == expRc, "Case 7f(\(sigName)) expected rc=\(expRc), got \(rc), err=\(err)")
            check((try? String(contentsOfFile: dstBin)) == "OLD_BIN", "Case 7f(\(sigName)) rolled back NEW_BIN -> OLD_BIN")
            check((try? String(contentsOfFile: dstPlist)) == oldPlistContent, "Case 7f(\(sigName)) old plist intact")
            check((try? String(contentsOfFile: stateFile)) == oldPlistContent, "Case 7f(\(sigName)) old service restarted")
            check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: maintLock), "Case 7f(\(sigName)) cleaned")
            check(err.contains("被中断") && err.contains("已自动回滚并恢复旧版服务"), "Case 7f(\(sigName)) clear msg: \(err)")
        }
        // Retry immediately after critical interruption must succeed cleanly!
        let (rcRetry, errRetry) = runShellWithMockPath(sGood, mockBinDir: mockBin)
        check(rcRetry == 0 && (try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
              (try? String(contentsOfFile: stateFile)) == newPlistContent,
              "Case 7f post-interrupt retry succeeds (rc=\(rcRetry), err=\(errRetry))")

        // Case 7g: Old files existed, but old service was NOT running before transaction -> restore files without starting service
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try? fm.removeItem(atPath: stateFile)
        let (rc7g, err7g) = runInterruptedInstall(mode: "after_first_mv", sig: SIGTERM)
        check(rc7g == 143, "Case 7g rc=143")
        check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" && (try? String(contentsOfFile: dstPlist)) == oldPlistContent,
              "Case 7g files restored")
        check(!fm.fileExists(atPath: stateFile), "Case 7g MUST NOT start service that was not running initially")
        check(err7g.contains("已自动回滚并还原原有后台文件") && err7g.contains("原服务在操作前未运行") && !fm.fileExists(atPath: maintLock),
              "Case 7g msg & lock: \(err7g)")
        do {
            var sess7g = DaemonLifecycleSession()
            _ = sess7g.beginInstall(openBattleNetOnReady: true)
            let p7g = sess7g.applyInstallCompletion(ok: false, stderr: err7g)
            if case .rolledBack(let m) = p7g.outcome {
                check(m.contains("原服务在操作前未运行"), "Case 7g caller preserves pre-stopped message")
            } else {
                check(false, "Case 7g clean restore of pre-stopped state MUST classify as .rolledBack (NOT incompleteRecovery), got \(p7g.outcome)")
            }
            check(!p7g.shouldVerifyHandshake && !p7g.shouldReconnectOnly && !sess7g.pendingOpenBattleNet,
                  "Case 7g caller cancels Battle.net and does not report incomplete recovery")
            check(p7g.logs.contains(where: { $0.contains("已回滚") && !$0.contains("恢复不完整") }),
                  "Case 7g caller log text clearly states rolledBack, not incompleteRecovery: \(p7g.logs)")
        }

        // Case 7h: Fresh install (no old files) interrupted after 1st mv -> cleans newly placed helper & lock
        try? fm.removeItem(atPath: dstBin)
        try? fm.removeItem(atPath: dstPlist)
        try? fm.removeItem(atPath: stateFile)
        let (rc7h, err7h) = runInterruptedInstall(mode: "after_first_mv", sig: SIGTERM)
        check(rc7h == 143 && !fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist) && !fm.fileExists(atPath: stateFile),
              "Case 7h fresh install rollback cleaned all files (err=\(err7h))")
        check(!fm.fileExists(atPath: maintLock) && err7h.contains("已清理未完成的安装文件"), "Case 7h lock & msg: \(err7h)")

        // Case 7i: Commit boundary — SIGTERM during bootstrap AFTER bootstrap already committed NEW service -> MUST NOT roll back!
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        let (rc7i, err7i) = runInterruptedInstall(mode: "after_bootstrap_commit", sig: SIGTERM)
        check(rc7i == 143, "Case 7i exits with signal rc=143")
        check((try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
              (try? String(contentsOfFile: dstPlist)) == newPlistContent &&
              (try? String(contentsOfFile: stateFile)) == newPlistContent,
              "Case 7i commit boundary MUST preserve committed NEW service (err=\(err7i))")
        let bLines7i = ((try? String(contentsOfFile: bootstrapLog)) ?? "").split(separator: "\n")
        check(bLines7i.count == 1, "Case 7i MUST NOT bootstrap a second time (count=\(bLines7i.count))")
        check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: dstPlist + ".bak") && !fm.fileExists(atPath: maintLock),
              "Case 7i cleans .bak and lock after committed exit")
        check(err7i.contains("新版后台服务已部署"), "Case 7i emits deployed-pending-handshake marker (err=\(err7i))")

        // Caller verification for Case 7i (committed + SIGTERM): MUST stay in verify-handshake & keep Battle.net request!
        do {
            var sess = DaemonLifecycleSession()
            check(sess.beginInstall(openBattleNetOnReady: true), "Case 7i caller beginInstall")
            // Even when osascript reports ok=false with signal exit 143, stderr carries committed marker
            let plan = sess.applyInstallCompletion(ok: (rc7i == 0), stderr: err7i)
            if case .deployedPendingHandshake(let warn) = plan.outcome {
                check(warn != nil && warn!.contains("新版后台服务已部署"), "Case 7i caller preserves warning")
            } else {
                check(false, "Case 7i caller must classify as deployedPendingHandshake, got \(plan.outcome)")
            }
            check(plan.shouldVerifyHandshake && sess.pendingDaemonVerify, "Case 7i caller enters handshake verification")
            check(sess.pendingOpenBattleNet, "Case 7i caller MUST NOT cancel pending Battle.net launch")

            // Matching version READY verifies handshake & proceeds to open Battle.net
            var readyMatch = HelperState()
            readyMatch.phase = .ready
            readyMatch.daemonMode = true
            readyMatch.helperVersion = kExpectedHelperVer
            readyMatch.sipOK = true
            let rpOk = sess.applyReadyState(readyMatch)
            check(!sess.pendingDaemonVerify && !sess.pendingOpenBattleNet, "Case 7i caller clears pending flags on READY")
            check(rpOk.shouldOpenBattleNet, "Case 7i caller opens Battle.net after version handshake succeeds")
            check(rpOk.logs.contains(where: { $0.contains("握手校验通过") }), "Case 7i caller logs version verified")

            // Mismatched version READY must log mismatch & NOT open Battle.net
            var sessBadVer = DaemonLifecycleSession()
            _ = sessBadVer.beginInstall(openBattleNetOnReady: true)
            _ = sessBadVer.applyInstallCompletion(ok: false, stderr: err7i)
            var readyOld = readyMatch
            readyOld.helperVersion = "2.3.0"
            let rpOld = sessBadVer.applyReadyState(readyOld)
            check(!rpOld.shouldOpenBattleNet, "Case 7i caller MUST NOT open Battle.net on version mismatch")
            check(rpOld.logs.contains(where: { $0.contains("版本校验未通过") }), "Case 7i caller logs version mismatch")

            // Timeout on deployedPendingHandshake marks daemonHandshakeTimedOut & clears Battle.net
            var sessTo = DaemonLifecycleSession()
            _ = sessTo.beginInstall(openBattleNetOnReady: true)
            let pTo = sessTo.applyInstallCompletion(ok: false, stderr: err7i)
            let toMsg = sessTo.handleVerifyTimeout(expectedGen: pTo.verifyGen)
            check(toMsg != nil && sessTo.daemonHandshakeTimedOut && !sessTo.pendingOpenBattleNet,
                  "Case 7i caller timeout clears pending Battle.net and flags timeout")
        }

        // Case 7j: Double signal (SIGTERM + SIGINT during rollback) -> idempotent single rollback
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        let (rc7j, err7j) = runInterruptedInstall(mode: "double_sig_rb", sig: SIGTERM, secondSigDuringRb: SIGINT)
        check(rc7j == 143, "Case 7j rc=143")
        check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist)) == oldPlistContent &&
              (try? String(contentsOfFile: stateFile)) == oldPlistContent,
              "Case 7j double signal still completes single clean rollback (err=\(err7j))")
        let bLines7j = ((try? String(contentsOfFile: bootstrapLog)) ?? "").split(separator: "\n")
        check(bLines7j.count == 1, "Case 7j double signal must bootstrap old service exactly once (count=\(bLines7j.count))")
        check(!fm.fileExists(atPath: maintLock), "Case 7j maintLock released")
        do {
            var sessRb = DaemonLifecycleSession()
            _ = sessRb.beginInstall(openBattleNetOnReady: true)
            let planRb = sessRb.applyInstallCompletion(ok: false, stderr: err7j)
            if case .rolledBack = planRb.outcome { } else {
                check(false, "Case 7j caller must classify as rolledBack, got \(planRb.outcome)")
            }
            check(!planRb.shouldVerifyHandshake && planRb.shouldReconnectOnly && !sessRb.pendingOpenBattleNet,
                  "Case 7j caller cancels Battle.net and schedules reconnect-only")
        }

        // Case 7k: Partial rollback failure during critical SIGTERM -> preserves last recoverable .bak, NO hybrid bootstrap
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failRbBinFlag, atomically: true, encoding: .utf8)
        let (rc7k, err7k) = runInterruptedInstall(mode: "after_first_mv", sig: SIGTERM)
        try? fm.removeItem(atPath: failRbBinFlag)
        check(rc7k == 143 && !fm.fileExists(atPath: stateFile), "Case 7k must not bootstrap hybrid service")
        check(fm.fileExists(atPath: dstBin + ".bak") && (try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN",
              "Case 7k MUST preserve last recoverable .bak backup on partial rollback failure")
        check(fm.fileExists(atPath: dstPlist + ".bak") && (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k MUST preserve last recoverable plist .bak backup")
        check(!fm.fileExists(atPath: maintLock) && err7k.contains("未能完整还原"), "Case 7k lock released & honest error: \(err7k)")
        do {
            var sessInc = DaemonLifecycleSession()
            _ = sessInc.beginInstall(openBattleNetOnReady: true)
            let planInc = sessInc.applyInstallCompletion(ok: false, stderr: err7k)
            if case .incompleteRecovery = planInc.outcome { } else {
                check(false, "Case 7k caller must classify as incompleteRecovery, got \(planInc.outcome)")
            }
            check(!planInc.shouldVerifyHandshake && !sessInc.pendingOpenBattleNet,
                  "Case 7k caller marks incomplete recovery and cancels Battle.net")
        }

        // Case 7k-1..7k-3: Direct consecutive retries FROM Case 7k's UNTOUCHED terminal state (no artificial rebuild!)
        // 7k-1a: Retry with missing srcBin (preflight failure) MUST preserve prior OLD_BIN & OLD_PLIST .bak!
        let sMissingSrc = DaemonManager.makeInstallScript(
            srcBin: "\(root)/missing_helper", expectedSHA256: validSHA, plistXML: newPlistContent,
            dstDir: dstDir, dstBin: dstBin, dstPlist: dstPlist, maintLock: maintLock
        )
        let sBadShaLocal = DaemonManager.makeInstallScript(
            srcBin: srcBin, expectedSHA256: "0000000000000000000000000000000000000000000000000000000000000000",
            plistXML: newPlistContent, dstDir: dstDir, dstBin: dstBin, dstPlist: dstPlist, maintLock: maintLock
        )
        let (rc7k1a, _) = runShellWithMockPath(sMissingSrc, mockBinDir: critMockBin)
        check(rc7k1a != 0, "Case 7k-1a missing srcBin fails")
        check((try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k-1a preflight missing-src retry MUST preserve prior .bak recovery copies")
        check(!fm.fileExists(atPath: maintLock), "Case 7k-1a lock released")

        // 7k-1b: Retry with bad SHA-256 (preflight failure) MUST preserve prior .bak!
        let (rc7k1b, _) = runShellWithMockPath(sBadShaLocal, mockBinDir: critMockBin)
        check(rc7k1b != 0, "Case 7k-1b bad SHA fails")
        check((try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k-1b preflight bad-SHA retry MUST preserve prior .bak recovery copies")
        check(!fm.fileExists(atPath: maintLock), "Case 7k-1b lock released")

        // 7k-2a: Retry passes preflight, then bootstrap FAILS -> MUST preserve prior .bak AND leave no .bak.tx.* orphans!
        try! "1".write(toFile: failNewFlag, atomically: true, encoding: .utf8)
        let (rc7k2a, err7k2a) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failNewFlag)
        check(rc7k2a != 0, "Case 7k-2a bootstrap failure exits non-zero (err=\(err7k2a))")
        check((try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k-2a post-preflight bootstrap failure MUST preserve prior .bak recovery copies")
        let txOrphans2a = ((try? fm.contentsOfDirectory(atPath: dstDir)) ?? []).filter { $0.contains(".bak.tx.") }
        check(txOrphans2a.isEmpty && !fm.fileExists(atPath: maintLock),
              "Case 7k-2a cleans per-tx backup and lock (orphans=\(txOrphans2a))")

        // 7k-2b: Retry passes preflight, then receives critical SIGTERM -> MUST still preserve prior .bak!
        let (rc7k2b, _) = runInterruptedInstall(mode: "after_first_mv", sig: SIGTERM)
        check(rc7k2b == 143, "Case 7k-2b critical SIGTERM exits 143")
        check((try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k-2b critical SIGTERM retry MUST still preserve prior .bak recovery copies")
        check(!fm.fileExists(atPath: maintLock), "Case 7k-2b lock released")

        // 7k-2c: Second CONSECUTIVE incomplete rollback -> leaves .bak.tx.<PID1> while STILL preserving original OLD_BIN .bak!
        try! "1".write(toFile: failRbBinFlag, atomically: true, encoding: .utf8)
        let (rc7k2c, err7k2c) = runInterruptedInstall(mode: "after_first_mv", sig: SIGTERM)
        try? fm.removeItem(atPath: failRbBinFlag)
        check(rc7k2c == 143 && err7k2c.contains("未能完整还原"), "Case 7k-2c second incomplete rollback exits 143 (err=\(err7k2c))")
        check((try? String(contentsOfFile: dstBin + ".bak")) == "OLD_BIN" &&
              (try? String(contentsOfFile: dstPlist + ".bak")) == oldPlistContent,
              "Case 7k-2c MUST still preserve original last-recoverable .bak after 2nd incomplete rollback")
        let txAfterSecondFail = ((try? fm.contentsOfDirectory(atPath: dstDir)) ?? []).filter { $0.contains(".bak.tx.") }
        check(!txAfterSecondFail.isEmpty, "Case 7k-2c created per-tx backup from 2nd incomplete rollback")
        check(!fm.fileExists(atPath: maintLock), "Case 7k-2c lock released")

        // 7k-3: Final recovery retry SUCCEEDS -> NEW_BIN & NEW_PLIST active, prior .bak AND ALL stale .bak.tx.* swept!
        let (rc7k3, err7k3) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        check(rc7k3 == 0, "Case 7k-3 final recovery retry succeeds (rc=\(rc7k3), err=\(err7k3))")
        check((try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
              (try? String(contentsOfFile: dstPlist)) == newPlistContent &&
              (try? String(contentsOfFile: stateFile)) == newPlistContent,
              "Case 7k-3 final recovery installs & activates NEW service")
        let remainingBakBin = ((try? fm.contentsOfDirectory(atPath: dstDir)) ?? []).filter { $0.contains(".bak") }
        let plistParent = (dstPlist as NSString).deletingLastPathComponent
        let remainingBakPlist = ((try? fm.contentsOfDirectory(atPath: plistParent)) ?? []).filter { $0.contains(".bak") }
        check(remainingBakBin.isEmpty && remainingBakPlist.isEmpty && !fm.fileExists(atPath: maintLock),
              "Case 7k-3 sweeps ALL prior .bak and stale .bak.tx.* after commit (bin=\(remainingBakBin), plist=\(remainingBakPlist))")

        // Case 7l: Cleanup rm failure MUST report visible error, STILL release own maintLock, never touch other's lock, & allow retry!
        // 7l-1: Pre-commit cleanup failure (bad SHA + mock rm fails on *.new)
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failRmNewFlag, atomically: true, encoding: .utf8)
        let (rc7l1, err7l1) = runShellWithMockPath(sBadShaLocal, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failRmNewFlag)
        check(rc7l1 != 0, "Case 7l-1 exits non-zero on cleanup failure")
        check(err7l1.contains("清理临时或备份文件失败") || err7l1.contains("mock rm failed"),
              "Case 7l-1 cleanup error is visible (err=\(err7l1))")
        check(!fm.fileExists(atPath: maintLock), "Case 7l-1 MUST release own maintLock despite cleanup failure")
        try? fm.removeItem(atPath: dstBin + ".new")

        // 7l-2: Post-commit cleanup failure (install succeeds + mock rm fails on *.bak)
        try! "1".write(toFile: failRmBakFlag, atomically: true, encoding: .utf8)
        let (rc7l2, err7l2) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failRmBakFlag)
        check(rc7l2 != 0, "Case 7l-2 post-commit cleanup failure exits non-zero")
        check(err7l2.contains("新版后台服务已部署") && err7l2.contains("清理临时或备份文件失败"),
              "Case 7l-2 reports both deployed status and cleanup failure (err=\(err7l2))")
        check(!fm.fileExists(atPath: maintLock), "Case 7l-2 MUST release own maintLock despite .bak cleanup failure")
        check((try? String(contentsOfFile: dstBin)) == "NEW_BIN" && (try? String(contentsOfFile: stateFile)) == newPlistContent,
              "Case 7l-2 committed service stays active")
        do {
            var sess7l2 = DaemonLifecycleSession()
            _ = sess7l2.beginInstall(openBattleNetOnReady: true)
            let p7l2 = sess7l2.applyInstallCompletion(ok: false, stderr: err7l2)
            if case .deployedPendingHandshake(let w) = p7l2.outcome {
                check(w != nil && w!.contains("清理临时或备份文件失败"), "Case 7l-2 caller keeps cleanup warning")
            } else {
                check(false, "Case 7l-2 caller must classify as deployedPendingHandshake, got \(p7l2.outcome)")
            }
            check(p7l2.shouldVerifyHandshake && sess7l2.pendingOpenBattleNet,
                  "Case 7l-2 caller still proceeds to version handshake & preserves Battle.net")
        }

        // 7l-3: Another live operation's lock MUST NOT be touched even when cleanup rm mock is failing
        try! fm.createDirectory(atPath: maintLock, withIntermediateDirectories: true)
        let otherOwner7l = maintLock + "/owner"
        let liveOwner7l = "\(getpid())"
        try! "\(liveOwner7l)\n".write(toFile: otherOwner7l, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failRmBakFlag, atomically: true, encoding: .utf8)
        let (rc7l3, err7l3) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failRmBakFlag)
        check(rc7l3 != 0 && err7l3.contains("正在进行中"), "Case 7l-3 rejects when another op holds lock: \(err7l3)")
        check((try? String(contentsOfFile: otherOwner7l))?.trimmingCharacters(in: .whitespacesAndNewlines) == liveOwner7l,
              "Case 7l-3 MUST NOT remove another operation's lock")
        try! fm.removeItem(atPath: maintLock)

        // 7l-4: Next maintenance run enters cleanly and cleans leftover .bak from 7l-2!
        let (rc7l4, err7l4) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        check(rc7l4 == 0 && !fm.fileExists(atPath: maintLock) && !fm.fileExists(atPath: dstBin + ".bak"),
              "Case 7l-4 subsequent maintenance enters cleanly & cleans leftover .bak (rc=\(rc7l4), err=\(err7l4))")

        // Case 7n: First SIGTERM and SIGINT delivered INSIDE cleanup_exit (after commit) MUST preserve deployed service,
        // release maintLock, and allow immediate next maintenance!
        for (sigName, sigNum) in [("SIGTERM", SIGTERM), ("SIGINT", SIGINT)] {
            try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
            try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
            let (rc7n, err7n) = runInterruptedInstall(mode: "in_cleanup_exit", sig: sigNum)
            check((try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
                  (try? String(contentsOfFile: dstPlist)) == newPlistContent &&
                  (try? String(contentsOfFile: stateFile)) == newPlistContent,
                  "Case 7n(\(sigName)) preserves deployed service (rc=\(rc7n), err=\(err7n))")
            check(!fm.fileExists(atPath: maintLock), "Case 7n(\(sigName)) MUST release maintLock even when signal hits inside cleanup_exit")
            let (rcNext, errNext) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
            check(rcNext == 0 && !fm.fileExists(atPath: maintLock),
                  "Case 7n(\(sigName)) immediate next maintenance enters cleanly (rc=\(rcNext), err=\(errNext))")
        }

        // Case 7o: Install maintLock removal failure MUST exit non-zero, NEVER claim "维护锁已释放",
        // report deployed + lock-cleanup guidance, and classify as deployedPendingHandshake(warning:)
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failRmLockFlag, atomically: true, encoding: .utf8)
        let (rc7o, err7o) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failRmLockFlag)
        check(rc7o != 0, "Case 7o install lock-rm failure MUST exit non-zero (got \(rc7o))")
        check(fm.fileExists(atPath: maintLock), "Case 7o lock genuinely remained on disk")
        check(err7o.contains("新版后台服务已部署") && err7o.contains("释放维护锁失败") && !err7o.contains("维护锁已释放"),
              "Case 7o honest deployed + lock-cleanup error without false release claim (err=\(err7o))")
        do {
            var sess7o = DaemonLifecycleSession()
            _ = sess7o.beginInstall(openBattleNetOnReady: true)
            let p7o = sess7o.applyInstallCompletion(ok: false, stderr: err7o)
            if case .deployedPendingHandshake(let w) = p7o.outcome {
                check(w != nil && w!.contains("释放维护锁失败"), "Case 7o caller surfaces lock-release warning")
            } else {
                check(false, "Case 7o caller must classify as deployedPendingHandshake, got \(p7o.outcome)")
            }
        }
        try? fm.removeItem(atPath: maintLock)

        // Case 7m (negative test): Old service WAS running, files restored OK, but restarting old service FAILS -> .incompleteRecovery!
        try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failNewFlag, atomically: true, encoding: .utf8)
        try! "1".write(toFile: failOldFlag, atomically: true, encoding: .utf8)
        let (rc7m, err7m) = runShellWithMockPath(sGood, mockBinDir: critMockBin)
        try? fm.removeItem(atPath: failNewFlag)
        try? fm.removeItem(atPath: failOldFlag)
        check(rc7m != 0 && (try? String(contentsOfFile: dstBin)) == "OLD_BIN" && !fm.fileExists(atPath: stateFile),
              "Case 7m files restored but old service failed to restart (err=\(err7m))")
        check(err7m.contains("已还原旧版文件但未能自动拉起旧服务") && !fm.fileExists(atPath: maintLock),
              "Case 7m explicit restart-failed message & lock released: \(err7m)")
        do {
            var sess7m = DaemonLifecycleSession()
            _ = sess7m.beginInstall(openBattleNetOnReady: true)
            let p7m = sess7m.applyInstallCompletion(ok: false, stderr: err7m)
            if case .incompleteRecovery(let m) = p7m.outcome {
                check(m.contains("未能自动拉起旧服务"), "Case 7m caller preserves restart-failed detail")
            } else {
                check(false, "Case 7m failed restart of previously running service MUST classify as .incompleteRecovery, got \(p7m.outcome)")
            }
            check(!p7m.shouldVerifyHandshake && !sess7m.pendingOpenBattleNet, "Case 7m cancels Battle.net")
        }

        // Case 7p: Verify-window repeated-click protection (after deploy, before READY):
        // main button & menu MUST share busy state, reject duplicate install/uninstall, preserve pendingOpenBattleNet,
        // and re-enable cleanly after READY (match or mismatch) or timeout!
        do {
            var sess7p = DaemonLifecycleSession()
            var startedOps = 0
            if sess7p.beginInstall(openBattleNetOnReady: true) { startedOps += 1 }
            let plan7p = sess7p.applyInstallCompletion(ok: true, stderr: "")
            check(startedOps == 1 && plan7p.shouldVerifyHandshake && sess7p.pendingDaemonVerify && sess7p.pendingOpenBattleNet,
                  "Case 7p entered verify window with pending Battle.net")
            check(sess7p.isMaintenanceBusy, "Case 7p isMaintenanceBusy is true during verify window")

            let ctlBusy = sess7p.controlsState(installed: true)
            check(ctlBusy.primaryAction == .busy && !ctlBusy.buttonEnabled && ctlBusy.buttonTitle == "握手校验中…" &&
                  !ctlBusy.menuDaemonEnabled && ctlBusy.menuDaemonTitle == "后台服务握手校验中…" &&
                  ctlBusy.menuUninstallHidden && !ctlBusy.menuUninstallEnabled,
                  "Case 7p main button & menu unified as disabled .busy during verify window")

            // Repeated clicks on main button & menu (install or uninstall) MUST all be rejected!
            for _ in 0..<3 {
                if sess7p.beginInstall(openBattleNetOnReady: false) { startedOps += 1 }
                if sess7p.beginUninstall() { startedOps += 1 }
            }
            check(startedOps == 1, "Case 7p repeated clicks during verify window MUST start only 1 maintenance (got \(startedOps))")
            check(sess7p.pendingDaemonVerify && sess7p.pendingOpenBattleNet && sess7p.daemonVerifyGen == plan7p.verifyGen,
                  "Case 7p rejected clicks MUST NOT clobber pendingDaemonVerify or pendingOpenBattleNet")

            // Path A: Matching READY completes verify, triggers Battle.net & unlocks controls to .uninstall
            var readyOk = HelperState(); readyOk.phase = .ready; readyOk.daemonMode = true
            readyOk.helperVersion = kExpectedHelperVer; readyOk.sipOK = true
            let rpA = sess7p.applyReadyState(readyOk)
            check(!sess7p.isMaintenanceBusy && rpA.shouldOpenBattleNet, "Case 7p Path A READY unlocks & opens Battle.net")
            let ctlA = sess7p.controlsState(installed: true)
            check(ctlA.primaryAction == .uninstall && ctlA.buttonEnabled && ctlA.menuDaemonEnabled,
                  "Case 7p Path A controls restored to enabled .uninstall")

            // Path B: Version-mismatch READY unlocks controls to .update & does NOT open Battle.net
            var sess7pB = DaemonLifecycleSession()
            _ = sess7pB.beginInstall(openBattleNetOnReady: true)
            _ = sess7pB.applyInstallCompletion(ok: true, stderr: "")
            check(sess7pB.controlsState(installed: true).primaryAction == .busy, "Case 7p Path B busy before READY")
            var readyOld = readyOk; readyOld.helperVersion = "2.3.0"
            let rpB = sess7pB.applyReadyState(readyOld)
            check(!sess7pB.isMaintenanceBusy && !rpB.shouldOpenBattleNet, "Case 7p Path B mismatch unlocks without Battle.net")
            check(sess7pB.controlsState(installed: true).primaryAction == .update && sess7pB.controlsState(installed: true).buttonEnabled,
                  "Case 7p Path B controls restored to enabled .update")

            // Path C: Handshake timeout unlocks controls to .reinstall & clears pendingOpenBattleNet
            var sess7pC = DaemonLifecycleSession()
            _ = sess7pC.beginInstall(openBattleNetOnReady: true)
            let pC = sess7pC.applyInstallCompletion(ok: true, stderr: "")
            check(sess7pC.controlsState(installed: true).primaryAction == .busy, "Case 7p Path C busy before timeout")
            let toMsgC = sess7pC.handleVerifyTimeout(expectedGen: pC.verifyGen)
            check(toMsgC != nil && !sess7pC.isMaintenanceBusy && !sess7pC.pendingOpenBattleNet,
                  "Case 7p Path C timeout unlocks & clears Battle.net")
            check(sess7pC.controlsState(installed: true).primaryAction == .reinstall && sess7pC.controlsState(installed: true).buttonEnabled,
                  "Case 7p Path C controls restored to enabled .reinstall")
        }

        // Case 7q (R4 P2 #1): Legitimate install lock handoff (A deletes own lock, B immediately acquires same-named lock)
        // across /bin/sh & /bin/bash --posix MUST succeed cleanly without manual-cleanup warning, while silent no-op rm still fails!
        do {
            let handoffMockBin = root + "/handoff_mock_bin"
            try! fm.copyItem(atPath: mockBin, toPath: handoffMockBin)
            let handoffModeFile = root + "/handoff_mode"
            try! """
            #!/bin/sh
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ]; then
                hmode=""
                [ -f "\(handoffModeFile)" ] && hmode="$(cat "\(handoffModeFile)")"
                case "$hmode" in
                  stamped_b)
                    /bin/rm "$@" || exit $?
                    /bin/mkdir "\(maintLock)" && printf '%s\\n' "NEXT_OP_B" > "\(maintLock)/owner"
                    exit 0
                    ;;
                  unstamped_b)
                    /bin/rm "$@" || exit $?
                    /bin/mkdir "\(maintLock)"
                    exit 0
                    ;;
                  silent_noop_own)
                    exit 0
                    ;;
                esac
              fi
            done
            exec /bin/rm "$@"
            """.write(toFile: handoffMockBin + "/rm", atomically: true, encoding: .utf8)
            chmod(handoffMockBin + "/rm", 0o755)

            for sh in posixTestShells {
                // 7q-1: Process B acquired maintLock and already stamped NEXT_OP_B
                try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                try! "stamped_b".write(toFile: handoffModeFile, atomically: true, encoding: .utf8)
                let (rc7q1, err7q1) = runShellWithMockPath(sGood, mockBinDir: handoffMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc7q1 == 0 && err7q1.isEmpty,
                      "Case 7q-1(\(sh.name)) legitimate stamped lock handoff MUST exit 0 without warning (rc=\(rc7q1), err=\(err7q1))")
                check(fm.fileExists(atPath: maintLock) &&
                      ((try? String(contentsOfFile: maintLock + "/owner"))?.trimmingCharacters(in: .whitespacesAndNewlines) == "NEXT_OP_B"),
                      "Case 7q-1(\(sh.name)) Process B's lock and owner MUST remain intact")
                try? fm.removeItem(atPath: maintLock)

                // 7q-2: Process B created maintLock via mkdir and has not written owner yet
                try! "unstamped_b".write(toFile: handoffModeFile, atomically: true, encoding: .utf8)
                let (rc7q2, err7q2) = runShellWithMockPath(sGood, mockBinDir: handoffMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc7q2 == 0 && err7q2.isEmpty,
                      "Case 7q-2(\(sh.name)) legitimate unstamped lock handoff MUST exit 0 without warning (rc=\(rc7q2), err=\(err7q2))")
                check(fm.fileExists(atPath: maintLock), "Case 7q-2(\(sh.name)) Process B's newly created lock directory survives")
                try? fm.removeItem(atPath: maintLock)

                // 7q-3: Two real consecutive operations back-to-back (A releases while waiter B spins to acquire immediately & run sGood)
                try? fm.removeItem(atPath: handoffModeFile)
                let aHoldMarker = root + "/a_in_cleanup"
                let bReadyMarker = root + "/b_spinning"
                try? fm.removeItem(atPath: aHoldMarker)
                try? fm.removeItem(atPath: bReadyMarker)
                let realHandoffBin = root + "/real_handoff_bin_\(sh.name)"
                try? fm.removeItem(atPath: realHandoffBin)
                try! fm.copyItem(atPath: mockBin, toPath: realHandoffBin)
                try! """
                #!/bin/sh
                for a in "$@"; do
                  if [ "$a" = "\(maintLock)" ] && [ ! -f "\(aHoldMarker)" ]; then
                    touch "\(aHoldMarker)"
                    w=0
                    while [ ! -f "\(bReadyMarker)" ] && [ $w -lt 300 ]; do /bin/sleep 0.005; w=$((w + 1)); done
                    exec /bin/rm "$@"
                  fi
                done
                exec /bin/rm "$@"
                """.write(toFile: realHandoffBin + "/rm", atomically: true, encoding: .utf8)
                chmod(realHandoffBin + "/rm", 0o755)

                let procA = Process()
                procA.executableURL = URL(fileURLWithPath: sh.path)
                procA.arguments = sh.args + ["-c", sGood]
                var envA = ProcessInfo.processInfo.environment
                envA["PATH"] = "\(realHandoffBin):/usr/bin:/bin:/usr/sbin:/sbin"
                procA.environment = envA
                let errPipeA = Pipe()
                procA.standardError = errPipeA
                procA.standardOutput = Pipe()
                try! procA.run()

                let dlA = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: aHoldMarker) && Date() < dlA { usleep(2_000) }
                check(fm.fileExists(atPath: aHoldMarker), "Case 7q-3(\(sh.name)) A reached lock-release handoff point")

                // Launch consecutive real install B that retries as soon as A releases the lock
                let procB = Process()
                procB.executableURL = URL(fileURLWithPath: sh.path)
                let bSpinThenInstall = """
                touch '\(bReadyMarker)'; \
                tries=0; \
                while [ $tries -lt 500 ]; do \
                    if [ ! -e '\(maintLock)' ]; then break; fi; \
                    /bin/sleep 0.002; \
                    tries=$((tries + 1)); \
                done; \
                \(sGood)
                """
                procB.arguments = sh.args + ["-c", bSpinThenInstall]
                var envB = ProcessInfo.processInfo.environment
                envB["PATH"] = "\(mockBin):/usr/bin:/bin:/usr/sbin:/sbin"
                procB.environment = envB
                let errPipeB = Pipe()
                procB.standardError = errPipeB
                procB.standardOutput = Pipe()
                try! procB.run()

                let errA = String(data: errPipeA.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                let errB = String(data: errPipeB.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                procA.waitUntilExit()
                procB.waitUntilExit()
                check(procA.terminationStatus == 0 && errA.isEmpty,
                      "Case 7q-3(\(sh.name)) consecutive Op A exited 0 cleanly (rc=\(procA.terminationStatus), err=\(errA))")
                check(procB.terminationStatus == 0 && errB.isEmpty && !fm.fileExists(atPath: maintLock),
                      "Case 7q-3(\(sh.name)) consecutive Op B exited 0 cleanly (rc=\(procB.terminationStatus), err=\(errB))")

                // 7q-4: Genuine silent-noop rm failure (own lock with own PID still on disk) MUST still warn & exit non-zero
                try! "silent_noop_own".write(toFile: handoffModeFile, atomically: true, encoding: .utf8)
                let (rc7q4, err7q4) = runShellWithMockPath(sGood, mockBinDir: handoffMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc7q4 != 0 && err7q4.contains("释放维护锁失败"),
                      "Case 7q-4(\(sh.name)) own unremoved lock MUST still fail & warn (rc=\(rc7q4), err=\(err7q4))")
                try? fm.removeItem(atPath: maintLock)
            }
            try? fm.removeItem(atPath: handoffModeFile)
        }

        // Case 7r (R4 P2 #2): Interrupt arriving right after mkdir created maintLock (before mkdir hands control back to script)
        // across /bin/sh & /bin/bash --posix and SIGTERM/SIGINT:
        //   Path 1 (acquired own lock): exits non-zero, cleans own lock, immediate retry succeeds!
        //   Path 2 (another operation holds lock): exits non-zero, NEVER deletes other owner's lock!
        do {
            let acqMockBin = root + "/acq_mock_bin"
            try! fm.copyItem(atPath: mockBin, toPath: acqMockBin)
            let acqMarker  = root + "/acq_mkdir_done"
            let acqRelease = root + "/acq_mkdir_release"
            try! """
            #!/bin/sh
            /bin/mkdir "$@"
            rc=$?
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ]; then
                touch "\(acqMarker)"
                w=0
                while [ ! -f "\(acqRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
              fi
            done
            exit $rc
            """.write(toFile: acqMockBin + "/mkdir", atomically: true, encoding: .utf8)
            chmod(acqMockBin + "/mkdir", 0o755)

            for sh in posixTestShells {
                for (sigName, sigNum, expRc) in [("SIGTERM", SIGTERM, Int32(143)), ("SIGINT", SIGINT, Int32(130))] {
                    // Path 1: Own lock acquired on disk while mkdir has not returned yet
                    try? fm.removeItem(atPath: maintLock)
                    try? fm.removeItem(atPath: acqMarker)
                    try? fm.removeItem(atPath: acqRelease)
                    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)

                    let p1 = Process()
                    p1.executableURL = URL(fileURLWithPath: sh.path)
                    p1.arguments = sh.args + ["-c", sGood]
                    var env1 = ProcessInfo.processInfo.environment
                    env1["PATH"] = "\(acqMockBin):/usr/bin:/bin:/usr/sbin:/sbin"
                    p1.environment = env1
                    let err1Pipe = Pipe()
                    p1.standardError = err1Pipe
                    p1.standardOutput = Pipe()
                    try! p1.run()

                    let dl1 = Date().addingTimeInterval(5.0)
                    while !fm.fileExists(atPath: acqMarker) && Date() < dl1 { usleep(2_000) }
                    check(fm.fileExists(atPath: acqMarker) && fm.fileExists(atPath: maintLock),
                          "Case 7r-1(\(sh.name),\(sigName)) maintLock physically exists while mkdir holds control")
                    kill(p1.processIdentifier, sigNum)
                    usleep(15_000)
                    try! "1".write(toFile: acqRelease, atomically: true, encoding: .utf8)
                    _ = err1Pipe.fileHandleForReading.readDataToEndOfFile()
                    p1.waitUntilExit()

                    check(p1.terminationStatus == expRc,
                          "Case 7r-1(\(sh.name),\(sigName)) exits \(expRc) (got \(p1.terminationStatus))")
                    check(!fm.fileExists(atPath: maintLock),
                          "Case 7r-1(\(sh.name),\(sigName)) MUST clean newly acquired maintLock on early interrupt")
                    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" &&
                          (try? String(contentsOfFile: stateFile)) == oldPlistContent,
                          "Case 7r-1(\(sh.name),\(sigName)) pre-existing service untouched")
                    let (rcRetry1, errRetry1) = runShellWithMockPath(sGood, mockBinDir: mockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                    check(rcRetry1 == 0 && !fm.fileExists(atPath: maintLock),
                          "Case 7r-1(\(sh.name),\(sigName)) immediate retry succeeds (rc=\(rcRetry1), err=\(errRetry1))")

                    // Path 2: Another operation already holds maintLock when interrupt arrives during mkdir
                    try? fm.removeItem(atPath: acqMarker)
                    try? fm.removeItem(atPath: acqRelease)
                    try! fm.createDirectory(atPath: maintLock, withIntermediateDirectories: true)
                    try! "OTHER_ACTIVE_OP".write(toFile: maintLock + "/owner", atomically: true, encoding: .utf8)

                    let p2 = Process()
                    p2.executableURL = URL(fileURLWithPath: sh.path)
                    p2.arguments = sh.args + ["-c", sGood]
                    p2.environment = env1
                    let err2Pipe = Pipe()
                    p2.standardError = err2Pipe
                    p2.standardOutput = Pipe()
                    try! p2.run()

                    let dl2 = Date().addingTimeInterval(5.0)
                    while !fm.fileExists(atPath: acqMarker) && Date() < dl2 { usleep(2_000) }
                    check(fm.fileExists(atPath: acqMarker), "Case 7r-2(\(sh.name),\(sigName)) reached mkdir barrier while busy")
                    kill(p2.processIdentifier, sigNum)
                    usleep(15_000)
                    try! "1".write(toFile: acqRelease, atomically: true, encoding: .utf8)
                    _ = err2Pipe.fileHandleForReading.readDataToEndOfFile()
                    p2.waitUntilExit()

                    check(p2.terminationStatus == expRc,
                          "Case 7r-2(\(sh.name),\(sigName)) exits \(expRc) (got \(p2.terminationStatus))")
                    check(fm.fileExists(atPath: maintLock) &&
                          (try? String(contentsOfFile: maintLock + "/owner")) == "OTHER_ACTIVE_OP",
                          "Case 7r-2(\(sh.name),\(sigName)) MUST NEVER delete another operation's maintLock")
                    try! fm.removeItem(atPath: maintLock)
                }
            }
        }

        // Case 7s (R5 P2): Interrupt right after A acquires maintLock, followed IMMEDIATELY by real Op B acquiring maintLock
        // BEFORE B writes owner (and before A finishes cleanup_exit post-check), across /bin/sh & /bin/bash --posix and INT/TERM:
        //   - A MUST exit 130/143 with ZERO manual-cleanup prompt;
        //   - B's lock MUST remain valid and real Op B MUST continue to full completion (rc=0)!
        //   - Genuine own-lock cleanup failure during early interrupt MUST still warn!
        do {
            let sBinA = root + "/r5_inst_a_bin"
            let sBinB = root + "/r5_inst_b_bin"
            try! fm.copyItem(atPath: mockBin, toPath: sBinA)
            try! fm.copyItem(atPath: mockBin, toPath: sBinB)

            let aMkDone   = root + "/r5_a_mk_done"
            let aMkRel    = root + "/r5_a_mk_rel"
            let aDeleted  = root + "/r5_a_rm_done"
            let bCreated  = root + "/r5_b_mk_created_no_owner"
            let bMkRel    = root + "/r5_b_mk_rel"
            let aRmMode   = root + "/r5_a_rm_mode"

            // Op A's mkdir: pauses so test delivers INT/TERM before mkdir returns control to A
            try! """
            #!/bin/sh
            /bin/mkdir "$@"
            rc=$?
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ]; then
                mode=""
                [ -f "\(aRmMode)" ] && mode="$(cat "\(aRmMode)")"
                if [ "$mode" = "block_owner_write" ] && [ "$rc" -eq 0 ]; then
                  /bin/chmod 555 "\(maintLock)"
                fi
                touch "\(aMkDone)"
                w=0
                while [ ! -f "\(aMkRel)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
              fi
            done
            exit $rc
            """.write(toFile: sBinA + "/mkdir", atomically: true, encoding: .utf8)
            chmod(sBinA + "/mkdir", 0o755)

            // Op A's rm: deletes A's lock, notifies waiting Op B to create maintLock (without owner yet!), then returns 0 to A
            try! """
            #!/bin/sh
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ]; then
                mode=""
                [ -f "\(aRmMode)" ] && mode="$(cat "\(aRmMode)")"
                case "$mode" in
                  handoff_to_b)
                    /bin/rm "$@" || exit $?
                    touch "\(aDeleted)"
                    w=0
                    while [ ! -f "\(bCreated)" ] && [ $w -lt 500 ]; do /bin/sleep 0.005; w=$((w + 1)); done
                    exit 0
                    ;;
                  block_owner_write)
                    /bin/chmod 755 "\(maintLock)" 2>/dev/null || true
                    /bin/rm "$@" || exit $?
                    /bin/mkdir "\(maintLock)"
                    exit 0
                    ;;
                  own_lock_noop)
                    exit 0
                    ;;
                esac
              fi
            done
            exec /bin/rm "$@"
            """.write(toFile: sBinA + "/rm", atomically: true, encoding: .utf8)
            chmod(sBinA + "/rm", 0o755)

            // Op B's mkdir: right after creating maintLock (before B writes B's owner!), signals A and pauses until A exits!
            try! """
            #!/bin/sh
            /bin/mkdir "$@"
            rc=$?
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ] && [ "$rc" -eq 0 ]; then
                touch "\(bCreated)"
                w=0
                while [ ! -f "\(bMkRel)" ] && [ $w -lt 500 ]; do /bin/sleep 0.005; w=$((w + 1)); done
              fi
            done
            exit $rc
            """.write(toFile: sBinB + "/mkdir", atomically: true, encoding: .utf8)
            chmod(sBinB + "/mkdir", 0o755)

            for sh in posixTestShells {
                for (sigName, sigNum, expRc) in [("SIGINT", SIGINT, Int32(130)), ("SIGTERM", SIGTERM, Int32(143))] {
                    // 7s-1: Real 2-process early-interrupt -> empty-owner handoff -> real Op B completes install!
                    for f in [maintLock, aMkDone, aMkRel, aDeleted, bCreated, bMkRel] { try? fm.removeItem(atPath: f) }
                    try! "handoff_to_b".write(toFile: aRmMode, atomically: true, encoding: .utf8)
                    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)

                    let pA = Process()
                    pA.executableURL = URL(fileURLWithPath: sh.path)
                    pA.arguments = sh.args + ["-c", sGood]
                    var envA = ProcessInfo.processInfo.environment
                    envA["PATH"] = "\(sBinA):/usr/bin:/bin:/usr/sbin:/sbin"
                    pA.environment = envA
                    let errAPipe = Pipe()
                    pA.standardError = errAPipe
                    pA.standardOutput = Pipe()
                    try! pA.run()

                    // Wait for Op A to create maintLock inside mkdir, then launch waiter Op B
                    let dlMkA = Date().addingTimeInterval(5.0)
                    while !fm.fileExists(atPath: aMkDone) && Date() < dlMkA { usleep(2_000) }
                    check(fm.fileExists(atPath: aMkDone) && fm.fileExists(atPath: maintLock),
                          "Case 7s-1(\(sh.name),\(sigName)) A created maintLock")

                    let pB = Process()
                    pB.executableURL = URL(fileURLWithPath: sh.path)
                    let bWaitAndRun = """
                    w=0; \
                    while [ ! -f '\(aDeleted)' ] && [ $w -lt 600 ]; do /bin/sleep 0.005; w=$((w + 1)); done; \
                    \(sGood)
                    """
                    pB.arguments = sh.args + ["-c", bWaitAndRun]
                    var envB = ProcessInfo.processInfo.environment
                    envB["PATH"] = "\(sBinB):/usr/bin:/bin:/usr/sbin:/sbin"
                    pB.environment = envB
                    let errBPipe = Pipe()
                    pB.standardError = errBPipe
                    pB.standardOutput = Pipe()
                    try! pB.run()

                    // Interrupt Op A during mkdir and let A release lock -> B immediately mkdirs maintLock (with NO owner yet!)
                    kill(pA.processIdentifier, sigNum)
                    usleep(15_000)
                    try! "1".write(toFile: aMkRel, atomically: true, encoding: .utf8)

                    let errAStr = String(data: errAPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                    pA.waitUntilExit()

                    // While B is STILL paused before writing owner, verify A exited 130/143 cleanly & B's lock is intact!
                    check(pA.terminationStatus == expRc,
                          "Case 7s-1(\(sh.name),\(sigName)) Op A exits \(expRc) (got \(pA.terminationStatus))")
                    check(!errAStr.contains("手动清理") && !errAStr.contains("释放维护锁失败") && errAStr.isEmpty,
                          "Case 7s-1(\(sh.name),\(sigName)) Op A MUST NOT advise deleting B's active lock (err=\(errAStr))")
                    check(fm.fileExists(atPath: maintLock) && !fm.fileExists(atPath: maintLock + "/owner"),
                          "Case 7s-1(\(sh.name),\(sigName)) Op B holds newly created empty-owner maintLock when A exits")

                    // Release Op B so B writes its owner and completes real install cleanly
                    try! "1".write(toFile: bMkRel, atomically: true, encoding: .utf8)
                    let errBStr = String(data: errBPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                    pB.waitUntilExit()
                    check(pB.terminationStatus == 0 && errBStr.isEmpty,
                          "Case 7s-1(\(sh.name),\(sigName)) real Op B completed install cleanly (rc=\(pB.terminationStatus), err=\(errBStr))")
                    check((try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
                          (try? String(contentsOfFile: stateFile)) == newPlistContent &&
                          !fm.fileExists(atPath: maintLock),
                          "Case 7s-1(\(sh.name),\(sigName)) Op B deployed NEW_BIN and cleaned its own lock")

                    // 7s-2: Even if wrote_owner==0 (owner write blocked) + early interrupt + empty reappearing dir, NO manual-delete prompt!
                    for f in [maintLock, aMkDone, aMkRel] { try? fm.removeItem(atPath: f) }
                    try! "block_owner_write".write(toFile: aRmMode, atomically: true, encoding: .utf8)
                    let pA2 = Process()
                    pA2.executableURL = URL(fileURLWithPath: sh.path)
                    pA2.arguments = sh.args + ["-c", sGood]
                    pA2.environment = envA
                    let errA2Pipe = Pipe()
                    pA2.standardError = errA2Pipe
                    pA2.standardOutput = Pipe()
                    try! pA2.run()
                    let dlA2 = Date().addingTimeInterval(5.0)
                    while !fm.fileExists(atPath: aMkDone) && Date() < dlA2 { usleep(2_000) }
                    kill(pA2.processIdentifier, sigNum)
                    usleep(15_000)
                    try! "1".write(toFile: aMkRel, atomically: true, encoding: .utf8)
                    let errA2Str = String(data: errA2Pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                    pA2.waitUntilExit()
                    check(pA2.terminationStatus == expRc && !errA2Str.contains("手动清理") && !errA2Str.contains("释放维护锁失败"),
                          "Case 7s-2(\(sh.name),\(sigName)) empty marker alone NEVER prompts manual lock deletion (rc=\(pA2.terminationStatus), err=\(errA2Str))")
                    try? fm.removeItem(atPath: maintLock)

                    // 7s-3: Genuine failure to remove A's own lock on early interrupt MUST still report lock-cleanup failure!
                    for f in [aMkDone, aMkRel] { try? fm.removeItem(atPath: f) }
                    try! "own_lock_noop".write(toFile: aRmMode, atomically: true, encoding: .utf8)
                    let pA3 = Process()
                    pA3.executableURL = URL(fileURLWithPath: sh.path)
                    pA3.arguments = sh.args + ["-c", sGood]
                    pA3.environment = envA
                    let errA3Pipe = Pipe()
                    pA3.standardError = errA3Pipe
                    pA3.standardOutput = Pipe()
                    try! pA3.run()
                    let dlA3 = Date().addingTimeInterval(5.0)
                    while !fm.fileExists(atPath: aMkDone) && Date() < dlA3 { usleep(2_000) }
                    kill(pA3.processIdentifier, sigNum)
                    usleep(15_000)
                    try! "1".write(toFile: aMkRel, atomically: true, encoding: .utf8)
                    let errA3Str = String(data: errA3Pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                    pA3.waitUntilExit()
                    check(pA3.terminationStatus == expRc && errA3Str.contains("释放维护锁失败"),
                          "Case 7s-3(\(sh.name),\(sigName)) genuine unremoved own lock on early interrupt MUST still warn (err=\(errA3Str))")
                    try? fm.removeItem(atPath: maintLock)
                }
            }
            try? fm.removeItem(atPath: aRmMode)
        }

        // Case 7t (R6 P2 #3): Stop-timeout matrix independently controlling launchd registration state & live process state
        // across /bin/sh & /bin/bash --posix:
        //   7t-1: had_old_svc=1, bootout unregistered (svc_still_reg=0), process still alive (proc_still_alive=1)
        //         -> safe condition NOT met, does NOT bootstrap over live process, reports .incompleteRecovery,
        //            exposes actionable "重装后台服务" & "卸载后台服务", and recovers cleanly once process exits!
        //   7t-2: had_old_svc=1, bootout unregistered (svc_still_reg=0), process cleared at boundary (proc_still_alive=0), re-bootstrap OK
        //         -> restores original launchd registration & reports .rolledBack (shouldReconnectOnly=true)!
        //   7t-3: had_old_svc=1, svc_still_reg=0, proc_still_alive=0, re-bootstrap FAILS -> reports .incompleteRecovery!
        //   7t-4: had_old_svc=1, bootout did NOT unregister (svc_still_reg=1) -> 0 bootstrap calls, reports .failedBeforeCommit!
        //   7t-5: had_old_svc=0, proc_still_alive=1 -> 0 bootstrap calls, reports .failedBeforeCommit!
        do {
            let stopMockBin = root + "/stop_matrix_mockbin"
            try? fm.removeItem(atPath: stopMockBin)
            try! fm.copyItem(atPath: mockBin, toPath: stopMockBin)
            let stopRegMode = root + "/stop_reg_mode"
            let stopProcMode = root + "/stop_proc_mode"
            let stopPgrepCount = root + "/stop_pgrep_count"
            let stopBootstrapLog = root + "/stop_bootstrap.log"
            let stopFailRebootstrap = root + "/stop_fail_rebootstrap"
            let stopSigMode = root + "/stop_sig_mode"

            try! "#!/bin/sh\nexit 0\n".write(toFile: stopMockBin + "/sleep", atomically: true, encoding: .utf8)
            chmod(stopMockBin + "/sleep", 0o755)

            try! """
            #!/bin/sh
            pmode="dead"
            [ -f "\(stopProcMode)" ] && pmode="$(cat "\(stopProcMode)")"
            case "$pmode" in
              alive_forever)
                for a in "$@"; do
                  if [ "$a" = "com.cnwow.patcher.helper" ]; then exit 0; fi
                done
                exit 1
                ;;
              clears_at_grace)
                for a in "$@"; do
                  if [ "$a" = "com.cnwow.patcher.helper" ]; then
                    n=0
                    [ -f "\(stopPgrepCount)" ] && n="$(cat "\(stopPgrepCount)")"
                    n=$((n + 1))
                    printf '%s\\n' "$n" > "\(stopPgrepCount)"
                    if [ "$n" -le 32 ]; then exit 0; fi
                    exit 1
                  fi
                done
                exit 1
                ;;
            esac
            exit 1
            """.write(toFile: stopMockBin + "/pgrep", atomically: true, encoding: .utf8)
            chmod(stopMockBin + "/pgrep", 0o755)

            try! """
            #!/bin/sh
            rmode="bootout_unregisters"
            [ -f "\(stopRegMode)" ] && rmode="$(cat "\(stopRegMode)")"
            case "$1" in
              bootout)
                if [ "$rmode" != "bootout_keeps_reg" ]; then
                  rm -f "\(stateFile)"
                fi
                exit 0
                ;;
              print)
                [ -f "\(stateFile)" ]
                exit $?
                ;;
              bootstrap)
                plist="$3"
                echo "bootstrap:$plist" >> "\(stopBootstrapLog)"
                if [ -f "\(stopSigMode)" ]; then
                  sm="$(cat "\(stopSigMode)")"
                  case "$sm" in
                    INT_FAIL)  kill -INT "$PPID" 2>/dev/null || true; exit 1 ;;
                    TERM_FAIL) kill -TERM "$PPID" 2>/dev/null || true; exit 1 ;;
                    INT_OK)    cat "$plist" > "\(stateFile)"; kill -INT "$PPID" 2>/dev/null || true; exit 0 ;;
                    TERM_OK)   cat "$plist" > "\(stateFile)"; kill -TERM "$PPID" 2>/dev/null || true; exit 0 ;;
                  esac
                fi
                if [ -f "\(stopFailRebootstrap)" ]; then exit 1; fi
                cat "$plist" > "\(stateFile)"
                exit 0
                ;;
            esac
            exit 0
            """.write(toFile: stopMockBin + "/launchctl", atomically: true, encoding: .utf8)
            chmod(stopMockBin + "/launchctl", 0o755)

            try! "NEW_BIN".write(toFile: srcBin, atomically: true, encoding: .utf8)

            for sh in posixTestShells {
                // 7t-1: svc unregistered + old process still alive -> .incompleteRecovery + actionable recovery
                try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                try! "bootout_unregisters".write(toFile: stopRegMode, atomically: true, encoding: .utf8)
                try! "alive_forever".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                try? fm.removeItem(atPath: stopBootstrapLog)
                try? fm.removeItem(atPath: stopFailRebootstrap)

                let (rc1, err1) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc1 == 1, "Case 7t-1(\(sh.name)) expected exit 1, got \(rc1)")
                check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" && (try? String(contentsOfFile: dstPlist)) == oldPlistContent,
                      "Case 7t-1(\(sh.name)) old files untouched")
                check(!fm.fileExists(atPath: stateFile) && !fm.fileExists(atPath: stopBootstrapLog),
                      "Case 7t-1(\(sh.name)) MUST NOT bootstrap while old helper process is still alive")
                check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: dstBin + ".new") && !fm.fileExists(atPath: maintLock),
                      "Case 7t-1(\(sh.name)) temp backups & lock cleaned")
                check(err1.contains("原服务注册已注销") && err1.contains("未能自动恢复"),
                      "Case 7t-1(\(sh.name)) explicit lost-registration incomplete recovery error: \(err1)")

                var sess1 = DaemonLifecycleSession()
                var prevReady = HelperState(); prevReady.phase = .ready; prevReady.daemonMode = true; prevReady.helperVersion = "2.3.0"
                _ = sess1.applyReadyState(prevReady)
                check(sess1.beginInstall(openBattleNetOnReady: true), "Case 7t-1(\(sh.name)) beginInstall")
                let plan1 = sess1.applyInstallCompletion(ok: false, stderr: err1)
                if case .incompleteRecovery = plan1.outcome { } else {
                    check(false, "Case 7t-1(\(sh.name)) MUST classify as .incompleteRecovery, got \(plan1.outcome)")
                }
                check(!plan1.shouldVerifyHandshake && !plan1.shouldReconnectOnly && !sess1.pendingOpenBattleNet,
                      "Case 7t-1(\(sh.name)) does not reconnect or verify after lost registration")
                check(sess1.latestState.phase == .disconnected, "Case 7t-1(\(sh.name)) drops stale ready state")
                let ctl1 = sess1.controlsState(installed: fm.fileExists(atPath: dstPlist))
                check(ctl1.primaryAction == .reinstall && ctl1.buttonEnabled && ctl1.menuDaemonEnabled &&
                      !ctl1.menuUninstallHidden && ctl1.menuUninstallEnabled,
                      "Case 7t-1(\(sh.name)) exposes enabled Reinstall + Uninstall recovery paths: \(ctl1)")

                // Once old process exits, clicking Reinstall from 7t-1's exact disk state recovers to NEW_BIN/NEW_PLIST!
                try! "dead".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                let (rc1Rec, err1Rec) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc1Rec == 0 && (try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
                      (try? String(contentsOfFile: stateFile)) == newPlistContent,
                      "Case 7t-1(\(sh.name)) recovery reinstall after old process exits succeeds (rc=\(rc1Rec), err=\(err1Rec))")

                // 7t-2: svc unregistered + process exits at grace boundary -> safe condition met -> restores OLD registration (.rolledBack)!
                try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                try! "clears_at_grace".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                try? fm.removeItem(atPath: stopPgrepCount)
                try? fm.removeItem(atPath: stopBootstrapLog)

                let (rc2, err2) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc2 == 1, "Case 7t-2(\(sh.name)) expected exit 1, got \(rc2)")
                check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" && (try? String(contentsOfFile: dstPlist)) == oldPlistContent,
                      "Case 7t-2(\(sh.name)) old files preserved")
                check((try? String(contentsOfFile: stateFile)) == oldPlistContent,
                      "Case 7t-2(\(sh.name)) safe condition met -> MUST restore original launchd registration!")
                check(err2.contains("已自动回滚并恢复旧版服务") && !fm.fileExists(atPath: maintLock),
                      "Case 7t-2(\(sh.name)) rolledBack message & lock cleaned: \(err2)")
                var sess2 = DaemonLifecycleSession()
                _ = sess2.beginInstall(openBattleNetOnReady: false)
                let plan2 = sess2.applyInstallCompletion(ok: false, stderr: err2)
                if case .rolledBack = plan2.outcome { } else {
                    check(false, "Case 7t-2(\(sh.name)) MUST classify as .rolledBack, got \(plan2.outcome)")
                }
                check(plan2.shouldReconnectOnly, "Case 7t-2(\(sh.name)) reconnects to restored old service")

                // 7t-3: svc unregistered + process cleared + re-bootstrap FAILS -> .incompleteRecovery!
                try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                try? fm.removeItem(atPath: stopPgrepCount)
                try? fm.removeItem(atPath: stopBootstrapLog)
                try! "1".write(toFile: stopFailRebootstrap, atomically: true, encoding: .utf8)

                let (rc3, err3) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                try? fm.removeItem(atPath: stopFailRebootstrap)
                check(rc3 == 1 && !fm.fileExists(atPath: stateFile) && err3.contains("未能自动恢复"),
                      "Case 7t-3(\(sh.name)) failed re-bootstrap reports incomplete recovery: \(err3)")
                if case .incompleteRecovery = DaemonManager.classifyInstallResult(ok: false, stderr: err3) { } else {
                    check(false, "Case 7t-3(\(sh.name)) MUST classify as .incompleteRecovery")
                }

                // 7t-4: bootout failed to unregister (svc_still_reg=1) -> registration NOT lost -> .failedBeforeCommit!
                try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                try! "bootout_keeps_reg".write(toFile: stopRegMode, atomically: true, encoding: .utf8)
                try! "alive_forever".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                try? fm.removeItem(atPath: stopBootstrapLog)

                let (rc4, err4) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc4 == 1 && (try? String(contentsOfFile: stateFile)) == oldPlistContent && !fm.fileExists(atPath: stopBootstrapLog),
                      "Case 7t-4(\(sh.name)) registration remained intact without calling bootstrap")
                check(err4.contains("原服务注册未丢失"), "Case 7t-4(\(sh.name)) honest intact-registration error: \(err4)")
                if case .failedBeforeCommit = DaemonManager.classifyInstallResult(ok: false, stderr: err4) { } else {
                    check(false, "Case 7t-4(\(sh.name)) intact registration MUST classify as .failedBeforeCommit")
                }

                // 7t-5: had_old_svc=0 (unregistered before install) + stray alive process -> never registers, .failedBeforeCommit!
                try? fm.removeItem(atPath: stateFile)
                try! "bootout_unregisters".write(toFile: stopRegMode, atomically: true, encoding: .utf8)
                try! "alive_forever".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                try? fm.removeItem(atPath: stopBootstrapLog)

                let (rc5s, err5s) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rc5s == 1 && !fm.fileExists(atPath: stateFile) && !fm.fileExists(atPath: stopBootstrapLog),
                      "Case 7t-5(\(sh.name)) had_old_svc=0 MUST NOT register service")
                if case .failedBeforeCommit = DaemonManager.classifyInstallResult(ok: false, stderr: err5s) { } else {
                    check(false, "Case 7t-5(\(sh.name)) MUST classify as .failedBeforeCommit, got \(err5s)")
                }

                // 7t-6 (R6 P2 #2): INT & TERM during stop-timeout recovery bootstrap BEFORE registration -> NEVER silent!
                // Must exit 130/143 with explicit .incompleteRecovery message, clean lock, and allow immediate retry!
                for (sigMode, expRc) in [("INT_FAIL", Int32(130)), ("TERM_FAIL", Int32(143))] {
                    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                    try! "bootout_unregisters".write(toFile: stopRegMode, atomically: true, encoding: .utf8)
                    try! "clears_at_grace".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                    try! sigMode.write(toFile: stopSigMode, atomically: true, encoding: .utf8)
                    try? fm.removeItem(atPath: stopPgrepCount)
                    try? fm.removeItem(atPath: stopBootstrapLog)
                    try? fm.removeItem(atPath: stopFailRebootstrap)

                    let (rc6, err6) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                    try? fm.removeItem(atPath: stopSigMode)
                    check(rc6 == expRc, "Case 7t-6(\(sh.name),\(sigMode)) expected rc=\(expRc), got \(rc6)")
                    check(!fm.fileExists(atPath: stateFile) && !fm.fileExists(atPath: maintLock),
                          "Case 7t-6(\(sh.name),\(sigMode)) unregistered & lock cleaned")
                    check((try? String(contentsOfFile: dstBin)) == "OLD_BIN" && (try? String(contentsOfFile: dstPlist)) == oldPlistContent,
                          "Case 7t-6(\(sh.name),\(sigMode)) old files intact")
                    check(err6.contains("未能自动恢复") && err6.contains("中断"),
                          "Case 7t-6(\(sh.name),\(sigMode)) MUST NOT exit silently: '\(err6)'")
                    var sess6 = DaemonLifecycleSession()
                    _ = sess6.beginInstall(openBattleNetOnReady: true)
                    let plan6 = sess6.applyInstallCompletion(ok: false, stderr: err6)
                    if case .incompleteRecovery = plan6.outcome { } else {
                        check(false, "Case 7t-6(\(sh.name),\(sigMode)) MUST classify as .incompleteRecovery, got \(plan6.outcome)")
                    }
                    check(!plan6.shouldReconnectOnly && !sess6.pendingOpenBattleNet,
                          "Case 7t-6(\(sh.name),\(sigMode)) clears state & cancels Battle.net auto-open")
                    // Immediate retry from exact post-interruption disk state recovers cleanly to NEW_BIN/NEW_PLIST
                    try! "dead".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                    let (rc6r, err6r) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                    check(rc6r == 0 && (try? String(contentsOfFile: dstBin)) == "NEW_BIN" &&
                          (try? String(contentsOfFile: stateFile)) == newPlistContent,
                          "Case 7t-6(\(sh.name),\(sigMode)) subsequent retry succeeds (rc=\(rc6r), err=\(err6r))")
                }

                // 7t-7 (R6 P2 #2): INT & TERM during stop-timeout recovery bootstrap AFTER registration succeeded -> .rolledBack!
                for (sigMode, expRc) in [("INT_OK", Int32(130)), ("TERM_OK", Int32(143))] {
                    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
                    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
                    try! "bootout_unregisters".write(toFile: stopRegMode, atomically: true, encoding: .utf8)
                    try! "clears_at_grace".write(toFile: stopProcMode, atomically: true, encoding: .utf8)
                    try! sigMode.write(toFile: stopSigMode, atomically: true, encoding: .utf8)
                    try? fm.removeItem(atPath: stopPgrepCount)
                    try? fm.removeItem(atPath: stopBootstrapLog)

                    let (rc7, err7) = runShellWithMockPath(sGood, mockBinDir: stopMockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                    try? fm.removeItem(atPath: stopSigMode)
                    check(rc7 == expRc, "Case 7t-7(\(sh.name),\(sigMode)) expected rc=\(expRc), got \(rc7)")
                    check((try? String(contentsOfFile: stateFile)) == oldPlistContent && !fm.fileExists(atPath: maintLock),
                          "Case 7t-7(\(sh.name),\(sigMode)) old service restored & lock cleaned")
                    check(err7.contains("旧版服务已恢复注册"),
                          "Case 7t-7(\(sh.name),\(sigMode)) explicit restored message: '\(err7)'")
                    var sess7 = DaemonLifecycleSession()
                    _ = sess7.beginInstall(openBattleNetOnReady: false)
                    let plan7 = sess7.applyInstallCompletion(ok: false, stderr: err7)
                    if case .rolledBack = plan7.outcome { } else {
                        check(false, "Case 7t-7(\(sh.name),\(sigMode)) MUST classify as .rolledBack, got \(plan7.outcome)")
                    }
                    check(plan7.shouldReconnectOnly, "Case 7t-7(\(sh.name),\(sigMode)) reconnects to restored old service")
                }
            }
            for f in [stopRegMode, stopProcMode, stopPgrepCount, stopBootstrapLog, stopFailRebootstrap, stopSigMode] {
                try? fm.removeItem(atPath: f)
            }
        }
    }

    // Case 8: Happy-path upgrade -> new binary & plist active, backups & lock cleaned, ZERO /tmp plist used
    try! "OLD_BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: dstPlist, atomically: true, encoding: .utf8)
    try! oldPlistContent.write(toFile: stateFile, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: failNewFlag)
    let (rc5, err5) = runShellWithMockPath(sGood, mockBinDir: mockBin)
    check(rc5 == 0, "Case 8 happy upgrade must exit 0 (err: \(err5))")
    check((try? String(contentsOfFile: dstBin)) == "NEW_BIN", "Case 8 new binary installed")
    check((try? String(contentsOfFile: dstPlist)) == newPlistContent, "Case 8 new plist installed directly")
    check((try? String(contentsOfFile: stateFile)) == newPlistContent, "Case 8 new service active")
    check(!fm.fileExists(atPath: dstBin + ".bak") && !fm.fileExists(atPath: dstPlist + ".bak") && !fm.fileExists(atPath: maintLock),
          "Case 8 staging, backup & lock cleaned")

    try? fm.removeItem(atPath: root)
    print("  [OK] DaemonManager transactional upgrade (SHA-256 gate, no /tmp plist, maint lock, rollback, critical INT/TERM, fresh cleanup, happy path)")
}

func testRealUninstallScriptExecution() {
    let fm = FileManager.default
    let root = (NSTemporaryDirectory() as NSString).appendingPathComponent("cnwow-uninst-test-\(getpid())")
    try? fm.removeItem(atPath: root)
    defer { try? fm.removeItem(atPath: root) }

    let mockBin     = root + "/mockbin"
    let binDir      = root + "/helpers"
    let plistDir    = root + "/daemons"
    let runDir      = root + "/run"
    let supportDir  = root + "/support"
    let dstBin      = binDir + "/com.cnwow.patcher.helper"
    let dstPlist    = plistDir + "/com.cnwow.patcher.helper.plist"
    let sockPath    = runDir + "/cnwow-patcher.sock"
    let maintLock   = runDir + "/maint.lock"
    let sentinelPid = runDir + "/cnwow-patcher.pid"
    let sentinelTsv = supportDir + "/offsets.tsv"
    let stateFile   = root + "/service.state"
    let stuckFlag   = root + "/stuck_service"
    let slowBootout = root + "/slow_bootout"
    let bootMarker  = root + "/in_bootout"
    let bootRelease = root + "/bootout_release"

    for d in [mockBin, binDir, plistDir, runDir, supportDir] {
        try! fm.createDirectory(atPath: d, withIntermediateDirectories: true)
    }

    func writeExec(_ name: String, _ body: String) {
        let path = mockBin + "/" + name
        try! body.write(toFile: path, atomically: true, encoding: .utf8)
        chmod(path, 0o755)
    }

    writeExec("sleep", "#!/bin/sh\nexit 0\n")
    writeExec("pgrep", """
    #!/bin/sh
    [ -f "\(stuckFlag)" ] && exit 0
    exit 1
    """)
    writeExec("pkill", "#!/bin/sh\nexit 0\n")
    writeExec("launchctl", """
    #!/bin/sh
    case "$1" in
      bootout)
        if [ -f "\(slowBootout)" ]; then
          touch "\(bootMarker)"
          w=0
          while [ ! -f "\(bootRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
        fi
        if [ ! -f "\(stuckFlag)" ]; then
          rm -f "\(stateFile)"
        fi
        exit 0
        ;;
      print)
        [ -f "\(stateFile)" ]
        exit $?
        ;;
    esac
    exit 0
    """)

    try! "1234 567890\n".write(toFile: sentinelPid, atomically: true, encoding: .utf8)
    try! "UUID-TEST\t0x1000\t0x1008\n".write(toFile: sentinelTsv, atomically: true, encoding: .utf8)

    func populateInstalled() {
        try! "BIN".write(toFile: dstBin, atomically: true, encoding: .utf8)
        try! "<plist>OLD</plist>\n".write(toFile: dstPlist, atomically: true, encoding: .utf8)
        try! "SOCK".write(toFile: sockPath, atomically: true, encoding: .utf8)
        try! "RUNNING".write(toFile: stateFile, atomically: true, encoding: .utf8)
    }
    func checkSentinels(_ ctx: String) {
        check((try? String(contentsOfFile: sentinelPid)) == "1234 567890\n", "\(ctx): PID lock sentinel must be preserved")
        check((try? String(contentsOfFile: sentinelTsv)) == "UUID-TEST\t0x1000\t0x1008\n", "\(ctx): offsets.tsv sentinel must be preserved")
    }

    let script = DaemonManager.makeUninstallScript(
        dstBin: dstBin, dstPlist: dstPlist, sockPath: sockPath, maintLock: maintLock
    )

    // Case U1: Normal uninstall stops service, removes helper/plist/sock AND all 6 owned transaction fixtures across both POSIX shells (R6 P3 #12),
    // cleans lock, and preserves PID lockfile + offsets.tsv sentinels
    for sh in posixTestShells {
        populateInstalled()
        let txArtifacts = [
            dstBin + ".new", dstBin + ".bak", dstBin + ".bak.tx.1111",
            dstPlist + ".new", dstPlist + ".bak", dstPlist + ".bak.tx.2222",
        ]
        for f in txArtifacts {
            try! "TX_FIXTURE".write(toFile: f, atomically: true, encoding: .utf8)
        }
        check(DaemonManager.hasInstalledDaemonArtifacts(dstPlist: dstPlist, dstBin: dstBin, sockPath: sockPath),
              "Case U1(\(sh.name)) detects installed daemon artifacts")
        let (rc1, err1) = runShellWithMockPath(script, mockBinDir: mockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
        check(rc1 == 0, "Case U1(\(sh.name)) normal uninstall rc=0 (got \(rc1), err=\(err1))")
        check(!fm.fileExists(atPath: stateFile), "Case U1(\(sh.name)) service stopped")
        check(!fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist) && !fm.fileExists(atPath: sockPath),
              "Case U1(\(sh.name)) helper/plist/sock removed")
        for f in txArtifacts {
            check(!fm.fileExists(atPath: f), "Case U1(\(sh.name)) transaction artifact removed: \(f)")
        }
        check(!DaemonManager.hasInstalledDaemonArtifacts(dstPlist: dstPlist, dstBin: dstBin, sockPath: sockPath),
              "Case U1(\(sh.name)) hasInstalledDaemonArtifacts is false after clean uninstall (even with sentinels present)")
        check(!fm.fileExists(atPath: maintLock), "Case U1(\(sh.name)) maintLock cleaned")
        checkSentinels("Case U1(\(sh.name))")
    }

    // Case U2: Repeat uninstall is idempotent (rc=0) and preserves sentinels
    let (rc2, err2) = runShellWithMockPath(script, mockBinDir: mockBin)
    check(rc2 == 0, "Case U2 repeat uninstall rc=0 (got \(rc2), err=\(err2))")
    check(!fm.fileExists(atPath: maintLock), "Case U2 maintLock cleaned")
    checkSentinels("Case U2")

    // Case U3: Maintenance lock held by live PID -> fails cleanly WITHOUT deleting other's lock or files
    populateInstalled()
    try! fm.createDirectory(atPath: maintLock, withIntermediateDirectories: true)
    let lockOwner = maintLock + "/owner"
    let liveOwnerStr = "\(getpid())"
    try! "\(liveOwnerStr)\n".write(toFile: lockOwner, atomically: true, encoding: .utf8)
    let (rc3, err3) = runShellWithMockPath(script, mockBinDir: mockBin)
    check(rc3 != 0 && err3.contains("正在进行中"), "Case U3 busy lock rejected (rc=\(rc3), err=\(err3))")
    check(fm.fileExists(atPath: maintLock) &&
          ((try? String(contentsOfFile: lockOwner))?.trimmingCharacters(in: .whitespacesAndNewlines) == liveOwnerStr),
          "Case U3 MUST NOT delete another operation's maintenance lock")
    check(fm.fileExists(atPath: stateFile) && fm.fileExists(atPath: dstBin) && fm.fileExists(atPath: dstPlist),
          "Case U3 must not touch running service or files")
    // Case U3b (R6 P3 #11): Stale maintenance lock (dead PID) -> explicit stale-lock guidance, never auto-deleted
    do {
        let dp = Process()
        dp.executableURL = URL(fileURLWithPath: "/usr/bin/true")
        try! dp.run()
        dp.waitUntilExit()
        let deadPid = dp.processIdentifier
        try! "\(deadPid)\n".write(toFile: lockOwner, atomically: true, encoding: .utf8)
        let (rc3b, err3b) = runShellWithMockPath(script, mockBinDir: mockBin)
        check(rc3b != 0 && err3b.contains("过期维护锁") && err3b.contains("\(deadPid)") && err3b.contains(maintLock),
              "Case U3b stale lock reports dead PID & lock path: \(err3b)")
        check(fm.fileExists(atPath: maintLock), "Case U3b stale lock not auto-deleted")
    }
    // Case U3c (R6 P3 #11): Non-numeric / missing owner stamp -> explicit anomalous lock guidance
    try! "CORRUPT\n".write(toFile: lockOwner, atomically: true, encoding: .utf8)
    let (rc3c, err3c) = runShellWithMockPath(script, mockBinDir: mockBin)
    check(rc3c != 0 && err3c.contains("缺少有效所有者记录") && err3c.contains(maintLock),
          "Case U3c invalid owner reports explicit guidance: \(err3c)")
    check(fm.fileExists(atPath: maintLock), "Case U3c anomalous lock not auto-deleted")
    try! fm.removeItem(atPath: maintLock)
    checkSentinels("Case U3")

    // Case U4: Stop failure (stuck service) -> exits non-zero BEFORE removing files, cleans own lock
    populateInstalled()
    try! "1".write(toFile: stuckFlag, atomically: true, encoding: .utf8)
    let (rc4, err4) = runShellWithMockPath(script, mockBinDir: mockBin)
    try? fm.removeItem(atPath: stuckFlag)
    check(rc4 != 0 && err4.contains("旧后台服务未能停止"), "Case U4 stop failure error (rc=\(rc4), err=\(err4))")
    check(fm.fileExists(atPath: stateFile) && fm.fileExists(atPath: dstBin) &&
          fm.fileExists(atPath: dstPlist) && fm.fileExists(atPath: sockPath),
          "Case U4 must NOT delete files when service fails to stop")
    check(!fm.fileExists(atPath: maintLock), "Case U4 own maintLock cleaned")
    checkSentinels("Case U4")

    // Case U5: Partial file delete failure (read-only plistDir) -> exits non-zero with clear error, cleans lock, retry succeeds
    populateInstalled()
    chmod(plistDir, 0o555)
    let (rc5, err5) = runShellWithMockPath(script, mockBinDir: mockBin)
    chmod(plistDir, 0o755)
    check(rc5 != 0, "Case U5 partial delete failure must exit non-zero (got \(rc5))")
    check(err5.contains("部分后台服务文件未能删除，卸载未完成"), "Case U5 clear visible error (got: '\(err5)')")
    check(fm.fileExists(atPath: dstPlist), "Case U5 locked plist still present")
    check(!fm.fileExists(atPath: maintLock), "Case U5 maintLock cleaned")
    checkSentinels("Case U5")
    // Retry after directory writable again must complete cleanly
    let (rc5r, err5r) = runShellWithMockPath(script, mockBinDir: mockBin)
    check(rc5r == 0 && !fm.fileExists(atPath: dstPlist) && !fm.fileExists(atPath: maintLock),
          "Case U5 retry after unlock succeeds (rc=\(rc5r), err=\(err5r))")
    checkSentinels("Case U5 retry")

    // Case U5b (R6 P2 #9): Partial uninstall deletes plist while helper delete fails (read-only binDir) ->
    // GUI driven by hasInstalledDaemonArtifacts MUST retain retry-uninstall & reinstall paths until cleanup completes!
    populateInstalled()
    chmod(binDir, 0o555)
    let (rc5b, err5b) = runShellWithMockPath(script, mockBinDir: mockBin)
    chmod(binDir, 0o755)
    check(rc5b != 0 && err5b.contains("部分后台服务文件未能删除，卸载未完成"),
          "Case U5b partial helper delete failure exits non-zero (rc=\(rc5b), err=\(err5b))")
    check(!fm.fileExists(atPath: dstPlist) && fm.fileExists(atPath: dstBin),
          "Case U5b plist deleted while privileged helper remained on disk")
    check(DaemonManager.hasInstalledDaemonArtifacts(dstPlist: dstPlist, dstBin: dstBin, sockPath: sockPath),
          "Case U5b hasInstalledDaemonArtifacts MUST remain true when helper binary survives without plist")
    do {
        var sess5b = DaemonLifecycleSession()
        var st5b = HelperState(); st5b.phase = .ready; st5b.daemonMode = true; st5b.helperVersion = kExpectedHelperVer
        _ = sess5b.applyReadyState(st5b)
        check(sess5b.beginUninstall(), "Case U5b beginUninstall")
        let plan5b = sess5b.applyUninstallCompletion(ok: false, stderr: err5b)
        if case .failed = plan5b.outcome { } else {
            check(false, "Case U5b must classify as .failed, got \(plan5b.outcome)")
        }
        // Helper stopped by bootout -> socket disconnects
        sess5b.handleDisconnect()
        let installedAfterPartial = DaemonManager.hasInstalledDaemonArtifacts(dstPlist: dstPlist, dstBin: dstBin, sockPath: sockPath)
        let ctlPartial = sess5b.controlsState(installed: installedAfterPartial)
        check(installedAfterPartial && ctlPartial.primaryAction == .reinstall &&
              !ctlPartial.menuUninstallHidden && ctlPartial.menuUninstallEnabled,
              "Case U5b GUI MUST keep retry-uninstall & reinstall visible after partial uninstall: \(ctlPartial)")

        // Retry uninstall now that binDir is writable -> removes residual helper, returns GUI to .install!
        check(sess5b.beginUninstall(), "Case U5b retry beginUninstall")
        let (rc5br, err5br) = runShellWithMockPath(script, mockBinDir: mockBin)
        check(rc5br == 0, "Case U5b retry uninstall rc=0 (got \(rc5br), err=\(err5br))")
        let plan5br = sess5b.applyUninstallCompletion(ok: true, stderr: err5br)
        check(plan5br.outcome == .uninstalledClean, "Case U5b retry classified clean")
        let installedAfterRetry = DaemonManager.hasInstalledDaemonArtifacts(dstPlist: dstPlist, dstBin: dstBin, sockPath: sockPath)
        let ctlClean = sess5b.controlsState(installed: installedAfterRetry)
        check(!installedAfterRetry && ctlClean.primaryAction == .install && ctlClean.menuUninstallHidden,
              "Case U5b GUI returns to .install only after all owned daemon artifacts are cleaned: \(ctlClean)")
    }
    checkSentinels("Case U5b")

    // Case U6: SIGTERM during uninstall -> exits 143 and cleans own lock
    populateInstalled()
    try! "1".write(toFile: slowBootout, atomically: true, encoding: .utf8)
    try? fm.removeItem(atPath: bootMarker)
    try? fm.removeItem(atPath: bootRelease)
    let tp = Process()
    tp.executableURL = URL(fileURLWithPath: "/bin/sh")
    tp.arguments = ["-c", script]
    var tenv = ProcessInfo.processInfo.environment
    tenv["PATH"] = "\(mockBin):/usr/bin:/bin:/usr/sbin:/sbin"
    tp.environment = tenv
    tp.standardError = Pipe()
    tp.standardOutput = Pipe()
    try! tp.run()
    let dl = Date().addingTimeInterval(5.0)
    while !fm.fileExists(atPath: bootMarker) && Date() < dl { usleep(5_000) }
    check(fm.fileExists(atPath: bootMarker), "Case U6 reached deterministic bootout barrier")
    kill(tp.processIdentifier, SIGTERM)
    try! "1".write(toFile: bootRelease, atomically: true, encoding: .utf8)
    tp.waitUntilExit()
    try? fm.removeItem(atPath: slowBootout)
    check(tp.terminationStatus == 143, "Case U6 SIGTERM exits 143 (got \(tp.terminationStatus))")
    check(!fm.fileExists(atPath: maintLock), "Case U6 maintLock cleaned on SIGTERM")
    checkSentinels("Case U6")

    // Case U7: Uninstall maintLock removal failure -> exits non-zero, reports uninstalled + lock cleanup failure,
    // caller classifies as uninstalledCleanupFailed & still clears UI state!
    let lockFailMockBin = root + "/lock_fail_mockbin"
    try! fm.copyItem(atPath: mockBin, toPath: lockFailMockBin)
    try! """
    #!/bin/sh
    for a in "$@"; do
      if [ "$a" = "\(maintLock)" ]; then echo "mock rm lock failed" >&2; exit 1; fi
    done
    exec /bin/rm "$@"
    """.write(toFile: lockFailMockBin + "/rm", atomically: true, encoding: .utf8)
    chmod(lockFailMockBin + "/rm", 0o755)
    populateInstalled()
    let (rc7, err7) = runShellWithMockPath(script, mockBinDir: lockFailMockBin)
    check(rc7 != 0, "Case U7 uninstall lock-rm failure MUST exit non-zero (got \(rc7))")
    check(!fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist) && !fm.fileExists(atPath: sockPath),
          "Case U7 service files were removed")
    check(fm.fileExists(atPath: maintLock), "Case U7 lock genuinely remained on disk")
    check(err7.contains("后台服务文件已卸载") && err7.contains("释放维护锁失败"),
          "Case U7 honest uninstalled + lock-release failure message (err=\(err7))")
    do {
        var sessU7 = DaemonLifecycleSession()
        var st = HelperState(); st.phase = .ready; st.daemonMode = true; st.helperVersion = kExpectedHelperVer
        _ = sessU7.applyReadyState(st)
        check(sessU7.beginUninstall(), "Case U7 caller beginUninstall")
        let planU7 = sessU7.applyUninstallCompletion(ok: false, stderr: err7)
        if case .uninstalledCleanupFailed(let w) = planU7.outcome {
            check(w.contains("释放维护锁失败"), "Case U7 caller surfaces lock warning")
        } else {
            check(false, "Case U7 caller must classify as uninstalledCleanupFailed, got \(planU7.outcome)")
        }
        check(planU7.shouldDisconnectAndClearState && sessU7.latestState.phase == .disconnected,
              "Case U7 caller still disconnects and clears stale connected state")
    }
    try? fm.removeItem(atPath: maintLock)
    checkSentinels("Case U7")

    // Case U8 (R4 P2 #1): Legitimate uninstall lock handoff across /bin/sh & /bin/bash --posix MUST exit 0 without warning,
    // while genuine silent-noop rm on own lock still warns & exits non-zero!
    do {
        let uHandoffBin = root + "/u_handoff_mockbin"
        try! fm.copyItem(atPath: mockBin, toPath: uHandoffBin)
        let uHandoffMode = root + "/u_handoff_mode"
        try! """
        #!/bin/sh
        for a in "$@"; do
          if [ "$a" = "\(maintLock)" ]; then
            hmode=""
            [ -f "\(uHandoffMode)" ] && hmode="$(cat "\(uHandoffMode)")"
            case "$hmode" in
              stamped_b)
                /bin/rm "$@" || exit $?
                /bin/mkdir "\(maintLock)" && printf '%s\\n' "NEXT_OP_B" > "\(maintLock)/owner"
                exit 0
                ;;
              unstamped_b)
                /bin/rm "$@" || exit $?
                /bin/mkdir "\(maintLock)"
                exit 0
                ;;
              silent_noop_own)
                exit 0
                ;;
            esac
          fi
        done
        exec /bin/rm "$@"
        """.write(toFile: uHandoffBin + "/rm", atomically: true, encoding: .utf8)
        chmod(uHandoffBin + "/rm", 0o755)

        for sh in posixTestShells {
            // U8-1: Next holder already stamped NEXT_OP_B
            populateInstalled()
            try! "stamped_b".write(toFile: uHandoffMode, atomically: true, encoding: .utf8)
            let (rcU81, errU81) = runShellWithMockPath(script, mockBinDir: uHandoffBin, shellPath: sh.path, shellPrefixArgs: sh.args)
            check(rcU81 == 0 && errU81.isEmpty,
                  "Case U8-1(\(sh.name)) legitimate stamped handoff MUST exit 0 without warning (rc=\(rcU81), err=\(errU81))")
            check(!fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist) && !fm.fileExists(atPath: sockPath),
                  "Case U8-1(\(sh.name)) uninstall completed")
            check(fm.fileExists(atPath: maintLock) &&
                  ((try? String(contentsOfFile: maintLock + "/owner"))?.trimmingCharacters(in: .whitespacesAndNewlines) == "NEXT_OP_B"),
                  "Case U8-1(\(sh.name)) next holder's lock & owner intact")
            try? fm.removeItem(atPath: maintLock)

            // U8-2: Next holder created maintLock via mkdir and has not written owner yet
            populateInstalled()
            try! "unstamped_b".write(toFile: uHandoffMode, atomically: true, encoding: .utf8)
            let (rcU82, errU82) = runShellWithMockPath(script, mockBinDir: uHandoffBin, shellPath: sh.path, shellPrefixArgs: sh.args)
            check(rcU82 == 0 && errU82.isEmpty,
                  "Case U8-2(\(sh.name)) legitimate unstamped handoff MUST exit 0 without warning (rc=\(rcU82), err=\(errU82))")
            check(fm.fileExists(atPath: maintLock), "Case U8-2(\(sh.name)) next holder's lock dir survives")
            try? fm.removeItem(atPath: maintLock)

            // U8-3: Two real consecutive uninstall operations handing off lock cleanly
            try? fm.removeItem(atPath: uHandoffMode)
            populateInstalled()
            let uHoldMarker = root + "/u_a_cleanup"
            let uSpinMarker = root + "/u_b_spinning"
            try? fm.removeItem(atPath: uHoldMarker)
            try? fm.removeItem(atPath: uSpinMarker)
            let uRealBin = root + "/u_real_handoff_\(sh.name)"
            try? fm.removeItem(atPath: uRealBin)
            try! fm.copyItem(atPath: mockBin, toPath: uRealBin)
            try! """
            #!/bin/sh
            for a in "$@"; do
              if [ "$a" = "\(maintLock)" ] && [ ! -f "\(uHoldMarker)" ]; then
                touch "\(uHoldMarker)"
                w=0
                while [ ! -f "\(uSpinMarker)" ] && [ $w -lt 300 ]; do /bin/sleep 0.005; w=$((w + 1)); done
                exec /bin/rm "$@"
              fi
            done
            exec /bin/rm "$@"
            """.write(toFile: uRealBin + "/rm", atomically: true, encoding: .utf8)
            chmod(uRealBin + "/rm", 0o755)

            let uA = Process()
            uA.executableURL = URL(fileURLWithPath: sh.path)
            uA.arguments = sh.args + ["-c", script]
            var uEnvA = ProcessInfo.processInfo.environment
            uEnvA["PATH"] = "\(uRealBin):/usr/bin:/bin:/usr/sbin:/sbin"
            uA.environment = uEnvA
            let uErrA = Pipe()
            uA.standardError = uErrA
            uA.standardOutput = Pipe()
            try! uA.run()

            let dlUA = Date().addingTimeInterval(5.0)
            while !fm.fileExists(atPath: uHoldMarker) && Date() < dlUA { usleep(2_000) }
            check(fm.fileExists(atPath: uHoldMarker), "Case U8-3(\(sh.name)) Op A reached handoff point")

            let uB = Process()
            uB.executableURL = URL(fileURLWithPath: sh.path)
            let uSpinCmd = """
            touch '\(uSpinMarker)'; \
            tries=0; \
            while [ $tries -lt 500 ]; do \
                if [ ! -e '\(maintLock)' ]; then break; fi; \
                /bin/sleep 0.002; \
                tries=$((tries + 1)); \
            done; \
            \(script)
            """
            uB.arguments = sh.args + ["-c", uSpinCmd]
            var uEnvB = ProcessInfo.processInfo.environment
            uEnvB["PATH"] = "\(mockBin):/usr/bin:/bin:/usr/sbin:/sbin"
            uB.environment = uEnvB
            let uErrB = Pipe()
            uB.standardError = uErrB
            uB.standardOutput = Pipe()
            try! uB.run()

            let uErrAStr = String(data: uErrA.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
            let uErrBStr = String(data: uErrB.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
            uA.waitUntilExit()
            uB.waitUntilExit()
            check(uA.terminationStatus == 0 && uErrAStr.isEmpty,
                  "Case U8-3(\(sh.name)) Op A exited 0 cleanly (rc=\(uA.terminationStatus), err=\(uErrAStr))")
            check(uB.terminationStatus == 0 && uErrBStr.isEmpty && !fm.fileExists(atPath: maintLock),
                  "Case U8-3(\(sh.name)) Op B exited 0 cleanly (rc=\(uB.terminationStatus), err=\(uErrBStr))")

            // U8-4: Silent no-op rm leaving own PID lock MUST still fail & warn
            populateInstalled()
            try! "silent_noop_own".write(toFile: uHandoffMode, atomically: true, encoding: .utf8)
            let (rcU84, errU84) = runShellWithMockPath(script, mockBinDir: uHandoffBin, shellPath: sh.path, shellPrefixArgs: sh.args)
            check(rcU84 != 0 && errU84.contains("释放维护锁失败"),
                  "Case U8-4(\(sh.name)) own unremoved lock MUST still fail & warn (rc=\(rcU84), err=\(errU84))")
            try? fm.removeItem(atPath: maintLock)
        }
        try? fm.removeItem(atPath: uHandoffMode)
        checkSentinels("Case U8")
    }

    // Case U9 (R4 P2 #2): Interrupt arriving right after mkdir created maintLock (before mkdir hands control back to script)
    // across /bin/sh & /bin/bash --posix and SIGTERM/SIGINT:
    //   Path 1 (acquired own lock): exits non-zero, cleans own lock, preserves installed files, immediate retry uninstalls cleanly!
    //   Path 2 (another operation holds lock): exits non-zero, NEVER deletes other owner's lock!
    do {
        let uAcqBin     = root + "/u_acq_mockbin"
        try! fm.copyItem(atPath: mockBin, toPath: uAcqBin)
        let uAcqMarker  = root + "/u_acq_mkdir_done"
        let uAcqRelease = root + "/u_acq_mkdir_release"
        try! """
        #!/bin/sh
        /bin/mkdir "$@"
        rc=$?
        for a in "$@"; do
          if [ "$a" = "\(maintLock)" ]; then
            touch "\(uAcqMarker)"
            w=0
            while [ ! -f "\(uAcqRelease)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          fi
        done
        exit $rc
        """.write(toFile: uAcqBin + "/mkdir", atomically: true, encoding: .utf8)
        chmod(uAcqBin + "/mkdir", 0o755)

        for sh in posixTestShells {
            for (sigName, sigNum, expRc) in [("SIGTERM", SIGTERM, Int32(143)), ("SIGINT", SIGINT, Int32(130))] {
                // Path 1: Own lock acquired
                try? fm.removeItem(atPath: maintLock)
                try? fm.removeItem(atPath: uAcqMarker)
                try? fm.removeItem(atPath: uAcqRelease)
                populateInstalled()

                let up1 = Process()
                up1.executableURL = URL(fileURLWithPath: sh.path)
                up1.arguments = sh.args + ["-c", script]
                var uenv1 = ProcessInfo.processInfo.environment
                uenv1["PATH"] = "\(uAcqBin):/usr/bin:/bin:/usr/sbin:/sbin"
                up1.environment = uenv1
                let uerr1 = Pipe()
                up1.standardError = uerr1
                up1.standardOutput = Pipe()
                try! up1.run()

                let udl1 = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: uAcqMarker) && Date() < udl1 { usleep(2_000) }
                check(fm.fileExists(atPath: uAcqMarker) && fm.fileExists(atPath: maintLock),
                      "Case U9-1(\(sh.name),\(sigName)) maintLock physically exists while mkdir holds control")
                kill(up1.processIdentifier, sigNum)
                usleep(15_000)
                try! "1".write(toFile: uAcqRelease, atomically: true, encoding: .utf8)
                _ = uerr1.fileHandleForReading.readDataToEndOfFile()
                up1.waitUntilExit()

                check(up1.terminationStatus == expRc,
                      "Case U9-1(\(sh.name),\(sigName)) exits \(expRc) (got \(up1.terminationStatus))")
                check(!fm.fileExists(atPath: maintLock),
                      "Case U9-1(\(sh.name),\(sigName)) MUST clean newly acquired maintLock on early interrupt")
                check(fm.fileExists(atPath: dstBin) && fm.fileExists(atPath: dstPlist) && fm.fileExists(atPath: stateFile),
                      "Case U9-1(\(sh.name),\(sigName)) installed service untouched before body ran")
                let (rcURetry, errURetry) = runShellWithMockPath(script, mockBinDir: mockBin, shellPath: sh.path, shellPrefixArgs: sh.args)
                check(rcURetry == 0 && !fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: maintLock),
                      "Case U9-1(\(sh.name),\(sigName)) immediate retry uninstall succeeds (rc=\(rcURetry), err=\(errURetry))")

                // Path 2: Another operation already holds maintLock
                try? fm.removeItem(atPath: uAcqMarker)
                try? fm.removeItem(atPath: uAcqRelease)
                populateInstalled()
                try! fm.createDirectory(atPath: maintLock, withIntermediateDirectories: true)
                try! "OTHER_ACTIVE_OP".write(toFile: maintLock + "/owner", atomically: true, encoding: .utf8)

                let up2 = Process()
                up2.executableURL = URL(fileURLWithPath: sh.path)
                up2.arguments = sh.args + ["-c", script]
                up2.environment = uenv1
                let uerr2 = Pipe()
                up2.standardError = uerr2
                up2.standardOutput = Pipe()
                try! up2.run()

                let udl2 = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: uAcqMarker) && Date() < udl2 { usleep(2_000) }
                check(fm.fileExists(atPath: uAcqMarker), "Case U9-2(\(sh.name),\(sigName)) reached mkdir barrier while busy")
                kill(up2.processIdentifier, sigNum)
                usleep(15_000)
                try! "1".write(toFile: uAcqRelease, atomically: true, encoding: .utf8)
                _ = uerr2.fileHandleForReading.readDataToEndOfFile()
                up2.waitUntilExit()

                check(up2.terminationStatus == expRc,
                      "Case U9-2(\(sh.name),\(sigName)) exits \(expRc) (got \(up2.terminationStatus))")
                check(fm.fileExists(atPath: maintLock) &&
                      (try? String(contentsOfFile: maintLock + "/owner")) == "OTHER_ACTIVE_OP",
                      "Case U9-2(\(sh.name),\(sigName)) MUST NEVER delete another operation's maintLock")
                check(fm.fileExists(atPath: dstBin) && fm.fileExists(atPath: dstPlist) && fm.fileExists(atPath: stateFile),
                      "Case U9-2(\(sh.name),\(sigName)) service files untouched")
                try! fm.removeItem(atPath: maintLock)
            }
        }
        checkSentinels("Case U9")
    }

    // Case U10 (R5 P2): Uninstall early interrupt during mkdir followed IMMEDIATELY by real Op B acquiring maintLock
    // BEFORE B writes owner, across /bin/sh & /bin/bash --posix and SIGINT/SIGTERM:
    //   - A exits 130/143 with ZERO manual-cleanup prompt;
    //   - B's lock stays valid and real Op B continues to full uninstall completion (rc=0)!
    //   - Genuine own-lock removal failure during early interrupt still warns!
    do {
        let uBinA = root + "/r5_uninst_a_bin"
        let uBinB = root + "/r5_uninst_b_bin"
        try! fm.copyItem(atPath: mockBin, toPath: uBinA)
        try! fm.copyItem(atPath: mockBin, toPath: uBinB)

        let uaMkDone  = root + "/r5_ua_mk_done"
        let uaMkRel   = root + "/r5_ua_mk_rel"
        let uaDeleted = root + "/r5_ua_rm_done"
        let ubCreated = root + "/r5_ub_mk_created_no_owner"
        let ubMkRel   = root + "/r5_ub_mk_rel"
        let uaRmMode  = root + "/r5_ua_rm_mode"

        try! """
        #!/bin/sh
        /bin/mkdir "$@"
        rc=$?
        for a in "$@"; do
          if [ "$a" = "\(maintLock)" ]; then
            mode=""
            [ -f "\(uaRmMode)" ] && mode="$(cat "\(uaRmMode)")"
            if [ "$mode" = "block_owner_write" ] && [ "$rc" -eq 0 ]; then
              /bin/chmod 555 "\(maintLock)"
            fi
            touch "\(uaMkDone)"
            w=0
            while [ ! -f "\(uaMkRel)" ] && [ $w -lt 500 ]; do /bin/sleep 0.01; w=$((w + 1)); done
          fi
        done
        exit $rc
        """.write(toFile: uBinA + "/mkdir", atomically: true, encoding: .utf8)
        chmod(uBinA + "/mkdir", 0o755)

        try! """
        #!/bin/sh
        for a in "$@"; do
          if [ "$a" = "\(maintLock)" ]; then
            mode=""
            [ -f "\(uaRmMode)" ] && mode="$(cat "\(uaRmMode)")"
            case "$mode" in
              handoff_to_b)
                /bin/rm "$@" || exit $?
                touch "\(uaDeleted)"
                w=0
                while [ ! -f "\(ubCreated)" ] && [ $w -lt 500 ]; do /bin/sleep 0.005; w=$((w + 1)); done
                exit 0
                ;;
              block_owner_write)
                /bin/chmod 755 "\(maintLock)" 2>/dev/null || true
                /bin/rm "$@" || exit $?
                /bin/mkdir "\(maintLock)"
                exit 0
                ;;
              own_lock_noop)
                exit 0
                ;;
            esac
          fi
        done
        exec /bin/rm "$@"
        """.write(toFile: uBinA + "/rm", atomically: true, encoding: .utf8)
        chmod(uBinA + "/rm", 0o755)

        try! """
        #!/bin/sh
        /bin/mkdir "$@"
        rc=$?
        for a in "$@"; do
          if [ "$a" = "\(maintLock)" ] && [ "$rc" -eq 0 ]; then
            touch "\(ubCreated)"
            w=0
            while [ ! -f "\(ubMkRel)" ] && [ $w -lt 500 ]; do /bin/sleep 0.005; w=$((w + 1)); done
          fi
        done
        exit $rc
        """.write(toFile: uBinB + "/mkdir", atomically: true, encoding: .utf8)
        chmod(uBinB + "/mkdir", 0o755)

        for sh in posixTestShells {
            for (sigName, sigNum, expRc) in [("SIGINT", SIGINT, Int32(130)), ("SIGTERM", SIGTERM, Int32(143))] {
                // U10-1: Real 2-process early-interrupt -> empty-owner handoff -> real Op B completes uninstall!
                for f in [maintLock, uaMkDone, uaMkRel, uaDeleted, ubCreated, ubMkRel] { try? fm.removeItem(atPath: f) }
                try! "handoff_to_b".write(toFile: uaRmMode, atomically: true, encoding: .utf8)
                populateInstalled()

                let uA = Process()
                uA.executableURL = URL(fileURLWithPath: sh.path)
                uA.arguments = sh.args + ["-c", script]
                var uenvA = ProcessInfo.processInfo.environment
                uenvA["PATH"] = "\(uBinA):/usr/bin:/bin:/usr/sbin:/sbin"
                uA.environment = uenvA
                let uerrAPipe = Pipe()
                uA.standardError = uerrAPipe
                uA.standardOutput = Pipe()
                try! uA.run()

                let udlMkA = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: uaMkDone) && Date() < udlMkA { usleep(2_000) }
                check(fm.fileExists(atPath: uaMkDone) && fm.fileExists(atPath: maintLock),
                      "Case U10-1(\(sh.name),\(sigName)) A created maintLock")

                let uB = Process()
                uB.executableURL = URL(fileURLWithPath: sh.path)
                let ubWaitAndRun = """
                w=0; \
                while [ ! -f '\(uaDeleted)' ] && [ $w -lt 600 ]; do /bin/sleep 0.005; w=$((w + 1)); done; \
                \(script)
                """
                uB.arguments = sh.args + ["-c", ubWaitAndRun]
                var uenvB = ProcessInfo.processInfo.environment
                uenvB["PATH"] = "\(uBinB):/usr/bin:/bin:/usr/sbin:/sbin"
                uB.environment = uenvB
                let uerrBPipe = Pipe()
                uB.standardError = uerrBPipe
                uB.standardOutput = Pipe()
                try! uB.run()

                kill(uA.processIdentifier, sigNum)
                usleep(15_000)
                try! "1".write(toFile: uaMkRel, atomically: true, encoding: .utf8)

                let uerrAStr = String(data: uerrAPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                uA.waitUntilExit()

                check(uA.terminationStatus == expRc,
                      "Case U10-1(\(sh.name),\(sigName)) Op A exits \(expRc) (got \(uA.terminationStatus))")
                check(!uerrAStr.contains("手动清理") && !uerrAStr.contains("释放维护锁失败") && uerrAStr.isEmpty,
                      "Case U10-1(\(sh.name),\(sigName)) Op A MUST NOT advise deleting B's active lock (err=\(uerrAStr))")
                check(fm.fileExists(atPath: maintLock) && !fm.fileExists(atPath: maintLock + "/owner"),
                      "Case U10-1(\(sh.name),\(sigName)) Op B holds newly created empty-owner maintLock when A exits")

                try! "1".write(toFile: ubMkRel, atomically: true, encoding: .utf8)
                let uerrBStr = String(data: uerrBPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                uB.waitUntilExit()
                check(uB.terminationStatus == 0 && uerrBStr.isEmpty,
                      "Case U10-1(\(sh.name),\(sigName)) real Op B completed uninstall cleanly (rc=\(uB.terminationStatus), err=\(uerrBStr))")
                check(!fm.fileExists(atPath: dstBin) && !fm.fileExists(atPath: dstPlist) &&
                      !fm.fileExists(atPath: sockPath) && !fm.fileExists(atPath: maintLock),
                      "Case U10-1(\(sh.name),\(sigName)) Op B uninstalled service files and cleaned its own lock")

                // U10-2: Even if wrote_owner==0 + early interrupt + empty reappearing dir, NO manual-delete prompt!
                for f in [maintLock, uaMkDone, uaMkRel] { try? fm.removeItem(atPath: f) }
                populateInstalled()
                try! "block_owner_write".write(toFile: uaRmMode, atomically: true, encoding: .utf8)
                let uA2 = Process()
                uA2.executableURL = URL(fileURLWithPath: sh.path)
                uA2.arguments = sh.args + ["-c", script]
                uA2.environment = uenvA
                let uerrA2Pipe = Pipe()
                uA2.standardError = uerrA2Pipe
                uA2.standardOutput = Pipe()
                try! uA2.run()
                let udlA2 = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: uaMkDone) && Date() < udlA2 { usleep(2_000) }
                kill(uA2.processIdentifier, sigNum)
                usleep(15_000)
                try! "1".write(toFile: uaMkRel, atomically: true, encoding: .utf8)
                let uerrA2Str = String(data: uerrA2Pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                uA2.waitUntilExit()
                check(uA2.terminationStatus == expRc && !uerrA2Str.contains("手动清理") && !uerrA2Str.contains("释放维护锁失败"),
                      "Case U10-2(\(sh.name),\(sigName)) empty marker alone NEVER prompts manual lock deletion (rc=\(uA2.terminationStatus), err=\(uerrA2Str))")
                try? fm.removeItem(atPath: maintLock)

                // U10-3: Genuine failure to remove A's own lock on early interrupt MUST still warn!
                for f in [uaMkDone, uaMkRel] { try? fm.removeItem(atPath: f) }
                try! "own_lock_noop".write(toFile: uaRmMode, atomically: true, encoding: .utf8)
                let uA3 = Process()
                uA3.executableURL = URL(fileURLWithPath: sh.path)
                uA3.arguments = sh.args + ["-c", script]
                uA3.environment = uenvA
                let uerrA3Pipe = Pipe()
                uA3.standardError = uerrA3Pipe
                uA3.standardOutput = Pipe()
                try! uA3.run()
                let udlA3 = Date().addingTimeInterval(5.0)
                while !fm.fileExists(atPath: uaMkDone) && Date() < udlA3 { usleep(2_000) }
                kill(uA3.processIdentifier, sigNum)
                usleep(15_000)
                try! "1".write(toFile: uaMkRel, atomically: true, encoding: .utf8)
                let uerrA3Str = String(data: uerrA3Pipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                uA3.waitUntilExit()
                check(uA3.terminationStatus == expRc && uerrA3Str.contains("释放维护锁失败"),
                      "Case U10-3(\(sh.name),\(sigName)) genuine unremoved own lock on early interrupt MUST still warn (err=\(uerrA3Str))")
                try? fm.removeItem(atPath: maintLock)
            }
        }
        try? fm.removeItem(atPath: uaRmMode)
        checkSentinels("Case U10")
    }

    print("  [OK] DaemonManager real isolated uninstall script (normal, repeat, busy lock, stop fail, partial delete + retry, SIGTERM, handoff, early INT/TERM, sentinels)")
}

func testDaemonScriptsSyntaxAndLockInvariant() {
    let uninst = DaemonManager.makeUninstallScript()
    let inst   = DaemonManager.makeInstallScript(srcBin: "/tmp/fake-helper")

    check(uninst.hasPrefix("set -e;"), "uninstall must start with set -e")
    check(inst.hasPrefix("set -e;"), "install must start with set -e")
    check(!uninst.contains("cnwow-patcher.pid"), "uninstall must NEVER touch /var/run/cnwow-patcher.pid")
    check(!inst.contains("cnwow-patcher.pid"), "install must NEVER touch /var/run/cnwow-patcher.pid")
    check(!inst.contains("/tmp/fake.plist"), "install must not stage plist in /tmp")
    check(!uninst.contains("/tmp/cnwow-patcher"), "zero legacy /tmp references in uninstall")
    check(inst.contains("trap 'on_signal 143 $?' TERM;"), "install traps TERM via acquisition- & critical-aware handler")
    check(inst.contains("trap 'on_signal 130 $?' INT;"), "install traps INT via acquisition- & critical-aware handler")
    check(uninst.contains("trap 'on_signal 143 $?' TERM;"), "uninstall traps TERM via acquisition-aware handler")
    check(uninst.contains("trap 'on_signal 130 $?' INT;"), "uninstall traps INT via acquisition-aware handler")
    check(inst.contains("pkill -9 -u 0 -x com.cnwow.patcher.helper"), "install stop snippet has SIGKILL fallback for legacy helpers")
    let plistXML = DaemonManager.makeLaunchDaemonPlistXML()
    check(plistXML.contains("AssociatedBundleIdentifiers") && plistXML.contains("com.cnwow.patcher.mac"), "LaunchDaemon plist declares AssociatedBundleIdentifiers")

    for sh in posixTestShells {
        for (name, script) in [("uninstall", uninst), ("install", inst)] {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: sh.path)
            p.arguments = sh.args + ["-n", "-c", script]
            try! p.run()
            p.waitUntilExit()
            check(p.terminationStatus == 0, "\(name) script failed \(sh.name) -n")
        }
    }
    print("  [OK] DaemonManager scripts pass /bin/sh -n & /bin/bash --posix -n & preserve flock lockfile invariant")
}

func testHelperClientSecurityAndEofFraming() {
    let sockPath = "/tmp/cnwow-swift-test-\(getpid()).sock"
    unlink(sockPath)

    let srv = socket(AF_UNIX, SOCK_STREAM, 0)
    check(srv >= 0, "socket")
    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    let bytes = sockPath.utf8CString
    withUnsafeMutablePointer(to: &addr.sun_path) { ptr in
        ptr.withMemoryRebound(to: CChar.self, capacity: bytes.count) { dst in
            for i in 0..<bytes.count { dst[i] = bytes[i] }
        }
    }
    let brc = withUnsafePointer(to: &addr) { ptr in
        ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
            Darwin.bind(srv, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
        }
    }
    check(brc == 0 && listen(srv, 4) == 0, "bind/listen")

    // 1. Non-root peer MUST be rejected when requireRootPeer == true (#17)
    if geteuid() != 0 {
        let c1 = HelperClient()
        check(c1.connect(path: sockPath, requireRootPeer: true) == false,
              "HelperClient must reject non-root peer when requireRootPeer=true")
        // Drain c1's closed connection from listen backlog before testing c2
        let rejectedFd = accept(srv, nil, nil)
        if rejectedFd >= 0 { close(rejectedFd) }
    }

    signal(SIGPIPE, SIG_IGN)

    // 2. Fragmented READY + STATE + trailing unterminated LOG on immediate EOF (#14)
    let gotLogs = DispatchSemaphore(value: 0)
    var sawReady = false
    var sawState = false
    var sawTrailingLog = false
    var sawDisconnect = false

    let serverQueue = DispatchQueue(label: "test.mock.server")
    serverQueue.async {
        let cfd = accept(srv, nil, nil)
        if cfd >= 0 {
            let chunks = [
                "READY\tpid=99\tsip=1\tdaemon=1\tver=2.4.7\t",
                "enabled=1\nSTATE\tsip=1\tbnet=1\tgame=0\tforever=0\tretail=0\tprocs=0\tuncensor=idle\tfstate=idle\trstate=idle\tenabled=1\tgear=fast\trpatch=0\tperm=0\n",
                "LOG\tFINAL_LINE_NO_NEWLINE"
            ]
            for ch in chunks {
                _ = ch.withCString { Darwin.send(cfd, $0, strlen($0), 0) }
                usleep(15_000)
            }
            close(cfd)
        }
    }

    let c2 = HelperClient()
    c2.onState = { st in
        if st.phase == .ready && st.helperVersion == "2.4.7" && st.enabled { sawReady = true }
        if st.bnetRunning && st.fastGear { sawState = true }
    }
    c2.onLog = { msg, _ in
        if msg == "FINAL_LINE_NO_NEWLINE" { sawTrailingLog = true }
    }
    c2.onDisconnect = {
        sawDisconnect = true
        gotLogs.signal()
    }
    check(c2.connect(path: sockPath, requireRootPeer: false), "connect mock server")

    // Pump main runloop briefly so DispatchQueue.main.async callbacks execute
    let deadline = Date().addingTimeInterval(2.0)
    while !sawDisconnect && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    _ = gotLogs.wait(timeout: .now())

    check(sawReady, "fragmented READY parsed with ver=2.4.7")
    check(sawState, "STATE parsed")
    check(sawTrailingLog, "EOF trailing LOG delivered before disconnect")
    check(sawDisconnect, "disconnect callback fired")

    // 3. Runaway unterminated frame >64KB MUST drop connection instead of growing unbounded (#24)
    var sawCapDrop = false
    serverQueue.async {
        let cfd = accept(srv, nil, nil)
        if cfd >= 0 {
            let chunk = [UInt8](repeating: 0x41, count: 8192)
            for _ in 0..<12 {
                let n = chunk.withUnsafeBytes { Darwin.send(cfd, $0.baseAddress!, chunk.count, 0) }
                if n <= 0 { break }
                usleep(5_000)
            }
            usleep(100_000)
            close(cfd)
        }
    }
    let c3 = HelperClient()
    c3.onDisconnect = { sawCapDrop = true }
    check(c3.connect(path: sockPath, requireRootPeer: false), "connect runaway server")
    let capDeadline = Date().addingTimeInterval(2.0)
    while !sawCapDrop && Date() < capDeadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    check(sawCapDrop, "HelperClient dropped runaway >64KB unterminated stream cleanly")

    // 4. Stale async callbacks queued before disconnect() MUST NOT fire afterward
    do {
        let sentSem = DispatchSemaphore(value: 0)
        serverQueue.async {
            let cfd = accept(srv, nil, nil)
            if cfd >= 0 {
                let msg = "READY\tpid=77\tsip=1\tdaemon=1\tver=2.4.7\tenabled=1\nLOG\tSTALE_LOG\n"
                _ = msg.withCString { Darwin.send(cfd, $0, strlen($0), 0) }
                usleep(30_000)
                sentSem.signal()
                usleep(60_000)
                close(cfd)
            }
        }
        var staleFired = false
        let c4 = HelperClient()
        c4.onState = { _ in staleFired = true }
        c4.onLog = { _, _ in staleFired = true }
        c4.onDisconnect = { staleFired = true }
        check(c4.connect(path: sockPath, requireRootPeer: false), "connect stale-disconnect server")
        _ = sentSem.wait(timeout: .now() + 2.0)
        c4.disconnect()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        check(!staleFired, "stale READY/LOG/onDisconnect MUST NOT fire after disconnect()")
    }

    // 5. Stale onDisconnect from old connection MUST NOT clobber a newer reconnected session
    do {
        let oldClosed = DispatchSemaphore(value: 0)
        let newReadySent = DispatchSemaphore(value: 0)
        serverQueue.async {
            // Session 1: send READY (ver=2.0.0) and immediately close -> queues stale onDisconnect
            let cfd1 = accept(srv, nil, nil)
            if cfd1 >= 0 {
                let msg1 = "READY\tpid=11\tsip=1\tdaemon=1\tver=2.0.0\tenabled=1\n"
                _ = msg1.withCString { Darwin.send(cfd1, $0, strlen($0), 0) }
                close(cfd1)
                usleep(30_000)
                oldClosed.signal()
            }
            // Session 2: stay open with fresh READY (ver=2.4.7)
            let cfd2 = accept(srv, nil, nil)
            if cfd2 >= 0 {
                let msg2 = "READY\tpid=22\tsip=1\tdaemon=1\tver=2.4.7\tenabled=1\n"
                _ = msg2.withCString { Darwin.send(cfd2, $0, strlen($0), 0) }
                usleep(30_000)
                newReadySent.signal()
                usleep(120_000)
                close(cfd2)
            }
        }
        var gotOldVer = false
        var gotDisconnectBeforeNewReady = false
        var gotNewReady = false
        let c5 = HelperClient()
        c5.onState = { st in
            if st.helperVersion == "2.0.0" { gotOldVer = true }
            if st.phase == .ready && st.helperVersion == "2.4.7" { gotNewReady = true }
        }
        c5.onDisconnect = {
            if !gotNewReady { gotDisconnectBeforeNewReady = true }
        }
        check(c5.connect(path: sockPath, requireRootPeer: false), "connect session 1")
        _ = oldClosed.wait(timeout: .now() + 2.0)
        // Reconnect synchronously BEFORE pumping RunLoop.main
        check(c5.connect(path: sockPath, requireRootPeer: false), "reconnect session 2")
        _ = newReadySent.wait(timeout: .now() + 2.0)
        let dl5 = Date().addingTimeInterval(1.0)
        while !gotNewReady && Date() < dl5 {
            RunLoop.main.run(until: Date().addingTimeInterval(0.02))
        }
        c5.disconnect()
        check(!gotOldVer, "stale session 1 READY MUST NOT be delivered after reconnect")
        check(!gotDisconnectBeforeNewReady, "stale session 1 onDisconnect MUST NOT clobber session 2")
        check(gotNewReady, "fresh session 2 READY delivered cleanly")
    }

    // 6. Queued disconnect followed immediately by a FAILED reconnect MUST NOT drop disconnect or leave UI in .uninstall!
    do {
        let dropSock = "/tmp/cnwow-drop-recon-\(getpid()).sock"
        unlink(dropSock)
        let dsrv = socket(AF_UNIX, SOCK_STREAM, 0)
        check(dsrv >= 0, "create drop-reconnect test socket")
        var daddr = sockaddr_un()
        daddr.sun_family = sa_family_t(AF_UNIX)
        let dbytes = dropSock.utf8CString
        withUnsafeMutablePointer(to: &daddr.sun_path) { ptr in
            ptr.withMemoryRebound(to: CChar.self, capacity: dbytes.count) { dst in
                for i in 0..<dbytes.count { dst[i] = dbytes[i] }
            }
        }
        let drc = withUnsafePointer(to: &daddr) { p in
            p.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(dsrv, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        check(drc == 0 && listen(dsrv, 4) == 0, "bind & listen drop-reconnect socket")

        var session = DaemonLifecycleSession()
        var disconnectCallbacks = 0
        let c6 = HelperClient()
        c6.onState = { st in
            _ = session.applyReadyState(st)
        }
        c6.onDisconnect = {
            disconnectCallbacks += 1
            session.handleDisconnect()
        }
        check(c6.connect(path: dropSock, requireRootPeer: false), "Case 6 connect initial")
        let peer = accept(dsrv, nil, nil)
        check(peer >= 0, "Case 6 accept peer")
        let readyMsg = "READY\tpid=99\tsip=1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1\n"
        _ = readyMsg.withCString { Darwin.send(peer, $0, strlen($0), 0) }
        let dlReady = Date().addingTimeInterval(2.0)
        while !session.latestState.isConnected && Date() < dlReady {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(session.latestState.isConnected, "Case 6 reached connected state")
        let ctlBefore = session.controlsState(installed: true)
        check(ctlBefore.primaryAction == .uninstall && ctlBefore.buttonTitle == "卸载后台服务",
              "Case 6 connected primary button is uninstall before drop")

        // Server drops peer AND unlinks socket so poll reconnect will fail
        close(peer)
        close(dsrv)
        unlink(dropSock)
        // Wait for background queue handleDrop() WITHOUT pumping RunLoop.main (disconnect is now queued on main!)
        let dlDrop = Date().addingTimeInterval(2.0)
        while c6.isSocketOpen && Date() < dlDrop { usleep(5_000) }
        check(!c6.isSocketOpen, "Case 6 background handleDrop completed and queued main notification")

        // Simulate pollTimer attempting reconnect BEFORE main queue executes the queued disconnect
        let reconOk = c6.connect(path: dropSock, requireRootPeer: false)
        check(!reconOk, "Case 6 reconnect fails because daemon socket is gone")

        // Verify HelperClient ITSELF delivers the preserved disconnect when main drains (without relying on caller sync)
        let dlDrain = Date().addingTimeInterval(1.0)
        while disconnectCallbacks == 0 && Date() < dlDrain {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(disconnectCallbacks == 1, "Case 6 preserved disconnect delivered exactly once (got \(disconnectCallbacks))")
        check(session.latestState.phase == .disconnected && !session.latestState.isConnected,
              "Case 6 final state is disconnected")

        let ctlAfter = session.controlsState(installed: true)
        check(ctlAfter.primaryAction == .reinstall, "Case 6 primary action MUST be .reinstall, NEVER .uninstall (got \(ctlAfter.primaryAction))")
        check(ctlAfter.buttonTitle == "重装后台服务" && ctlAfter.menuDaemonTitle == "重装后台服务 (\(kAppVersion))" && !ctlAfter.menuUninstallHidden,
              "Case 6 main button & menu synced to reinstall + separate menu uninstall")

        // Verify synchronous caller sync (pollTimer failure path) ALSO flips controls immediately before RunLoop drains
        var syncSess = DaemonLifecycleSession()
        var connectedSt = HelperState()
        connectedSt.phase = .ready
        connectedSt.daemonMode = true
        connectedSt.helperVersion = kExpectedHelperVer
        _ = syncSess.applyReadyState(connectedSt)
        check(syncSess.controlsState(installed: true).primaryAction == .uninstall, "Case 6b pre-sync is uninstall")
        syncSess.handleReconnectAttemptFailed()
        check(syncSess.controlsState(installed: true).primaryAction == .reinstall,
              "Case 6b synchronous poll reconnect failure immediately switches primary action to .reinstall")

        // Subsequent idle failed reconnect must NOT emit duplicate onDisconnect
        let reconAgain = c6.connect(path: dropSock, requireRootPeer: false)
        check(!reconAgain, "Case 6c idle reconnect still fails")
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(disconnectCallbacks == 1, "Case 6c idle failed reconnect does NOT spam duplicate onDisconnect (got \(disconnectCallbacks))")
    }

    // 7. R4 P3 & R5 P1: 5-second handshake timeout on a REAL reference-type DaemonMaintenanceHost (stored var daemonSession):
    //   Branch A (socket CLOSED when 5s expires): MUST complete session mutation BEFORE reading back daemonSession in
    //     renderDisconnectedLocalIndicators() (zero Swift exclusivity conflict in Release -O!), showing "未就绪" & enabling reinstall/uninstall.
    //   Branch B (2nd poll socket STILL OPEN without READY when 5s expires): MUST immediately enable main button & menu items
    //     without overwriting open-socket handshaking indicators.
    //   Branch C (stale 5s timer from earlier session): MUST return false and leave new session untouched.
    do {
        final class TestDaemonMaintenanceAppHost: NSObject, NSMenuItemValidation, DaemonMaintenanceHost {
            let client = HelperClient()
            var daemonSession = DaemonLifecycleSession()
            var installed = true
            var cachedLocalSIP: SIPDebugStatus? = .allowed
            var logs: [String] = []
            var disconnectedRenders = 0
            var bnetOpenCount = 0
            var readyCallbackCount = 0

            let btnDaemon = NSButton(title: "安装后台服务", target: nil, action: nil)
            let trayMenu = NSMenu()
            let menuInfoItem = NSMenuItem(title: "CN-WoW Patcher · 未连接", action: nil, keyEquivalent: "")
            let menuEnableItem = NSMenuItem(title: "启用反和谐", action: #selector(onMenuToggleEnable), keyEquivalent: "")
            let menuDaemonItem = NSMenuItem(title: "安装后台服务", action: #selector(onToggleDaemon), keyEquivalent: "")
            let menuUninstallItem = NSMenuItem(title: "卸载后台服务", action: #selector(onUninstallDaemonOnly), keyEquivalent: "")
            let menuQuitItem = NSMenuItem(title: "退出界面", action: #selector(onQuitApp), keyEquivalent: "q")
            let lblSIP = NSTextField(labelWithString: "")
            let lblStatus = NSTextField(labelWithString: "")
            let lblHelper = NSTextField(labelWithString: "")

            var isHelperSocketOpen: Bool { client.isSocketOpen }
            func isDaemonInstalled() -> Bool { installed }
            func appendMaintenanceLog(_ message: String) { logs.append(message) }

            @objc func onMenuToggleEnable() {}
            @objc func onToggleDaemon() {}
            @objc func onUninstallDaemonOnly() {}
            @objc func onQuitApp() {}

            override init() {
                super.init()
                menuInfoItem.isEnabled = false
                menuEnableItem.target = self
                menuDaemonItem.target = self
                menuUninstallItem.target = self
                menuUninstallItem.isHidden = true
                menuQuitItem.target = self

                trayMenu.addItem(menuInfoItem)
                trayMenu.addItem(.separator())
                trayMenu.addItem(menuEnableItem)
                trayMenu.addItem(.separator())
                trayMenu.addItem(menuDaemonItem)
                trayMenu.addItem(menuUninstallItem)
                trayMenu.addItem(.separator())
                trayMenu.addItem(menuQuitItem)

                client.onState = { [weak self] st in
                    guard let self = self else { return }
                    self.daemonSession.latestState = st
                    self.menuEnableItem.isEnabled = st.isConnected
                    if st.phase == .handshaking {
                        self.applyDaemonControls(self.daemonSession.controlsState(installed: self.isDaemonInstalled()))
                        return
                    }
                    if st.phase == .ready {
                        let readyPlan = self.daemonSession.applyReadyState(st)
                        for m in readyPlan.logs { self.logs.append(m) }
                        if readyPlan.shouldOpenBattleNet {
                            self.bnetOpenCount += 1
                        }
                        self.readyCallbackCount += 1
                    }
                    self.applyDaemonControls(self.daemonSession.controlsState(installed: self.isDaemonInstalled()))
                }
                client.onDisconnect = { [weak self] in
                    guard let self = self else { return }
                    self.daemonSession.handleDisconnect()
                    self.refreshDaemonUI()
                }
            }

            func validateMenuItem(_ menuItem: NSMenuItem) -> Bool {
                return validateTrayMenuItem(
                    menuItem,
                    enableItem: menuEnableItem,
                    daemonItem: menuDaemonItem,
                    uninstallItem: menuUninstallItem
                )
            }

            func applyDaemonControls(_ ctl: DaemonControlsState) {
                btnDaemon.title = ctl.buttonTitle
                btnDaemon.isEnabled = ctl.buttonEnabled
                menuDaemonItem.title = ctl.menuDaemonTitle
                menuDaemonItem.isEnabled = ctl.menuDaemonEnabled
                menuUninstallItem.isHidden = ctl.menuUninstallHidden
                menuUninstallItem.isEnabled = ctl.menuUninstallEnabled
            }

            func renderDisconnectedLocalIndicators() {
                disconnectedRenders += 1
                menuEnableItem.isEnabled = false
                // Explicitly re-read stored self.daemonSession fields on the real class holder (mirroring AppDelegate)
                _ = self.daemonSession.daemonOpInProgress
                _ = self.daemonSession.pendingDaemonVerify
                _ = self.daemonSession.daemonHandshakeTimedOut
                let ind = self.daemonSession.disconnectedIndicatorsState(
                    cachedLocalSIP: cachedLocalSIP,
                    installed: isDaemonInstalled()
                )
                lblSIP.stringValue = ind.sipText
                lblStatus.stringValue = ind.statusText
                lblHelper.stringValue = ind.helperText
                menuInfoItem.title = ind.menuInfoTitle
            }
        }

        let toSock = "/tmp/cnwow-swift-timeout-ui-\(getpid()).sock"
        unlink(toSock)
        let tsrv = socket(AF_UNIX, SOCK_STREAM, 0)
        check(tsrv >= 0, "Case 7p-host create socket")
        var taddr = sockaddr_un()
        taddr.sun_family = sa_family_t(AF_UNIX)
        let tbytes = toSock.utf8CString
        withUnsafeMutablePointer(to: &taddr.sun_path) { ptr in
            ptr.withMemoryRebound(to: CChar.self, capacity: tbytes.count) { dst in
                for i in 0..<tbytes.count { dst[i] = tbytes[i] }
            }
        }
        let trc = withUnsafePointer(to: &taddr) { p in
            p.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                bind(tsrv, $0, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        check(trc == 0 && listen(tsrv, 4) == 0, "Case 7p-host bind & listen")

        // --- Branch A: Socket is ALREADY CLOSED when 5s handshake timeout fires (R5 P1 Release exclusivity regression) ---
        do {
            let hostA = TestDaemonMaintenanceAppHost()
            check(hostA.daemonSession.beginInstall(openBattleNetOnReady: true), "Case 7p-closed beginInstall")
            let planA = hostA.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            hostA.refreshDaemonUI()
            check(hostA.lblStatus.stringValue == "正在连接并校验后台服务，请稍候…" &&
                  hostA.lblHelper.stringValue == "后台服务：等待握手…" &&
                  !hostA.btnDaemon.isEnabled && hostA.btnDaemon.title == "握手校验中…",
                  "Case 7p-closed initial verify-window UI rendered")

            // Connect once and drop immediately so socket is CLOSED when 5s expires
            check(hostA.client.connect(path: toSock, requireRootPeer: false), "Case 7p-closed 1st connect")
            let pA1 = accept(tsrv, nil, nil)
            check(pA1 >= 0, "Case 7p-closed accept 1st peer")
            close(pA1)
            let dlA = Date().addingTimeInterval(1.0)
            while hostA.isHelperSocketOpen && Date() < dlA {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.05))
            check(!hostA.isHelperSocketOpen && hostA.daemonSession.pendingDaemonVerify,
                  "Case 7p-closed socket is closed before 5s timeout")

            let rendersBeforeA = hostA.disconnectedRenders
            let firedA = hostA.handleScheduledVerifyTimeout(expectedGen: planA.verifyGen)
            check(firedA && hostA.disconnectedRenders == rendersBeforeA + 1,
                  "Case 7p-closed timeout completed full disconnected rendering without exclusivity trap")
            check(hostA.logs.contains(where: { $0.contains("5 秒内未返回握手") }),
                  "Case 7p-closed warning logged")
            check(hostA.lblStatus.stringValue == "后台服务已注册但未就绪，请点击「重装后台服务」或从菜单栏卸载" &&
                  hostA.lblHelper.stringValue == "后台服务：未连接" &&
                  hostA.menuInfoItem.title == "CN-WoW Patcher · 未连接",
                  "Case 7p-closed status clearly shows daemon not ready (got status=\(hostA.lblStatus.stringValue), helper=\(hostA.lblHelper.stringValue))")
            check(hostA.btnDaemon.isEnabled && hostA.btnDaemon.title == "重装后台服务" &&
                  hostA.menuDaemonItem.isEnabled && hostA.menuDaemonItem.title == "重装后台服务 (\(kAppVersion))" &&
                  !hostA.menuUninstallItem.isHidden && hostA.menuUninstallItem.isEnabled,
                  "Case 7p-closed maintenance buttons & menu items enabled for immediate retry")
            check(hostA.daemonSession.beginInstall(openBattleNetOnReady: false),
                  "Case 7p-closed user can immediately start reinstall after closed-socket timeout")
        }

        // --- Branch B: 2nd poll socket is STILL OPEN without READY when 5s handshake timeout fires (R4 P3 regression) ---
        do {
            let hostB = TestDaemonMaintenanceAppHost()
            check(hostB.daemonSession.beginInstall(openBattleNetOnReady: true), "Case 7p-open beginInstall")
            let planB = hostB.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            hostB.refreshDaemonUI()

            check(hostB.client.connect(path: toSock, requireRootPeer: false), "Case 7p-open 1st connect")
            let pB1 = accept(tsrv, nil, nil)
            check(pB1 >= 0, "Case 7p-open accept 1st peer")
            close(pB1)
            let dlB1 = Date().addingTimeInterval(1.0)
            while hostB.isHelperSocketOpen && Date() < dlB1 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.05))

            // 2nd socket opens and stays open without sending READY
            check(hostB.client.connect(path: toSock, requireRootPeer: false), "Case 7p-open 2nd connect")
            let pB2 = accept(tsrv, nil, nil)
            check(pB2 >= 0, "Case 7p-open accept 2nd peer")
            let dlB2 = Date().addingTimeInterval(1.0)
            while hostB.daemonSession.latestState.phase != .handshaking && Date() < dlB2 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            check(hostB.isHelperSocketOpen && !hostB.client.isConnected && !hostB.btnDaemon.isEnabled,
                  "Case 7p-open 2nd socket open in .handshaking with controls still busy before 5s")

            let rendersBeforeB = hostB.disconnectedRenders
            let firedB = hostB.handleScheduledVerifyTimeout(expectedGen: planB.verifyGen)
            check(firedB && hostB.isHelperSocketOpen && !hostB.client.isConnected,
                  "Case 7p-open timeout fired while 2nd socket remained open without READY")
            check(hostB.disconnectedRenders == rendersBeforeB,
                  "Case 7p-open disconnected indicators skipped while 2nd socket is open")
            check(hostB.btnDaemon.isEnabled && hostB.btnDaemon.title == "重装后台服务" &&
                  hostB.menuDaemonItem.isEnabled && hostB.menuDaemonItem.title == "重装后台服务 (\(kAppVersion))" &&
                  !hostB.menuUninstallItem.isHidden && hostB.menuUninstallItem.isEnabled,
                  "Case 7p-open main button & menu items immediately enabled while 2nd socket is open")

            // Branch C: Stale timer from an older session MUST NOT disrupt a new session!
            check(hostB.daemonSession.beginInstall(openBattleNetOnReady: true), "Case 7p-stale start new session")
            let planNew = hostB.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            hostB.refreshDaemonUI()
            let logCountBeforeStale = hostB.logs.count
            let staleFired = hostB.handleScheduledVerifyTimeout(expectedGen: planB.verifyGen)
            check(!staleFired && hostB.logs.count == logCountBeforeStale &&
                  hostB.daemonSession.pendingDaemonVerify && hostB.daemonSession.pendingOpenBattleNet &&
                  !hostB.daemonSession.daemonHandshakeTimedOut &&
                  hostB.daemonSession.daemonVerifyGen == planNew.verifyGen &&
                  !hostB.btnDaemon.isEnabled && hostB.btnDaemon.title == "握手校验中…",
                  "Case 7p-stale old timer MUST NOT affect newer verify session")

            close(pB2)
            hostB.client.disconnect()
        }

        // --- Branch D (R6 P2 #8): "安装后打开战网" MUST bind strictly to post-deploy verification READY ---
        // Regression sequence: beginInstall(openBattleNetOnReady: true) -> old READY -> applyInstallCompletion -> new READY
        //   1) Outdated old READY (2.3.0) during install MUST NOT consume pendingOpenBattleNet; final new READY opens once!
        //   2) Same-version old READY (kExpectedHelperVer) during install MUST NOT open Battle.net prematurely; final new READY opens once!
        do {
            // Live socket end-to-end Case 1: old connection delivers outdated 2.3.0 READY during install
            let hostBnet1 = TestDaemonMaintenanceAppHost()
            check(hostBnet1.client.connect(path: toSock, requireRootPeer: false), "R6 #8-1 old socket handshaking")
            let pOld1 = accept(tsrv, nil, nil)
            check(pOld1 >= 0, "R6 #8-1 accept old peer")

            // User starts install(openBattleNetOnReady: true) while old socket is handshaking
            check(hostBnet1.daemonSession.beginInstall(openBattleNetOnReady: true), "R6 #8-1 beginInstall")
            check(hostBnet1.daemonSession.pendingOpenBattleNet && hostBnet1.bnetOpenCount == 0, "R6 #8-1 armed for install")

            // Old socket delivers outdated 2.3.0 READY BEFORE applyInstallCompletion
            let oldMsg230 = "READY\tpid=101\tsip=1\tdaemon=1\tver=2.3.0\tenabled=1\n"
            _ = oldMsg230.withCString { Darwin.send(pOld1, $0, strlen($0), 0) }
            close(pOld1)
            let dlOld1 = Date().addingTimeInterval(1.0)
            while hostBnet1.isHelperSocketOpen && Date() < dlOld1 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.05))
            check(hostBnet1.bnetOpenCount == 0 && hostBnet1.daemonSession.pendingOpenBattleNet,
                  "R6 #8-1 old 2.3.0 READY + disconnect MUST NOT consume pendingOpenBattleNet")

            // Install finishes -> post-deploy verification starts -> new kExpectedHelperVer READY arrives -> opens ONCE!
            let planBnet1 = hostBnet1.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            check(planBnet1.shouldVerifyHandshake && hostBnet1.daemonSession.pendingOpenBattleNet,
                  "R6 #8-1 post-deploy verify armed")
            hostBnet1.client.disconnect()
            hostBnet1.daemonSession.latestState = HelperState()
            let readyBeforeNew1 = hostBnet1.readyCallbackCount
            check(hostBnet1.client.connect(path: toSock, requireRootPeer: false), "R6 #8-1 post-deploy connect")
            let pNew1 = accept(tsrv, nil, nil)
            check(pNew1 >= 0, "R6 #8-1 accept new peer")
            let newMsgExpected = "READY\tpid=202\tsip=1\tdaemon=1\tver=\(kExpectedHelperVer)\tenabled=1\n"
            _ = newMsgExpected.withCString { Darwin.send(pNew1, $0, strlen($0), 0) }
            let dlNew1 = Date().addingTimeInterval(1.0)
            while hostBnet1.readyCallbackCount <= readyBeforeNew1 && Date() < dlNew1 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            check(hostBnet1.readyCallbackCount == readyBeforeNew1 + 1 &&
                  hostBnet1.bnetOpenCount == 1 && !hostBnet1.daemonSession.pendingOpenBattleNet,
                  "R6 #8-1 Battle.net opened exactly once on post-deploy READY main callback (count=\(hostBnet1.bnetOpenCount))")
            close(pNew1)
            hostBnet1.client.disconnect()

            // Live socket end-to-end Case 2: old connection delivers SAME-VERSION READY BEFORE applyInstallCompletion
            let hostBnet2 = TestDaemonMaintenanceAppHost()
            check(hostBnet2.client.connect(path: toSock, requireRootPeer: false), "R6 #8-2 old socket handshaking")
            let pOld2 = accept(tsrv, nil, nil)
            check(pOld2 >= 0, "R6 #8-2 accept old peer")
            check(hostBnet2.daemonSession.beginInstall(openBattleNetOnReady: true), "R6 #8-2 beginInstall")

            _ = newMsgExpected.withCString { Darwin.send(pOld2, $0, strlen($0), 0) }
            let dlOld2 = Date().addingTimeInterval(1.0)
            while hostBnet2.readyCallbackCount < 1 && Date() < dlOld2 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            check(hostBnet2.readyCallbackCount == 1 && hostBnet2.bnetOpenCount == 0 && hostBnet2.daemonSession.pendingOpenBattleNet,
                  "R6 #8-2 pre-completion same-version READY MUST NOT prematurely open Battle.net!")

            // Install finishes: unconditionally disconnect & advance generation (mirroring AppDelegate.installOrUpdateDaemon)
            let planBnet2 = hostBnet2.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            check(planBnet2.shouldVerifyHandshake, "R6 #8-2 verify handshake scheduled")
            hostBnet2.client.disconnect()
            hostBnet2.daemonSession.latestState = HelperState()
            close(pOld2)

            let readyBeforeNew2 = hostBnet2.readyCallbackCount
            check(hostBnet2.client.connect(path: toSock, requireRootPeer: false), "R6 #8-2 post-deploy connect")
            let pNew2 = accept(tsrv, nil, nil)
            check(pNew2 >= 0, "R6 #8-2 accept post-deploy peer")
            _ = newMsgExpected.withCString { Darwin.send(pNew2, $0, strlen($0), 0) }
            let dlNew2 = Date().addingTimeInterval(1.0)
            while hostBnet2.readyCallbackCount <= readyBeforeNew2 && Date() < dlNew2 {
                RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            }
            check(hostBnet2.readyCallbackCount == readyBeforeNew2 + 1 &&
                  hostBnet2.bnetOpenCount == 1 && !hostBnet2.daemonSession.pendingOpenBattleNet,
                  "R6 #8-2 Battle.net opened once ONLY on final post-deploy READY main callback (count=\(hostBnet2.bnetOpenCount))")

            // Any subsequent READY on later reconnect MUST NOT re-open Battle.net
            var stAgain = HelperState(); stAgain.phase = .ready; stAgain.daemonMode = true; stAgain.helperVersion = kExpectedHelperVer; stAgain.sipOK = true
            let rpAgain = hostBnet2.daemonSession.applyReadyState(stAgain)
            check(!rpAgain.shouldOpenBattleNet && hostBnet2.bnetOpenCount == 1,
                  "R6 #8-2 subsequent READY does not re-open Battle.net")
            close(pNew2)
            hostBnet2.client.disconnect()

            // Live socket queue-barrier Cases 3 & 4 (R6 P2 #3 & P3 #14):
            // EOF closes fd on background IPC queue BEFORE main queue delivers the old socket's queued READY.
            // Unconditional client.disconnect() on entering post-deploy verify MUST invalidate both same-version
            // (kExpectedHelperVer) and outdated (2.3.0) queued READY callbacks so ONLY the post-deploy connection opens Battle.net once!
            do {
                // Barrier negative control: prove that spinning with usleep (without pumping RunLoop.main) genuinely
                // leaves the old READY queued on DispatchQueue.main AFTER !client.isSocketOpen!
                let probeClient = HelperClient()
                var probeReady = 0
                probeClient.onState = { st in
                    if st.phase == .ready { probeReady += 1 }
                }
                check(probeClient.connect(path: toSock, requireRootPeer: false), "R6 #3 barrier-probe connect")
                let pProbe = accept(tsrv, nil, nil)
                check(pProbe >= 0, "R6 #3 barrier-probe accept")
                RunLoop.main.run(until: Date().addingTimeInterval(0.03))
                _ = newMsgExpected.withCString { Darwin.send(pProbe, $0, strlen($0), 0) }
                close(pProbe)
                let dlProbe = Date().addingTimeInterval(1.0)
                while probeClient.isSocketOpen && Date() < dlProbe { usleep(1_000) }
                check(!probeClient.isSocketOpen && probeReady == 0,
                      "R6 #3 barrier-probe confirmed EOF closed fd while READY is still queued on main queue")
                RunLoop.main.run(until: Date().addingTimeInterval(0.05))
                check(probeReady == 1, "R6 #3 barrier-probe confirmed queued READY executes if generation is not invalidated")
                probeClient.disconnect()
            }

            for (caseLabel, staleReadyLine) in [
                ("same-ver-\(kExpectedHelperVer)", newMsgExpected),
                ("outdated-2.3.0", oldMsg230),
            ] {
                let hostRace = TestDaemonMaintenanceAppHost()
                check(hostRace.client.connect(path: toSock, requireRootPeer: false), "R6 #3(\(caseLabel)) old connect")
                let pOldRace = accept(tsrv, nil, nil)
                check(pOldRace >= 0, "R6 #3(\(caseLabel)) accept old peer")
                let dlHs = Date().addingTimeInterval(1.0)
                while hostRace.daemonSession.latestState.phase != .handshaking && Date() < dlHs {
                    RunLoop.main.run(until: Date().addingTimeInterval(0.01))
                }
                check(hostRace.daemonSession.beginInstall(openBattleNetOnReady: true), "R6 #3(\(caseLabel)) beginInstall")

                // Old peer emits READY and immediately sends EOF; hold main queue via usleep until IPC queue closes fd!
                _ = staleReadyLine.withCString { Darwin.send(pOldRace, $0, strlen($0), 0) }
                close(pOldRace)
                let dlEof = Date().addingTimeInterval(1.0)
                while hostRace.isHelperSocketOpen && Date() < dlEof {
                    usleep(1_000)
                }
                check(!hostRace.isHelperSocketOpen && hostRace.readyCallbackCount == 0,
                      "R6 #3(\(caseLabel)) barrier: fd closed by EOF while old READY is still queued on main")

                // Install completes while !isHelperSocketOpen -> unconditional disconnect() MUST invalidate queued old READY!
                let planRace = hostRace.daemonSession.applyInstallCompletion(ok: true, stderr: "")
                check(planRace.shouldVerifyHandshake, "R6 #3(\(caseLabel)) armed post-deploy verify")
                hostRace.client.disconnect()
                hostRace.daemonSession.latestState = HelperState()

                // Flush all queued main-queue callbacks from the old connection
                RunLoop.main.run(until: Date().addingTimeInterval(0.06))
                check(hostRace.readyCallbackCount == 0 &&
                      hostRace.daemonSession.pendingDaemonVerify &&
                      hostRace.bnetOpenCount == 0 &&
                      hostRace.daemonSession.pendingOpenBattleNet,
                      "R6 #3(\(caseLabel)) queued old READY after EOF MUST NOT complete verify or consume Battle.net!")

                // Only the fresh post-deploy connection completes verification and opens Battle.net once
                check(hostRace.client.connect(path: toSock, requireRootPeer: false), "R6 #3(\(caseLabel)) post-deploy connect")
                let pNewRace = accept(tsrv, nil, nil)
                check(pNewRace >= 0, "R6 #3(\(caseLabel)) accept post-deploy peer")
                _ = newMsgExpected.withCString { Darwin.send(pNewRace, $0, strlen($0), 0) }
                let dlNewRace = Date().addingTimeInterval(1.0)
                while hostRace.readyCallbackCount < 1 && Date() < dlNewRace {
                    RunLoop.main.run(until: Date().addingTimeInterval(0.01))
                }
                check(hostRace.readyCallbackCount == 1 &&
                      !hostRace.daemonSession.pendingDaemonVerify &&
                      hostRace.bnetOpenCount == 1 &&
                      !hostRace.daemonSession.pendingOpenBattleNet,
                      "R6 #3(\(caseLabel)) fresh post-deploy READY verified & opened Battle.net once (count=\(hostRace.bnetOpenCount))")
                close(pNewRace)
                hostRace.client.disconnect()
            }
        }

        // --- Branch E (R6 P3 #9): Real AppKit NSMenu automatic validation (menu.update()) across busy, disconnected & recovered states ---
        do {
            _ = NSApplication.shared // Required so AppKit NSMenu.update() runs real target/action auto-validation!

            // Negative control: verify AppKit NSMenu.update() genuinely re-enables an unvalidated target's disabled item
            final class UnvalidatedMenuTarget: NSObject {
                @objc func onAction() {}
            }
            let rawTarget = UnvalidatedMenuTarget()
            let rawMenu = NSMenu()
            check(rawMenu.autoenablesItems, "NSMenu defaults to autoenablesItems == true")
            let rawItem = NSMenuItem(title: "Raw", action: #selector(UnvalidatedMenuTarget.onAction), keyEquivalent: "")
            rawItem.target = rawTarget
            rawItem.isEnabled = false
            rawMenu.addItem(rawItem)
            rawMenu.update()
            check(rawItem.isEnabled, "Negative control: real AppKit NSMenu.update() flips unvalidated disabled item to true")

            let hostMenu = TestDaemonMaintenanceAppHost()
            check(hostMenu.trayMenu.autoenablesItems, "Production-mirroring trayMenu uses default autoenablesItems == true")

            // 1. Disconnected state (installed == true & installed == false)
            hostMenu.installed = true
            hostMenu.refreshDaemonUI()
            hostMenu.trayMenu.update()
            check(!hostMenu.menuInfoItem.isEnabled &&
                  !hostMenu.menuEnableItem.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled == hostMenu.btnDaemon.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled &&
                  hostMenu.menuDaemonItem.title == "重装后台服务 (\(kAppVersion))" &&
                  !hostMenu.menuUninstallItem.isHidden && hostMenu.menuUninstallItem.isEnabled &&
                  hostMenu.menuQuitItem.isEnabled,
                  "R6 #9 disconnected(installed=true) after trayMenu.update()")

            hostMenu.installed = false
            hostMenu.refreshDaemonUI()
            hostMenu.trayMenu.update()
            check(!hostMenu.menuEnableItem.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled &&
                  hostMenu.menuDaemonItem.title.contains("安装后台服务") &&
                  hostMenu.menuUninstallItem.isHidden && !hostMenu.menuUninstallItem.isEnabled,
                  "R6 #9 disconnected(installed=false) after trayMenu.update()")

            // 2. Busy state (both daemonOpInProgress AND post-deploy pendingDaemonVerify window)
            hostMenu.installed = true
            check(hostMenu.daemonSession.beginInstall(openBattleNetOnReady: false), "R6 #9 enter busy op")
            hostMenu.refreshDaemonUI()
            hostMenu.trayMenu.update()
            check(!hostMenu.btnDaemon.isEnabled &&
                  !hostMenu.menuDaemonItem.isEnabled &&
                  hostMenu.menuDaemonItem.title == "后台服务维护进行中…" &&
                  hostMenu.menuUninstallItem.isHidden && !hostMenu.menuUninstallItem.isEnabled &&
                  !hostMenu.menuEnableItem.isEnabled &&
                  hostMenu.menuQuitItem.isEnabled,
                  "R6 #9 busy(op in progress): trayMenu.update() MUST NOT re-enable disabled maintenance items!")

            let planMenu = hostMenu.daemonSession.applyInstallCompletion(ok: true, stderr: "")
            hostMenu.refreshDaemonUI()
            hostMenu.trayMenu.update()
            check(!hostMenu.btnDaemon.isEnabled &&
                  !hostMenu.menuDaemonItem.isEnabled &&
                  hostMenu.menuDaemonItem.title == "后台服务握手校验中…" &&
                  hostMenu.menuUninstallItem.isHidden && !hostMenu.menuUninstallItem.isEnabled &&
                  !hostMenu.menuEnableItem.isEnabled,
                  "R6 #9 busy(pending verify): trayMenu.update() MUST keep maintenance items disabled!")

            // 3. Recovery & Connected states (post-timeout recovery, connected current 2.4.7, connected outdated 2.3.2)
            check(hostMenu.handleScheduledVerifyTimeout(expectedGen: planMenu.verifyGen), "R6 #9 timeout recovery")
            hostMenu.trayMenu.update()
            check(hostMenu.btnDaemon.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled &&
                  hostMenu.menuDaemonItem.title == "重装后台服务 (\(kAppVersion))" &&
                  !hostMenu.menuUninstallItem.isHidden && hostMenu.menuUninstallItem.isEnabled &&
                  !hostMenu.menuEnableItem.isEnabled,
                  "R6 #9 recovered after timeout: trayMenu.update() enables reinstall + uninstall while enable toggle stays disabled")

            var stReadyCur = HelperState()
            stReadyCur.phase = .ready; stReadyCur.daemonMode = true; stReadyCur.helperVersion = kExpectedHelperVer; stReadyCur.sipOK = true
            _ = hostMenu.daemonSession.applyReadyState(stReadyCur)
            hostMenu.menuEnableItem.isEnabled = true
            hostMenu.applyDaemonControls(hostMenu.daemonSession.controlsState(installed: true))
            hostMenu.trayMenu.update()
            check(hostMenu.menuEnableItem.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled && hostMenu.menuDaemonItem.title == "卸载后台服务" &&
                  hostMenu.menuUninstallItem.isHidden && !hostMenu.menuUninstallItem.isEnabled,
                  "R6 #9 connected(current \(kAppVersion)) after trayMenu.update()")

            var stReadyOld = stReadyCur
            stReadyOld.helperVersion = "2.3.2"
            _ = hostMenu.daemonSession.applyReadyState(stReadyOld)
            hostMenu.applyDaemonControls(hostMenu.daemonSession.controlsState(installed: true))
            hostMenu.trayMenu.update()
            check(hostMenu.menuEnableItem.isEnabled &&
                  hostMenu.menuDaemonItem.isEnabled && hostMenu.menuDaemonItem.title == "更新后台服务到 \(kAppVersion)" &&
                  !hostMenu.menuUninstallItem.isHidden && hostMenu.menuUninstallItem.isEnabled,
                  "R6 #9 connected(outdated v2.3.2) after trayMenu.update()")
        }

        close(tsrv)
        unlink(toSock)
    }

    close(srv)
    unlink(sockPath)
    print("  [OK] HelperClient getpeereid(uid==0) gate, fragmented EOF, stale drop, queued-disconnect & Release closed/open-socket 5s timeout")
}

@main
struct SwiftTestRunner {
    static func main() {
        print("=== Running Swift Unit Tests ===")
        testReadyAndUpgradeDetection()
        testStatusFormatterMatrix()
        testBattleNetLauncher()
        testDaemonScriptsSyntaxAndLockInvariant()
        testTransactionalUpgradeAndRollback()
        testRealUninstallScriptExecution()
        testHelperClientSecurityAndEofFraming()
        print("=== SWIFT TESTS: ALL PASSED ===")
    }
}
