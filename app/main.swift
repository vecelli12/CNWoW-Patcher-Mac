import Cocoa
import Foundation

// MARK: - Palette matching CN-WoW Patcher dark aesthetic
private extension NSColor {
    static let bgDark     = NSColor(srgbRed: 0x16/255.0, green: 0x17/255.0, blue: 0x1D/255.0, alpha: 1)
    static let panelDark  = NSColor(srgbRed: 0x1E/255.0, green: 0x20/255.0, blue: 0x26/255.0, alpha: 1)
    static let borderDark = NSColor(srgbRed: 0x2C/255.0, green: 0x30/255.0, blue: 0x3A/255.0, alpha: 1)
    static let textLight  = NSColor(srgbRed: 0xF8/255.0, green: 0xF8/255.0, blue: 0xF8/255.0, alpha: 1)
    static let textMuted  = NSColor(srgbRed: 0x8F/255.0, green: 0x96/255.0, blue: 0xA3/255.0, alpha: 1)
    static let accentBlue = NSColor(srgbRed: 0x00/255.0, green: 0x74/255.0, blue: 0xE0/255.0, alpha: 1)
    static let accentHov  = NSColor(srgbRed: 0x1F/255.0, green: 0x8A/255.0, blue: 0xF0/255.0, alpha: 1)
    static let accentDown = NSColor(srgbRed: 0x44/255.0, green: 0xA4/255.0, blue: 0xFC/255.0, alpha: 1)
    static let dotGreen   = NSColor(srgbRed: 0x35/255.0, green: 0xC4/255.0, blue: 0x7A/255.0, alpha: 1)
    static let dotOrange  = NSColor(srgbRed: 0xE8/255.0, green: 0x94/255.0, blue: 0x3A/255.0, alpha: 1)
    static let dotRed     = NSColor(srgbRed: 0xE0/255.0, green: 0x52/255.0, blue: 0x52/255.0, alpha: 1)
    static let dotGray    = NSColor(srgbRed: 0x5C/255.0, green: 0x64/255.0, blue: 0x70/255.0, alpha: 1)
    static let hintGold   = NSColor(srgbRed: 0xFF/255.0, green: 0xD7/255.0, blue: 0x00/255.0, alpha: 1)
}

private let kAppVersion           = "v1.12.5"
private let kExpectedHelperVer    = "1.12.5"
private let kSockPath             = "/tmp/cnwow-patcher.sock"
// Note: helper's flock lockfile (/var/run/cnwow-patcher.pid) is intentionally NOT unlinked on exit or uninstall
// so concurrent starters always contend on the same inode (macOS clears /var/run on reboot).
private let kLaunchDaemonLabel    = "com.cnwow.patcher.helper"
private let kLaunchDaemonPlist    = "/Library/LaunchDaemons/com.cnwow.patcher.helper.plist"
private let kPrivilegedHelperDir  = "/Library/PrivilegedHelperTools"
private let kPrivilegedHelperPath = "/Library/PrivilegedHelperTools/com.cnwow.patcher.helper"
private let kHideDockKey          = "CNWoWHideDockIcon"
private let kChaosOnKey           = "CNWoWChaosOn"
private let kChaosFixedKey        = "CNWoWChaosFixed"

// MARK: - Custom Views
final class StatusDotView: NSView {
    var color: NSColor = .dotGray {
        didSet { needsDisplay = true }
    }
    override func draw(_ dirtyRect: NSRect) {
        let inset = bounds.insetBy(dx: 1, dy: 1)
        let path = NSBezierPath(ovalIn: inset)
        color.setFill()
        path.fill()
    }
}

final class PrimaryButton: NSButton {
    private var tracking: NSTrackingArea?
    private var isHovered = false
    private var isPressed = false

    override init(frame frameRect: NSRect) {
        super.init(frame: frameRect)
        isBordered = false
        wantsLayer = true
        layer?.cornerRadius = 8
        font = NSFont.systemFont(ofSize: 17, weight: .semibold)
    }
    required init?(coder: NSCoder) { fatalError() }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        if let t = tracking { removeTrackingArea(t) }
        let area = NSTrackingArea(rect: bounds, options: [.mouseEnteredAndExited, .activeAlways], owner: self, userInfo: nil)
        addTrackingArea(area)
        tracking = area
    }

    override func mouseEntered(with event: NSEvent) {
        isHovered = true
        needsDisplay = true
    }

    override func mouseExited(with event: NSEvent) {
        isHovered = false
        isPressed = false
        needsDisplay = true
    }

    override func mouseDown(with event: NSEvent) {
        isPressed = true
        needsDisplay = true
        super.mouseDown(with: event)
        isPressed = false
        needsDisplay = true
    }

    override func draw(_ dirtyRect: NSRect) {
        let bg: NSColor = isPressed ? .accentDown : (isHovered ? .accentHov : .accentBlue)
        let path = NSBezierPath(roundedRect: bounds, xRadius: 8, yRadius: 8)
        bg.setFill()
        path.fill()

        let attrs: [NSAttributedString.Key: Any] = [
            .font: font ?? NSFont.systemFont(ofSize: 17, weight: .semibold),
            .foregroundColor: NSColor.white
        ]
        let str = NSAttributedString(string: title, attributes: attrs)
        let sz = str.size()
        let pt = NSPoint(x: (bounds.width - sz.width) / 2, y: (bounds.height - sz.height) / 2 - 1)
        str.draw(at: pt)
    }
}

final class ChaosCheckbox: NSButton {
    var onRightClick: ((NSEvent) -> Void)?
    override func rightMouseUp(with event: NSEvent) {
        onRightClick?(event)
    }
}

// MARK: - Helper Socket Client
struct HelperState {
    var connected = false
    var readyReceived = false
    var daemonMode = false
    var helperVersion = ""
    var sipOK = false
    var bnetRunning = false
    var gameRunning = false
    var hasForever = false
    var hasRetail = false
    var procCount = 0
    var uncensorState = "idle"
    var foreverState = ""
    var retailState = ""
    var expValue = 11
    var chaosOn = false
    var chaosFixed = 0
    var enabled = true
    var fastGear = false
    var retailPatchState = 0   // 0 = scanning, 1 = patched/verified, 2 = gave up
}

final class HelperClient {
    private var fd: Int32 = -1
    private var readSource: DispatchSourceRead?
    private var buffer = Data()
    private let queue = DispatchQueue(label: "com.cnwow.patcher.ipc")
    private var state = HelperState()

    var onState: ((HelperState) -> Void)?
    var onLog: ((String, Bool) -> Void)?
    var onDisconnect: (() -> Void)?

    var isConnected: Bool {
        queue.sync { fd >= 0 }
    }

    func connect() -> Bool {
        queue.sync { connectLocked() }
    }

