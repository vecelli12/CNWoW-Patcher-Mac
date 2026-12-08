import Cocoa
import Foundation

enum BattleNetLauncher {
    static let bundleIdentifier = "net.battle.app"
    static let defaultBundlePath = "/Applications/Battle.net.app"

    /// Validate that a candidate path points to an executable Battle.net.app bundle.
    static func isValidBundle(
        atPath path: String,
        isExecutable: (String) -> Bool = { FileManager.default.isExecutableFile(atPath: $0) }
    ) -> Bool {
        let std = URL(fileURLWithPath: path).standardizedFileURL
        guard std.lastPathComponent == "Battle.net.app" else { return false }
        let execPath = std.appendingPathComponent("Contents/MacOS/Battle.net").path
        return isExecutable(execPath)
    }

    /// Pure selection logic (unit-testable): pick the first valid Battle.net.app path in priority order.
    static func selectBundlePath(
        runningBundlePath: String?,
        launchServicesPaths: [String],
        fallbackPaths: [String],
        isExecutable: (String) -> Bool = { FileManager.default.isExecutableFile(atPath: $0) }
    ) -> String? {
        var candidates: [String] = []
        if let running = runningBundlePath, !running.isEmpty {
            candidates.append(running)
        }
        candidates.append(defaultBundlePath)
        candidates.append(contentsOf: launchServicesPaths)
        candidates.append(contentsOf: fallbackPaths)

        var seen = Set<String>()
        for raw in candidates {
            let std = URL(fileURLWithPath: raw).standardizedFileURL.path
            guard !seen.contains(std) else { continue }
            seen.insert(std)
            if isValidBundle(atPath: std, isExecutable: isExecutable) {
                return std
            }
        }
        return nil
    }

    /// Return the currently running Battle.net application instance, if any.
    static func runningApplication() -> NSRunningApplication? {
        NSWorkspace.shared.runningApplications.first { app in
            if app.bundleIdentifier == bundleIdentifier { return true }
            if app.bundleURL?.lastPathComponent == "Battle.net.app" { return true }
            return app.localizedName == "Battle.net"
        }
    }

    /// Discover Battle.net.app across running instances, /Applications, LaunchServices, and common subdirs.
    static func findBundlePath() -> String? {
        let runningPath = runningApplication()?.bundleURL?.path

        var lsPaths: [String] = []
        for url in NSWorkspace.shared.urlsForApplications(withBundleIdentifier: bundleIdentifier) {
            lsPaths.append(url.path)
        }

        var fallbacks: [String] = [
            NSHomeDirectory() + "/Applications/Battle.net.app"
        ]
        if let subs = try? FileManager.default.contentsOfDirectory(atPath: "/Applications") {
            for sub in subs.sorted() where !sub.hasPrefix(".") && !sub.hasSuffix(".app") {
                fallbacks.append("/Applications/\(sub)/Battle.net.app")
            }
        }

        return selectBundlePath(
            runningBundlePath: runningPath,
            launchServicesPaths: lsPaths,
            fallbackPaths: fallbacks
        )
    }

    /// Launch Battle.net or bring the existing Battle.net window to the foreground.
    static func openBattleNet(completion: @escaping (_ wasRunning: Bool, _ pid: pid_t?, _ error: String?) -> Void) {
        let running = runningApplication()
        let wasRunning = (running != nil)

        guard let bundlePath = findBundlePath() else {
            if let running = running {
                NSApp?.yieldActivation(to: running)
                running.activate()
                completion(true, running.processIdentifier, nil)
                return
            }
            completion(false, nil, nil)
            return
        }

        let appURL = URL(fileURLWithPath: bundlePath)
        let config = NSWorkspace.OpenConfiguration()
        config.createsNewApplicationInstance = false
        config.activates = true
        NSWorkspace.shared.openApplication(at: appURL, configuration: config) { app, error in
            DispatchQueue.main.async {
                if let error = error {
                    completion(wasRunning, nil, error.localizedDescription)
                } else {
                    completion(wasRunning, app?.processIdentifier ?? running?.processIdentifier, nil)
                }
            }
        }
    }
}
