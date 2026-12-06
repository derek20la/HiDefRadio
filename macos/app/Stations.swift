// Stations.swift - the built-in FCC station list (macOS port, step 2c): the Android app's
// Stations.kt, line for line, its notes carried over.
//
// The files are the Android app's own (app/src/main/assets/stations/fm.txt and am.txt - git keeps
// one copy); macos/CMakeLists.txt copies them into HiDefRadio.app/Contents/Resources/stations/.
//
// Where Swift has to differ from the Kotlin, it says so at the spot:
//   - reading: Kotlin's BufferedReader.readLine() -> lines(), the same lines, from the file mapped
//     into memory (only the pages up to the frequency's group are read - as the reader stops there);
//   - Kotlin's `synchronized(lock)` -> an NSLock around the same cached answers;
//   - powerText's "%.2f" / "%.1f": Java rounds a half UP ("2.675" -> "2.68"), C's printf (Swift's
//     String(format:)) rounds the binary value ("2.67") - javaFixed() does it Java's way.

import Foundation

/// 13b: one station from the built-in FCC list (see Stations).
///
/// - freqHz:    its frequency (101_100_000 or 1_260_000)
/// - call:      call letters as the FCC writes them: "KRTH", "KGB-FM", "KFUG-LP", "K266CG", "XHITZ-FM"
/// - service:   FM = full power, FL = low power (LPFM), FX = translator, FB = booster, AM
/// - fccClass:  the station class ("B", "C1", "A", "LP1", "D"...; "" if none)
/// - hd:        the FCC has an HD Radio (hybrid digital) notification on file for it (FM only)
/// - country:   "US", "CA" (Canada), "MX" (Mexico)...
/// - kw:        power in kW (FM: effective radiated power; AM: by day)
/// - nightKw:   AM only: power at night (-1 = none / unknown)
/// - haatM:     FM only: antenna height above average terrain, metres
/// - directional: AM only: "d" / "n" / "dn" = directional antenna by day / at night
struct Station: Sendable {
    let freqHz: Int
    let call: String
    let service: String
    let fccClass: String
    let hd: Bool
    let city: String
    let state: String
    let country: String
    let lat: Double
    let lon: Double
    let kw: Double
    let nightKw: Double
    let haatM: Int
    let directional: String

    /// The letters alone: "KGB-FM" -> "KGB", "KFUG-LP" -> "KFUG".
    var baseCall: String { Stations.baseCall(call) }

    /// "Springfield, IL" - other countries get their name: "Monterrey, NL, Mexico".
    var place: String {
        // (Kotlin's isNotBlank(): not empty and not only spaces)
        [city, state, Stations.countryName(country)].filter { !$0.allSatisfy(\.isWhitespace) }
            .joined(separator: ", ")
    }

    /// "51 kW" / "250 W" - AM: "20 kW day, 7.5 kW night".
    var power: String {
        if kw < 0 && nightKw < 0 { return "" }
        if service != "AM" { return Stations.powerText(kw) }
        if nightKw < 0 { return Stations.powerText(kw) + " day only" }
        if kw < 0 { return Stations.powerText(nightKw) + " night only" }
        if kw == nightKw { return Stations.powerText(kw) }
        return Stations.powerText(kw) + " day, " + Stations.powerText(nightKw) + " night"
    }

    /// What kind of station: "class B", "translator", "low power (LPFM)", "booster".
    var kind: String {
        switch service {
        case "FX": return "translator"
        case "FL": return "low power (LPFM)"
        case "FB": return "booster"
        default: return fccClass.isEmpty ? "" : "class \(fccClass)"
        }
    }
}

/// 13b: the built-in station list - who is licensed on which frequency.
///
/// The data comes from the FCC (public domain; tools/fcc/make_stations.py turns the
/// FCC's FM and AM Query downloads into the two small text files in assets/stations/).
/// It covers the US, plus the Canadian and Mexican stations the FCC keeps on file.
/// Nothing is looked up on the internet - the list is inside the app and gets a
/// refresh with app updates.
///
/// What the app does with it:
///  - Call letters for stations whose RDS code (PI) can't be turned back into letters.
///    iHeart stations send the PI with its first digit replaced by 1, which leaves nine
///    possible calls - but normally only ONE of the nine is licensed on the frequency
///    you are tuned to. callsOn() hands the engine that frequency's calls (Radio.swift,
///    before each FM tune - hidef_set_channel_calls).
///  - Telling a call sign from a name that only looks like one: KTWV's HD Radio name
///    is "WAVE"; nobody called WAVE is licensed on 94.7, so it is just a name.
///  - The "Station" row in the signal details: city of license, power, class (Details.swift).
///  - Later: distances for a DX log (every station has its coordinates).
///
/// The files are grouped by frequency ("@10110" = 101.1 MHz, "@1260" = 1260 kHz) and
/// sorted, so finding one frequency means reading the file only up to that group
/// (a few milliseconds). Nothing is kept in memory but the last answers.
///
/// The parsing (parse, search) is plain Swift on the file's bytes, so it can be checked on its own
/// (STATUS.md, 2c: every group of both files read, the totals as in the files' headers).
enum Stations {
    private static let fileFm = "fm"       // Resources/stations/fm.txt (Android: assets/stations/fm.txt)
    private static let fileAm = "am"       // Resources/stations/am.txt