    private func connectLocked() -> Bool {
        disconnectLocked(sendQuit: false)
        let s = socket(AF_UNIX, SOCK_STREAM, 0)
        guard s >= 0 else { return false }

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let pathBytes = kSockPath.utf8CString
        guard pathBytes.count <= MemoryLayout.size(ofValue: addr.sun_path) else {
            close(s)
            return false
        }
        withUnsafeMutablePointer(to: &addr.sun_path) { ptr in
            ptr.withMemoryRebound(to: CChar.self, capacity: pathBytes.count) { dst in
                for i in 0..<pathBytes.count { dst[i] = pathBytes[i] }
            }
        }

        let rc = withUnsafePointer(to: &addr) { ptr in
            ptr.withMemoryRebound(to: sockaddr.self, capacity: 1) { sa in
                Darwin.connect(s, sa, socklen_t(MemoryLayout<sockaddr_un>.size))
            }
        }
        if rc != 0 {
            close(s)
            return false
        }

        var nosig: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, socklen_t(MemoryLayout<Int32>.size))
        var rcvbuf: Int32 = 65536
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcvbuf, socklen_t(MemoryLayout<Int32>.size))
        _ = fcntl(s, F_SETFL, O_NONBLOCK)
        fd = s
        buffer.removeAll(keepingCapacity: true)
        state = HelperState()
        state.connected = true

        let src = DispatchSource.makeReadSource(fileDescriptor: s, queue: queue)
        src.setEventHandler { [weak self] in
            self?.handleReadable()
        }
        src.setCancelHandler {
            close(s)
        }
        readSource = src
        src.resume()
        return true
    }

    func sendCommand(_ cmd: String) {
        queue.async { [weak self] in
            guard let self = self, self.fd >= 0 else { return }
            let line = cmd.hasSuffix("\n") ? cmd : (cmd + "\n")
            _ = line.withCString { cstr in
                Darwin.send(self.fd, cstr, strlen(cstr), 0)
            }
        }
    }

    func disconnect(sendQuit: Bool) {
        queue.sync { disconnectLocked(sendQuit: sendQuit) }
    }

    private func disconnectLocked(sendQuit: Bool) {
        if sendQuit && fd >= 0 {
            let q = "QUIT\n"
            _ = q.withCString { Darwin.send(fd, $0, strlen($0), 0) }
        }
        if let src = readSource {
            readSource = nil
            fd = -1
            src.cancel()
        } else if fd >= 0 {
            close(fd)
            fd = -1
        }
        state.connected = false
        state.readyReceived = false
    }

    private func handleReadable() {
        guard fd >= 0 else { return }
        var tmp = [UInt8](repeating: 0, count: 4096)
        while true {
            let n = Darwin.recv(fd, &tmp, tmp.count, 0)
            if n > 0 {
                buffer.append(contentsOf: tmp[0..<n])
            } else if n == 0 {
                handleDrop()
                return
            } else {
                if errno == EAGAIN || errno == EWOULDBLOCK { break }
                handleDrop()
                return
            }
        }
        while let nl = buffer.firstIndex(of: 0x0A) {
            let lineData = buffer.subdata(in: 0..<nl)
            buffer.removeSubrange(0...nl)
            if let line = String(data: lineData, encoding: .utf8) {
                parseLine(line)
            }
        }
    }

    private func handleDrop() {
        let src = readSource
        readSource = nil
        fd = -1
        src?.cancel()
        state.connected = false
        let st = state
        DispatchQueue.main.async { [weak self] in
            self?.onState?(st)
            self?.onDisconnect?()
        }
    }

    private func parseLine(_ line: String) {
        let parts = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
        guard let tag = parts.first else { return }
        if tag == "READY" {
            state.readyReceived = true
            if parts.count >= 4 {
                state.sipOK = (parts[2] == "1")
                state.daemonMode = (parts[3] == "1")
            }
            state.helperVersion = (parts.count >= 5) ? parts[4] : ""
            if parts.count >= 6 { state.enabled = (parts[5] == "1") }
            let st = state
            DispatchQueue.main.async { [weak self] in self?.onState?(st) }
        } else if tag == "LOG" {
            let msg = parts.dropFirst().joined(separator: "\t")
            DispatchQueue.main.async { [weak self] in self?.onLog?(msg, false) }
        } else if tag == "HIST" {
            let msg = parts.dropFirst().joined(separator: "\t")
            DispatchQueue.main.async { [weak self] in self?.onLog?(msg, true) }
        } else if tag == "STATE" {
            state.foreverState = ""
            state.retailState = ""
            for kv in parts.dropFirst() {
                let pair = kv.split(separator: "=", maxSplits: 1).map(String.init)
                guard pair.count == 2 else { continue }
                switch pair[0] {
                case "sip":      state.sipOK = (pair[1] == "1")
                case "bnet":     state.bnetRunning = (pair[1] == "1")
                case "game":     state.gameRunning = (pair[1] == "1")
                case "forever":  state.hasForever = (pair[1] == "1")
                case "retail":   state.hasRetail = (pair[1] == "1")
                case "procs":    state.procCount = Int(pair[1]) ?? 0
                case "uncensor": state.uncensorState = pair[1]
                case "fstate":   state.foreverState = pair[1]
                case "rstate":   state.retailState = pair[1]
                case "exp":      state.expValue = Int(pair[1]) ?? 11
                case "chaos":    state.chaosOn = (pair[1] == "1")
                case "fixed":    state.chaosFixed = Int(pair[1]) ?? 0
                case "enabled":  state.enabled = (pair[1] == "1")
                case "gear":     state.fastGear = (pair[1] == "fast")
                case "rpatch":   state.retailPatchState = Int(pair[1]) ?? 0
                default: break
                }
            }
            let st = state
            DispatchQueue.main.async { [weak self] in self?.onState?(st) }
        }
    }
}

// MARK: - Flavor Info
struct WowInstall {
    let label: String
    let uidArg: String
    let appBundlePath: String
    let execPath: String
}

