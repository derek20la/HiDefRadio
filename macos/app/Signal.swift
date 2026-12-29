// Signal.swift - what the engine says about the station (macOS port, steps 2b-2 / 2b-3): the
// signal details and the programs on the air, read the way the Android app reads them.

import Foundation

/// The signal details: hidef_get_signal()'s "key=value" lines (engine.cpp lists the keys), read
/// exactly as Signal.parse() in the Android app's Signal.kt reads them - 2b-3: every key, each
/// with Signal.kt's default when it is missing or doesn't read as a number, the same trimming, and
/// its derived values. (Signal.kt explains each one; the comments here are short.)
struct Signal: Sendable {
    let values: [String: String]

    /// Nothing known (the radio is off, or tuning) - Android's Signal.NONE = parse("").
    static let none = Signal(values: [:])

    /// "merLower=12.3" -> values["merLower"] = "12.3". Split at the FIRST "=" only, so a station
    /// name containing "=" stays whole.
    static func parse(_ text: String) -> Signal {
        var v: [String: String] = [:]
        for line in text.split(separator: "\n") {
            guard let eq = line.firstIndex(of: "=") else { continue }
            v[String(line[..<eq])] = String(line[line.index(after: eq)...])
        }
        return Signal(values: v)
    }

    // Signal.kt's four readers (its long() is Int here), plus its .trim() and .ifEmpty { }.
    func str(_ key: String) -> String { values[key] ?? "" }
    func bool(_ key: String) -> Bool { values[key] == "1" }
    func float(_ key: String, _ orElse: Float = -1) -> Float { values[key].flatMap { Float($0) } ?? orElse }
    func int(_ key: String, _ orElse: Int = -1) -> Int { values[key].flatMap { Int($0) } ?? orElse }
    func trimmed(_ key: String) -> String { str(key).trimmingCharacters(in: .whitespacesAndNewlines) }
    func str(_ key: String, ifEmpty: String) -> String { let s = str(key); return s.isEmpty ? ifEmpty : s }

    // ---- HD ----
    var synced: Bool { bool("synced") }               // what to SHOW (with the 1.5 s grace period)
    var locked: Bool { bool("locked") }               // the real sync state right now
    var everSynced: Bool { bool("everSynced") }
    var mode: String { str("mode") }                  // e.g. "MP1"
    var am: Bool { bool("am") }                       // an AM station (no MER)
    var offsetHz: Int { Int(float("offsetHz", 0)) }
    var merLower: Float { float("merLower", 0) }      // MER of each sideband, dB
    var merUpper: Float { float("merUpper", 0) }
    var merCount: Int { int("merCount", 0) }
    var berCount: Int { int("berCount", 0) }
    var ber: Float { float("ber") }                   // bit error rate 0..1 (-1 = none yet)
    var berAvg: Float { float("berAvg") }
    var berMin: Float { float("berMin") }
    var berMax: Float { float("berMax") }
    var kbps: Float { float("kbps", 0) }
    var crcErrors: Int { int("crcErrors", 0) }
    var syncMs: Int { int("syncMs") }                 // ms from tuning to the first sync / audio (-1 = not yet)
    var audioMs: Int { int("audioMs") }
    var tunedMs: Int { int("tunedMs", 0) }            // ms since tuning
    var station: String { trimmed("station") }
    var slogan: String { trimmed("slogan") }
    var hdOn: Bool { bool("hdOn") }                   // the HD decoder runs (off in Analog only)
    var hdStereo: Bool { bool("hdStereo") }
    var hdSearch: String { str("hdSearch", ifEmpty: "on") }   // on / rest / look (build 9)
    var hdLookIn: Int { int("hdLookIn", 0) }

    // ---- P3 line (dev builds, 2026-12-11): AM figures over the last ~15 s (engine.cpp, AmFigures) ----
    var p3Frames: Int { int("p3Frames", 0) }          // AM frames that carried P3 since the tune
    var amWinFrames: Int { int("amWinFrames", 0) }    // AM frames in the window (0 = none since the sync)
    var amMerLower: Float { float("amMerLower", -99) }   // primary carriers, true sides, dB (-99 = none)
    var amMerUpper: Float { float("amMerUpper", -99) }
    var p3MerS: Float { float("p3MerS", -99) }        // secondary / tertiary carriers, dB
    var p3MerT: Float { float("p3MerT", -99) }
    var p3HdrOk: Int { int("p3HdrOk", 0) }            // P3 headers fixed / all
    var p3Hdr: Int { int("p3Hdr", 0) }
    var p3PktOk: Int { int("p3PktOk", 0) }            // P3 audio packets with a good CRC / all
    var p3Pkt: Int { int("p3Pkt", 0) }

