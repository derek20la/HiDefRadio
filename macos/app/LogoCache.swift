// LogoCache.swift - every station logo received, saved (macOS port, step 2d-2): the Android app's
// LogoCache.kt, line for line, its notes carried over.
//
// Where Swift has to differ from the Kotlin, it says so at the spot:
//   - the folder: Android's private files/logos/ -> the Mac's
//     ~/Library/Application Support/io.github.derek20la.hidefradio.mac/logos/;
//   - hidden files (Finder may leave a .DS_Store there) are not logos - left out of every list;
//   - Kotlin's File.renameTo -> POSIX rename(), which it is on Android too (a file already there
//     under the new name is replaced);
//   - Kotlin's @Synchronized -> an NSLock (Radio reads the owner on the engine queue, the
//     pictures on the main thread, and saves on a files queue).

import Foundation
import os

/// Milestone 9d step 3 (decision 17): remembers every station logo we receive,
/// one file per frequency + program, e.g. "101.1-HD2.img" in the app's own
/// folder (Application Support/.../logos/).
///
/// Why: logos take a while to arrive after tuning (stations repeat them every
/// few minutes). With the cache the window shows the logo straight away, and
/// (9e - on the Mac, step 2e) the preset tiles show it as a thumbnail even when
/// you're not tuned in.
///
/// The files are whatever the station sent (PNG or JPEG) - NSImage works that
/// out by itself when it decodes them, so they all end in ".img".
///
/// Build 10: a logo knows its OWNER. A frequency is not a station: on 91.1 west of
/// LA KDSC's HD logo was saved one evening, and the next morning 91X from
/// MX played on the same frequency under "Classical". So the file
/// name carries who the picture belongs to - the HD station's name as it sent it
/// (letters and digits, upper case) and, once the app has worked it out, that
/// station's own RDS code:
///     91.1-HD1.img                  as saved by Android builds 1-9 (owner not known)
///     91.1-HD1-KDSC.img             the HD named itself KDSC
///     91.1-HD1-KDSC-19C2.img        ... and its analog sends the RDS code 19C2
/// A saved logo is shown unless something says it is another station's: the HD on the
/// air names itself differently, or the analog you hear sends another RDS code than
/// the owner's (fits). No RDS, or an owner without a code = no contradiction = shown.
/// The same owner is handed to the engine before a tune (hidef_set_hd_owner, in
/// Radio.startStream), which is how it knows a foreign code at once. Files without an
/// owner are shown and get theirs the next time that station's HD is received.
enum LogoCache {
    private static let log = Logger(subsystem: "io.github.derek20la.hidefradio.mac", category: "logos")

    /// Where the logos are kept: Application Support/<the app's bundle id>/logos/ (Android:
    /// files/logos/). A variable only so that the name check (STATUS.md, 2d-2) can point it at a
    /// scratch folder; the app never changes it.
    nonisolated(unsafe) static var folder: URL =
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("io.github.derek20la.hidefradio.mac", isDirectory: true)
            .appendingPathComponent("logos", isDirectory: true)

    // Kotlin's @Synchronized (the object's own lock): owner, save, setOwner (and here clear and
    // version too). `nonisolated(unsafe)`: the lock - not an actor - guards these.
    private static let lock = NSLock()
    nonisolated(unsafe) private static var versionValue = 0

    /// 9e step 1: goes up by one whenever a logo is saved (or renamed, or they are cleared), so
    /// the pictures - and the preset tiles (2e) - know when to load again.
    static var version: Int { lock.withLock { versionValue } }

    /// 101_100_000 Hz, program 1 -> "101.1-HD2"; AM (9c) 1_260_000 Hz -> "1260k-HD1".
    static func key(_ freqHz: Int, _ program: Int) -> String {
        let freq = freqHz >= 30_000_000
            ? Details.mhzText(freqHz)                       // FM: MHz (9i: "87.75" too)
            : "\(freqHz / 1000)k"                           // AM: kHz
        return "\(freq)-HD\(program + 1)"
    }

    // ---- build 10: the owner in the file name ----

    /// Whose logo a file is: the HD station's name in file-name form ("" = not known) and its own
    /// RDS code ("" = not known).
    struct Owner: Equatable, Sendable {
        let name: String
        let pi: String
    }

    /// A station name in file-name form: upper case, letters and digits only, at most 12
    /// ("KDSC-FM" -> "KDSCFM", "Go Country" -> "GOCOUNTRY"). The engine compares names
    /// the same way (ident::ownerKey in stationid.hpp) - keep the two alike.
    static func ownerKey(_ name: String) -> String {
        let kept = name.uppercased(with: Locale(identifier: "en_US")).unicodeScalars
            .filter { ("A"..."Z").contains($0) || ("0"..."9").contains($0) }
        return String(String(String.UnicodeScalarView(kept)).prefix(12))
    }