// MARK: - Main Application Delegate
final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private var mainWindow: NSWindow!
    private var logWindow: NSWindow?
    private var logTextView: NSTextView?
    private var statusItem: NSStatusItem!
    private var statusMenuInfoItem: NSMenuItem!
    private var statusMenuLaunchItem: NSMenuItem!
    private var statusMenuEnableItem: NSMenuItem!
    private var statusMenuHideDockItem: NSMenuItem!
    private var statusMenuDaemonItem: NSMenuItem!

    private let dotSIP = StatusDotView()
    private let lblSIP = NSTextField(labelWithString: "SIP：检测中…")
    private let dotHelper = StatusDotView()
    private let lblHelper = NSTextField(labelWithString: "核心服务：未连接")
    private let btnAuth = NSButton(title: "授权启动", target: nil, action: nil)

    private let dotBnet = StatusDotView()
    private let lblBnet = NSTextField(labelWithString: "战网：检测中…")
    private let flavorPopup = NSPopUpButton(frame: .zero, pullsDown: false)

    private let btnStart = PrimaryButton(frame: .zero)

    private let dotStatus = StatusDotView()
    private let lblStatus = NSTextField(labelWithString: "等待核心服务启动…")
    private let lblSwitch = NSTextField(labelWithString: "反和谐")
    private let swEnable = NSSwitch()

    private let lblHint = NSTextField(labelWithString: "")
    private let chkChaos = ChaosCheckbox(checkboxWithTitle: "混乱模式", target: nil, action: nil)
    private let btnLog = NSButton(title: "日志", target: nil, action: nil)
    private let btnDaemon = NSButton(title: "免密服务", target: nil, action: nil)

    private let client = HelperClient()
    private var latestState = HelperState()
    private var wowInstalls: [WowInstall] = []
    private var logLines: [String] = []
    private var chaosOn = false
    private var chaosFixed = 0
    private var chaosSyncTarget: (on: Bool, fixed: Int)? = nil
    private var cachedLocalSIP: Bool? = nil
    private var probingLocalSIP = false
    private var uncensorEnabled = true
    private var launchingHelper = false
    private var pollTimer: Timer?
    private var keyMonitor: Any?
    private var wordBuf = ""

    private var bundledHelperPath: String {
        let bundled = Bundle.main.bundlePath + "/Contents/Helpers/cnwow-helper"
        if FileManager.default.isExecutableFile(atPath: bundled) { return bundled }
        return "/Applications/CN-WoW Patcher.app/Contents/Helpers/cnwow-helper"
    }

    private var isLaunchDaemonInstalled: Bool {
        FileManager.default.fileExists(atPath: kLaunchDaemonPlist)
    }

    private var isDaemonOutdated: Bool {
        latestState.connected && latestState.readyReceived && latestState.daemonMode &&
        latestState.helperVersion != kExpectedHelperVer
    }

    private var hideDockIcon: Bool {
        get { UserDefaults.standard.bool(forKey: kHideDockKey) }
        set {
            UserDefaults.standard.set(newValue, forKey: kHideDockKey)
            applyDockPolicy()
        }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSApp.appearance = NSAppearance(named: .darkAqua)
        chaosOn = UserDefaults.standard.bool(forKey: kChaosOnKey)
        let savedFixed = UserDefaults.standard.integer(forKey: kChaosFixedKey)
        chaosFixed = (savedFixed >= 0 && savedFixed <= 12) ? savedFixed : 0
        applyDockPolicy()
        detectInstalledClients()
        buildMainWindow()
        buildStatusItem()
        setupKeyEasterEgg()

        client.onState = { [weak self] st in self?.applyState(st) }
        client.onLog = { [weak self] line, isHistory in self?.appendLog(line, isHistory: isHistory) }
        client.onDisconnect = { [weak self] in
            self?.latestState.connected = false
            self?.latestState.readyReceived = false
            self?.chaosSyncTarget = nil
            self?.appendLog("[系统] 与核心服务断开连接")
            self?.refreshLocalIndicators()
        }

        probeLocalSIPOnce()
        refreshLocalIndicators()
        connectOrStartHelper(interactive: true)

        pollTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            guard let self = self else { return }
            if self.client.isConnected {
                self.client.sendCommand("PING")
            } else {
                if self.client.connect() {
                    self.appendLog("[系统] 已重新连接到核心服务")
                    self.sendModeToHelper()
                } else {
                    self.refreshLocalIndicators()
                }
            }
        }
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        showMainWindow()
        return true
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        if sender == mainWindow {
            mainWindow.orderOut(nil)
            return false
        }
        return true
    }

    private func applyDockPolicy() {
        let policy: NSApplication.ActivationPolicy = hideDockIcon ? .accessory : .regular
        NSApp.setActivationPolicy(policy)
        statusMenuHideDockItem?.state = hideDockIcon ? .on : .off
    }

    // MARK: - Build UI
    private func buildMainWindow() {
        let W: CGFloat = 576
        let H: CGFloat = 388
        mainWindow = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: W, height: H),
            styleMask: [.titled, .closable, .miniaturizable],
            backing: .buffered,
            defer: false
        )
        mainWindow.title = "CN-WoW Patcher  \(kAppVersion)  (macOS)"
        mainWindow.titlebarAppearsTransparent = true
        mainWindow.backgroundColor = .bgDark
        mainWindow.isReleasedWhenClosed = false
        mainWindow.delegate = self
        mainWindow.center()

        let root = NSView(frame: NSRect(x: 0, y: 0, width: W, height: H))
        root.wantsLayer = true
        root.layer?.backgroundColor = NSColor.bgDark.cgColor
        mainWindow.contentView = root

        // Top subtitle
        let topLbl = NSTextField(labelWithString: "保持本程序运行，从战网或点击下方按钮启动游戏")
        topLbl.font = NSFont.systemFont(ofSize: 13)
        topLbl.textColor = .textMuted
        topLbl.alignment = .center
        topLbl.frame = NSRect(x: 20, y: H - 36, width: W - 40, height: 20)
        root.addSubview(topLbl)

        // Status Card
        let card = NSView(frame: NSRect(x: 24, y: H - 136, width: W - 48, height: 88))
        card.wantsLayer = true
        card.layer?.backgroundColor = NSColor.panelDark.cgColor
        card.layer?.cornerRadius = 10
        card.layer?.borderColor = NSColor.borderDark.cgColor
        card.layer?.borderWidth = 1
        root.addSubview(card)

        // Row 1: SIP & Helper
        dotSIP.frame = NSRect(x: 16, y: 56, width: 12, height: 12)
        lblSIP.font = NSFont.systemFont(ofSize: 13, weight: .medium)
        lblSIP.textColor = .textLight
        lblSIP.frame = NSRect(x: 34, y: 53, width: 190, height: 18)
        card.addSubview(dotSIP)
        card.addSubview(lblSIP)

        dotHelper.frame = NSRect(x: 236, y: 56, width: 12, height: 12)
        lblHelper.font = NSFont.systemFont(ofSize: 13, weight: .medium)
        lblHelper.textColor = .textLight
        lblHelper.frame = NSRect(x: 254, y: 53, width: 180, height: 18)
        card.addSubview(dotHelper)
        card.addSubview(lblHelper)

        btnAuth.bezelStyle = .rounded
        btnAuth.controlSize = .small
        btnAuth.target = self
        btnAuth.action = #selector(onAuthClicked)
        btnAuth.frame = NSRect(x: card.bounds.width - 88, y: 50, width: 76, height: 24)
        card.addSubview(btnAuth)

        // Divider inside card
        let div = NSView(frame: NSRect(x: 14, y: 43, width: card.bounds.width - 28, height: 1))
        div.wantsLayer = true
        div.layer?.backgroundColor = NSColor.borderDark.cgColor
        card.addSubview(div)

        // Row 2: Battle.net & Client selector
        dotBnet.frame = NSRect(x: 16, y: 15, width: 12, height: 12)
        lblBnet.font = NSFont.systemFont(ofSize: 13, weight: .medium)
        lblBnet.textColor = .textLight
        lblBnet.frame = NSRect(x: 34, y: 12, width: 190, height: 18)
        card.addSubview(dotBnet)
        card.addSubview(lblBnet)

        let cliLbl = NSTextField(labelWithString: "客户端：")
        cliLbl.font = NSFont.systemFont(ofSize: 13)
        cliLbl.textColor = .textMuted
        cliLbl.frame = NSRect(x: 236, y: 12, width: 54, height: 18)
        card.addSubview(cliLbl)

        flavorPopup.frame = NSRect(x: 290, y: 8, width: card.bounds.width - 302, height: 25)
        flavorPopup.controlSize = .small
        flavorPopup.target = self
        flavorPopup.action = #selector(onFlavorChanged)
        populateFlavorPopup()
        card.addSubview(flavorPopup)

        // Big Start Game button
        btnStart.title = "▶   进入游戏"
        btnStart.frame = NSRect(x: 24, y: H - 210, width: W - 48, height: 54)
        btnStart.target = self
        btnStart.action = #selector(onLaunchGame)
        root.addSubview(btnStart)

        // Live Patch Status box + native Anti-Censorship toggle switch
        let statusCard = NSView(frame: NSRect(x: 24, y: H - 282, width: W - 48, height: 56))
        statusCard.wantsLayer = true
        statusCard.layer?.backgroundColor = NSColor.panelDark.cgColor
        statusCard.layer?.cornerRadius = 10
        statusCard.layer?.borderColor = NSColor.borderDark.cgColor
        statusCard.layer?.borderWidth = 1
        root.addSubview(statusCard)

        dotStatus.frame = NSRect(x: 16, y: 22, width: 13, height: 13)
        lblStatus.font = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
        lblStatus.textColor = .textLight
        lblStatus.lineBreakMode = .byTruncatingTail
        lblStatus.frame = NSRect(x: 38, y: 18, width: statusCard.bounds.width - 148, height: 22)
        statusCard.addSubview(dotStatus)
        statusCard.addSubview(lblStatus)

        lblSwitch.font = NSFont.systemFont(ofSize: 12.5, weight: .medium)
        lblSwitch.textColor = .textMuted
        lblSwitch.alignment = .right
        lblSwitch.frame = NSRect(x: statusCard.bounds.width - 108, y: 19, width: 50, height: 18)
        statusCard.addSubview(lblSwitch)

        swEnable.state = .on
        swEnable.controlSize = .small
        swEnable.target = self
        swEnable.action = #selector(onSwitchEnableChanged)
        swEnable.toolTip = "一键暂停或启用反和谐（无需卸载后台服务）"
        swEnable.frame = NSRect(x: statusCard.bounds.width - 52, y: 17, width: 38, height: 22)
        statusCard.addSubview(swEnable)

        // Hint line
        lblHint.font = NSFont.systemFont(ofSize: 12.5)
        lblHint.textColor = .dotOrange
        lblHint.frame = NSRect(x: 26, y: 58, width: W - 52, height: 20)
        root.addSubview(lblHint)

        // Bottom controls
        chkChaos.font = NSFont.systemFont(ofSize: 13)
        chkChaos.contentTintColor = .textLight
        chkChaos.state = chaosOn ? .on : .off
        chkChaos.target = self
        chkChaos.action = #selector(onChaosToggled)
        chkChaos.toolTip = "仅正式服 (_retail_) 生效：右键可固定 1.0~12.0 载入界面"
        chkChaos.frame = NSRect(x: 24, y: 20, width: 130, height: 22)
        chkChaos.onRightClick = { [weak self] ev in self?.showChaosMenu(event: ev) }
        updateChaosLabel()
        root.addSubview(chkChaos)

        btnDaemon.bezelStyle = .rounded
        btnDaemon.target = self
        btnDaemon.action = #selector(onToggleDaemon)
        btnDaemon.frame = NSRect(x: W - 216, y: 16, width: 112, height: 28)
        root.addSubview(btnDaemon)

        btnLog.bezelStyle = .rounded
        btnLog.target = self
        btnLog.action = #selector(onOpenLogWindow)
        btnLog.frame = NSRect(x: W - 96, y: 16, width: 72, height: 28)
        root.addSubview(btnLog)

        updateDaemonButtonTitle()
        if !hideDockIcon {
            NSApp.activate(ignoringOtherApps: true)
            mainWindow.makeKeyAndOrderFront(nil)
        }
    }

    private func buildStatusItem() {
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        if let btn = statusItem.button {
            btn.image = makeTrayImage(mode: .ready)
            btn.toolTip = "CN-WoW Patcher \(kAppVersion)"
        }
        let menu = NSMenu()
        statusMenuInfoItem = NSMenuItem(title: "CN-WoW Patcher · 等待启动", action: nil, keyEquivalent: "")
        statusMenuInfoItem.isEnabled = false
        menu.addItem(statusMenuInfoItem)
        menu.addItem(.separator())

        statusMenuLaunchItem = NSMenuItem(title: "▶ 进入游戏", action: #selector(onLaunchGame), keyEquivalent: "")
        statusMenuLaunchItem.target = self
        menu.addItem(statusMenuLaunchItem)

        statusMenuEnableItem = NSMenuItem(title: "启用反和谐", action: #selector(onMenuToggleEnable), keyEquivalent: "")
        statusMenuEnableItem.target = self
        statusMenuEnableItem.state = .on
        menu.addItem(statusMenuEnableItem)

        menu.addItem(.separator())
        let showItem = NSMenuItem(title: "显示主窗口", action: #selector(showMainWindow), keyEquivalent: "")
        showItem.target = self
        menu.addItem(showItem)

        let logItem = NSMenuItem(title: "查看运行日志", action: #selector(onOpenLogWindow), keyEquivalent: "l")
        logItem.target = self
        menu.addItem(logItem)

        menu.addItem(.separator())
        statusMenuHideDockItem = NSMenuItem(title: "隐藏 Dock 图标（仅菜单栏运行）", action: #selector(onToggleHideDock), keyEquivalent: "")
        statusMenuHideDockItem.target = self
        statusMenuHideDockItem.state = hideDockIcon ? .on : .off
        menu.addItem(statusMenuHideDockItem)

        statusMenuDaemonItem = NSMenuItem(title: "安装免密后台服务", action: #selector(onToggleDaemon), keyEquivalent: "")
        statusMenuDaemonItem.target = self
        menu.addItem(statusMenuDaemonItem)

        menu.addItem(.separator())
        let quitItem = NSMenuItem(title: "彻底退出", action: #selector(onQuitApp), keyEquivalent: "q")
        quitItem.target = self
        menu.addItem(quitItem)

        statusItem.menu = menu
        updateDaemonButtonTitle()
        updateLaunchMenuTitle()
    }

    private enum TrayMode { case ready, active, paused }

    private func makeTrayImage(mode: TrayMode) -> NSImage {
        let sz = NSSize(width: 18, height: 18)
        let img = NSImage(size: sz)
        img.lockFocus()
        let rect = NSRect(x: 1, y: 1, width: 16, height: 16)
        let path = NSBezierPath(roundedRect: rect, xRadius: 4, yRadius: 4)
        switch mode {
        case .active: NSColor.dotGreen.setFill()
        case .ready:  NSColor.accentBlue.setFill()
        case .paused: NSColor.dotGray.setFill()
        }
        path.fill()
        let attrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 10.5, weight: .bold),
            .foregroundColor: NSColor.white
        ]
        let s = NSAttributedString(string: "12", attributes: attrs)
        let tsz = s.size()
        s.draw(at: NSPoint(x: (sz.width - tsz.width) / 2, y: (sz.height - tsz.height) / 2))
        img.unlockFocus()
        img.isTemplate = false
        return img
    }

    private func setupKeyEasterEgg() {
        keyMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self] ev in
            guard let self = self, let chars = ev.charactersIgnoringModifiers?.lowercased(), !chars.isEmpty else { return ev }
            for ch in chars where ch.isLetter {
                self.wordBuf.append(ch)
                if self.wordBuf.count > 13 { self.wordBuf.removeFirst(self.wordBuf.count - 13) }
                if self.wordBuf == "whosyourdaddy" {
                    self.wordBuf = ""
                    self.appendLog("秘籍生效！Log 模式开启")
                    self.onOpenLogWindow()
                }
            }
            return ev
        }
    }

    // MARK: - macOS-Native Multi-Drive / Multi-Flavor Client Auto-Discovery
    private func readFlavorUID(near bundlePath: String) -> String {
        let parentDir = URL(fileURLWithPath: bundlePath).deletingLastPathComponent()
        let flavorInfo = parentDir.appendingPathComponent(".flavor.info")
        if let content = try? String(contentsOf: flavorInfo, encoding: .utf8) {
            let lines = content.components(separatedBy: .newlines).map { $0.trimmingCharacters(in: .whitespaces) }.filter { !$0.isEmpty }
            if lines.count >= 2 { return lines[1] }
        }
        let dirName = parentDir.lastPathComponent
        switch dirName {
        case "_forever_":       return "wowf"
        case "_retail_":        return "wow"
        case "_classic_":       return "wow_classic"
        case "_classic_era_":   return "wow_classic_era"
        case "_classic_titan_": return "wow_classic_titan"
        case "_anniversary_":   return "wow_anniversary"
        default:                return "wow"
        }
    }

    private func formatFlavorLabel(bundlePath: String) -> String {
        let parentDir = URL(fileURLWithPath: bundlePath).deletingLastPathComponent()
        let dirName = parentDir.lastPathComponent
        let baseLabel: String
        switch dirName {
        case "_forever_":       baseLabel = "魔兽 Forever (_forever_)"
        case "_retail_":        baseLabel = "正式服 (_retail_)"
        case "_classic_":       baseLabel = "怀旧服 (_classic_)"
        case "_classic_era_":   baseLabel = "经典旧世 (_classic_era_)"
        case "_classic_titan_": baseLabel = "泰坦重铸 (_classic_titan_)"
        case "_anniversary_":   baseLabel = "周年服 (_anniversary_)"
        default:                baseLabel = "魔兽世界 (\(dirName))"
        }
        if bundlePath.hasPrefix("/Volumes/") {
            let comps = bundlePath.split(separator: "/")
            if comps.count >= 2 {
                return "\(baseLabel) [\(comps[1])]"
            }
        }
        return baseLabel
    }

    private func discoverWowRootsFromBattleNetConfig() -> [String] {
        var roots: [String] = []
        let cfgPath = NSHomeDirectory() + "/Library/Application Support/Battle.net/Battle.net.config"
        guard let data = FileManager.default.contents(atPath: cfgPath),
              let text = String(data: data, encoding: .utf8) else { return roots }
        // Extract any JSON string paths containing "World of Warcraft"
        let pattern = "\"([^\"]*World of Warcraft[^\"]*)\""
        if let regex = try? NSRegularExpression(pattern: pattern) {
            let ns = text as NSString
            for m in regex.matches(in: text, range: NSRange(location: 0, length: ns.length)) {
                let raw = ns.substring(with: m.range(at: 1)).replacingOccurrences(of: "\\/", with: "/")
                if raw.hasPrefix("/") { roots.append(raw) }
            }
        }
        return roots
    }

    private func detectInstalledClients() {
        var bundlePaths: [String] = []
        var seen = Set<String>()

        func considerBundle(_ path: String) {
            let std = URL(fileURLWithPath: path).standardizedFileURL.path
            guard !seen.contains(std) else { return }
            let exec = std + "/Contents/MacOS/World of Warcraft"
            if FileManager.default.isExecutableFile(atPath: exec) {
                seen.insert(std)
                bundlePaths.append(std)
            }
        }

        // 1. macOS LaunchServices (auto-discovers external SSDs & custom install paths!)
        for url in NSWorkspace.shared.urlsForApplications(withBundleIdentifier: "com.blizzard.worldofwarcraft") {
            considerBundle(url.path)
        }

        // 2. Standard /Applications + Battle.net.config + /Applications/<subdir> roots
        var searchRoots = ["/Applications/World of Warcraft"]
        searchRoots.append(contentsOf: discoverWowRootsFromBattleNetConfig())
        if let subs = try? FileManager.default.contentsOfDirectory(atPath: "/Applications") {
            for sub in subs.sorted() where !sub.hasPrefix(".") && !sub.hasSuffix(".app") {
                let subPath = "/Applications/\(sub)"
                var isDir: ObjCBool = false
                if FileManager.default.fileExists(atPath: subPath, isDirectory: &isDir), isDir.boolValue {
                    searchRoots.append(subPath + "/World of Warcraft")
                    searchRoots.append(subPath)
                }
            }
        }
        let subdirs = ["_forever_", "_retail_"]
        for root in searchRoots {
            for sub in subdirs {
                considerBundle("\(root)/\(sub)/World of Warcraft.app")
            }
            considerBundle("\(root)/World of Warcraft.app")
        }

        // Sort with _forever_ and _retail_ prioritized
        let priority: (String) -> Int = { p in
            if p.contains("/_forever_/") { return 0 }
            if p.contains("/_retail_/")  { return 1 }
            return 2
        }
        bundlePaths.sort { (a, b) in
            let pa = priority(a), pb = priority(b)
            return pa != pb ? (pa < pb) : (a < b)
        }

        wowInstalls = bundlePaths.map { bp in
            WowInstall(
                label: formatFlavorLabel(bundlePath: bp),
                uidArg: readFlavorUID(near: bp),
                appBundlePath: bp,
                execPath: bp + "/Contents/MacOS/World of Warcraft"
            )
        }
    }

    private func populateFlavorPopup() {
        let prev = flavorPopup.titleOfSelectedItem
        flavorPopup.removeAllItems()
        if wowInstalls.isEmpty {
            flavorPopup.addItem(withTitle: "未检测到客户端")
            flavorPopup.isEnabled = false
        } else {
            for item in wowInstalls { flavorPopup.addItem(withTitle: item.label) }
            flavorPopup.isEnabled = true
            if let prev = prev, flavorPopup.itemTitles.contains(prev) {
                flavorPopup.selectItem(withTitle: prev)
            }
        }
        updateLaunchMenuTitle()
    }

    private func updateLaunchMenuTitle() {
        guard let item = statusMenuLaunchItem else { return }
        if wowInstalls.isEmpty {
            item.title = "▶ 进入游戏（未检测到客户端）"
        } else {
            let idx = max(0, min(flavorPopup.indexOfSelectedItem, wowInstalls.count - 1))
            item.title = "▶ 进入游戏（\(wowInstalls[idx].label)）"
        }
    }

    private func probeLocalSIPOnce() {
        guard cachedLocalSIP == nil, !probingLocalSIP else { return }
        probingLocalSIP = true
        DispatchQueue.global(qos: .utility).async { [weak self] in
            let p = Process()
            p.executableURL = URL(fileURLWithPath: "/usr/bin/csrutil")
            p.arguments = ["status"]
            let pipe = Pipe()
            p.standardOutput = pipe
            p.standardError = pipe
            var ok = false
            do {
                try p.run()
                p.waitUntilExit()
                let data = pipe.fileHandleForReading.readDataToEndOfFile()
                let text = String(data: data, encoding: .utf8) ?? ""
                ok = text.contains("Debugging Restrictions: disabled") || text.contains("status: disabled")
            } catch {
                ok = false
            }
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.probingLocalSIP = false
                self.cachedLocalSIP = ok
                if !self.client.isConnected {
                    self.refreshLocalIndicators()
                }
            }
        }
    }

    private func isBattleNetRunningLocally() -> Bool {
        NSWorkspace.shared.runningApplications.contains {
            $0.bundleIdentifier == "net.battle.app" || $0.localizedName == "Battle.net"
        }
    }

    private func refreshLocalIndicators() {
        if client.isConnected { return }
        if let sipOK = cachedLocalSIP {
            dotSIP.color = sipOK ? .dotGreen : .dotRed
            lblSIP.stringValue = sipOK ? "SIP 调试：已放行" : "SIP 调试：未放行"
            lblStatus.stringValue = sipOK ? "请点击右上角「授权启动」激活反和谐引擎" : "请先在恢复模式执行 csrutil enable --without debug"
        } else {
            dotSIP.color = .dotGray
            lblSIP.stringValue = "SIP：检测中…"
            lblStatus.stringValue = "正在检测系统环境…"
            probeLocalSIPOnce()
        }

        dotHelper.color = .dotOrange
        lblHelper.stringValue = "核心服务：未授权"
        btnAuth.isHidden = false

        let bnet = isBattleNetRunningLocally()
        dotBnet.color = bnet ? .dotGreen : .dotGray
        lblBnet.stringValue = bnet ? "战网：运行中" : "战网：未运行"

        dotStatus.color = .dotOrange
        lblHint.stringValue = bnet ? "多开/重开自动独立处理" : "⚠ 战网未运行，仅可查看登录界面"
        lblHint.textColor = bnet ? .hintGold : .dotOrange
        statusItem.button?.image = makeTrayImage(mode: .ready)
        statusMenuInfoItem.title = "CN-WoW Patcher · 未授权"
    }

    private func saveChaosPrefs() {
        UserDefaults.standard.set(chaosOn, forKey: kChaosOnKey)
        UserDefaults.standard.set(chaosFixed, forKey: kChaosFixedKey)
    }

    private func sendModeToHelper() {
        saveChaosPrefs()
        chaosSyncTarget = (chaosOn, chaosFixed)
        client.sendCommand("MODE\t\(chaosOn ? 1 : 0)\t\(chaosFixed)")
    }

    private func applyState(_ st: HelperState) {
        latestState = st
        cachedLocalSIP = st.sipOK
        uncensorEnabled = st.enabled
        swEnable.state = st.enabled ? .on : .off
        statusMenuEnableItem?.state = st.enabled ? .on : .off
        lblSwitch.stringValue = st.enabled ? "反和谐" : "已暂停"
        lblSwitch.textColor = st.enabled ? .dotGreen : .dotOrange

        // Sync Chaos Mode UI cleanly without flickering on stale in-flight STATE packets
        if let target = chaosSyncTarget {
            if st.chaosOn == target.on && st.chaosFixed == target.fixed {
                chaosSyncTarget = nil
            }
        } else if st.readyReceived {
            if chaosOn != st.chaosOn || chaosFixed != st.chaosFixed {
                chaosOn = st.chaosOn
                chaosFixed = st.chaosFixed
                chkChaos.state = chaosOn ? .on : .off
                updateChaosLabel()
                saveChaosPrefs()
            }
        }

        dotSIP.color = st.sipOK ? .dotGreen : .dotRed
        lblSIP.stringValue = st.sipOK ? "SIP 调试：已放行" : "SIP 调试：未放行"

        dotHelper.color = st.connected ? (isDaemonOutdated ? .dotOrange : .dotGreen) : .dotOrange
        if !st.connected {
            lblHelper.stringValue = "核心服务：未连接"
        } else if isDaemonOutdated {
            let verLabel = st.helperVersion.isEmpty ? "旧版" : st.helperVersion
            lblHelper.stringValue = "后台服务待更新 (\(verLabel))"
        } else if st.daemonMode {
            lblHelper.stringValue = st.fastGear ? "后台常驻 · 待命" : "后台常驻 · 省电"
        } else {
            lblHelper.stringValue = "核心服务：运行中"
        }
        btnAuth.isHidden = st.connected

        dotBnet.color = st.bnetRunning ? .dotGreen : .dotGray
        lblBnet.stringValue = st.bnetRunning ? "战网：运行中" : "战网：未运行"
        lblHint.stringValue = st.bnetRunning
            ? "多开/重开自动独立处理 · 战网未开时自动进入低功耗省电待机"
            : "⚠ 战网未运行，仅可查看登录界面（后台已进入低功耗省电待机）"
        lblHint.textColor = st.bnetRunning ? .hintGold : .dotOrange

        var statusText = st.enabled ? "等待游戏启动…" : "反和谐已暂停（新开游戏将保持原版）"
        var color = st.enabled ? NSColor.dotGray : NSColor.dotOrange
        var trayMode: TrayMode = st.enabled ? .ready : .paused
        var allVerified = false

        if !st.connected {
            statusText = "核心服务未连接，请点击「授权启动」"
            color = .dotOrange
            trayMode = .paused
        } else if !st.sipOK {
            statusText = "SIP 调试限制未放行，无法读写游戏内存"
            color = .dotRed
            trayMode = .paused
        } else if st.gameRunning {
            let fState = st.foreverState.isEmpty ? st.uncensorState : st.foreverState
            let rState = st.retailState.isEmpty ? st.uncensorState : st.retailState
            let retailSuffix: String
            let retailCompact: String
            switch st.retailPatchState {
            case 1:
                retailSuffix = st.chaosOn
                    ? "混乱模式 → \(st.expValue + 1).0"
                    : "载入界面 → \(st.expValue + 1).0"
                retailCompact = st.chaosOn ? "混乱→\(st.expValue + 1).0" : "\(st.expValue + 1).0"
            case 2:
                retailSuffix = "载入界面未匹配"
                retailCompact = "界面未匹配"
            default:
                retailSuffix = "载入界面扫描中…"
                retailCompact = "界面扫描中"
            }

            if st.hasForever && st.hasRetail && fState != rState {
                func shortBadge(_ s: String, isRetail: Bool) -> String {
                    switch s {
                    case "active":       return isRetail ? "已生效(\(retailCompact))" : "已验证"
                    case "locked":       return "已锁定(未验证)"
                    case "pinning":      return "锁定中…"
                    case "calibrating":  return "校准中…"
                    case "need_restart": return "需重启"
                    case "failed":       return "未命中"
                    case "paused":       return "已暂停"
                    case "non_cn":       return "外服跳过"
                    default:             return "运行中"
                    }
                }
                statusText = "无限服：\(shortBadge(fState, isRetail: false)) · 正式服：\(shortBadge(rState, isRetail: true))"
                if fState == "failed" || rState == "failed" {
                    color = .dotRed
                    trayMode = .ready
                } else if (fState == "active" || fState == "non_cn") && (rState == "active" || rState == "non_cn") {
                    color = .dotGreen
                    trayMode = .active
                } else {
                    color = .dotOrange
                    trayMode = .ready
                }
            } else {
                let effState = st.hasForever ? fState : (st.hasRetail ? rState : st.uncensorState)
                switch effState {
                case "paused":
                    statusText = "游戏运行中（反和谐已暂停，保持原版）"
                    color = .dotOrange
                    trayMode = .paused
                case "calibrating":
                    statusText = "发现新版本，正在自动校准反和谐偏移…"
                    color = .dotOrange
                case "pinning":
                    statusText = "已捕获游戏启动 · 共享内存直写锁定中…"
                    color = .dotOrange
                case "need_restart":
                    statusText = "请重启一次游戏（反和谐需在游戏启动前开启）"
                    color = .dotOrange
                case "failed":
                    statusText = "反和谐未命中，请重启游戏重试（查看日志）"
                    color = .dotRed
                case "non_cn":
                    trayMode = .active
                    color = .dotGreen
                    statusText = "非国服客户端（无需处理，已自动跳过）"
                case "active", "locked":
                    let isVerified = (effState == "active")
                    allVerified = isVerified
                    trayMode = isVerified ? .active : .ready
                    color = isVerified ? .dotGreen : .dotOrange
                    if isVerified {
                        if st.hasRetail && st.hasForever {
                            statusText = "已生效 · 魔兽 Forever + 正式服 (\(retailSuffix))"
                        } else if st.hasRetail {
                            statusText = "已生效 · 正式服反和谐 + \(retailSuffix)"
                        } else {
                            statusText = "已生效 · 反和谐已验证 (overrideArchive = 0)"
                        }
                    } else {
                        if st.hasRetail && st.hasForever {
                            statusText = "已锁定（未读回 CVar） · Forever + 正式服 (\(retailSuffix))"
                        } else if st.hasRetail {
                            statusText = "已锁定（未读回 CVar） · 正式服 + \(retailSuffix)"
                        } else {
                            statusText = "已锁定 · 默认值已写入（未读回 CVar 验证）"
                        }
                    }
                default:
                    statusText = "检测到运行中游戏 (\(st.procCount) 个进程)"
                    color = .dotOrange
                }
            }
        }

        lblStatus.stringValue = statusText
        lblStatus.toolTip = statusText
        dotStatus.color = color
        statusItem.button?.image = makeTrayImage(mode: trayMode)
        statusMenuInfoItem.title = allVerified ? "已生效 · 反和谐运行中" : "CN-WoW Patcher · \(statusText)"
        updateDaemonButtonTitle()
        updateLaunchMenuTitle()
    }

    private func shellSingleQuote(_ s: String) -> String {
        return "'" + s.replacingOccurrences(of: "'", with: "'\\''") + "'"
    }

    // MARK: - Privileged Helper Launch & LaunchDaemon (Fixed /Library/PrivilegedHelperTools Path)
    private func connectOrStartHelper(interactive: Bool) {
        if client.connect() {
            appendLog("[系统] 已连接到核心服务")
            sendModeToHelper()
            return
        }
        guard interactive, !launchingHelper else { return }
        launchingHelper = true

        let bin = bundledHelperPath
        guard FileManager.default.isExecutableFile(atPath: bin) else {
            launchingHelper = false
            appendLog("[错误] 找不到核心组件: \(bin)")
            return
        }

        let uid = getuid()
        let pid = ProcessInfo.processInfo.processIdentifier
        let cmd = "\(shellSingleQuote(bin)) --uid \(uid) --parent-pid \(pid) >/dev/null 2>&1 &"
        let escaped = cmd.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
        let script = "do shell script \"\(escaped)\" with administrator privileges"

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
            proc.arguments = ["-e", script]
            let errPipe = Pipe()
            proc.standardError = errPipe
            do {
                try proc.run()
                proc.waitUntilExit()
            } catch {
                DispatchQueue.main.async {
                    self?.launchingHelper = false
                    self?.appendLog("[错误] 拉起授权失败: \(error.localizedDescription)")
                }
                return
            }

            if proc.terminationStatus != 0 {
                let msg = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                DispatchQueue.main.async {
                    self?.launchingHelper = false
                    self?.appendLog("[提示] 未完成管理员授权: \(msg.trimmingCharacters(in: .whitespacesAndNewlines))")
                    self?.refreshLocalIndicators()
                }
                return
            }

            var connected = false
            for _ in 0..<30 {
                if self?.client.connect() == true {
                    connected = true
                    break
                }
                usleep(100_000)
            }
            DispatchQueue.main.async {
                self?.launchingHelper = false
                if connected {
                    self?.appendLog("[系统] 核心服务已启动并连接成功")
                    self?.sendModeToHelper()
                } else {
                    self?.appendLog("[错误] 核心服务启动超时，请检查日志")
                    self?.refreshLocalIndicators()
                }
            }
        }
    }

    private func updateDaemonButtonTitle() {
        if isDaemonOutdated {
            btnDaemon.title = "更新后台服务"
            statusMenuDaemonItem?.title = "更新免密后台服务到 \(kAppVersion)"
            return
        }
        let installed = isLaunchDaemonInstalled
        btnDaemon.title = installed ? "卸载免密服务" : "安装免密服务"
        statusMenuDaemonItem?.title = installed ? "卸载免密后台服务" : "安装免密后台服务（下次免输密码）"
    }

    @objc private func onToggleDaemon() {
        let stopHelpersSnippet = """
        launchctl bootout system/\(kLaunchDaemonLabel) 2>/dev/null || true; \
        i=0; \
        while [ $i -lt 20 ]; do \
            if ! launchctl print system/\(kLaunchDaemonLabel) >/dev/null 2>&1 \
                && ! pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
                && ! pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then break; fi; \
            if [ $i -eq 4 ]; then \
                launchctl bootout system/\(kLaunchDaemonLabel) 2>/dev/null || true; \
                pkill -u 0 -x com.cnwow.patcher.helper 2>/dev/null || true; \
                pkill -u 0 -x cnwow-helper 2>/dev/null || true; \
            fi; \
            sleep 0.1; \
            i=$((i + 1)); \
        done; \
        if launchctl print system/\(kLaunchDaemonLabel) >/dev/null 2>&1 \
            || pgrep -u 0 -x com.cnwow.patcher.helper >/dev/null 2>&1 \
            || pgrep -u 0 -x cnwow-helper >/dev/null 2>&1; then \
            echo "旧后台服务未能停止，已中止操作" >&2; exit 1; \
        fi
        """
        if isLaunchDaemonInstalled && !isDaemonOutdated {
            let cmd = """
            \(stopHelpersSnippet); \
            rm -f '\(kLaunchDaemonPlist)' '\(kPrivilegedHelperPath)' '\(kSockPath)'; \
            if [ ! -L '/tmp/cnwow-patcher.pid' ] && [ -f '/tmp/cnwow-patcher.pid' ] && [ -O '/tmp/cnwow-patcher.pid' ]; then rm -f '/tmp/cnwow-patcher.pid'; fi
            """
            runAdminScript(cmd) { [weak self] ok, err in
                if ok {
                    self?.appendLog("[系统] 已彻底卸载免密后台服务及特权助手文件")
                    self?.client.disconnect(sendQuit: false)
                    self?.updateDaemonButtonTitle()
                    self?.refreshLocalIndicators()
                } else if !err.isEmpty {
                    self?.appendLog("[错误] 卸载失败: \(err)")
                }
            }
        } else {
            let srcBin = bundledHelperPath
            let plist = """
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
            </dict>
            </plist>
            """
            let tmp = (NSTemporaryDirectory() as NSString)
                .appendingPathComponent("cnwow-daemon-\(UUID().uuidString).plist")
            do {
                try plist.write(toFile: tmp, atomically: true, encoding: .utf8)
            } catch {
                appendLog("[错误] 无法写入临时配置文件: \(error.localizedDescription)")
                return
            }
            let qSrcBin = shellSingleQuote(srcBin)
            let qDstDir = shellSingleQuote(kPrivilegedHelperDir)
            let qDstBin = shellSingleQuote(kPrivilegedHelperPath)
            let qTmp    = shellSingleQuote(tmp)
            let qPlist  = shellSingleQuote(kLaunchDaemonPlist)
            let cmd = """
            \(stopHelpersSnippet); \
            mkdir -p \(qDstDir); \
            cp \(qSrcBin) \(qDstBin); \
            chown root:wheel \(qDstBin); \
            chmod 755 \(qDstBin); \
            codesign --force --sign - \(qDstBin) 2>/dev/null || true; \
            cp \(qTmp) \(qPlist); \
            chown root:wheel \(qPlist); \
            chmod 644 \(qPlist); \
            rm -f \(qTmp); \
            launchctl bootstrap system \(qPlist)
            """
            runAdminScript(cmd) { [weak self] ok, err in
                if ok {
                    self?.appendLog("[系统] 免密后台服务已安装至 \(kPrivilegedHelperPath)，移动 App 位置不影响运行")
                    self?.updateDaemonButtonTitle()
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
                        if self?.client.connect() == true {
                            self?.sendModeToHelper()
                        }
                    }
                } else {
                    try? FileManager.default.removeItem(atPath: tmp)
                    if !err.isEmpty {
                        self?.appendLog("[错误] 安装免密服务失败: \(err)")
                    }
                }
            }
        }
    }

    private func runAdminScript(_ shellCmd: String, completion: @escaping (Bool, String) -> Void) {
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

    // MARK: - Actions
    @objc private func onAuthClicked() {
        connectOrStartHelper(interactive: true)
    }

    @objc private func onFlavorChanged() {
        updateLaunchMenuTitle()
    }

    @objc private func onSwitchEnableChanged() {
        let en = (swEnable.state == .on)
        uncensorEnabled = en
        client.sendCommand("ENABLED\t\(en ? 1 : 0)")
    }

    @objc private func onMenuToggleEnable() {
        let next = !uncensorEnabled
        uncensorEnabled = next
        swEnable.state = next ? .on : .off
        client.sendCommand("ENABLED\t\(next ? 1 : 0)")
    }

    @objc private func onToggleHideDock() {
        hideDockIcon = !hideDockIcon
        if hideDockIcon {
            appendLog("[界面] 已切换为「仅菜单栏运行」，随时可点击顶部 12 图标呼出窗口")
        } else {
            appendLog("[界面] 已恢复 Dock 图标显示")
            showMainWindow()
        }
    }

    @objc private func onLaunchGame() {
        detectInstalledClients()
        populateFlavorPopup()
        guard !wowInstalls.isEmpty else {
            let alert = NSAlert()
            alert.messageText = "未找到魔兽世界客户端"
            alert.informativeText = "未通过系统及战网配置检测到已安装的魔兽世界客户端。您也可以直接从战网点击「进入游戏」，本程序会在后台自动生效。"
            alert.runModal()
            return
        }
        let idx = max(0, min(flavorPopup.indexOfSelectedItem, wowInstalls.count - 1))
        let chosen = wowInstalls[idx]

        if !client.isConnected {
            let alert = NSAlert()
            alert.messageText = "核心服务尚未授权启动"
            alert.informativeText = "请先点击右上角「授权启动」后再启动游戏，否则反和谐不会在本次启动中生效。"
            alert.addButton(withTitle: "立即授权")
            alert.addButton(withTitle: "取消")
            if alert.runModal() == .alertFirstButtonReturn {
                connectOrStartHelper(interactive: true)
            }
            return
        }

        // Wake helper into 15ms fast gear BEFORE launching WoW (handles case when Battle.net is closed)
        client.sendCommand("WAKE")

        let appURL = URL(fileURLWithPath: chosen.appBundlePath)
        let config = NSWorkspace.OpenConfiguration()
        config.createsNewApplicationInstance = true
        config.activates = true
        let bnet = latestState.bnetRunning || isBattleNetRunningLocally()
        if bnet {
            config.arguments = ["-launcherlogin", "-uid", chosen.uidArg]
        }
        NSWorkspace.shared.openApplication(at: appURL, configuration: config) { [weak self] runningApp, error in
            DispatchQueue.main.async {
                if let error = error {
                    self?.appendLog("[错误] 启动游戏失败: \(error.localizedDescription)")
                } else if let app = runningApp {
                    self?.appendLog("[启动] 已启动 \(chosen.label) (PID \(app.processIdentifier))")
                }
            }
        }
    }

    @objc private func onChaosToggled() {
        chaosOn = (chkChaos.state == .on)
        updateChaosLabel()
        sendModeToHelper()
    }

    private func updateChaosLabel() {
        if chaosOn && chaosFixed >= 1 && chaosFixed <= 12 {
            chkChaos.title = "混乱: \(chaosFixed).0"
        } else {
            chkChaos.title = "混乱模式"
        }
    }

    private func showChaosMenu(event: NSEvent) {
        let menu = NSMenu()
        let randItem = NSMenuItem(title: "混乱模式（随机）", action: #selector(onSelectChaosVersion(_:)), keyEquivalent: "")
        randItem.tag = 0
        randItem.state = (chaosFixed == 0) ? .on : .off
        randItem.target = self
        menu.addItem(randItem)
        menu.addItem(.separator())
        for v in 1...12 {
            let it = NSMenuItem(title: "\(v).0", action: #selector(onSelectChaosVersion(_:)), keyEquivalent: "")
            it.tag = v
            it.state = (chaosFixed == v) ? .on : .off
            it.target = self
            menu.addItem(it)
        }
        NSMenu.popUpContextMenu(menu, with: event, for: chkChaos)
    }

    @objc private func onSelectChaosVersion(_ sender: NSMenuItem) {
        chaosFixed = sender.tag
        chaosOn = true
        chkChaos.state = .on
        updateChaosLabel()
        sendModeToHelper()
    }

    @objc private func showMainWindow() {
        NSApp.activate(ignoringOtherApps: true)
        mainWindow.makeKeyAndOrderFront(nil)
    }

    @objc private func onOpenLogWindow() {
        if logWindow == nil {
            let win = NSWindow(
                contentRect: NSRect(x: 0, y: 0, width: 660, height: 390),
                styleMask: [.titled, .closable, .resizable, .miniaturizable],
                backing: .buffered,
                defer: false
            )
            win.title = "CN-WoW Patcher · 运行日志"
            win.backgroundColor = .panelDark
            win.isReleasedWhenClosed = false

            let scroll = NSScrollView(frame: win.contentView!.bounds)
            scroll.autoresizingMask = [.width, .height]
            scroll.hasVerticalScroller = true
            scroll.drawsBackground = true
            scroll.backgroundColor = .panelDark

            let tv = NSTextView(frame: scroll.bounds)
            tv.isEditable = false
            tv.isSelectable = true
            tv.backgroundColor = .panelDark
            tv.textColor = .textLight
            tv.font = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
            tv.autoresizingMask = [.width]
            scroll.documentView = tv

            win.contentView?.addSubview(scroll)
            logWindow = win
            logTextView = tv
            refreshLogTextView()
        }
        if let lw = logWindow {
            var pt = mainWindow.frame.origin
            pt.x += mainWindow.frame.width + 12
            lw.setFrameOrigin(pt)
            NSApp.activate(ignoringOtherApps: true)
            lw.makeKeyAndOrderFront(nil)
        }
    }

    private func appendLog(_ line: String, isHistory: Bool = false) {
        if isHistory && logLines.contains(line) { return }
        logLines.append(line)
        if logLines.count > 200 { logLines.removeFirst(logLines.count - 200) }
        refreshLogTextView()
    }

    private func refreshLogTextView() {
        guard let tv = logTextView else { return }
        tv.string = logLines.joined(separator: "\n")
        tv.scrollToEndOfDocument(nil)
    }

    @objc private func onQuitApp() {
        if !latestState.daemonMode {
            client.disconnect(sendQuit: true)
        } else {
            client.disconnect(sendQuit: false)
        }
        NSApp.terminate(nil)
    }
}

// MARK: - Entry Point
let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.run()
