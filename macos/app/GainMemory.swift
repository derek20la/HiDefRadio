// GainMemory.swift - the auto gain that worked for each frequency, remembered (macOS port,
// build 49): the Android app's GainMemory.kt, line for line.
//
// The next time you tune there, the engine's auto-gain checks that gain first and skips its
// search if it still fits (doAutoGain in engine.cpp). Radio.swift saves it when the engine's gain
// watchdog says so (hidef_watch_gain's "remember": the station has been synced and a TESTED gain
// has stayed the same for 20 s) - the engine decides, this app only keeps it, as on Android.
//
// From GainMemory.kt's own notes:
//   - Build 39: on FM the remembered gain is where the quality sweep STARTS (doAutoGainFm): it has
//     to show HD and is compared with its neighbours; only a tested gain gets in here. Since build
//     42 the AM auto-gain measures on every tune and only logs a remembered AM gain.
//   - Build 39a: for such a tested FM gain a second note is kept: how far the HD sideband stood
//     out of the noise when the gain was chosen. With it the next tune needs ONE look to see that
//     the gain is still good - no search.
//
// Stored in the app's settings (UserDefaults) as two dictionaries - Android's two
// SharedPreferences files: Prefs.gainMemory (frequency in Hz, as text -> the gain in tenths of a
// dB) and Prefs.gainQuality (frequency -> gain * 1000 + quality, both in tenths of a dB).

import Foundation

enum GainMemory {
    private static func stored(_ key: String) -> [String: Int] {
        UserDefaults.standard.dictionary(forKey: key) as? [String: Int] ?? [:]
    }

    /// The remembered gain for freqHz in tenths of a dB, or -1 = none.
    static func get(_ freqHz: Int) -> Int {
        stored(Prefs.gainMemory)[String(freqHz)] ?? -1
    }

    /// Build 39a: what is known about the remembered gainTenths of freqHz: -1 = nothing (AM, or
    /// not known), 0 = it was tested, more = tested, and its HD sideband stood this many tenths of
    /// a dB over the noise floor then. A note for another gain doesn't count.
    static func quality(_ freqHz: Int, _ gainTenths: Int) -> Int {
        let packed = stored(Prefs.gainQuality)[String(freqHz)] ?? -1
        return packed >= 0 && packed / 1000 == gainTenths ? packed % 1000 : -1
    }

    /// Remembers gainTenths for freqHz - only writes what is different. qualityTenths: see
    /// quality(); -1 = nothing to note (AM). Returns true if the gain itself was new.
    @discardableResult
    static func set(_ freqHz: Int, _ gainTenths: Int, _ qualityTenths: Int = -1) -> Bool {
        let key = String(freqHz)
        if qualityTenths >= 0 && quality(freqHz, gainTenths) != qualityTenths {
            var notes = stored(Prefs.gainQuality)
            notes[key] = gainTenths * 1000 + min(qualityTenths, 999)
            UserDefaults.standard.set(notes, forKey: Prefs.gainQuality)
        }
        if get(freqHz) == gainTenths { return false }
        var gains = stored(Prefs.gainMemory)
        gains[key] = gainTenths
        UserDefaults.standard.set(gains, forKey: Prefs.gainMemory)
        return true
    }

    /// T3-pre (build 65): forgets freqHz's gain and its quality note, so the next Auto tune there
    /// searches afresh - the gain sweep's step 0 (Android: GainMemory.forget). Returns true if a
    /// gain was remembered.
    @discardableResult
    static func forget(_ freqHz: Int) -> Bool {
        let key = String(freqHz)
        var notes = stored(Prefs.gainQuality)
        if notes.removeValue(forKey: key) != nil {
            UserDefaults.standard.set(notes, forKey: Prefs.gainQuality)
        }
        var gains = stored(Prefs.gainMemory)
        guard gains.removeValue(forKey: key) != nil else { return false }
        UserDefaults.standard.set(gains, forKey: Prefs.gainMemory)
        return true
    }

    /// For how many frequencies a gain is remembered.
    static func count() -> Int {
        stored(Prefs.gainMemory).count
    }

    /// Forgets them all: auto-gain searches afresh on every station (and remembers again).
    static func clear() {
        UserDefaults.standard.removeObject(forKey: Prefs.gainMemory)
        UserDefaults.standard.removeObject(forKey: Prefs.gainQuality)
    }
}
