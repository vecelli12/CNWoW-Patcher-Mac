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

// MARK: - Main Application Delegate
final class AppDelegate: NSObject, NSApplicationDelegate, NSWindowDelegate {
    private var mainWindow: NSWindow!
    private var logWindow: NSWindow?
    private var logScrollView: NSScrollView?
    private var logTextView: NSTextView?
    private var statusItem: NSStatusItem!
    private var statusMenuInfoItem: NSMenuItem!
    private var statusMenuBnetItem: NSMenuItem!
    private var statusMenuEnableItem: NSMenuItem!
    private var statusMenuHideDockItem: NSMenuItem!
    private var statusMenuDaemonItem: NSMenuItem!
    private var statusMenuUninstallItem: NSMenuItem!
    private var statusMenuDiskPermItem: NSMenuItem!
    private var statusMenuQuitItem: NSMenuItem!
    private var appMenuQuitItem: NSMenuItem?

    private let dotSIP = StatusDotView()
    private let lblSIP = NSTextField(labelWithString: "SIP：检测中…")
    private let dotHelper = StatusDotView()
    private let lblHelper = NSTextField(labelWithString: "后台服务：未连接")

    private let dotBnet = StatusDotView()
    private let lblBnet = NSTextField(labelWithString: "战网：检测中…")

    private let btnStart = PrimaryButton(frame: .zero)

    private let dotStatus = StatusDotView()
    private let lblStatus = NSTextField(labelWithString: "等待后台服务启动…")
    private let lblSwitch = NSTextField(labelWithString: "反和谐")
    private let swEnable = NSSwitch()

    private let lblHint = NSTextField(labelWithString: "")
    private let btnDiskPerm = NSButton(title: "打开权限设置", target: nil, action: nil)
    private let btnLog = NSButton(title: "日志", target: nil, action: nil)
    private let btnDaemon = NSButton(title: "安装后台服务", target: nil, action: nil)

    private let client = HelperClient()
    private var latestState = HelperState()
    private var logLines: [String] = []
    private var pendingDaemonVerify = false
    private var daemonVerifyGen: UInt64 = 0
    private var pendingOpenBattleNet = false
    private var daemonHandshakeTimedOut = false
    private var daemonOpInProgress = false
    private var cachedLocalSIP: Bool? = nil
    private var probingLocalSIP = false
    private var uncensorEnabled = true
    private var pollTimer: Timer?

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
        applyDockPolicy()
        buildMainMenu()
        buildMainWindow()
        buildStatusItem()

        client.onState = { [weak self] st in self?.applyState(st) }
        client.onLog = { [weak self] line, isHistory in self?.appendLog(line, isHistory: isHistory) }
        client.onDisconnect = { [weak self] in
            self?.latestState.phase = .disconnected
            if self?.daemonOpInProgress != true {
                self?.pendingOpenBattleNet = false
            }
            self?.appendLog("[系统] 与后台服务断开连接")
            self?.refreshLocalIndicators()
        }

        probeLocalSIPOnce()
        refreshLocalIndicators()
        // Never auto-prompt admin password on first launch; connect silently if LaunchDaemon is already running
        if client.connect() {
            appendLog("[系统] 正在与后台服务握手…")
        }