    // ---- gain ----
    var direct: Bool { bool("direct") }               // direct sampling: no tuner gain
    var gainNoEffect: Bool { bool("gainNoEffect") }   // rtl_tcp on AM: the gain changes nothing
    var gainSwept: Bool { bool("gainSwept") }
    var gainQuality: Int { Int(float("gainQuality", -1)) }
    var gainDb: Float { float("gainDb") }             // tuner gain (-1 = the tuner's AGC)
    var gainAuto: Bool { bool("gainAuto") }
    var peakDbfs: Float { float("peakDbfs", -99) }    // "no value" = -99 (quiet)
    var gainRemembered: Bool { bool("gainRemembered") }
    var gainSearchMs: Int { int("gainSearchMs") }

    // ---- what plays: the analog, the blend ----
    var audioSource: String { str("audioSource") }    // hd / analog / auto
    var analog: Bool { audioSource == "analog" || (audioSource == "auto" && str("blendState") == "analog") }
    var auto: Bool { audioSource == "auto" }
    var demodOn: Bool { bool("demodOn") }
    var fmCarrierDb: Float { float("fmCarrierDb", -99) }
    var fmQuietDb: Float { float("fmQuietDb", -99) }
    var fmOffsetHz: Int { Int(float("fmOffsetHz", 0)) }
    var fmLoadPct: Int { int("fmLoadPct", 0) }
    var fmStereoMode: String { str("fmStereoMode", ifEmpty: "auto") }
    var fmPilot: Bool { bool("fmPilot") }
    var fmPilotPct: Float { float("fmPilotPct", 0) }
    var fmStereoPct: Int { int("fmStereoPct", 0) }
    var hdLoadPct: Int { int("hdLoadPct", 0) }
    var cpuCore: Int { int("cpuCore", -1) }
    var cpuMhz: Int { int("cpuMhz", -1) }
    var cpuMaxMhz: Int { int("cpuMaxMhz", -1) }
    var blendState: String { str("blendState", ifEmpty: "off") }
    var blendAligned: Bool { bool("blendAligned") }
    var blendMismatch: Bool { bool("blendMismatch") }
    var blendToHd: Int { int("blendToHd", 0) }
    var blendToAnalog: Int { int("blendToAnalog", 0) }
    var blendDips: Int { int("blendDips", 0) }
    var blendHdSecs: Int { int("blendHdSecs", 0) }
    var blendSinceSecs: Int { int("blendSinceSecs", 0) }
    var blendMatchDb: Float { float("blendMatchDb", 0) }
    var blendReason: String { str("blendReason") }
    var blendSilent: Bool { bool("blendSilent") }
    var blendSilentSecs: Int { int("blendSilentSecs", 0) }
    var blendSilences: Int { int("blendSilences", 0) }

    // ---- the alignment and the dongle's clock ----
    var alignState: String { str("alignState", ifEmpty: "waiting") }
    var alignMs: Float { float("alignMs", 0) }
    var alignFrames: Int { int("alignFrames", 0) }
    var alignCorr: Float { float("alignCorr", 0) }
    var alignLastCorr: Float { float("alignLastCorr", 0) }      // the latest try's, accepted or not
    var alignInverted: Bool { bool("alignInverted") }  // 1.5.1: the HD is the analog upside down (the blend inverts it)
    var alignGainDb: Float { float("alignGainDb", 0) }
    var alignCount: Int { int("alignCount", 0) }
    var alignTries: Int { int("alignTries", 0) }
    var alignJumps: Int { int("alignJumps", 0) }
    var clockState: String { str("clockState", ifEmpty: "off") }
    var clockPpm: Float { float("clockPpm", 0) }
    var clockUnused: String { str("clockUnused") }
    var clockUnusedPpm: Float { float("clockUnusedPpm", 0) }

