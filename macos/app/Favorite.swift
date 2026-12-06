// Favorite.swift - one favorite, and the favorites list as text (macOS port, step 2e-1): the
// Android app's Preset.kt, line for line, its notes carried over. (Android's code still says
// "preset"; on screen both apps say "favorites" - Derek, 13a, and for the Mac's code too,
// 2026-12-05.)
//
// Plain Swift (nothing from AppKit), so it can be checked on its own (STATUS.md, 2e-1).
// Favorites.swift does the saving and loading.
//
// Where Swift has to differ from the Kotlin, it says so at the spot. One Mac addition: `key`
// ("101100000/1"), a favorite's identity for SwiftUI's lists and drags.

import Foundation

/// Milestone 9e step 1: one favorite = a frequency + a program (e.g. 101.1 HD2).
///
/// Besides the frequency and program we remember what the station called
/// itself when you saved it, so the tile has a name even when the radio is off:
///   station = the call sign, e.g. "KRTH"
///   label   = the program's name at the time, e.g. "Channel Q" or "Top 40"
///   name    = YOUR name for the favorite ("" = none; set with right-click > Rename…)
///   analog  = M12 step 2: saved from an analog-only FM station (no HD - the name came
///             from RDS); the tile then says "99.5 FM" instead of "99.5 HD1". Cleared
///             as soon as HD shows up on that frequency (Favorites.refresh).
///             Build 19: also an analog-only AM station ("1260 AM"; AM sends no RDS, so it
///             has no name until you give it one - right-click > Rename…).
struct Favorite: Equatable, Sendable {
    var freqHz: Int
    var program: Int                // 0 = HD1, 1 = HD2 ...
    var station: String = ""
    var label: String = ""
    var name: String = ""
    var analog: Bool = false        // M12 step 2

    /// "HD1", "HD2", ...
    var hdName: String { "HD\(program + 1)" }

    /// "101.1 HD2" (FM, in MHz), "1260 HD1" (AM, kHz), or "99.5 FM" / "1260 AM" (M12, build 19: no HD).
    var freqText: String {
        let freq = freqHz >= 30_000_000
            ? Details.mhzText(freqHz)       // 9i: "87.75" when needed
            : "\(freqHz / 1000)"
        return analog ? "\(freq) \(band)" : "\(freq) \(hdName)"
    }

    /// Build 19: "FM", or "AM" for an analog-only AM favorite (saved from the analog AM demodulator).
    private var band: String { freqHz >= 30_000_000 ? "FM" : "AM" }

    /// M12 step 2: the big letters on a tile without a logo: the call sign, else "HD2" / "FM".
    var initials: String { station.isEmpty ? (analog ? band : hdName) : station }

    /// The name on the tile:
    ///   1. your own name, if you gave it one;
    ///   2. for HD2 and up: the program's name ("Channel Q"), because the call
    ///      sign is the same for every program of a station;
    ///   3. the call sign ("KRTH");
    ///   4. the program's name, or "" if we know nothing (saved while off).
    var title: String {
        if !Favorite.blank(name) { return name }
        if program > 0 && !Favorite.blank(label) { return label }
        if !Favorite.blank(station) { return station }
        return label
    }

    /// Is this favorite for freqHz + program?
    func matches(_ freqHz: Int, _ program: Int) -> Bool {
        self.freqHz == freqHz && self.program == program
    }

    /// Mac: a favorite's identity in SwiftUI's lists and drags - its frequency + program, which
    /// the list holds only once (Favorites.add replaces an old one).
    var key: String { "\(freqHz)/\(program)" }

    // ------------------------------------------------------------ the list as text

    /// The whole list -> text, to save it. One favorite per line, fields
    /// separated by TAB (same idea as hidef_get_programs):
    ///   101100000 <TAB> 1 <TAB> KRTH <TAB> Channel Q <TAB> (your name) [<TAB> A]
    /// M12 step 2: a 6th field "A" = an analog-only station (older lists have 5 fields).
    static func encodeList(_ list: [Favorite]) -> String {
        list.map { p in
            [String(p.freqHz), String(p.program), clean(p.station), clean(p.label), clean(p.name)]
                .joined(separator: "\t") + (p.analog ? "\tA" : "")
        }.joined(separator: "\n")
    }