    // The last answers (the details row asks again every second). Under the lock: the engine queue
    // (callsOn, before a tune) and the window (the details row) both ask. `nonisolated(unsafe)`
    // tells Swift 6 that the lock - not an actor - guards them.
    private static let lock = NSLock()
    nonisolated(unsafe) private static var cachedHz = -1
    nonisolated(unsafe) private static var cached: [Station] = []
    nonisolated(unsafe) private static var elsewhereCache: [String: Station?] = [:]
    nonisolated(unsafe) private static var infoLine: String? = nil

    /// The stations licensed on hz, or nil if the list can't be read
    /// (which shouldn't happen - it is part of the app).
    static func on(_ hz: Int) -> [Station]? {
        lock.withLock {
            if hz == cachedHz { return cached }
            let am = isAm(hz)
            guard let data = file(am) else { return nil }
            let found = parse(data, am: am, wantedKey: key(hz))
            cachedHz = hz
            cached = found
            return found
        }
    }

    /// The station on hz that `name` talks about, or nil. `name` is whatever the
    /// station calls itself: "KRTH", "KGB-FM", "101.5 KGB" - any word of it that is
    /// a call licensed on this frequency counts ("WAVE" on 94.7: none).
    static func find(_ hz: Int, _ name: String) -> Station? {
        guard let list = on(hz) else { return nil }
        for word in words(name) {
            if let station = list.first(where: { $0.baseCall == word }) { return station }
        }
        return nil
    }

    /// `name`'s station wherever it is licensed (same band as hz) - for a call that
    /// is NOT licensed on the frequency it was heard on: a translator or booster
    /// carrying it. Reads the whole list (~20 ms on a phone), so each answer is remembered.
    static func elsewhere(_ hz: Int, _ name: String) -> Station? {
        lock.withLock {
            let am = isAm(hz)
            for word in words(name) {
                if word.utf16.count < 3 { continue }            // (Kotlin's length: UTF-16 units)
                let cacheKey = (am ? "AM " : "FM ") + word
                if elsewhereCache.index(forKey: cacheKey) == nil {
                    if elsewhereCache.count > 50 { elsewhereCache.removeAll() }
                    // updateValue, not `[key] = found`: assigning nil would REMOVE the key, and
                    // "nobody by that name" is an answer to remember too (as Kotlin's map keeps null).
                    elsewhereCache.updateValue(file(am).flatMap { search($0, am: am, base: word) },
                                               forKey: cacheKey)
                }
                if let found = elsewhereCache[cacheKey] ?? nil { return found }
            }
            return nil
        }
    }

    /// For the engine: the US call letters licensed on hz, letters only,
    /// separated by spaces ("KHYL KWYE KRTH ..."). Translators' own calls (K266CG)
    /// are left out - no station identifies with those over RDS or HD Radio.
    /// "" = nobody; nil = the list can't be read (the engine then works without it).
    static func callsOn(_ hz: Int) -> String? {
        guard let list = on(hz) else { return nil }
        // Kotlin: map { baseCall }.filter { isUsCall }.distinct() - the first of each, in file order.
        var seen = Set<String>()
        var calls: [String] = []
        for station in list {
            let base = station.baseCall
            if isUsCall(base) && seen.insert(base).inserted { calls.append(base) }
        }
        return calls.joined(separator: " ")
    }

    /// "FCC data of 2026-10-01" for an About section ("" if the list can't be read). (Android's
    /// Settings shows it; the Mac has no About yet.)
    static func info() -> String {
        lock.withLock {
            if let line = infoLine { return line }
            var first = ""
            if let data = file(false) { lines(data) { first = $0; return false } }
            let text = headerInfo(first)
            infoLine = text
            return text
        }
    }

