import Foundation

enum HelperProtocolEvent: Equatable {
    case state(HelperState)
    case log(String, Bool)
}

final class HelperClient {
    private static let maxBufferBytes = 64 * 1024

    private var fd: Int32 = -1
    private var connectGen: UInt64 = 0
    private let genLock = NSLock()
    private var activeGen: UInt64 = 0
    private var pendingDisconnectDelivery = false
    private var readSource: DispatchSourceRead?
    private var buffer = Data()
    private let queue = DispatchQueue(label: "com.cnwow.patcher.ipc")
    private var state = HelperState()

    var onState: ((HelperState) -> Void)?
    var onLog: ((String, Bool) -> Void)?
    var onDisconnect: (() -> Void)?

    private func advanceGenerationLocked(clearPendingDisconnect: Bool = false) -> UInt64 {
        connectGen &+= 1
        let g = connectGen
        genLock.lock()
        activeGen = g
        if clearPendingDisconnect { pendingDisconnectDelivery = false }
        genLock.unlock()
        return g
    }

    private func isActiveGeneration(_ gen: UInt64) -> Bool {
        genLock.lock()
        let ok = (activeGen == gen)
        genLock.unlock()
        return ok
    }

    private func markDisconnectPending() {
        genLock.lock()
        pendingDisconnectDelivery = true
        genLock.unlock()
    }

    private func consumePendingDisconnect() -> Bool {
        genLock.lock()
        let had = pendingDisconnectDelivery
        pendingDisconnectDelivery = false
        genLock.unlock()
        return had
    }

    private func finishDisconnectDeliveryIfActive(_ gen: UInt64) -> Bool {
        genLock.lock()
        let ok = (activeGen == gen)
        if ok { pendingDisconnectDelivery = false }
        genLock.unlock()
        return ok
    }

    var isSocketOpen: Bool {
        queue.sync { fd >= 0 }
    }

    var isConnected: Bool {
        queue.sync { fd >= 0 && state.phase == .ready }
    }

    /// Connect strictly to root-owned /var/run/cnwow-patcher.sock and verify getpeereid == 0.
    func connect(path: String = kSockPath, requireRootPeer: Bool = true) -> Bool {
        queue.sync { connectLocked(path: path, requireRootPeer: requireRootPeer) }
    }

    private func connectToPath(_ path: String, requireRootPeer: Bool) -> Int32 {
        let s = socket(AF_UNIX, SOCK_STREAM, 0)
        guard s >= 0 else { return -1 }

        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        let pathBytes = path.utf8CString
        guard pathBytes.count <= MemoryLayout.size(ofValue: addr.sun_path) else {
            close(s)
            return -1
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
        guard rc == 0 else {
            close(s)
            return -1
        }

        if requireRootPeer {
            var peerUid: uid_t = uid_t.max
            var peerGid: gid_t = gid_t.max
            guard Darwin.getpeereid(s, &peerUid, &peerGid) == 0, peerUid == 0 else {
                close(s)
                return -1
            }
        }
        return s
    }

    private func connectLocked(path: String, requireRootPeer: Bool) -> Bool {
        let wasOpen = (readSource != nil || fd >= 0)
        let hadPendingDrop = consumePendingDisconnect()
        disconnectLocked(clearPendingDisconnect: true)
        let s = connectToPath(path, requireRootPeer: requireRootPeer)
        guard s >= 0 else {
            if hadPendingDrop || wasOpen {
                let gen = connectGen
                state = HelperState()
                state.phase = .disconnected
                let st = state
                markDisconnectPending()
                DispatchQueue.main.async { [weak self] in
                    guard let self = self, self.finishDisconnectDeliveryIfActive(gen) else { return }
                    self.onState?(st)
                    self.onDisconnect?()
                }
            }
            return false
        }

        var nosig: Int32 = 1
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &nosig, socklen_t(MemoryLayout<Int32>.size))
        var rcvbuf: Int32 = 65536
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &rcvbuf, socklen_t(MemoryLayout<Int32>.size))
        _ = fcntl(s, F_SETFL, O_NONBLOCK)
        fd = s
        let expectedGen = advanceGenerationLocked(clearPendingDisconnect: true)
        buffer.removeAll(keepingCapacity: true)
        state = HelperState()
        state.phase = .handshaking