    /// Text -> the list again. Broken lines are skipped.
    static func decodeList(_ text: String) -> [Favorite] {
        lines(text)
            .filter { !blank($0) }
            .compactMap { line in
                // split('\t'): every field, empty ones too
                let f = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
                guard let freq = Int(f[0]), f.count > 1, let program = Int(f[1]) else { return nil }
                return Favorite(freqHz: freq, program: program,
                                station: f.count > 2 ? f[2] : "",
                                label: f.count > 3 ? f[3] : "",
                                name: f.count > 4 ? f[4] : "",
                                analog: f.count > 5 && f[5] == "A")
            }
    }

    /// 13a: the list with the favorite at `from` taken out and put back in at `to`
    /// (drag & drop of a tile). The others close the gap / make room, keeping their
    /// order. Wrong positions -> the list as it was.
    static func move(_ list: [Favorite], _ from: Int, _ to: Int) -> [Favorite] {
        guard list.indices.contains(from), list.indices.contains(to), from != to else { return list }
        var result = list
        result.insert(result.remove(at: from), at: to)
        return result
    }

    /// Build 22: the favorites as a FILE (Settings -> Export favorites - on the Mac in 2e-2), to
    /// keep, or to move between devices. The same lines encodeList() saves, after two header lines:
    ///   # HiDef Radio favorites 1
    ///   # 12 favorites, exported 2026-10-24 by 1.1-beta1 (build 22). Logos are not included ...
    ///   101100000 <TAB> 0 <TAB> KRTH <TAB> Adult Hits <TAB> <TAB>
    ///   ...
    /// "1" is the format's version (a later app can tell old files from new ones). Lines that
    /// start with "#" are comments. Plain text on purpose: it opens in any text editor, and
    /// people can share a list of their city's stations. (The phone's files and the Mac's are the
    /// same.)
    static let FILE_HEADER = "# HiDef Radio favorites 1"

    static func exportText(_ list: [Favorite], _ date: String, _ version: String) -> String {
        FILE_HEADER + "\n" +
            "# \(list.count) favorites, exported \(date) by \(version). Logos are not included - " +
            "each one comes back the next time that station's HD is received.\n" +
            encodeList(list) + "\n"
    }

    /// Build 22: a file's text -> its favorites, or nil when it isn't a favorites file at all
    /// (no header and no line that reads as a favorite). Comment lines and broken lines are
    /// skipped; a file listing the same station + program twice keeps the first one.
    static func importText(_ text: String) -> [Favorite]? {
        let kept = lines(text).filter { !trimStart($0).hasPrefix("#") }.joined(separator: "\n")
        let found = decodeList(kept).filter { $0.freqHz > 0 && (0...7).contains($0.program) }
        let unique = found.enumerated()
            .filter { i, p in found.firstIndex(where: { $0.matches(p.freqHz, p.program) }) == i }
            .map(\.element)
        return unique.isEmpty && !trimStart(text).hasPrefix(FILE_HEADER) ? nil : unique
    }

    /// Build 22: "Add the new ones" - your list as it is (order, names, everything), then the
    /// file's favorites that you don't have yet (same frequency + program = you have it), in
    /// the file's order.
    static func merge(_ current: [Favorite], _ incoming: [Favorite]) -> [Favorite] {
        current + incoming.filter { p in !current.contains { $0.matches(p.freqHz, p.program) } }
    }

    // Tabs and new-lines would break the format -> replace them with spaces.
    private static func clean(_ s: String) -> String {
        s.replacingOccurrences(of: "\t", with: " ")
            .replacingOccurrences(of: "\n", with: " ")
            .replacingOccurrences(of: "\r", with: " ")
            .trimmingCharacters(in: .whitespacesAndNewlines)
    }

    // ---- Kotlin's string helpers, as the code above uses them ----

    /// Kotlin's isBlank(): empty, or only white space.
    static func blank(_ s: String) -> Bool { s.allSatisfy(\.isWhitespace) }

    /// Kotlin's lines(): split at "\r\n", "\n" or "\r".
    private static func lines(_ text: String) -> [String] {
        text.replacingOccurrences(of: "\r\n", with: "\n").replacingOccurrences(of: "\r", with: "\n")
            .split(separator: "\n", omittingEmptySubsequences: false).map(String.init)
    }

    /// Kotlin's trimStart(): without the white space at the front.
    private static func trimStart(_ s: String) -> String { String(s.drop(while: \.isWhitespace)) }
}
