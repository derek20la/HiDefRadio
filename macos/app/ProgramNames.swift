// ProgramNames.swift - names YOU give to HD programs (macOS port, build 68): the Android app's
// ProgramNames.kt (milestone 9b step 3b), line for line.
//
// E.g. "Deep Tracks" for KLOS 95.5 HD2, which the station itself only calls "SPS1". A name you
// give always wins over the station's - on the HD buttons, in the program line under the station
// ("HD2 · Deep Tracks"), on a new favorite, and in Control Center's Now Playing.
//
// Saved in the app's settings (UserDefaults) as one dictionary, Prefs.programNames - Android's
// SharedPreferences file "program_names" - one entry per frequency + program:
//     "95500000_1" -> "Deep Tracks"      (95.5 MHz, program 1 = HD2)
// so they survive restarts. Given on Android with a long press on an HD button; on the Mac with
// a right-click on it, Rename… (RadioView).

import Foundation

enum ProgramNames {
    /// The longest name you can type (MainActivity.MAX_NAME_LENGTH: keeps the buttons a sane size).
    static let maxLength = 24

    private static func key(_ freqHz: Int, _ program: Int) -> String { "\(freqHz)_\(program)" }

    private static func stored() -> [String: String] {
        UserDefaults.standard.dictionary(forKey: Prefs.programNames) as? [String: String] ?? [:]
    }

    /// Your name for this program, or nil if you haven't named it.
    static func get(_ freqHz: Int, _ program: Int) -> String? {
        guard let name = stored()[key(freqHz, program)], !name.allSatisfy(\.isWhitespace) else { return nil }
        return name
    }

    /// Saves a name. An empty name (or nil) removes it -> back to the station's name.
    static func set(_ freqHz: Int, _ program: Int, _ name: String?) {
        var names = stored()
        let clean = (name ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if clean.isEmpty { names.removeValue(forKey: key(freqHz, program)) }
        else { names[key(freqHz, program)] = String(clean.prefix(maxLength)) }
        UserDefaults.standard.set(names, forKey: Prefs.programNames)
    }

    /// The name to show: yours if you set one, otherwise the station's (ProgramInfo.nameFor - its
    /// own name for the program unless that only repeats the call sign `station`, else its type).
    static func label(_ freqHz: Int, _ program: ProgramInfo, station: String) -> String {
        get(freqHz, program.number) ?? program.nameFor(station)
    }
}