    // ------------------------------------------------------------ plain Swift (checkable)

    /// FmBand.isAm: below 30 MHz it's AM (the engine uses the same limit: Radio.amBelowHz).
    static func isAm(_ hz: Int) -> Bool { hz >= 1 && hz < Radio.amBelowHz }

    /// The file's group number for a frequency: FM in 10 kHz units (10110), AM in kHz (1260).
    static func key(_ hz: Int) -> Int { isAm(hz) ? hz / 1000 : (hz + 5000) / 10_000 }

    /// Reads the group "@wantedKey" out of a station file. The groups are sorted,
    /// so reading stops at the first group past the wanted one.
    static func parse(_ data: Data, am: Bool, wantedKey: Int) -> [Station] {
        var out: [Station] = []
        var inGroup = false
        lines(data) { line in
            if line.isEmpty || line.hasPrefix("#") { return true }
            if line.hasPrefix("@") {
                guard let k = Int(line.dropFirst().trimmingCharacters(in: .whitespacesAndNewlines)) else { return true }
                if k > wantedKey { return false }                       // past it: stop reading
                inGroup = k == wantedKey
            } else if inGroup {
                if let station = station(line, am: am, key: wantedKey) { out.append(station) }
            }
            return true
        }
        return out
    }

    /// The first station in the whole file whose letters are `base` ("KGB"), or nil.
    static func search(_ data: Data, am: Bool, base: String) -> Station? {
        var k = 0
        var found: Station? = nil
        lines(data) { line in
            if line.isEmpty || line.hasPrefix("#") { return true }
            if line.hasPrefix("@") {
                k = Int(line.dropFirst().trimmingCharacters(in: .whitespacesAndNewlines)) ?? 0
                return true
            }
            // cheap test first: the line starts with the letters, then "|" or "-"
            // (compared as bytes: the calls in the file are plain ASCII)
            guard line.utf8.starts(with: base.utf8), let next = line.utf8.dropFirst(base.utf8.count).first,
                  next == UInt8(ascii: "|") || next == UInt8(ascii: "-") else { return true }
            guard let station = station(line, am: am, key: k) else { return true }
            // a station's own licence, not its booster ("KBIG-FM1") or a translator
            if station.service == "FB" || station.service == "FX" { return true }
            found = station
            return false                                                // the first one: done
        }
        return found
    }

    /// One line of a station file -> a Station (nil if it is damaged).
    /// (Kotlin's toDouble() throws on a bad number -> null; here Double(...) gives nil -> nil.
    /// toDoubleOrNull() / toIntOrNull() -> `?? -1` / `?? 0`, as there.)
    static func station(_ line: String, am: Bool, key: Int) -> Station? {
        // split('|'): every field, empty ones too
        let p = line.split(separator: "|", omittingEmptySubsequences: false).map(String.init)
        if p.count < 11 { return nil }
        if am {
            // call|AM|class|city|state|country|lat|lon|day kW|night kW|d/n
            guard let lat = Double(p[6]), let lon = Double(p[7]) else { return nil }
            return Station(freqHz: key * 1000, call: p[0], service: p[1], fccClass: p[2], hd: false,
                           city: p[3], state: p[4], country: p[5], lat: lat, lon: lon,
                           kw: Double(p[8]) ?? -1.0, nightKw: Double(p[9]) ?? -1.0, haatM: 0,
                           directional: p[10])
        } else {
            // call|service|class|H|city|state|country|lat|lon|ERP kW|HAAT m
            guard let lat = Double(p[7]), let lon = Double(p[8]) else { return nil }
            return Station(freqHz: key * 10_000, call: p[0], service: p[1], fccClass: p[2], hd: p[3] == "H",
                           city: p[4], state: p[5], country: p[6], lat: lat, lon: lon,
                           kw: Double(p[9]) ?? -1.0, nightKw: -1.0, haatM: Int(p[10]) ?? 0,
                           directional: "")
        }
    }

    /// "KGB-FM" -> "KGB", "kfug-lp" -> "KFUG".
    static func baseCall(_ call: String) -> String {
        // Kotlin: substringBefore('-') (all of it if there is no '-'), trim(), uppercase(Locale.US)
        let before = call.firstIndex(of: "-").map { String(call[..<$0]) } ?? call
        return before.trimmingCharacters(in: .whitespacesAndNewlines).uppercased(with: Locale(identifier: "en_US"))
    }

