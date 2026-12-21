import Foundation

/// 1.5.2: the last rtl_tcp servers that connected - the "Recent servers" list under the Server
/// field in Settings > Source (as Android's server popup, Settings.kt). "host:port", newest first,
/// no repeats, at most `max`. Kept in the app's own preferences on this Mac only (one string,
/// lines joined by "\n", so SettingsView's @AppStorage sees each change). Never logged.
enum RecentServers {
    static let max = 5

    static func list(_ text: String) -> [String] {
        text.split(separator: "\n").map(String.init).filter { !$0.isEmpty }
    }

    static func current() -> [String] {
        list(UserDefaults.standard.string(forKey: Prefs.tcpRecent) ?? "")
    }

    /// A connection worked: host:port goes to the top.
    static func add(host: String, port: Int32) {
        guard !host.isEmpty else { return }
        let entry = "\(host):\(port)"
        let all = [entry] + current().filter { $0 != entry }
        UserDefaults.standard.set(all.prefix(max).joined(separator: "\n"), forKey: Prefs.tcpRecent)
    }

    static func remove(_ entry: String) {
        UserDefaults.standard.set(current().filter { $0 != entry }.joined(separator: "\n"),
                                  forKey: Prefs.tcpRecent)
    }
}
