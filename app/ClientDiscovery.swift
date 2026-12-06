import Cocoa
import Foundation

struct WowInstall: Equatable {
    let label: String
    let uidArg: String
    let appBundlePath: String
    let execPath: String
}

enum ClientDiscovery {
    static func readFlavorUID(near bundlePath: String) -> String {
        let flavorDir = URL(fileURLWithPath: bundlePath).deletingLastPathComponent()
        let fi = flavorDir.appendingPathComponent(".flavor.info")
        if let txt = try? String(contentsOf: fi, encoding: .utf8) {
            let lines = txt.components(separatedBy: .newlines).filter { !$0.trimmingCharacters(in: .whitespaces).isEmpty }
            if lines.count >= 2 {
                let u = lines[1].trimmingCharacters(in: .whitespaces)
                if !u.isEmpty { return u }
            }
        }
        switch flavorDir.lastPathComponent {
        case "_forever_":       return "wowf"
        case "_classic_":       return "wow_classic"
        case "_classic_era_":   return "wow_classic_era"
        case "_classic_titan_": return "wow_classic_titan"
        case "_anniversary_":   return "wow_anniversary"
        default:                return "wow"
        }
    }

    static func formatFlavorLabel(bundlePath: String) -> String {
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

    /// Disambiguate identical display titles (e.g. two _retail_ installations on the same volume).
    static func disambiguate(_ installs: [WowInstall]) -> [WowInstall] {
        var counts: [String: Int] = [:]
        for inst in installs { counts[inst.label, default: 0] += 1 }
        return installs.map { inst in
            guard (counts[inst.label] ?? 0) > 1 else { return inst }
            let flavorDir = URL(fileURLWithPath: inst.appBundlePath).deletingLastPathComponent()
            let rootDir = flavorDir.deletingLastPathComponent()
            let grandDir = rootDir.deletingLastPathComponent()
            let disambig = "\(grandDir.lastPathComponent)/\(rootDir.lastPathComponent)"
            return WowInstall(
                label: "\(inst.label) [\(disambig)]",
                uidArg: inst.uidArg,
                appBundlePath: inst.appBundlePath,
                execPath: inst.execPath
            )
        }
    }

    private static func discoverWowRootsFromBattleNetConfig() -> [String] {
        var roots: [String] = []
        let cfgPath = NSHomeDirectory() + "/Library/Application Support/Battle.net/Battle.net.config"
        guard let data = FileManager.default.contents(atPath: cfgPath),
              let text = String(data: data, encoding: .utf8) else { return roots }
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

    /// Strict allowlist matching helper scope: check ONLY the direct parent directory of World of Warcraft.app
    /// so ancestor directories named _retail_ or _forever_ cannot misclassify Classic installs.
    static func isSupportedBundlePath(_ path: String) -> Bool {
        let url = URL(fileURLWithPath: path).standardizedFileURL
        guard url.lastPathComponent == "World of Warcraft.app" else { return false }
        let parentDir = url.deletingLastPathComponent().lastPathComponent
        return parentDir == "_forever_" || parentDir == "_retail_"
    }

    static func detectInstalledClients() -> [WowInstall] {
        var bundlePaths: [String] = []
        var seen = Set<String>()

        func considerBundle(_ path: String) {
            let std = URL(fileURLWithPath: path).standardizedFileURL.path
            guard isSupportedBundlePath(std) else { return }
            guard !seen.contains(std) else { return }
            let exec = std + "/Contents/MacOS/World of Warcraft"
            if FileManager.default.isExecutableFile(atPath: exec) {
                seen.insert(std)
                bundlePaths.append(std)
            }
        }

        // 1. macOS LaunchServices (auto-discovers external SSDs & custom install paths)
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

        let priority: (String) -> Int = { p in
            if p.contains("/_forever_/") { return 0 }
            if p.contains("/_retail_/")  { return 1 }
            return 2
        }
        bundlePaths.sort { (a, b) in
            let pa = priority(a), pb = priority(b)
            return pa != pb ? (pa < pb) : (a < b)
        }

        let raw = bundlePaths.map { bp in
            WowInstall(
                label: formatFlavorLabel(bundlePath: bp),
                uidArg: readFlavorUID(near: bp),
                appBundlePath: bp,
                execPath: bp + "/Contents/MacOS/World of Warcraft"
            )
        }
        return disambiguate(raw)
    }
}