        pollTimer = Timer.scheduledTimer(withTimeInterval: 2.0, repeats: true) { [weak self] _ in
            guard let self = self else { return }
            if self.client.isConnected {
                self.client.sendCommand("PING")
            } else if !self.client.isSocketOpen && !self.daemonOpInProgress {
                if self.client.connect() {
                    self.appendLog("[系统] 已重新连接到后台服务")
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
    private func buildMainMenu() {
        let mainMenu = NSMenu()

        let appItem = NSMenuItem()
        let appMenu = NSMenu(title: "CN-WoW Patcher")
        appMenu.addItem(withTitle: "隐藏 CN-WoW Patcher", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
        appMenu.addItem(withTitle: "关闭窗口", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
        appMenu.addItem(.separator())
        let quitItem = NSMenuItem(title: "退出界面", action: #selector(onQuitApp), keyEquivalent: "q")
        quitItem.target = self
        appMenu.addItem(quitItem)
        appMenuQuitItem = quitItem
        appItem.submenu = appMenu
        mainMenu.addItem(appItem)

        let editItem = NSMenuItem()
        let editMenu = NSMenu(title: "编辑")
        editMenu.addItem(withTitle: "复制", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        editMenu.addItem(withTitle: "全选", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        editItem.submenu = editMenu
        mainMenu.addItem(editItem)

        NSApp.mainMenu = mainMenu
    }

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

        let topLbl = NSTextField(labelWithString: "安装后台服务后开机静默待命，从战网正常启动游戏即可自动生效")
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
        lblHelper.frame = NSRect(x: 254, y: 53, width: card.bounds.width - 266, height: 18)
        card.addSubview(dotHelper)
        card.addSubview(lblHelper)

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

        let scopeLbl = NSTextField(labelWithString: "支持范围：国服正式服 / 无限服")
        scopeLbl.font = NSFont.systemFont(ofSize: 13)
        scopeLbl.textColor = .textMuted
        scopeLbl.frame = NSRect(x: 236, y: 12, width: card.bounds.width - 248, height: 18)
        card.addSubview(scopeLbl)

        btnStart.title = "打开战网"
        btnStart.frame = NSRect(x: 24, y: H - 210, width: W - 48, height: 54)
        btnStart.target = self
        btnStart.action = #selector(onOpenBattleNet)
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
        lblHint.textColor = .textMuted
        lblHint.frame = NSRect(x: 26, y: 58, width: W - 52, height: 20)
        root.addSubview(lblHint)

        btnDiskPerm.bezelStyle = .rounded
        btnDiskPerm.controlSize = .small
        btnDiskPerm.font = NSFont.systemFont(ofSize: 11.5)
        btnDiskPerm.target = self
        btnDiskPerm.action = #selector(onOpenFullDiskAccess)
        btnDiskPerm.frame = NSRect(x: W - 122, y: 55, width: 98, height: 24)
        btnDiskPerm.isHidden = true
        root.addSubview(btnDiskPerm)

        let footerLbl = NSTextField(labelWithString: "纯内存生效 · 不修改暴雪客户端文件")
        footerLbl.font = NSFont.systemFont(ofSize: 12)
        footerLbl.textColor = .textMuted
        footerLbl.frame = NSRect(x: 26, y: 21, width: 250, height: 18)
        root.addSubview(footerLbl)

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

        statusMenuBnetItem = NSMenuItem(title: "打开战网", action: #selector(onOpenBattleNet), keyEquivalent: "")
        statusMenuBnetItem.target = self
        menu.addItem(statusMenuBnetItem)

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

        statusMenuDaemonItem = NSMenuItem(title: "安装后台服务", action: #selector(onToggleDaemon), keyEquivalent: "")
        statusMenuDaemonItem.target = self
        menu.addItem(statusMenuDaemonItem)

        statusMenuUninstallItem = NSMenuItem(title: "卸载后台服务", action: #selector(onUninstallDaemonOnly), keyEquivalent: "")
        statusMenuUninstallItem.target = self
        statusMenuUninstallItem.isHidden = true
        menu.addItem(statusMenuUninstallItem)

        statusMenuDiskPermItem = NSMenuItem(title: "打开完全磁盘访问权限设置…", action: #selector(onOpenFullDiskAccess), keyEquivalent: "")
        statusMenuDiskPermItem.target = self
        statusMenuDiskPermItem.isHidden = true
        menu.addItem(statusMenuDiskPermItem)

        menu.addItem(.separator())
        statusMenuQuitItem = NSMenuItem(title: "退出界面", action: #selector(onQuitApp), keyEquivalent: "q")
        statusMenuQuitItem.target = self
        menu.addItem(statusMenuQuitItem)

        statusItem.menu = menu
        updateDaemonButtonTitle()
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
            .font: NSFont.systemFont(ofSize: 11.0, weight: .bold),
            .foregroundColor: NSColor.white
        ]
        let s = NSAttributedString(string: "W", attributes: attrs)
        let tsz = s.size()
        s.draw(at: NSPoint(x: (sz.width - tsz.width) / 2, y: (sz.height - tsz.height) / 2))
        img.unlockFocus()
        img.isTemplate = false
        return img
    }

    // MARK: - Local Environment Probes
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
                let data = pipe.fileHandleForReading.readDataToEndOfFile()
                p.waitUntilExit()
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
        BattleNetLauncher.runningApplication() != nil
    }

    // MARK: - State & Indicators Rendering
    private func refreshLocalIndicators() {
        if client.isSocketOpen { return }
        let statusText: String
        var statusTone: StatusTone = .orange
        if let sipOK = cachedLocalSIP {
            dotSIP.color = sipOK ? .dotGreen : .dotRed
            lblSIP.stringValue = sipOK ? "SIP 调试：已放行" : "SIP 调试：未放行"
            if !sipOK {
                statusText = "请先在恢复模式执行 csrutil enable --without debug"
                statusTone = .red
            } else if daemonOpInProgress {
                statusText = "正在维护后台服务，请稍候…"
            } else if pendingDaemonVerify {
                statusText = "正在连接并校验后台服务，请稍候…"
            } else if daemonHandshakeTimedOut && DaemonManager.isLaunchDaemonInstalled {
                statusText = "后台服务已注册但未就绪，请点击「重装后台服务」或从菜单栏卸载"
            } else if DaemonManager.isLaunchDaemonInstalled {
                statusText = "检测到旧版或未运行的后台服务，请点击「重装后台服务」"
            } else {
                statusText = "请点击右下角「安装后台服务」（仅需输入一次密码）"
            }
        } else {
            dotSIP.color = .dotGray
            lblSIP.stringValue = "SIP：检测中…"
            if daemonOpInProgress {
                statusText = "正在维护后台服务，请稍候…"
            } else if pendingDaemonVerify {
                statusText = "正在连接并校验后台服务，请稍候…"
            } else {
                statusText = "正在检测系统环境…"
            }
            probeLocalSIPOnce()
        }

        lblStatus.stringValue = statusText
        lblStatus.toolTip = statusText
        dotStatus.color = .forTone(statusTone)

        dotHelper.color = .dotOrange
        if daemonOpInProgress {
            lblHelper.stringValue = "后台服务：维护中…"
        } else if pendingDaemonVerify {
            lblHelper.stringValue = "后台服务：等待握手…"
        } else {
            lblHelper.stringValue = "后台服务：未连接"
        }
        swEnable.isEnabled = false
        statusMenuEnableItem?.isEnabled = false
        statusMenuQuitItem?.title = "退出界面"
        appMenuQuitItem?.title = "退出界面"

        let bnet = isBattleNetRunningLocally()
        dotBnet.color = bnet ? .dotGreen : .dotGray
        lblBnet.stringValue = bnet ? "战网：运行中" : "战网：未运行"

        btnDiskPerm.isHidden = true
        statusMenuDiskPermItem?.isHidden = true
        lblHint.frame = NSRect(x: 26, y: 58, width: (mainWindow.contentView?.bounds.width ?? 480) - 52, height: 20)
        lblHint.stringValue = bnet
            ? "安装后台服务后，从战网启动游戏即可自动生效"
            : "安装后台服务后点击上方「打开战网」，从战网正常进入游戏"
        lblHint.textColor = bnet ? .hintGold : .textMuted
        statusItem.button?.image = makeTrayImage(mode: .paused)
        if daemonOpInProgress {
            statusMenuInfoItem.title = "CN-WoW Patcher · 维护中…"
        } else if pendingDaemonVerify {
            statusMenuInfoItem.title = "CN-WoW Patcher · 等待握手…"
        } else {
            statusMenuInfoItem.title = "CN-WoW Patcher · 未连接"
        }
        updateDaemonButtonTitle()
    }

    private func applyState(_ st: HelperState) {
        latestState = st
        swEnable.isEnabled = st.isConnected
        statusMenuEnableItem?.isEnabled = st.isConnected
        let quitTitle = st.isConnected ? "关闭界面（后台继续运行）" : "退出界面"
        statusMenuQuitItem?.title = quitTitle
        appMenuQuitItem?.title = quitTitle

        if st.phase == .handshaking {
            let disp = StatusFormatter.format(st)
            dotHelper.color = .dotOrange
            lblHelper.stringValue = "后台服务：握手中…"
            dotStatus.color = .forTone(disp.tone)
            lblStatus.stringValue = disp.text
            lblStatus.toolTip = disp.text
            statusItem.button?.image = makeTrayImage(mode: disp.trayMode)
            statusMenuInfoItem.title = disp.menuTitle
            updateDaemonButtonTitle()
            return
        }

        if st.phase == .ready {
            cachedLocalSIP = st.sipOK
            daemonHandshakeTimedOut = false
            if pendingDaemonVerify && st.daemonMode {
                pendingDaemonVerify = false
                daemonVerifyGen &+= 1
                if st.helperVersion == kExpectedHelperVer {
                    appendLog("[系统] 后台服务 v\(st.helperVersion) 握手校验通过并正常运行")
                } else {
                    let actual = st.helperVersion.isEmpty ? "未知版本" : st.helperVersion
                    appendLog("[警告] 后台服务版本校验未通过（期望 \(kExpectedHelperVer)，实际 \(actual)），请重试更新")
                }
            }
            if pendingOpenBattleNet {
                pendingOpenBattleNet = false
                if st.sipOK {
                    client.sendCommand("WAKE")
                    launchBattleNetNow()
                }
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
            lblHelper.stringValue = "后台服务：未连接"
        } else if st.isDaemonOutdated {
            let verLabel = st.helperVersion.isEmpty ? "旧版" : st.helperVersion
            lblHelper.stringValue = st.daemonMode ? "后台服务待更新 (\(verLabel))" : "检测到旧按需服务，请安装常驻"
        } else {
            lblHelper.stringValue = st.fastGear ? "后台常驻 · 待命" : "后台常驻 · 省电"
        }

        dotBnet.color = st.bnetRunning ? .dotGreen : .dotGray
        lblBnet.stringValue = st.bnetRunning ? "战网：运行中" : "战网：未运行"
        let contentW = mainWindow.contentView?.bounds.width ?? 480
        let showPermGuide = st.hasPermDenied
        btnDiskPerm.isHidden = !showPermGuide
        statusMenuDiskPermItem?.isHidden = !showPermGuide
        lblHint.frame = NSRect(x: 26, y: 58, width: showPermGuide ? (contentW - 156) : (contentW - 52), height: 20)
        if showPermGuide {
            lblHint.stringValue = "请勾选 \(kLaunchDaemonLabel) 放行外置盘，再重启游戏"
            lblHint.textColor = .dotOrange
        } else if !st.enabled {
            lblHint.stringValue = "当前已暂停反和谐，开启右侧开关后重新启动游戏即可恢复生效"
            lblHint.textColor = .textMuted
        } else if st.bnetRunning {
            lblHint.stringValue = "从战网正常进入游戏即可自动生效 · 支持多开/重开独立处理"
            lblHint.textColor = .hintGold
        } else {
            lblHint.stringValue = "战网未运行，后台已进入低功耗省电待机（点上方按钮可打开战网）"
            lblHint.textColor = .textMuted
        }

        let disp = StatusFormatter.format(st)
        lblStatus.stringValue = disp.text
        lblStatus.toolTip = disp.text
        dotStatus.color = .forTone(disp.tone)
        statusItem.button?.image = makeTrayImage(mode: disp.trayMode)
        statusMenuInfoItem.title = disp.menuTitle
        updateDaemonButtonTitle()
    }

    // MARK: - LaunchDaemon Lifecycle Actions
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
            if installed {
                btnDaemon.title = "更新后台服务"
                statusMenuDaemonItem?.title = "更新后台服务到 \(kAppVersion)"
                statusMenuUninstallItem?.isHidden = false
            } else {
                btnDaemon.title = "安装后台服务"
                statusMenuDaemonItem?.title = "安装后台服务（一次授权，后续免密）"
                statusMenuUninstallItem?.isHidden = true
            }
        } else if installed && !latestState.isConnected {
            btnDaemon.title = "重装后台服务"
            statusMenuDaemonItem?.title = "重装后台服务 (\(kAppVersion))"
            statusMenuUninstallItem?.isHidden = false
        } else if installed {
            btnDaemon.title = "卸载后台服务"
            statusMenuDaemonItem?.title = "卸载后台服务"
            statusMenuUninstallItem?.isHidden = true
        } else {
            btnDaemon.title = "安装后台服务"
            statusMenuDaemonItem?.title = "安装后台服务（一次授权，后续免密）"
            statusMenuUninstallItem?.isHidden = true
        }
    }

    @objc private func onOpenFullDiskAccess() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles") {
            NSWorkspace.shared.open(url)
            appendLog("[提示] 已打开「完全磁盘访问权限」，请勾选 \(kLaunchDaemonLabel)（如未出现，点 + 并按 Cmd+Shift+G 添加 \(kPrivilegedHelperPath)）")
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
        pendingDaemonVerify = false
        pendingOpenBattleNet = false
        daemonVerifyGen &+= 1
        daemonHandshakeTimedOut = false
        updateDaemonButtonTitle()
        refreshLocalIndicators()

        let cmd = DaemonManager.makeUninstallScript()
        DaemonManager.runAdminScript(cmd) { [weak self] ok, err in
            guard let self = self else { return }
            self.daemonOpInProgress = false
            if ok {
                self.pendingDaemonVerify = false
                self.daemonVerifyGen &+= 1
                self.appendLog("[系统] 已卸载后台服务与特权助手文件（已按设计保留锁文件与版本缓存）")
                self.client.disconnect()
                self.latestState = HelperState()
                self.updateDaemonButtonTitle()
                self.refreshLocalIndicators()
            } else {
                if !err.isEmpty {
                    self.appendLog("[错误] 卸载失败: \(err)")
                }
                self.updateDaemonButtonTitle()
                self.refreshLocalIndicators()
            }
        }
    }

    private func installOrUpdateDaemon(openBattleNetOnReady: Bool = false) {
        guard !daemonOpInProgress else {
            appendLog("[提示] 后台服务维护操作正在进行中，请稍候…")
            return
        }
        daemonOpInProgress = true
        pendingDaemonVerify = false
        pendingOpenBattleNet = openBattleNetOnReady
        daemonVerifyGen &+= 1
        daemonHandshakeTimedOut = false
        updateDaemonButtonTitle()
        refreshLocalIndicators()

        let cmd = DaemonManager.makeInstallScript(srcBin: bundledHelperPath)
        DaemonManager.runAdminScript(cmd) { [weak self] ok, err in
            guard let self = self else { return }
            self.daemonOpInProgress = false
            if ok {
                self.daemonVerifyGen &+= 1
                let expectedGen = self.daemonVerifyGen
                self.pendingDaemonVerify = true
                self.appendLog("[系统] 后台文件已部署至 \(kPrivilegedHelperPath)，正在等待 v\(kExpectedHelperVer) 握手校验…")
                self.updateDaemonButtonTitle()
                self.refreshLocalIndicators()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [weak self] in
                    guard let self = self, self.daemonVerifyGen == expectedGen, !self.client.isSocketOpen else { return }
                    _ = self.client.connect()
                }
                DispatchQueue.main.asyncAfter(deadline: .now() + 5.0) { [weak self] in
                    guard let self = self, self.pendingDaemonVerify, self.daemonVerifyGen == expectedGen else { return }
                    self.pendingDaemonVerify = false
                    self.pendingOpenBattleNet = false
                    self.daemonHandshakeTimedOut = true
                    self.appendLog("[警告] 后台服务已注册但 5 秒内未返回握手（服务未就绪），请查看日志后重试「重装后台服务」或卸载")
                    self.refreshLocalIndicators()
                }
            } else {
                self.pendingOpenBattleNet = false
                if !err.isEmpty {
                    self.appendLog("[错误] 安装或更新后台服务失败: \(err)")
                }
                self.updateDaemonButtonTitle()
                self.refreshLocalIndicators()
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { [weak self] in
                    guard let self = self, !self.daemonOpInProgress, !self.client.isSocketOpen else { return }
                    _ = self.client.connect()
                }
            }
        }
    }

    @objc private func onToggleDaemon() {
        if DaemonManager.isLaunchDaemonInstalled && latestState.isConnected && !latestState.isDaemonOutdated {
            performUninstallDaemon()
            return
        }
        installOrUpdateDaemon()
    }

    // MARK: - User Actions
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
            appendLog("[界面] 已切换为「仅菜单栏运行」，随时可点击顶部 W 图标呼出窗口")
        } else {
            appendLog("[界面] 已恢复 Dock 图标显示")
            showMainWindow()
        }
    }

    @objc private func onOpenBattleNet() {
        if !client.isConnected {
            NSApp.activate(ignoringOtherApps: true)
            if daemonOpInProgress || pendingDaemonVerify {
                let alert = NSAlert()
                alert.messageText = "后台服务正在部署中"
                alert.informativeText = "后台服务维护操作尚未完成，请等待片刻亮绿灯后再进游戏；也可以先打开战网。"
                alert.addButton(withTitle: "好，稍候再开")
                alert.addButton(withTitle: "仍打开战网")
                if alert.runModal() != .alertSecondButtonReturn {
                    return
                }
                launchBattleNetNow()
                return
            }
            let actionTitle = DaemonManager.isLaunchDaemonInstalled ? "重装后台服务" : "安装后台服务"
            let alert = NSAlert()
            alert.messageText = "后台服务尚未运行"
            alert.informativeText = "当前后台反和谐服务未运行，直接进入游戏将不会生效。建议先点击「\(actionTitle)」（仅需输入一次密码，后续开机自动生效），也可以先打开战网更新客户端。"
            alert.addButton(withTitle: actionTitle)
            alert.addButton(withTitle: "仍打开战网")
            alert.addButton(withTitle: "取消")
            let resp = alert.runModal()
            if resp == .alertFirstButtonReturn {
                installOrUpdateDaemon(openBattleNetOnReady: true)
                return
            } else if resp != .alertSecondButtonReturn {
                return
            }
        } else {
            client.sendCommand("WAKE")
        }

        launchBattleNetNow()
    }

    private func launchBattleNetNow() {
        BattleNetLauncher.openBattleNet { [weak self] wasRunning, pid, error in
            guard let self = self else { return }
            if let error = error {
                self.appendLog("[错误] 打开战网失败: \(error)")
            } else if let pid = pid {
                let action = wasRunning ? "已切换到战网客户端" : "已启动战网客户端"
                self.appendLog("[战网] \(action) (PID \(pid))")
            } else {
                self.appendLog("[提示] 未检测到 Battle.net.app")
                NSApp.activate(ignoringOtherApps: true)
                let alert = NSAlert()
                alert.messageText = "未找到战网客户端（Battle.net.app）"
                alert.informativeText = "请确认已安装暴雪战网客户端（通常位于「应用程序」文件夹），或手动打开战网后启动游戏。"
                alert.runModal()
            }
        }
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
            if let vis = (mainWindow.screen ?? NSScreen.main)?.visibleFrame {
                if pt.x + lw.frame.width > vis.maxX {
                    pt.x = mainWindow.frame.minX - lw.frame.width - 12
                }
                let maxX = max(vis.minX, vis.maxX - lw.frame.width)
                let maxY = max(vis.minY, vis.maxY - lw.frame.height)
                pt.x = min(max(pt.x, vis.minX), maxX)
                pt.y = min(max(pt.y, vis.minY), maxY)
            }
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
        client.disconnect()
        NSApp.terminate(nil)
    }
}

// MARK: - Entry Point
let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.run()