    /// "19c2" -> "19C2"; anything that is not four hex digits -> "".
    private static func piKey(_ pi: String) -> String {
        let p = pi.trimmingCharacters(in: .whitespacesAndNewlines).uppercased(with: Locale(identifier: "en_US"))
        let hex = p.unicodeScalars.allSatisfy { ("0"..."9").contains($0) || ("A"..."F").contains($0) }
        return p.utf16.count == 4 && hex ? p : ""
    }

    /// "91.1-HD1", "KDSC", "19C2" -> "91.1-HD1-KDSC-19C2.img" (no code without a name).
    static func fileName(_ key: String, _ owner: String, _ pi: String) -> String {
        if owner.isEmpty { return "\(key).img" }
        if pi.isEmpty { return "\(key)-\(owner).img" }
        return "\(key)-\(owner)-\(pi).img"
    }

    /// The owner written in a file name ("91.1-HD1-KDSC-19C2.img" -> KDSC, 19C2).
    static func ownerOf(_ fileName: String) -> Owner {
        // freq - HDn - owner - code: neither the frequency ("91.1", "1260k") nor an owner has a "-" in it
        let p = parts(fileName)
        return Owner(name: p.count > 2 ? p[2] : "", pi: piKey(p.count > 3 ? p[3] : ""))
    }

    /// Kotlin's fileName.removeSuffix(".img").split('-'): the name's pieces, empty ones too.
    private static func parts(_ fileName: String) -> [String] {
        let base = fileName.hasSuffix(".img") ? String(fileName.dropLast(4)) : fileName
        return base.split(separator: "-", omittingEmptySubsequences: false).map(String.init)
    }

    /// Is this file the logo of `key` ("91.1-HD1"), whoever owns it?
    private static func isFor(_ name: String, _ key: String) -> Bool {
        name.hasSuffix(".img") && (name == "\(key).img" || name.hasPrefix("\(key)-"))
    }

    /// The files in the folder (Kotlin: dir.listFiles() filtered by isFile; none if there is no
    /// folder yet). Mac: hidden files (.DS_Store) left out.
    private static func files() -> [URL] {
        let urls = (try? FileManager.default.contentsOfDirectory(
            at: folder, includingPropertiesForKeys: [.isRegularFileKey], options: [.skipsHiddenFiles])) ?? []
        return urls.filter { (try? $0.resourceValues(forKeys: [.isRegularFileKey]).isRegularFile) == true }
    }

    /// The file holding the logo of this frequency + program (one at most), or nil.
    private static func find(_ freqHz: Int, _ program: Int) -> URL? {
        let key = Self.key(freqHz, program)
        return files().first { isFor($0.lastPathComponent, key) }
    }

    /// All the saved logos of one frequency (HD1, HD2 ...).
    private static func filesOf(_ freqHz: Int) -> [URL] {
        // Kotlin: key(freqHz, 0).substringBeforeLast("HD") -> "91.1-" (all of it if there's no "HD")
        let k = key(freqHz, 0)
        let prefix = k.range(of: "HD", options: .backwards).map { String(k[..<$0.lowerBound]) } ?? k
        return files().filter { $0.lastPathComponent.hasSuffix(".img") && $0.lastPathComponent.hasPrefix(prefix + "HD") }
    }

    // owner() is asked every second (the pictures) - remember the answer until a file changes.
    nonisolated(unsafe) private static var ownerKnownFor = ""
    nonisolated(unsafe) private static var ownerKnown: Owner? = nil

    /// Whose HD the saved logos of this frequency belong to, read from the file names
    /// (the HD1 file first). nil = no saved logo there, or none that knows its owner.
    static func owner(_ freqHz: Int) -> Owner? {
        lock.withLock {
            let asked = "\(freqHz)/\(versionValue)"
            if asked == ownerKnownFor { return ownerKnown }
            let owners = filesOf(freqHz).map(\.lastPathComponent).sorted().map(ownerOf).filter { !$0.name.isEmpty }
            let found = owners.first { !$0.pi.isEmpty } ?? owners.first
            ownerKnownFor = asked
            ownerKnown = found
            return found
        }
    }

    /// May the logo saved for this frequency be shown right now? Not when something says it
    /// is another station's:
    ///  - the HD on the air names itself differently than the logo's owner, or
    ///  - you HEAR the analog and it sends another RDS code than the owner's.
    /// Everything else - no owner in the file name, no code, no RDS - is no contradiction.
    /// station = the HD's name ("" = none received), rdsPi = the analog's confirmed code.
    static func fits(_ freqHz: Int, _ station: String, _ analogHeard: Bool, _ rdsPi: String) -> Bool {
        guard let o = owner(freqHz) else { return true }
        let name = ownerKey(station)
        if !station.isEmpty && !name.isEmpty && name != o.name { return false }
        let pi = piKey(rdsPi)
        if analogHeard && !o.pi.isEmpty && !pi.isEmpty && pi != o.pi { return false }
        return true
    }

