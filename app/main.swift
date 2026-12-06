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

    static func forTone(_ tone: StatusTone) -> NSColor {
        switch tone {
        case .green:  return .dotGreen
        case .orange: return .dotOrange
        case .red:    return .dotRed
        case .gray:   return .dotGray
        }
    }
}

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

    override func mouseEntered(with event: NSEvent) { isHovered = true; needsDisplay = true }
    override func mouseExited(with event: NSEvent)  { isHovered = false; isPressed = false; needsDisplay = true }
    override func mouseDown(with event: NSEvent) {
        isPressed = true; needsDisplay = true
        super.mouseDown(with: event)
        isPressed = false; needsDisplay = true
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

// MARK: - Main Application Delegate
final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private var mainWindow: NSWindow!
    private var logWindow: NSWindow?
    private var logScrollView: NSScrollView?
    private var logTextView: NSTextView?
    private var statusItem: NSStatusItem!
    private var statusMenuInfoItem: NSMenuItem!
    private var statusMenuLaunchItem: NSMenuItem!
    private var statusMenuEnableItem: NSMenuItem!
    private var statusMenuHideDockItem: NSMenuItem!
    private var statusMenuDaemonItem: NSMenuItem!
    private var statusMenuUninstallItem: NSMenuItem!
    private var statusMenuQuitItem: NSMenuItem!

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
    private var selectedInstallPath: String = ""
    private var logLines: [String] = []
    private var chaosOn = false
    private var chaosFixed = 0
    private var chaosSyncTarget: (on: Bool, fixed: Int)? = nil
    private var syncedPrefsForConnection = false
    private var pendingDaemonVerify = false
    private var daemonHandshakeTimedOut = false
    private var daemonOpInProgress = false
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
        wowInstalls = ClientDiscovery.detectInstalledClients()
        buildMainWindow()
        buildStatusItem()
        setupKeyEasterEgg()

        client.onState = { [weak self] st in self?.applyState(st) }
        client.onLog = { [weak self] line, isHistory in self?.appendLog(line, isHistory: isHistory) }
        client.onDisconnect = { [weak self] in
            self?.latestState.phase = .disconnected
            self?.chaosSyncTarget = nil
            self?.syncedPrefsForConnection = false
            self?.appendLog("[系统] 与核心服务断开连接")
            self?.refreshLocalIndicators()
        }

        probeLocalSIPOnce()
        refreshLocalIndicators()
        // Never auto-prompt admin password on first launch; connect silently if helper is already running
        connectOrStartHelper(interactive: false)

        pollTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            guard let self = self else { return }
            if self.client.isConnected {
                self.client.sendCommand("PING")
            } else if !self.client.isSocketOpen {
                if self.client.connect() {
                    self.appendLog("[系统] 已重新连接到核心服务")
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

        let topLbl = NSTextField(labelWithString: "保持本程序运行，从战网或点击下方按钮启动游戏")
        topLbl.font = NSFont.systemFont(ofSize: 13)
        topLbl.textColor = .textMuted
        topLbl.alignment = .center
        topLbl.frame = NSRect(x: 20, y: H - 36, width: W - 40, height: 20)
        root.addSubview(topLbl)

        let card = NSView(frame: NSRect(x: 24, y: H - 136, width: W - 48, height: 88))
        card.wantsLayer = true
        card.layer?.backgroundColor = NSColor.panelDark.cgColor
        card.layer?.cornerRadius = 10
        card.layer?.borderColor = NSColor.borderDark.cgColor
        card.layer?.borderWidth = 1
        root.addSubview(card)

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

        let div = NSView(frame: NSRect(x: 14, y: 43, width: card.bounds.width - 28, height: 1))
        div.wantsLayer = true
        div.layer?.backgroundColor = NSColor.borderDark.cgColor
        card.addSubview(div)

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

        btnStart.title = "▶   进入游戏"
        btnStart.frame = NSRect(x: 24, y: H - 210, width: W - 48, height: 54)
        btnStart.target = self
        btnStart.action = #selector(onLaunchGame)
        root.addSubview(btnStart)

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

        lblHint.font = NSFont.systemFont(ofSize: 12.5)
        lblHint.textColor = .dotOrange
        lblHint.frame = NSRect(x: 26, y: 58, width: W - 52, height: 20)
        root.addSubview(lblHint)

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

        statusMenuUninstallItem = NSMenuItem(title: "卸载免密后台服务", action: #selector(onUninstallDaemonOnly), keyEquivalent: "")
        statusMenuUninstallItem.target = self
        statusMenuUninstallItem.isHidden = true
        menu.addItem(statusMenuUninstallItem)

        menu.addItem(.separator())
        statusMenuQuitItem = NSMenuItem(title: "彻底退出", action: #selector(onQuitApp), keyEquivalent: "q")
        statusMenuQuitItem.target = self
        menu.addItem(statusMenuQuitItem)

        statusItem.menu = menu
        updateDaemonButtonTitle()
        updateLaunchMenuTitle()
    }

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

    // MARK: - Client Selector & Local Environment Probes
    private func populateFlavorPopup() {
        flavorPopup.removeAllItems()
        if wowInstalls.isEmpty {
            flavorPopup.addItem(withTitle: "未检测到客户端")
            flavorPopup.isEnabled = false
            selectedInstallPath = ""
        } else {
            for item in wowInstalls { flavorPopup.addItem(withTitle: item.label) }
            flavorPopup.isEnabled = true
            if !selectedInstallPath.isEmpty,
               let idx = wowInstalls.firstIndex(where: { $0.appBundlePath == selectedInstallPath }) {
                flavorPopup.selectItem(at: idx)
            } else {
                flavorPopup.selectItem(at: 0)
                selectedInstallPath = wowInstalls[0].appBundlePath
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
                if !self.client.isSocketOpen {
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

    // MARK: - State & Indicators Rendering
    private func refreshLocalIndicators() {
        if client.isSocketOpen { return }
        if let sipOK = cachedLocalSIP {
            dotSIP.color = sipOK ? .dotGreen : .dotRed
            lblSIP.stringValue = sipOK ? "SIP 调试：已放行" : "SIP 调试：未放行"
            if !sipOK {
                lblStatus.stringValue = "请先在恢复模式执行 csrutil enable --without debug"
            } else if daemonHandshakeTimedOut && DaemonManager.isLaunchDaemonInstalled {
                lblStatus.stringValue = "后台服务已注册但未就绪，请点击「重装免密服务」或从菜单栏卸载"
            } else if DaemonManager.isLaunchDaemonInstalled {
                lblStatus.stringValue = "检测到旧版或未运行的后台服务，请点击「重装免密服务」"
            } else {
                lblStatus.stringValue = "请点击「安装免密服务」或右上角「授权启动」"
            }
        } else {
            dotSIP.color = .dotGray
            lblSIP.stringValue = "SIP：检测中…"
            lblStatus.stringValue = "正在检测系统环境…"
            probeLocalSIPOnce()
        }

        dotHelper.color = .dotOrange
        lblHelper.stringValue = "核心服务：未连接"
        btnAuth.isHidden = false
        swEnable.isEnabled = false
        statusMenuEnableItem?.isEnabled = false
        statusMenuQuitItem?.title = "彻底退出"

        let bnet = isBattleNetRunningLocally()
        dotBnet.color = bnet ? .dotGreen : .dotGray
        lblBnet.stringValue = bnet ? "战网：运行中" : "战网：未运行"

        dotStatus.color = .dotOrange
        lblHint.stringValue = bnet ? "多开/重开自动独立处理" : "⚠ 战网未运行，仅可查看登录界面"
        lblHint.textColor = bnet ? .hintGold : .dotOrange
        statusItem.button?.image = makeTrayImage(mode: .ready)
        statusMenuInfoItem.title = "CN-WoW Patcher · 未连接"
        updateDaemonButtonTitle()
    }

    private func saveChaosPrefs() {
        UserDefaults.standard.set(chaosOn, forKey: kChaosOnKey)
        UserDefaults.standard.set(chaosFixed, forKey: kChaosFixedKey)
    }

    private func sendModeToHelper() {
        saveChaosPrefs()
        guard client.isConnected else { return }
        chaosSyncTarget = (chaosOn, chaosFixed)
        client.sendCommand("MODE\t\(chaosOn ? 1 : 0)\t\(chaosFixed)")
    }

    private func applyState(_ st: HelperState) {
        latestState = st
        swEnable.isEnabled = st.isConnected
        statusMenuEnableItem?.isEnabled = st.isConnected
        statusMenuQuitItem?.title = (st.isConnected && st.daemonMode) ? "关闭界面（后台继续运行）" : "彻底退出"

        if st.phase == .handshaking {
            let disp = StatusFormatter.format(st)
            dotHelper.color = .dotOrange
            lblHelper.stringValue = "核心服务：握手中…"
            btnAuth.isHidden = true
            dotStatus.color = .forTone(disp.tone)
            lblStatus.stringValue = disp.text
            lblStatus.toolTip = disp.text
            statusItem.button?.image = makeTrayImage(mode: disp.trayMode)
            statusMenuInfoItem.title = disp.menuTitle
            return
        }

        if st.phase == .ready {
            cachedLocalSIP = st.sipOK
            daemonHandshakeTimedOut = false
            if pendingDaemonVerify && st.daemonMode {
                pendingDaemonVerify = false
                if st.helperVersion == kExpectedHelperVer {
                    appendLog("[系统] 免密后台服务 v\(st.helperVersion) 握手校验通过并正常运行")
                } else {
                    let actual = st.helperVersion.isEmpty ? "未知版本" : st.helperVersion
                    appendLog("[警告] 后台服务版本校验未通过（期望 \(kExpectedHelperVer)，实际 \(actual)），请重试更新")
                }
            }
            if !syncedPrefsForConnection {
                syncedPrefsForConnection = true
                let rec = ChaosPreferenceSync.reconcileOnHandshake(
                    localOn: chaosOn, localFixed: chaosFixed, state: st
                )
                if rec.pushToHelper {
                    sendModeToHelper()
                } else if chaosOn != rec.on || chaosFixed != rec.fixed {
                    chaosOn = rec.on
                    chaosFixed = rec.fixed
                    chkChaos.state = chaosOn ? .on : .off
                    updateChaosLabel()
                    saveChaosPrefs()
                }
            } else if let target = chaosSyncTarget {
                if st.chaosOn == target.on && st.chaosFixed == target.fixed {
                    chaosSyncTarget = nil
                }
            } else if chaosOn != st.chaosOn || chaosFixed != st.chaosFixed {
                chaosOn = st.chaosOn
                chaosFixed = st.chaosFixed
                chkChaos.state = chaosOn ? .on : .off
                updateChaosLabel()
                saveChaosPrefs()
            }
        }

        uncensorEnabled = st.enabled
        swEnable.state = st.enabled ? .on : .off
        statusMenuEnableItem?.state = st.enabled ? .on : .off
        lblSwitch.stringValue = st.enabled ? "反和谐" : "已暂停"
        lblSwitch.textColor = st.enabled ? .dotGreen : .dotOrange

        dotSIP.color = st.sipOK ? .dotGreen : .dotRed
        lblSIP.stringValue = st.sipOK ? "SIP 调试：已放行" : "SIP 调试：未放行"

        dotHelper.color = st.isConnected ? (st.isDaemonOutdated ? .dotOrange : .dotGreen) : .dotOrange
        if !st.isConnected {
            lblHelper.stringValue = "核心服务：未连接"
        } else if st.isDaemonOutdated {
            let verLabel = st.helperVersion.isEmpty ? "旧版" : st.helperVersion
            lblHelper.stringValue = "后台服务待更新 (\(verLabel))"
        } else if st.daemonMode {
            lblHelper.stringValue = st.fastGear ? "后台常驻 · 待命" : "后台常驻 · 省电"
        } else {
            lblHelper.stringValue = "核心服务：运行中"
        }
        btnAuth.isHidden = st.isConnected

        dotBnet.color = st.bnetRunning ? .dotGreen : .dotGray
        lblBnet.stringValue = st.bnetRunning ? "战网：运行中" : "战网：未运行"
        lblHint.stringValue = st.bnetRunning
            ? "多开/重开自动独立处理 · 战网未开时自动进入低功耗省电待机"
            : "⚠ 战网未运行，仅可查看登录界面（后台已进入低功耗省电待机）"
        lblHint.textColor = st.bnetRunning ? .hintGold : .dotOrange

        let disp = StatusFormatter.format(st)
        lblStatus.stringValue = disp.text
        lblStatus.toolTip = disp.text
        dotStatus.color = .forTone(disp.tone)
        statusItem.button?.image = makeTrayImage(mode: disp.trayMode)
        statusMenuInfoItem.title = disp.menuTitle
        updateDaemonButtonTitle()
        updateLaunchMenuTitle()
    }

    // MARK: - Daemon & On-Demand Helper Actions
    private func connectOrStartHelper(interactive: Bool) {
        if client.connect() {
            appendLog("[系统] 正在与核心服务握手…")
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

        DaemonManager.launchOnDemandHelper(
            bin: bin,
            connectFn: { [weak self] in self?.client.connect() == true },
            onAuthorizedAndConnected: { [weak self] in
                self?.launchingHelper = false
                self?.appendLog("[系统] 按需核心服务已启动，正在握手确认…")
            },
            onFailure: { [weak self] msg, isAuthCancel in
                self?.launchingHelper = false
                self?.appendLog(isAuthCancel ? "[提示] \(msg)" : "[错误] \(msg)")
                self?.refreshLocalIndicators()
            }
        )
    }

    private func updateDaemonButtonTitle() {
        let installed = DaemonManager.isLaunchDaemonInstalled
        btnDaemon.isEnabled = !daemonOpInProgress
        statusMenuDaemonItem?.isEnabled = !daemonOpInProgress
        statusMenuUninstallItem?.isEnabled = !daemonOpInProgress
        if daemonOpInProgress {
            btnDaemon.title = "处理中…"
            statusMenuDaemonItem?.title = "后台服务维护进行中…"
            return
        }
        if latestState.isDaemonOutdated {
            btnDaemon.title = "更新后台服务"
            statusMenuDaemonItem?.title = "更新免密后台服务到 \(kAppVersion)"
            statusMenuUninstallItem?.isHidden = !installed
        } else if installed && !latestState.isConnected {
            btnDaemon.title = "重装免密服务"
            statusMenuDaemonItem?.title = "重装免密后台服务 (\(kAppVersion))"
            statusMenuUninstallItem?.isHidden = false
        } else if installed {
            btnDaemon.title = "卸载免密服务"
            statusMenuDaemonItem?.title = "卸载免密后台服务"
            statusMenuUninstallItem?.isHidden = true
        } else {
            btnDaemon.title = "安装免密服务"
            statusMenuDaemonItem?.title = "安装免密后台服务（下次免输密码）"
            statusMenuUninstallItem?.isHidden = true
        }
    }

    @objc private func onUninstallDaemonOnly() {
        performUninstallDaemon()
    }

    private func performUninstallDaemon() {
        guard !daemonOpInProgress else {
            appendLog("[提示] 后台服务维护操作正在进行中，请稍候…")
            return
        }
        daemonOpInProgress = true
        daemonHandshakeTimedOut = false
        updateDaemonButtonTitle()

        let cmd = DaemonManager.makeUninstallScript()
        DaemonManager.runAdminScript(cmd) { [weak self] ok, err in
            guard let self = self else { return }
            self.daemonOpInProgress = false
            if ok {
                self.pendingDaemonVerify = false
                self.appendLog("[系统] 已卸载免密后台服务与特权助手文件（已按设计保留锁文件与版本缓存）")
                self.client.disconnect(sendQuit: false)
                self.updateDaemonButtonTitle()
                self.refreshLocalIndicators()
            } else {
                if !err.isEmpty {
                    self.appendLog("[错误] 卸载失败: \(err)")
                }
                self.updateDaemonButtonTitle()
            }
        }
    }

    @objc private func onToggleDaemon() {
        guard !daemonOpInProgress else {
            appendLog("[提示] 后台服务维护操作正在进行中，请稍候…")
            return
        }
        if DaemonManager.isLaunchDaemonInstalled && latestState.isConnected && !latestState.isDaemonOutdated {
            performUninstallDaemon()
            return
        }

        daemonOpInProgress = true
        daemonHandshakeTimedOut = false
        updateDaemonButtonTitle()

        let cmd = DaemonManager.makeInstallScript(srcBin: bundledHelperPath)
        DaemonManager.runAdminScript(cmd) { [weak self] ok, err in
            guard let self = self else { return }
            self.daemonOpInProgress = false
            if ok {
                self.pendingDaemonVerify = true
                self.appendLog("[系统] 后台文件已部署至 \(kPrivilegedHelperPath)，正在等待 v\(kExpectedHelperVer) 握手校验…")
                self.updateDaemonButtonTitle()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [weak self] in
                    _ = self?.client.connect()
                }
                DispatchQueue.main.asyncAfter(deadline: .now() + 5.0) { [weak self] in
                    guard let self = self, self.pendingDaemonVerify else { return }
                    self.pendingDaemonVerify = false
                    self.daemonHandshakeTimedOut = true
                    self.appendLog("[警告] 后台服务已注册但 5 秒内未返回握手（服务未就绪），请查看日志后重试「重装免密服务」或卸载")
                    self.refreshLocalIndicators()
                }
            } else {
                if !err.isEmpty {
                    self.appendLog("[错误] 安装或更新免密服务失败: \(err)")
                }
                self.updateDaemonButtonTitle()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [weak self] in
                    guard let self = self, !self.client.isSocketOpen else { return }
                    _ = self.client.connect()
                }
            }
        }
    }

    // MARK: - User Actions
    @objc private func onAuthClicked() {
        connectOrStartHelper(interactive: true)
    }

    @objc private func onFlavorChanged() {
        let idx = flavorPopup.indexOfSelectedItem
        if idx >= 0 && idx < wowInstalls.count {
            selectedInstallPath = wowInstalls[idx].appBundlePath
        }
        updateLaunchMenuTitle()
    }

    @objc private func onSwitchEnableChanged() {
        guard latestState.isConnected else {
            swEnable.state = uncensorEnabled ? .on : .off
            return
        }
        let en = (swEnable.state == .on)
        uncensorEnabled = en
        client.sendCommand("ENABLED\t\(en ? 1 : 0)")
    }

    @objc private func onMenuToggleEnable() {
        guard latestState.isConnected else { return }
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
        wowInstalls = ClientDiscovery.detectInstalledClients()
        populateFlavorPopup()
        guard !wowInstalls.isEmpty else {
            let alert = NSAlert()
            alert.messageText = "未找到受支持的魔兽世界客户端"
            if client.isConnected {
                alert.informativeText = "未检测到正式服（_retail_）或无限服（_forever_）客户端（本工具暂不适配怀旧系客户端）。如果您已将正式服或无限服安装在其他目录，可直接从战网启动，后台服务会在启动时自动识别国服并生效。"
            } else {
                alert.informativeText = "未检测到正式服（_retail_）或无限服（_forever_）客户端（本工具暂不适配怀旧系客户端），且核心服务尚未启动。请先点击「安装免密服务」或右上角「授权启动」，再从战网启动受支持的国服客户端。"
            }
            alert.runModal()
            return
        }
        let idx = max(0, min(flavorPopup.indexOfSelectedItem, wowInstalls.count - 1))
        let chosen = wowInstalls[idx]

        if !client.isConnected {
            let alert = NSAlert()
            alert.messageText = "核心服务尚未授权启动"
            alert.informativeText = "请先点击「安装免密服务」或右上角「授权启动」后再启动游戏，否则反和谐不会在本次启动中生效。"
            alert.addButton(withTitle: "立即授权")
            alert.addButton(withTitle: "取消")
            if alert.runModal() == .alertFirstButtonReturn {
                connectOrStartHelper(interactive: true)
            }
            return
        }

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

    // MARK: - Log Window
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
            logScrollView = scroll
            logTextView = tv
            refreshLogTextView(forceScrollToBottom: true)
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
        refreshLogTextView(forceScrollToBottom: false)
    }

    private func refreshLogTextView(forceScrollToBottom: Bool) {
        guard let tv = logTextView else { return }
        let scroll = logScrollView
        let wasAtBottom: Bool
        let prevOrigin = scroll?.contentView.bounds.origin ?? .zero
        if forceScrollToBottom {
            wasAtBottom = true
        } else if let sv = scroll {
            let visibleMaxY = sv.documentVisibleRect.maxY
            let contentMaxY = tv.bounds.maxY
            wasAtBottom = (contentMaxY <= sv.contentSize.height) || (visibleMaxY >= contentMaxY - 24)
        } else {
            wasAtBottom = true
        }
        tv.string = logLines.joined(separator: "\n")
        if wasAtBottom {
            tv.scrollToEndOfDocument(nil)
        } else if let sv = scroll {
            tv.layoutManager?.ensureLayout(for: tv.textContainer!)
            let maxY = max(0, tv.bounds.height - sv.contentSize.height)
            let clamped = NSPoint(x: prevOrigin.x, y: min(prevOrigin.y, maxY))
            sv.contentView.scroll(to: clamped)
            sv.reflectScrolledClipView(sv.contentView)
        }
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