        let src = DispatchSource.makeReadSource(fileDescriptor: s, queue: queue)
        src.setEventHandler { [weak self] in
            guard let self = self, self.connectGen == expectedGen else { return }
            self.handleReadable()
        }
        src.setCancelHandler {
            close(s)
        }
        readSource = src
        src.resume()

        let st = state
        DispatchQueue.main.async { [weak self] in
            guard let self = self, self.isActiveGeneration(expectedGen) else { return }
            self.onState?(st)
        }

        // Drop stalled peers that accept a connection but never complete READY handshake
        queue.asyncAfter(deadline: .now() + 3.0) { [weak self] in
            guard let self = self, self.connectGen == expectedGen, self.state.phase != .ready else { return }
            self.handleDrop()
        }
        return true
    }

    private func writeAllLocked(_ text: String) -> Bool {
        guard fd >= 0 else { return false }
        let bytes = Array(text.utf8)
        var off = 0
        var eagainRetries = 0
        while off < bytes.count {
            let n = bytes.withUnsafeBytes { raw -> Int in
                guard let base = raw.baseAddress else { return -1 }
                return Darwin.send(fd, base.advanced(by: off), bytes.count - off, 0)
            }
            if n > 0 {
                off += n
                eagainRetries = 0
            } else if n < 0 && errno == EINTR {
                continue
            } else if n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && eagainRetries < 25 {
                eagainRetries += 1
                usleep(2000)
            } else {
                return false
            }
        }
        return true
    }

    func sendCommand(_ cmd: String) {
        queue.async { [weak self] in
            guard let self = self, self.fd >= 0 else { return }
            let line = cmd.hasSuffix("\n") ? cmd : (cmd + "\n")
            if !self.writeAllLocked(line) {
                self.handleDrop()
            }
        }
    }

    func disconnect() {
        queue.sync { disconnectLocked() }
    }

    private func disconnectLocked(clearPendingDisconnect: Bool = true) {
        _ = advanceGenerationLocked(clearPendingDisconnect: clearPendingDisconnect)
        if let src = readSource {
            readSource = nil
            fd = -1
            src.cancel()
        } else if fd >= 0 {
            close(fd)
            fd = -1
        }
        state.phase = .disconnected
    }

    private func drainBufferLines(flushTrailing: Bool) {
        while let nl = buffer.firstIndex(of: 0x0A) {
            var lineData = buffer.subdata(in: 0..<nl)
            buffer.removeSubrange(0...nl)
            if lineData.last == 0x0D { lineData.removeLast() }
            if let line = String(data: lineData, encoding: .utf8), !line.isEmpty {
                dispatchParsed(line)
            }
        }
        if flushTrailing && !buffer.isEmpty {
            var lineData = buffer
            buffer.removeAll(keepingCapacity: true)
            if lineData.last == 0x0D { lineData.removeLast() }
            if let line = String(data: lineData, encoding: .utf8), !line.isEmpty {
                dispatchParsed(line)
            }
        }
    }

    private func handleReadable() {
        guard fd >= 0 else { return }
        var tmp = [UInt8](repeating: 0, count: 4096)
        var dropped = false
        while true {
            let n = Darwin.recv(fd, &tmp, tmp.count, 0)
            if n > 0 {
                buffer.append(contentsOf: tmp[0..<n])
                if buffer.count > Self.maxBufferBytes {
                    // Drain any complete lines first; if still over cap (unterminated runaway frame), drop peer
                    drainBufferLines(flushTrailing: false)
                    if buffer.count > Self.maxBufferBytes {
                        buffer.removeAll(keepingCapacity: false)
                        dropped = true
                        break
                    }
                }
            } else if n == 0 {
                dropped = true
                break
            } else {
                if errno == EINTR { continue }
                if errno == EAGAIN || errno == EWOULDBLOCK { break }
                dropped = true
                break
            }
        }
        // Always flush all buffered complete lines (and trailing line on EOF) before dropping
        drainBufferLines(flushTrailing: dropped)
        if dropped {
            handleDrop()
        }
    }

    private func handleDrop() {
        guard readSource != nil || fd >= 0 else { return }
        let gen = connectGen
        let src = readSource
        readSource = nil
        fd = -1
        src?.cancel()
        state.phase = .disconnected
        let st = state
        markDisconnectPending()
        DispatchQueue.main.async { [weak self] in
            guard let self = self, self.finishDisconnectDeliveryIfActive(gen) else { return }
            self.onState?(st)
            self.onDisconnect?()
        }
    }

    private func dispatchParsed(_ line: String) {
        guard let ev = HelperClient.parseProtocolLine(line, into: &state) else { return }
        let gen = connectGen
        switch ev {
        case .state(let st):
            DispatchQueue.main.async { [weak self] in
                guard let self = self, self.isActiveGeneration(gen) else { return }
                self.onState?(st)
            }
        case .log(let msg, let isHist):
            DispatchQueue.main.async { [weak self] in
                guard let self = self, self.isActiveGeneration(gen) else { return }
                self.onLog?(msg, isHist)
            }
        }
    }

    static func parseSIPStatusValue(_ raw: String) -> SIPDebugStatus {
        switch raw {
        case "1": return .allowed
        case "0": return .restricted
        default:  return .unknown
        }
    }

    /// Pure key-value protocol line parser shared between READY and STATE (directly unit-testable).
    static func parseProtocolLine(_ line: String, into state: inout HelperState) -> HelperProtocolEvent? {
        let parts = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
        guard let tag = parts.first else { return nil }

        if tag == "LOG" {
            return .log(parts.dropFirst().joined(separator: "\t"), false)
        }
        if tag == "HIST" {
            return .log(parts.dropFirst().joined(separator: "\t"), true)
        }
        if tag == "READY" {
            state.phase = .ready
            for kv in parts.dropFirst() {
                let pair = kv.split(separator: "=", maxSplits: 1).map(String.init)
                guard pair.count == 2 else { continue }
                switch pair[0] {
                case "sip":     state.sipStatus = HelperClient.parseSIPStatusValue(pair[1])
                case "daemon":  state.daemonMode = (pair[1] == "1")
                case "ver":     state.helperVersion = pair[1]
                case "enabled": state.enabled = (pair[1] == "1")
                default: break
                }
            }
            return .state(state)
        }
        if tag == "STATE" {
            state.foreverState = ""
            state.retailState = ""
            state.anyPermDenied = false
            for kv in parts.dropFirst() {
                let pair = kv.split(separator: "=", maxSplits: 1).map(String.init)
                guard pair.count == 2 else { continue }
                switch pair[0] {
                case "sip":      state.sipStatus = HelperClient.parseSIPStatusValue(pair[1])
                case "bnet":     state.bnetRunning = (pair[1] == "1")
                case "game":     state.gameRunning = (pair[1] == "1")
                case "forever":  state.hasForever = (pair[1] == "1")
                case "retail":   state.hasRetail = (pair[1] == "1")
                case "procs":    state.procCount = Int(pair[1]) ?? 0
                case "uncensor": state.uncensorState = pair[1]
                case "fstate":   state.foreverState = pair[1]
                case "rstate":   state.retailState = pair[1]
                case "enabled":  state.enabled = (pair[1] == "1")
                case "gear":     state.fastGear = (pair[1] == "fast")
                case "rpatch":   state.retailPatchState = Int(pair[1]) ?? 0
                case "perm":     state.anyPermDenied = (pair[1] == "1")
                default: break
                }
            }
            return .state(state)
        }
        return nil
    }
}