    /// The saved logo, or nil if we've never received one for this frequency + program.
    static func load(_ freqHz: Int, _ program: Int) -> Data? {
        find(freqHz, program).flatMap { try? Data(contentsOf: $0) }
    }

    /// Saves a logo - but only if it's new or different (saves disk writes).
    /// Build 10: owner = the HD station's name as it sent it, ownerPi = that station's own
    /// RDS code in hex (either may be "" when not known yet - setOwner adds them later).
    /// A logo saved under a new owner removes the frequency's logos of any OTHER owner:
    /// they are another station's pictures.
    static func save(_ freqHz: Int, _ program: Int, _ bytes: Data, _ owner: String = "", _ ownerPi: String = "") {
        if bytes.isEmpty { return }
        lock.withLock {
            let key = Self.key(freqHz, program)
            let old = find(freqHz, program)
            // No name known at this moment: keep the owner the file already has.
            let had = old.map { ownerOf($0.lastPathComponent) } ?? Owner(name: "", pi: "")
            let newName = ownerKey(owner)
            let name = newName.isEmpty ? had.name : newName
            let newPi = piKey(ownerPi)
            let pi = name == had.name ? (newPi.isEmpty ? had.pi : newPi) : newPi
            let target = folder.appendingPathComponent(fileName(key, name, pi))
            // the same picture as saved (Kotlin: same length, then the same bytes)
            if let old, let saved = try? Data(contentsOf: old), saved == bytes {
                if old.lastPathComponent != target.lastPathComponent && rename(old.path, target.path) == 0 {
                    versionValue += 1                       // the same picture - now with its owner
                    log.info("Logo \(old.lastPathComponent, privacy: .public) is now \(target.lastPathComponent, privacy: .public)")
                }
                return
            }
            do {
                try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
                try bytes.write(to: target)
            } catch {
                log.error("Could not save logo \(target.lastPathComponent, privacy: .public): \(error.localizedDescription, privacy: .public)")
                return
            }
            if let old, old.lastPathComponent != target.lastPathComponent { try? FileManager.default.removeItem(at: old) }
            if !name.isEmpty {
                for f in filesOf(freqHz) {
                    let o = ownerOf(f.lastPathComponent).name
                    if !o.isEmpty && o != name && (try? FileManager.default.removeItem(at: f)) != nil {
                        log.info("Removed \(f.lastPathComponent, privacy: .public): this frequency's HD is \(name, privacy: .public) now")
                    }
                }
            }
            versionValue += 1
            log.info("Saved logo \(target.lastPathComponent, privacy: .public) (\(bytes.count) bytes)")
        }
    }

    /// Build 10: writes the owner into the names of this frequency's saved logos - for logos
    /// saved before the name or the code was known (the code takes a few seconds to work
    /// out), and when the station's code turns out to be another one than remembered. Logos
    /// of a DIFFERENT owner are left alone (they go when that frequency's new station sends
    /// its own). pi = "" keeps the code a file has.
    static func setOwner(_ freqHz: Int, _ owner: String, _ pi: String) {
        let name = ownerKey(owner)
        if name.isEmpty { return }
        lock.withLock {
            var renamed = 0
            for f in filesOf(freqHz) {
                let o = ownerOf(f.lastPathComponent)
                if !o.name.isEmpty && o.name != name { continue }
                let key = parts(f.lastPathComponent).prefix(2).joined(separator: "-")       // "91.1-HD1"
                let newPi = piKey(pi)
                let target = f.deletingLastPathComponent().appendingPathComponent(fileName(key, name, newPi.isEmpty ? o.pi : newPi))
                if target.lastPathComponent == f.lastPathComponent { continue }
                if rename(f.path, target.path) == 0 {
                    renamed += 1
                    log.info("Logo \(f.lastPathComponent, privacy: .public) is now \(target.lastPathComponent, privacy: .public)")
                } else {
                    log.error("Could not rename logo \(f.lastPathComponent, privacy: .public)")
                }
            }
            if renamed > 0 { versionValue += 1 }
        }
    }

    // ---- 13a step 2: Settings > Saved logos (Android: Settings > Storage > Clear saved data) ----

    /// How many logos are saved.
    static func count() -> Int { files().count }

    /// How much room they take, in bytes.
    static func bytes() -> Int {
        files().reduce(0) { $0 + ((try? $1.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0) }
    }

    /// Deletes every saved logo and returns how many there were. The pictures notice through
    /// version. (A station you're listening to sends its logos again, so those come back by
    /// themselves - fresh ones.)
    @discardableResult
    static func clear() -> Int {
        lock.withLock {
            var deleted = 0
            for f in files() {
                if (try? FileManager.default.removeItem(at: f)) != nil {
                    deleted += 1
                } else {
                    log.error("Could not delete logo \(f.lastPathComponent, privacy: .public)")
                }
            }
            versionValue += 1
            log.info("Cleared \(deleted) saved logos")
            return deleted
        }
    }
}
