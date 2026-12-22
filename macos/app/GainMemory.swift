// GainMemory.swift - per-frequency remembered auto-gain records (version 2, macOS).
//
// When a tune stays stable and unclipped in Auto mode for 20 s, the native engine produces a
// full GainRecord (gain, 20 s mean carrier/RMS/SNR, dynamic clip ceiling, carrier knee, and
// HD flag) and the app stores it under the frequency in Hz as 8 semicolon-separated integers
// inside one UserDefaults dictionary (Prefs.gainRecords), matching Android's GainMemory.kt.
//
// On the next Auto tune to that frequency, stage 1 runs a 2-burst fast verify against the
// record and skips the full scan if the RF levels, linearity, and HD presence still match;
// otherwise it rejects the record and runs a fresh full scan.
//
// Legacy version-1 dictionaries (Prefs.gainMemory and Prefs.gainQuality) are never read or
// counted; entries in them are cleaned up as frequencies are saved, forgotten, or cleared.

import Foundation

/// Remembered auto-gain record (version 2) for a single frequency.
/// All gain and RF level fields are in tenths of a dB (e.g. 297 = 29.7 dB, -142 = -14.2 dBFS),
/// matching core/src/gainrecord.hpp. `knee` and `snr` (when `hasHd` is false) use `none` (-10000).
struct GainRecord: Equatable, Sendable {
    static let version: Int = 2
    static let none: Int = -10000
    static let fieldCount: Int = 8

    let gain: Int
    let car: Int
    let rms: Int
    let snr: Int
    let clipHi: Int
    let knee: Int
    let hasHd: Bool

    init(gain: Int, car: Int, rms: Int, snr: Int, clipHi: Int, knee: Int, hasHd: Bool) {
        self.gain = gain
        self.car = car
        self.rms = rms
        self.snr = snr
        self.clipHi = clipHi
        self.knee = knee
        self.hasHd = hasHd
    }

    /// Serializes as 8 Int32 values in gainrecord::Record order, with version 2 first.
    var ints: [Int32] {
        [
            Int32(Self.version),
            Int32(clamping: gain),
            Int32(clamping: car),
            Int32(clamping: rms),
            Int32(clamping: snr),
            Int32(clamping: clipHi),
            Int32(clamping: knee),
            hasHd ? 1 : 0,
        ]
    }

    /// Reconstructs a version-2 GainRecord from 8 Int32 values, or nil if malformed / wrong version.
    init?(ints: [Int32]) {
        guard ints.count == Self.fieldCount, ints[0] == Int32(Self.version) else { return nil }
        let hd = ints[7]
        guard hd == 0 || hd == 1 else { return nil }
        self.gain = Int(ints[1])
        self.car = Int(ints[2])
        self.rms = Int(ints[3])
        self.snr = Int(ints[4])
        self.clipHi = Int(ints[5])
        self.knee = Int(ints[6])
        self.hasHd = hd == 1
    }
}

enum GainMemory {
    private static func storedRecords() -> [String: String] {
        UserDefaults.standard.dictionary(forKey: Prefs.gainRecords) as? [String: String] ?? [:]
    }

    private static func encode(_ record: GainRecord) -> String {
        record.ints.map(String.init).joined(separator: ";")
    }

    private static func decode(_ raw: String?) -> GainRecord? {
        guard let raw, !raw.isEmpty else { return nil }
        let parts = raw.split(separator: ";", omittingEmptySubsequences: false)
        guard parts.count == GainRecord.fieldCount else { return nil }
        var vals: [Int32] = []
        vals.reserveCapacity(GainRecord.fieldCount)
        for part in parts {
            guard let v = Int32(part) else { return nil }
            vals.append(v)
        }
        return GainRecord(ints: vals)
    }

    private static func removeLegacy(_ key: String) {
        for prefKey in [Prefs.gainMemory, Prefs.gainQuality] {
            guard var dict = UserDefaults.standard.dictionary(forKey: prefKey),
                  dict.removeValue(forKey: key) != nil else { continue }
            if dict.isEmpty {
                UserDefaults.standard.removeObject(forKey: prefKey)
            } else {
                UserDefaults.standard.set(dict, forKey: prefKey)
            }
        }
    }

    /// Returns the version-2 remembered record for `freqHz`, or nil if absent or malformed.
    static func get(_ freqHz: Int) -> GainRecord? {
        decode(storedRecords()[String(freqHz)])
    }

    /// Stores `record` for `freqHz` (writing only if different) and removes any legacy v1 entries
    /// for `freqHz`. Returns true if a write occurred.
    @discardableResult
    static func set(_ freqHz: Int, _ record: GainRecord) -> Bool {
        let key = String(freqHz)
        removeLegacy(key)
        let encoded = encode(record)
        var records = storedRecords()
        if records[key] == encoded { return false }
        records[key] = encoded
        UserDefaults.standard.set(records, forKey: Prefs.gainRecords)
        return true
    }

    /// Forgets `freqHz`'s remembered record (and any legacy v1 entries) so Auto scans afresh.
    /// Returns true if a valid version-2 record was present.
    @discardableResult
    static func forget(_ freqHz: Int) -> Bool {
        let key = String(freqHz)
        removeLegacy(key)
        var records = storedRecords()
        let removed = records.removeValue(forKey: key)
        if removed != nil {
            UserDefaults.standard.set(records, forKey: Prefs.gainRecords)
        }
        return decode(removed) != nil
    }

    /// Number of frequencies with a valid version-2 remembered record (legacy v1 is not counted).
    static func count() -> Int {
        storedRecords().values.reduce(0) { acc, raw in
            acc + (decode(raw) != nil ? 1 : 0)
        }
    }

    /// Forgets all remembered records and removes both legacy v1 preference dictionaries.
    static func clear() {
        UserDefaults.standard.removeObject(forKey: Prefs.gainRecords)
        UserDefaults.standard.removeObject(forKey: Prefs.gainMemory)
        UserDefaults.standard.removeObject(forKey: Prefs.gainQuality)
    }
}