    // ---- RDS, and whose station this is ----
    var rdsSync: Bool { bool("rdsSync") }
    var rdsBler: Int { int("rdsBler", 100) }
    var rdsPi: String { trimmed("rdsPi") }
    var rdsCall: String { trimmed("rdsCall") }
    var rdsCallMaybe: String { trimmed("rdsCallMaybe") }
    var rdsPs: String { trimmed("rdsPs") }
    var rdsPsSecs: Int { int("rdsPsSecs", 0) }
    /// M12 step 2 (Signal.kt's rdsName; on the Mac since 2e-1, for analog-only favorites): the
    /// station's name from RDS - its call letters, else a PS that has stood still for
    /// RDS_NAME_AFTER_S and doesn't scroll; "" if neither.
    var rdsName: String {
        if !rdsCall.isEmpty { return rdsCall }
        return rdsPsSecs >= Signal.RDS_NAME_AFTER_S && rdsPsChanges < Signal.PS_SCROLLING_CHANGES ? rdsPs : ""
    }
    var rdsPsChanges: Int { int("rdsPsChanges", 0) }
    var rdsRt: String { trimmed("rdsRt") }
    var rdsPsText: String { trimmed("rdsPsText") }
    var rdsRtOther: String { trimmed("rdsRtOther") }
    var rdsTitle: String { trimmed("rdsTitle") }
    var rdsArtist: String { trimmed("rdsArtist") }
    var rdsPty: Int { int("rdsPty", -1) }
    /// Build 77 (Signal.kt's rdsLine1 / rdsLine2 - M12, build 37): "what's on" from RDS, for the
    /// window's song lines on an RDS station. The tagged song (RT+) first: its title over its
    /// artist. Else a station that scrolls its song through the PS (91X, Z90, Magic 92.5, Alt
    /// 98.7) gets the whole scrolled message, put back together (rdsPsText, psstitch.hpp), steady
    /// once it has gone round once - and under it whatever its RadioText says that isn't already
    /// in it (91X's app ad; rdsRtOther). Else the RadioText alone.
    var rdsLine1: String {
        if !rdsTitle.isEmpty { return rdsTitle }
        if !rdsPsText.isEmpty { return rdsPsText }
        return rdsRt
    }
    var rdsLine2: String {
        if !rdsTitle.isEmpty { return rdsArtist }
        if !rdsPsText.isEmpty { return rdsRtOther }
        return ""
    }
    var hdSame: Int { int("hdSame", 0) }              // HD_SAME_... (below)
    var hdSameCall: String { trimmed("hdSameCall") }
    var hdOtherName: String { trimmed("hdOtherName") }
    var hdOwnPi: String { trimmed("hdOwnPi") }
    var hdContest: Int { int("hdContest", 0) }        // HD_CONTEST_... (below)
    /// 1.5.2: the analog here is a station of its own, with a button after the HD's (Auto only) ...
    var analogProgram: Bool { bool("analogProgram") }
    /// ... and that is what plays.
    var analogSelected: Bool { bool("analogSelected") }

    // ---- analog AM ----
    var amLocked: Bool { bool("amLocked") }
    var amCarrierDb: Float { float("amCarrierDb", -99) }
    var amSnrDb: Float { float("amSnrDb", -99) }
    var amOffsetHz: Float { float("amOffsetHz", 0) }
    var amPilot: Bool { bool("amPilot") }
    var amPilotPct: Float { float("amPilotPct", 0) }
    var amStereoPct: Int { int("amStereoPct", 0) }
    var amBandwidth: Int { int("amBandwidth", 5000) }
    var amDeemph: Bool { int("amDeemph", 1) != 0 }
    var sourceLost: Bool { bool("sourceLost") }
    /// 1.5.2: the rtl_tcp connection is still open, but the samples stopped (engine: sourceLost=2).
    var sourceStalled: Bool { int("sourceLost", 0) == 2 }

    /// Signal.kt's hearsOther, from the reading alone (Radio.hearsOther: from the click on).
    var hearsOther: Bool { analogProgram ? analogSelected : otherHd && analog }

    // ---- derived (Signal.kt's own) ----
    /// The HD search rests on a station without HD (build 9).
    var hdResting: Bool { hdSearch == "rest" || hdSearch == "look" }
    /// The HD here is ANOTHER station's - once the audio has said so too (M12 step 2).
    /// 1.5.2: or, without any RDS, once the engine is sure by the audio alone (analogProgram).
    var otherHd: Bool {
        analogProgram || (hdSame == Signal.HD_SAME_NO && (alignState == "nomatch" || hdContest == Signal.HD_CONTEST_CONFIRMED))
    }
    /// Two stations share this frequency, and the analog now is the HD station's own again (build 13).
    var ownAnalogBack: Bool {
        hdContest == Signal.HD_CONTEST_CONFIRMED && !hdOwnPi.isEmpty && rdsPi.lowercased() == hdOwnPi.lowercased()
    }
    /// 1.5.2: the OTHER station's name, for the analog's button ("" = not known). While the HD
    /// station's own analog is back for a moment, RDS says that one's name - so not then. And
    /// hdSameCall is another station's only as long as the verdict says so.
    var analogName: String {
        let call = hdSame == Signal.HD_SAME_NO ? hdSameCall : ""
        return ownAnalogBack || rdsName.isEmpty ? call : rdsName
    }
    /// The HD stands alone: the analog here is another station's (build 10).
    var blendAlone: Bool { blendState == "alone" }
    /// Synced a moment ago, lost it, and still inside the grace period.
    var holding: Bool { synced && !locked }
    /// Build 50: no reading at all (Signal.none - a tune is under way, or the radio is off). Its
    /// defaults read like a real state ("searching", "off (Digital only)"), so the window says
    /// "tuning" instead. The Mac's own: build 50 did the same in the Android app, and build 51 took
    /// it out again there (Derek: on Android the moment was never visible - details closed on a
    /// phone, a fraction of a second on a tablet). Here the details pane is always open.
    var isNone: Bool { values.isEmpty }

