// LocalNetwork.swift - rtl_tcp on the home network: what the window says when the server can't be
// reached or goes away (macOS port, build 77; gap 4 of the Android ↔ Mac comparison).
//
// The Android app's LocalNetwork.kt (build 33: Android 17's "local network" permission) and
// RadioService's vpnHint() (build 25), the Mac's way:
//   - macOS 15 and later ask too: the first time an app connects to a device on the home network
//     (192.168.x.x, 10.x.x.x, raspberrypi.local ...), "HiDef Radio would like to find and connect
//     to devices on your local network" - with our reason, NSLocalNetworkUsageDescription in
//     Info.plist.in. 127.0.0.1 (a server on this Mac) is never asked about.
//   - Android can ask whether the permission is given; macOS has no way for an app to ask. When
//     it isn't, the connection fails - "No route to host" - or gets no answer. So: a connection
//     to a home-network address that failed WITHOUT an answer from the server gets the hint where
//     to allow it. ("Connection refused" is an answer: the Mac reached it, no rtl_tcp runs there.)
//   - A VPN can send the connection away from the home network: Android says so when one is on
//     (tcp_vpn_hint) - after a failure and after a lost connection; so does the Mac.

import Darwin

enum LocalNetwork {
    /// Android's tcp_vpn_hint, word for word.
    static let vpnText = "A VPN is on - it may be sending this connection elsewhere. Turn it off, "
                       + "or allow LAN access in the VPN app."
    /// The Mac's counterpart of Android's tcp_local_network_off - an "if": the Mac can't know.
    static let localNetworkText = "If HiDef Radio isn't allowed on the local network, allow it in "
                                + "System Settings > Privacy & Security > Local Network."

    /// The red line when opening the rtl_tcp server failed (Radio.turnOn) - it was "No dongle open.
    /// rtl_tcp: can't connect to ...". The engine's report without its "rtl_tcp: " (as Android:
    /// report.removePrefix), said as what couldn't be done; then the hints that may apply.
    /// The reports (iqsource_tcp.hpp): "can't find HOST (...)", "can't connect to HOST:PORT (why)",
    /// "HOST:PORT answered, but it isn't an rtl_tcp server"; and the Mac's own "no server set".
    static func openFailure(_ report: String, host: String) -> String {
        if host.isEmpty { return "No rtl_tcp server is set - enter one in Settings > Source." }
        var why = report.hasPrefix("rtl_tcp: ") ? String(report.dropFirst("rtl_tcp: ".count)) : report
        if !why.hasSuffix(".") { why += "." }
        var text = "Couldn't start from the rtl_tcp server - \(why)"
        let noAnswer = why.hasPrefix("can't connect") && !why.contains("refused")
        if noAnswer && isHomeNetwork(host) { text += " " + localNetworkText }
        return text + vpnHint()
    }

    /// " A VPN is on - ..." while one is, else "" (RadioService.vpnHint) - for the end of a message.
    static func vpnHint() -> String {
        vpnOn() ? " " + vpnText : ""
    }

    /// A VPN is on (Android: the active network has TRANSPORT_VPN). The Mac has no such question,
    /// so: a VPN's tunnel interface - utun (WireGuard, OpenVPN, Tailscale, the VPNs System Settings
    /// sets up), ipsec, ppp, tun / tap - that is up and has an IPv4 address. (macOS keeps a few
    /// utun interfaces of its own for iCloud and Continuity; they have IPv6 link-local addresses
    /// only, so they don't count.)
    static func vpnOn() -> Bool {
        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return false }
        defer { freeifaddrs(list) }
        let tunnels = ["utun", "ipsec", "ppp", "tun", "tap"]
        for entry in sequence(first: first, next: { $0.pointee.ifa_next }) {
            let a = entry.pointee
            let up = Int32(a.ifa_flags) & (IFF_UP | IFF_RUNNING) == (IFF_UP | IFF_RUNNING)
            guard up, let address = a.ifa_addr, address.pointee.sa_family == UInt8(AF_INET) else { continue }
            let name = String(cString: a.ifa_name)
            if tunnels.contains(where: { name.hasPrefix($0) }) { return true }
        }
        return false
    }

    /// The server's address is on the home network, as typed in Settings: a .local name, a private
    /// or link-local IPv4 address (10.x, 172.16-31.x, 192.168.x, 169.254.x), or an IPv6 link-local /
    /// unique-local one. (A plain name such as "raspberrypi" can't be told without looking it up -
    /// it gets no hint.)
    static func isHomeNetwork(_ host: String) -> Bool {
        let h = host.lowercased()
        if h.hasSuffix(".local") { return true }
        let parts = h.split(separator: ".", omittingEmptySubsequences: false).map { Int($0) }
        if parts.count == 4, parts.allSatisfy({ $0 != nil }) {
            switch (parts[0]!, parts[1]!) {
            case (10, _), (192, 168), (169, 254), (172, 16...31): return true
            default: return false
            }
        }
        return h.contains(":") && (h.hasPrefix("fe80:") || h.hasPrefix("fc") || h.hasPrefix("fd"))
    }
}
