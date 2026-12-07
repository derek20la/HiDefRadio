// FmBand.swift - the band of your region, a setting (macOS port, build 74): the Android app's
// FmBand.kt (milestone 9e step 2, 9c, 9i, 11b), line for line. Until build 74 the Mac was fixed to
// the Americas (Radio.stepped / parseFrequency, 75 µs, RBDS, the FCC list), and without 9i's 87.75.
//
//   minHz...maxHz           = what you may TYPE (click the VFD)
//   firstHz...lastHz, stepHz = the channels ❮ ❯ step through
//   extraHz                 = one extra channel below firstHz, or 0 (9i)
//
// 9i (Derek's idea): the Americas band starts at 87.75 MHz - the sound of analog TV channel 6.
// Some channel-6 TV stations (ATSC 3.0) still send an FM audio carrier there ("Franken FM"), in
// LA, Chicago and other cities. ❮ ❯ step 87.75, 87.9, 88.1 ... 107.9, so you can find one even if
// you never knew your town had it. Typed frequencies round to 0.05 MHz.
//
// The US uses channels 0.2 MHz apart on odd tenths (87.9, 88.1 ... 107.9), most of the world 0.1
// MHz. HD Radio is mostly an Americas thing, so AMERICAS is the default; the others are there for
// completeness.
//
// 9c: each region also has its AM band. Anything below 30 MHz is AM (Radio.amBelowHz); ❮ ❯ step
// through the AM channels then: the Americas 530-1700 kHz in 10 kHz steps, the rest of the world
// 531-1602 in 9 kHz steps. (The name "FmBand" stayed on Android; the setting is the region.)
//
// What else follows the region (as on Android): the FM de-emphasis (75 µs in the Americas and
// Brazil, 50 elsewhere), RBDS (North America's program-type names) or RDS, and the built-in FCC
// station list handed to the engine at a tune - the Americas only.

import Foundation

enum FmBand: String, CaseIterable, Sendable {
    case americas, world, japan, brazil

    /// The setting (Prefs.band; unknown or missing = the Americas). Any thread.
    static func current() -> FmBand {
        FmBand(rawValue: UserDefaults.standard.string(forKey: Prefs.band) ?? "") ?? .americas
    }

    /// Settings' names for them (strings.xml band_names).
    var name: String {
        switch self {
        case .americas: return "Americas (FM 87.75–107.9 MHz, 0.2 steps · AM 530–1700 kHz, 10 steps)"
        case .world: return "Europe and most of the world (FM 87.5–108.0, 0.1 · AM 531–1602, 9)"
        case .japan: return "Japan (FM 76.0–99.0, 0.1 · AM 531–1602, 9)"
        case .brazil: return "Brazil (FM 76.1–107.9, 0.2 · AM 530–1700, 10)"
        }
    }

    // ---- the band's numbers (FmBand.kt's constructor arguments) ----
    // Japan: 76-90 MHz, "wide FM" to 95 MHz (2014), and 95-99 MHz opened on 2025-05-19 (Derek found
    // it: AFN expanding on FM in Japan). 99-108 MHz may follow later.

    var minHz: Int { [.americas: 87_750_000, .world: 87_500_000, .japan: 76_000_000, .brazil: 76_000_000][self]! }
    var maxHz: Int { [.americas: 107_900_000, .world: 108_000_000, .japan: 99_000_000, .brazil: 108_000_000][self]! }
    var firstHz: Int { [.americas: 87_900_000, .world: 87_500_000, .japan: 76_000_000, .brazil: 76_100_000][self]! }
    var lastHz: Int { [.americas: 107_900_000, .world: 108_000_000, .japan: 99_000_000, .brazil: 107_900_000][self]! }
    var stepHz: Int { self == .americas || self == .brazil ? 200_000 : 100_000 }
    var extraHz: Int { self == .americas ? 87_750_000 : 0 }
    // 9c: the AM band (typing and ❮ ❯ use the same grid)
    var amFirstHz: Int { self == .americas || self == .brazil ? 530_000 : 531_000 }
    var amLastHz: Int { self == .americas || self == .brazil ? 1_700_000 : 1_602_000 }
    var amStepHz: Int { self == .americas || self == .brazil ? 10_000 : 9_000 }

    /// 11b step 2: FM de-emphasis in microseconds. Stations boost the treble by this much and the
    /// receiver turns it back down (that also turns the hiss down). 75 µs in the Americas (incl.
    /// Brazil) and South Korea, 50 µs everywhere else.
    var deemphasisUs: Int { self == .americas || self == .brazil ? 75 : 50 }

    /// 9i: every channel ❮ ❯ can land on, lowest first (extraHz, then the grid).
    var channels: [Int] {
        let grid = (0...(lastHz - firstHz) / stepHz).map { firstHz + $0 * stepHz }
        return extraHz > 0 ? [extraHz] + grid : grid
    }

    /// 9c: every AM channel, lowest first.
    var amChannels: [Int] {
        (0...(amLastHz - amFirstHz) / amStepHz).map { amFirstHz + $0 * amStepHz }
    }

    /// Can you tune here by typing it? 9c: the FM range, or an AM channel.
    func contains(_ hz: Int) -> Bool {
        if hz < Radio.amBelowHz { return (amFirstHz...amLastHz).contains(hz) && (hz - amFirstHz) % amStepHz == 0 }
        return (minHz...maxHz).contains(hz)
    }

    /// ❮ (up = false) or ❯ (up = true): the next channel. Always lands ON a channel (101.2 ❯ ->
    /// 101.3 in the Americas), and wraps round at the ends of the band (107.9 ❯ -> 87.75).
    func step(_ hz: Int, up: Bool) -> Int {
        let list = hz < Radio.amBelowHz ? amChannels : channels           // 9c: AM steps stay on AM
        return up ? (list.first { $0 > hz } ?? list[0])                     // wrap to the bottom
                  : (list.last { $0 < hz } ?? list[list.count - 1])         // wrap to the top
    }

    /// 9c: what you typed -> Hz, or nil if it's no frequency of this band. Numbers from 100 up are
    /// kHz (AM): "1260" -> 1_260_000. Anything else is MHz (FM), rounded to 0.05 MHz: "105.1" ->
    /// 105_100_000, "87.75" -> 87_750_000. A comma works as a decimal point too ("105,1").
    func parseTyped(_ text: String) -> Int? {
        guard let v = Double(text.trimmingCharacters(in: .whitespaces).replacingOccurrences(of: ",", with: ".")) else {
            return nil
        }
        let hz: Int
        if v >= 100, v < 10_000, v >= Double(amFirstHz / 1000 - 50) { hz = Int(v.rounded()) * 1000 }     // kHz
        else if v >= 1, v < 1000 { hz = Int((v * 20).rounded()) * 50_000 }                                // MHz
        else { return nil }
        return contains(hz) ? hz : nil
    }

    /// The message for a typed frequency outside the band (strings.xml bad_frequency):
    /// "Enter FM 87.75–107.9 MHz, or AM 530–1700 kHz (10 kHz steps)".
    var badFrequencyText: String {
        "Enter FM \(Details.mhzText(minHz))–\(Details.mhzText(maxHz)) MHz, or AM \(amFirstHz / 1000)–\(amLastHz / 1000) kHz (\(amStepHz / 1000) kHz steps)"
    }
}