    /// The words of a station name as possible calls: "101.5 KGB-FM" -> ["101.5", "KGB"].
    static func words(_ name: String) -> [String] {
        name.split(whereSeparator: { $0 == " " || $0 == "/" || $0 == "," })
            .map { baseCall(String($0)) }.filter { !$0.isEmpty }
    }

    /// K or W + 2 or 3 more letters - what a US station's own call looks like.
    static func isUsCall(_ base: String) -> Bool {
        let b = Array(base.utf8)
        return (3...4).contains(b.count) && (b[0] == UInt8(ascii: "K") || b[0] == UInt8(ascii: "W")) &&
            b.allSatisfy { $0 >= UInt8(ascii: "A") && $0 <= UInt8(ascii: "Z") }
    }

    /// 51.0 -> "51 kW", 0.25 -> "250 W", 0.028 -> "28 W".
    static func powerText(_ kw: Double) -> String {
        if kw < 0 { return "" }
        if kw >= 1.0 { return trimZeros(javaFixed(kw, 2)) + " kW" }
        return trimZeros(javaFixed(kw * 1000.0, 1)) + " W"
    }

    private static func trimZeros(_ number: String) -> String {
        guard number.contains(".") else { return number }
        var s = number
        while s.hasSuffix("0") { s.removeLast() }                       // trimEnd('0')
        while s.hasSuffix(".") { s.removeLast() }                       // trimEnd('.')
        return s
    }

    /// Kotlin's String.format(Locale.US, "%.Nf", x) for x >= 0. Java takes the double's shortest
    /// decimal form (what "\(x)" prints: 2.675 -> "2.675") and rounds THAT half up -> "2.68";
    /// C's printf rounds the binary value (2.67499999...) -> "2.67". Decimal's .plain rounding = half
    /// up (away from zero); its text drops trailing zeros, which powerText trims anyway.
    private static func javaFixed(_ x: Double, _ decimals: Int) -> String {
        guard var exact = Decimal(string: "\(x)", locale: Locale(identifier: "en_US_POSIX")) else {
            return String(format: "%.\(decimals)f", x)                  // (not reached for a finite x)
        }
        var rounded = Decimal()
        NSDecimalRound(&rounded, &exact, decimals, .plain)
        return NSDecimalNumber(decimal: rounded).description(withLocale: Locale(identifier: "en_US_POSIX"))
    }

    /// The FCC's country codes -> names; the US gets none ("Springfield, IL" is enough).
    static func countryName(_ code: String) -> String {
        switch code {
        case "US": return ""
        case "CA": return "Canada"
        case "MX": return "Mexico"
        case "VG": return "British Virgin Islands"
        default: return code
        }
    }

    /// The first line of fm.txt ("# ... - date 2026-10-01 - stations 22919") -> "FCC data of 2026-10-01".
    static func headerInfo(_ firstLine: String) -> String {
        guard let r = firstLine.range(of: #"date \d{4}-\d{2}-\d{2}"#, options: .regularExpression) else { return "" }
        return "FCC data of " + firstLine[r].dropFirst("date ".count)
    }

    // ------------------------------------------------------------ reading the files

    /// fm.txt or am.txt from the app's Resources/stations/, mapped into memory (the pages are read
    /// only when touched - like Kotlin's reader, which reads up to the group it wants). nil = not
    /// there (Kotlin: the asset can't be opened).
    private static func file(_ am: Bool) -> Data? {
        guard let url = Bundle.main.url(forResource: am ? fileAm : fileFm, withExtension: "txt",
                                        subdirectory: "stations") else { return nil }
        return try? Data(contentsOf: url, options: .mappedIfSafe)
    }

    /// Kotlin's readLine() loop: hands `body` one line at a time, without its "\n" or "\r\n";
    /// `body` returns false to stop. The text is UTF-8; a bad byte becomes "\u{FFFD}", as Java's
    /// reader does.
    static func lines(_ data: Data, _ body: (String) -> Bool) {
        data.withUnsafeBytes { (raw: UnsafeRawBufferPointer) in
            let bytes = raw.bindMemory(to: UInt8.self)
            var start = 0
            while start < bytes.count {
                var end = start
                while end < bytes.count && bytes[end] != UInt8(ascii: "\n") { end += 1 }
                var stop = end
                if stop > start && bytes[stop - 1] == UInt8(ascii: "\r") { stop -= 1 }
                let line = String(decoding: UnsafeBufferPointer(rebasing: bytes[start..<stop]), as: UTF8.self)
                if !body(line) { return }
                start = end + 1
            }
        }
    }
}
