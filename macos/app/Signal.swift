// Signal.swift - what the engine says about the station (macOS port, step 2b-2): the signal
// details and the programs on the air, read the way the Android app reads them.

import Foundation

/// The signal details: hidef_get_signal()'s "key=value" lines (engine.cpp lists the keys), read as
/// Signal.parse() in the Android app's Signal.kt reads them. A key that is missing or doesn't read
/// as a number gives the same default as there. 2b-2 names the keys the window uses; 2b-3 adds the
/// details table's.
struct Signal: Sendable {
    let values: [String: String]

    /// Nothing known (the radio is off, or tuning) - Android's Signal.NONE.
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

    // Signal.kt's four readers.
    func str(_ key: String) -> String { values[key] ?? "" }
    func bool(_ key: String) -> Bool { values[key] == "1" }
    func float(_ key: String, _ orElse: Float = -1) -> Float { values[key].flatMap { Float($0) } ?? orElse }
    func int(_ key: String, _ orElse: Int = -1) -> Int { values[key].flatMap { Int($0) } ?? orElse }

    var synced: Bool { bool("synced") }               // HD sync to SHOW (with the 1.5 s grace)
    var station: String { str("station") }           // the HD station's name ("" = not yet)
    var am: Bool { bool("am") }                       // an AM station (no MER)
    var merLower: Float { float("merLower", 0) }      // MER of each sideband, dB
    var merUpper: Float { float("merUpper", 0) }
    var ber: Float { float("ber") }                   // bit error rate 0..1 (-1 = none yet)
    var gainDb: Float { float("gainDb") }             // tuner gain (-1 = the tuner's AGC)
    var gainAuto: Bool { bool("gainAuto") }
    var audioSource: String { str("audioSource") }    // hd / analog / auto
    var blendState: String { str("blendState") }      // Auto's blend: analog / toHd / hd / toAnalog ...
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

    static func parse(_ text: String) -> [ProgramInfo] {
        text.split(separator: "\n").compactMap { line in
            let f = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
            guard f.count >= 5, let n = Int(f[0]) else { return nil }
            return ProgramInfo(number: n, type: f[1], name: f[2], artist: f[3], title: f[4])
        }
    }
}