    static let RDS_NAME_AFTER_S = 15                  // M12: a PS this steady (s) is the station's name
    static let PS_SCROLLING_CHANGES = 3              // a PS changed this often = scrolling text (build 36)
    static let HD_SAME_UNKNOWN = 0, HD_SAME_YES = 1, HD_SAME_NO = 2              // = blend::SameStation
    static let HD_CONTEST_NONE = 0, HD_CONTEST_SUSPECTED = 1, HD_CONTEST_CONFIRMED = 2   // = ident::CONTEST_*

    /// 0.000131 -> "0.01%", -1 -> "-" (always a dot).
    static func percent(_ ber: Float, _ decimals: Int = 2) -> String {
        ber < 0 ? "-" : String(format: "%.\(decimals)f%%", ber * 100)
    }

    /// 2160 -> "2.16 s", -1 -> "-".
    static func seconds(_ ms: Int) -> String {
        ms < 0 ? "-" : String(format: "%.2f s", Double(ms) / 1000)
    }
}

/// One program on the air: a line of hidef_get_programs() - number (0 = HD1), type, the
/// program's name, artist and title, TAB-separated (engine.cpp; the engine replaces TABs and
/// new-lines inside the fields with spaces).
struct ProgramInfo: Sendable, Identifiable {
    let number: Int
    let type: String
    let name: String
    let artist: String
    let title: String

    var id: Int { number }

    /// 9d step 4 (Program.kt's nameFor; on the Mac since 2e-1, for the favorites' labels): a short
    /// name for the program, or "" if there's nothing useful:
    ///  1. the station's own name for it ("ALT 98.7", "TikTok Radio"), unless it's a generic one
    ///     like "MPS", "SPS1" or "HD-2" (KLOS, KKGO), or just the station's call sign (KRTH calls
    ///     its HD1 "KRTH" - "HD1 · KRTH" under the big "KRTH" tells you nothing);
    ///  2. otherwise the program type ("Rock"), unless it's "None" / "Unknown".
    /// station = the station name, e.g. "KRTH" ("" = not known yet). (On Android, names you give a
    /// program yourself - ProgramNames - win over both; the Mac has none yet.)
    func nameFor(_ station: String) -> String {
        let sig = name.trimmingCharacters(in: .whitespacesAndNewlines)
        if !sig.isEmpty && !ProgramInfo.isGeneric(sig) && !ProgramInfo.sameStation(sig, station) { return sig }
        if !type.allSatisfy(\.isWhitespace) && type != "None" && type != "Unknown" { return type }
        return ""
    }

    /// Names that don't tell you anything: MPS, SPS1..SPS7, HD1, HD-1, HD 1 - any case (Kotlin's
    /// GENERIC_NAME.matches: the whole name; its \d = 0-9).
    private static func isGeneric(_ s: String) -> Bool {
        s.range(of: "^(MPS|SPS[0-9]|HD[- ]?[0-9])$", options: [.regularExpression, .caseInsensitive]) != nil
    }

    /// "KRTH" = "KRTH", "krth-fm", "KRTH FM" (ignoring case and an "FM" ending).
    private static func sameStation(_ name: String, _ station: String) -> Bool {
        func callSign(_ s: String) -> String {
            var t = s.trimmingCharacters(in: .whitespacesAndNewlines).uppercased()
            if t.hasSuffix("FM") { t.removeLast(2) }                        // removeSuffix("FM")
            while t.hasSuffix("-") || t.hasSuffix(" ") { t.removeLast() }   // trimEnd('-', ' ')
            return t
        }
        return !station.allSatisfy(\.isWhitespace) && callSign(name) == callSign(station)
    }

    static func parse(_ text: String) -> [ProgramInfo] {
        text.split(separator: "\n").compactMap { line in
            let f = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
            guard f.count >= 5, let n = Int(f[0]) else { return nil }
            return ProgramInfo(number: n, type: f[1], name: f[2], artist: f[3], title: f[4])
        }
    }
}
