// Recorder.swift - recording: the ⏺ button (macOS port, step 2f). Android's Recorder.kt, ported.
//
// Two kinds, chosen in Settings > Recording > "⏺ records":
//  - AUDIO: what you hear (HD, analog or the blend), as an .aac file (macos/audio/aacwriter.h),
//    about 1 MB a minute. The copy is taken where the audio leaves the engine (the audio output's
//    tap), so it keeps recording while the sound is paused.
//  - IQ: the raw samples from the dongle / rtl_tcp server, untouched (the engine's IQ recorder,
//    engine.h hidef_start_iq_record), as a .cu8 file - about 180 MB a minute, so it stops by
//    itself after the IQ limit (Settings, 60 s unless you choose otherwise).
//  - or both at once.
//
// WHERE THE FILES GO (a Mac difference): Android asks for a folder the first time - it needs the
// permission. A Mac app may simply write, so recordings go to ~/Music/HiDef Radio (made at the
// first recording) unless another folder is chosen in Settings. (Not Downloads / Desktop /
// Documents as the default: macOS asks before an app writes there - maybe again after every
// ad-hoc-signed test build.)
//
// WHEN A RECORDING ENDS: ⏺ again (or ⌘R); another station, or anything else that restarts the
// stream (the Automatic gain - Radio.restartStream); Stop; Quit (stopForQuit - the files are
// complete before the dongle closes); or for IQ the limit, a full disk, or a disk too slow for
// 3 MB a second. Switching HD1 -> HD2 does NOT end it (same station, same file).
//
// 1.5.2 (build 89): THE GAIN LOG (Android's, Recorder.kt). With Settings > Recording > "Save a gain
// log with recordings" on, a small .txt goes next to the recording, with the same name: the
// station, the app version, the gain at the start, then one line per gain change - when, from ->
// to, and why. The engine makes the text (engine.h: hidef_gain_log_header / _take), so both apps
// write the same file; here it is only written out, once a second (watch()), each line straight to
// the file - a crash or a pulled cable leaves the log up to that second. With audio and IQ there is
// one log (named like the .aac). It ends with the recording. The .aac / .cu8 don't change.
//
// Main thread, except finishing a file (encoding the last audio, writing the rest of the IQ
// buffer): that takes a moment, so it runs on a queue of its own; the message ("Saved ...")
// comes when it's done (onMessage -> the window's notice line).

import AppKit
import CHidef
import os

@MainActor
@Observable
final class Recorder {
    /// What ⏺ records (Settings.REC_AUDIO / REC_IQ / REC_BOTH; Prefs.recWhat).
    enum What: String {
        case audio, iq, both
    }

    // ---- what is being recorded (the window reads `recording`, `startMs`, `iqOnly`) ----
    @ObservationIgnored private var audio: WriterRef?
    private var audioOn = false
    @ObservationIgnored private var audioURL: URL?
    @ObservationIgnored private var audioStartMs: Int64 = 0
    private var iqOn = false
    @ObservationIgnored private var iqURL: URL?
    @ObservationIgnored private var iqStartMs: Int64 = 0
    /// The IQ limit this recording was started with, seconds (0 = none).
    private(set) var iqLimit = 0

    // 1.5.2: the gain log (see the top): its file, and the engine-clock time the recording began.
    @ObservationIgnored private var gainLog: FileHandle?
    @ObservationIgnored private var gainLogStartMs: Int64 = 0

    /// Says what happened - a started recording's problem, "Saved ..." - with the files it is
    /// about (Show in Finder). Set by Radio: its notice line.
    @ObservationIgnored var onMessage: ((String, [URL]) -> Void)?

    @ObservationIgnored private let log = Logger(subsystem: "io.github.derek20la.hidefradio.mac", category: "recorder")

    /// Finishing files - never on the main thread (hidef_mac_aac_finish / hidef_stop_iq_record wait).
    @ObservationIgnored private let finisher = DispatchQueue(label: "io.github.derek20la.hidefradio.recorder")

    /// Something is being recorded (⏺ is a red ■).
    var recording: Bool { audioOn || iqOn }

    /// When the recording started (the oldest of the two; Radio.nowMs()), for the timer.
    var startMs: Int64 {
        [audioOn ? audioStartMs : nil, iqOn ? iqStartMs : nil].compactMap { $0 }.min() ?? 0
    }

    /// Only IQ is being recorded (the window shows its limit next to the timer).
    var iqOnly: Bool { iqOn && !audioOn }

    // ================================ start / stop ================================

    /// Starts recording `what`. hz, station and program (0 = HD1) only go into the file names;
    /// playing = the station is streaming (not off, not tuning). nil = it started; otherwise the
    /// message to show (Recorder.kt start()).
    /// 1.5.2: heard = the name for the audio file, when that is another station's than the HD.
    func start(_ what: What, hz: Int, station: String, heard: String? = nil, program: Int, playing: Bool) -> String? {
        if recording { return nil }
        guard playing else { return Recorder.Texts.notPlaying }
        let folder = Recorder.folder()
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        } catch {
            return Recorder.Texts.folderGone
        }
        // A recording that ended while nobody looked: free it.
        var old = [Int64](repeating: 0, count: 2)
        _ = hidef_take_iq_record(&old)

        let now = Date()
        var problem: String?

        if what != .audio {
            iqLimit = Recorder.iqLimitS()
            // No "_HD2" here: an IQ file holds every program of the station.
            let url = Recorder.freeURL(folder, Recorder.baseName(hz, station, 0, now), "cu8")
            let fd = open(url.path, O_WRONLY | O_CREAT | O_EXCL, 0o644)
            if fd < 0 {
                problem = Recorder.Texts.folderGone
            } else {
                // The engine owns the handle from here on and closes it (even when it doesn't start).
                let r = hidef_start_iq_record(fd, Int32(iqLimit))
                if r == 0 {
                    iqOn = true
                    iqURL = url
                    iqStartMs = Radio.nowMs()
                } else {
                    try? FileManager.default.removeItem(at: url)     // an empty file helps nobody
                    problem = r == 1 ? Recorder.Texts.notPlaying
                            : r == 3 ? Recorder.Texts.iqNoMemory : Recorder.Texts.cantWrite
                }
            }
        }

        if what != .iq && problem == nil {
            let url = Recorder.freeURL(folder, Recorder.baseName(hz, heard ?? station, program, now), "aac")
            var err: Int32 = 0
            if let writer = hidef_mac_aac_start(url.path, &err) {
                audio = WriterRef(pointer: writer)
                audioOn = true
                audioURL = url
                audioStartMs = Radio.nowMs()
                hidef_mac_audio_set_tap(writer)                      // AudioPlayer.tap = writer.feed
            } else {
                problem = err == 1 ? Recorder.Texts.folderGone : Recorder.Texts.cantWrite
            }
        }

        if let problem {
            stop(quiet: true)                    // the half that did start, if any: removed again
            return problem
        }
        if UserDefaults.standard.bool(forKey: Prefs.recGainLog) {
            startGainLog(what: what, hz: hz, station: station, program: program)
        }
        log.info("Recording started: \(self.audioURL?.lastPathComponent ?? "", privacy: .public) \(self.iqURL?.lastPathComponent ?? "", privacy: .public)")
        return nil
    }

    /// Ends everything being recorded and says what was saved ("Saved 3.2 MB: ...") once the
    /// files are complete. quiet = a start that only half worked: no message, files removed.
    func stop(quiet: Bool = false) {
        guard recording else { return }
        endGainLog()                                                 // the last changes, then closed
        hidef_mac_audio_set_tap(nil)                                 // the pull thread lets go
        let writer = audio
        let audioFile = audioOn ? audioURL : nil
        let iqFile = iqOn ? iqURL : nil
        let wasIq = iqOn
        audio = nil
        audioOn = false
        iqOn = false
        finisher.async { [self] in
            let audioOK = writer.map { hidef_mac_aac_finish($0.pointer) } ?? true
            var result = [Int64](repeating: 0, count: 2)             // bytes, why it ended
            if wasIq {
                hidef_stop_iq_record()                               // waits until the file is complete
                if !hidef_take_iq_record(&result) { result = [0, Int64(Recorder.reasonByYou)] }
            }
            let iqResult = result
            Task { @MainActor in
                if quiet {
                    for url in [audioFile, iqFile].compactMap({ $0 }) { try? FileManager.default.removeItem(at: url) }
                } else {
                    self.report(audio: audioFile.map { Saved(url: $0, bytes: Recorder.fileSize($0), failed: !audioOK) },
                                iq: iqFile.map { Saved(url: $0, bytes: iqResult[0], reason: Int(iqResult[1])) })
                }
            }
        }
    }

    /// Quitting (Radio.shutDown, before the dongle closes): everything finished NOW, on this
    /// thread - the files must be complete before the app is gone. No messages.
    func stopForQuit() {
        endGainLog()
        hidef_mac_audio_set_tap(nil)
        if let writer = audio { _ = hidef_mac_aac_finish(writer.pointer) }
        if iqOn {
            hidef_stop_iq_record()
            var result = [Int64](repeating: 0, count: 2)
            _ = hidef_take_iq_record(&result)
        }
        audio = nil
        audioOn = false
        iqOn = false
        finisher.sync {}                         // and a stop() still finishing its files
    }

    /// Once a second while recording (Radio's reading; Recorder.kt's watcher): did the IQ stop
    /// by itself (the limit ...), did the audio fail?
    func watch() {
        if iqOn {
            var state = [Int64](repeating: 0, count: 2)
            hidef_get_iq_record(&state)
            if state[0] == Recorder.stateEnded {
                var result = [Int64](repeating: 0, count: 2)
                let took = hidef_take_iq_record(&result)
                iqOn = false
                if took, let url = iqURL {
                    report(audio: nil, iq: Saved(url: url, bytes: result[0], reason: Int(result[1])), audioGoesOn: audioOn)
                }
            }
        }
        if audioOn, let writer = audio, hidef_mac_aac_failed(writer.pointer) {
            hidef_mac_audio_set_tap(nil)
            audio = nil
            audioOn = false
            let url = audioURL
            finisher.async { [self] in
                _ = hidef_mac_aac_finish(writer.pointer)
                Task { @MainActor in
                    if let url { self.report(audio: Saved(url: url, bytes: Recorder.fileSize(url), failed: true), iq: nil) }
                }
            }
        }
        writeGainLog()
        if !recording { endGainLog() }           // e.g. IQ alone, at its limit
    }

    // ================================ the gain log (1.5.2) ================================

    /// Starts the gain log next to the recording that just started (see the top): named like the
    /// .aac, else the .cu8. If the file can't be made, the recording goes on without it.
    private func startGainLog(what: What, hz: Int, station: String, program: Int) {
        guard let media = audioOn ? audioURL : iqURL else { return }
        _ = hidef_gain_log_take(0).map { hidef_free($0) }   // what was queued before is not this recording's
        gainLogStartMs = hidef_clock_ms()
        let url = media.deletingPathExtension().appendingPathExtension("txt")
        guard FileManager.default.createFile(atPath: url.path, contents: nil),
              let handle = try? FileHandle(forWritingTo: url) else {
            log.error("Gain log: no file - the recording goes on without it")
            return
        }
        gainLog = handle
        let kind = audioOn && iqOn ? "Audio and IQ" : iqOn ? "IQ" : "Audio"
        gainLogWrite(hidef_gain_log_header(Int32(hz), station, Int32(program), kind))
    }

    /// The gain changes since the last time, into the log (once a second while recording).
    private func writeGainLog() {
        guard gainLog != nil else { return }
        gainLogWrite(hidef_gain_log_take(gainLogStartMs))
    }

    /// The last changes, then the log is closed. Nothing to do without one.
    private func endGainLog() {
        writeGainLog()
        try? gainLog?.close()
        gainLog = nil
    }

    /// The engine's text (freed here), written straight to the file. A failed write ends the log.
    private func gainLogWrite(_ text: UnsafeMutablePointer<CChar>?) {
        guard let text else { return }
        let data = Data(bytes: text, count: strlen(text))
        hidef_free(text)
        do { try gainLog?.write(contentsOf: data) } catch {
            log.error("Gain log write failed - the recording goes on without it")
            try? gainLog?.close()
            gainLog = nil
        }
    }

    // ================================ what it says ================================

    /// One finished file.
    private struct Saved {
        let url: URL
        var bytes: Int64 = 0
        var failed = false
        var reason = Recorder.reasonByYou
    }

    /// Says what was saved, in one message (Recorder.kt report()). Empty files are deleted.
    private func report(audio: Saved?, iq: Saved?, audioGoesOn: Bool = false) {
        var lines: [String] = []
        var files: [URL] = []
        if let audio {
            let name = audio.url.lastPathComponent
            if audio.bytes == 0 {
                try? FileManager.default.removeItem(at: audio.url)
                lines.append(Recorder.Texts.audioFailedEmpty)
            } else {
                files.append(audio.url)
                lines.append(audio.failed
                    ? "Audio recording stopped: couldn't encode or write any more. Saved \(Recorder.size(audio.bytes)): \(name)"
                    : "Saved \(Recorder.size(audio.bytes)): \(name)")
            }
        }
        if let iq {
            let name = iq.url.lastPathComponent
            let saved = "Saved \(Recorder.size(iq.bytes)): \(name)"
            if iq.bytes == 0 {
                try? FileManager.default.removeItem(at: iq.url)
                lines.append(Recorder.Texts.iqFailedEmpty)
            } else {
                files.append(iq.url)
                switch iq.reason {
                case Recorder.reasonLimit:
                    lines.append("IQ recording reached the \(Recorder.limitText(iqLimit)) limit. \(saved)")
                case Recorder.reasonTooSlow:
                    lines.append("IQ recording stopped: the storage couldn't keep up. \(saved)")
                case Recorder.reasonWriteFailed:
                    lines.append("IQ recording stopped: couldn't write any more (is the disk full?). \(saved)")
                default:
                    lines.append(saved)
                }
            }
            if audioGoesOn { lines.append("Audio keeps recording.") }
        }
        if !lines.isEmpty {
            log.info("\(lines.joined(separator: " / "), privacy: .public)")
            onMessage?(lines.joined(separator: "\n"), files)
        }
    }

    /// What ⏺ says when it starts (MainActivity.startRecording).
    static func startedText(_ what: What, _ limit: Int) -> String {
        let limitText = Recorder.limitText(limit)
        switch what {
        case .iq: return limit > 0 ? "⏺ Recording IQ - stops after \(limitText)"
                                   : "⏺ Recording IQ - no limit, about 180 MB a minute"
        case .both: return limit > 0 ? "⏺ Recording audio and IQ (IQ stops after \(limitText))"
                                     : "⏺ Recording audio and IQ"
        case .audio: return "⏺ Recording audio"
        }
    }

    /// Android's texts (strings.xml rec_*), the ones used in more than one place.
    enum Texts {
        static let notPlaying = "Recording starts once the station is playing."
        static let folderGone = "Couldn't create a file in the recordings folder. Please choose it again in Settings > Recording."
        static let cantWrite = "Couldn't open the recording file for writing."
        static let iqNoMemory = "Not enough free memory for an IQ recording right now."
        static let iqFailedEmpty = "The IQ recording couldn't be saved."
        static let audioFailedEmpty = "The audio recording couldn't be saved."
    }

    /// 3,276,800 -> "3.3 MB" (Android: Formatter.formatShortFileSize).
    static func size(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: bytes, countStyle: .file)
    }

    /// 60 -> "60 s", 300 -> "5 min" (for the messages).
    static func limitText(_ seconds: Int) -> String {
        seconds % 60 == 0 && seconds >= 120 ? "\(seconds / 60) min" : "\(seconds) s"
    }

    /// 42 -> "0:42", 3725 -> "1:02:05" (MainActivity.clock - the timer beside ⏺).
    static func clock(_ seconds: Int64) -> String {
        let s = Int(seconds)
        return s >= 3600 ? String(format: "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60)
                         : String(format: "%ld:%02ld", s / 60, s % 60)
    }

    // ================================ files and settings ================================

    /// Build 40's names (Recorder.baseName) - short, and what tells files apart comes first:
    ///     101.1FM_KRTH_HD2_12-06_1612.aac        950AM_XEKA_12-06_1612.cu8
    /// Frequency + band, the station (if known), the HD program (audio only, HD2 and up), then
    /// month-day and hour-minute (the file's own date has the year; a second recording in the
    /// same minute gets " (1)" - freeURL).
    static func baseName(_ hz: Int, _ station: String, _ program: Int, _ date: Date) -> String {
        let freq = Details.bandText(hz).replacingOccurrences(of: " ", with: "")   // "101.1FM", "950AM"
        let call = clean(station)
        let hd = program > 0 ? "_HD\(program + 1)" : ""
        let format = DateFormatter()
        format.locale = Locale(identifier: "en_US_POSIX")
        format.dateFormat = "MM-dd_HHmm"
        return freq + (call.isEmpty ? "" : "_\(call)") + hd + "_" + format.string(from: date)
    }

    /// "KRTH-FM" stays, "K-Love 99.5/HD" -> "K-Love_99.5_HD": safe in a file name everywhere.
    static func clean(_ text: String) -> String {
        let s = text.trimmingCharacters(in: .whitespacesAndNewlines)
            .replacingOccurrences(of: "[^A-Za-z0-9.+-]+", with: "_", options: .regularExpression)
            .trimmingCharacters(in: CharacterSet(charactersIn: "_"))
        return String(s.prefix(40))
    }

    /// name.ext in folder, or "name (1).ext", "name (2).ext" ... if taken (Android's own way).
    static func freeURL(_ folder: URL, _ name: String, _ ext: String) -> URL {
        var url = folder.appending(path: "\(name).\(ext)")
        var n = 1
        while FileManager.default.fileExists(atPath: url.path) {
            url = folder.appending(path: "\(name) (\(n)).\(ext)")
            n += 1
        }
        return url
    }

    static func fileSize(_ url: URL) -> Int64 {
        ((try? FileManager.default.attributesOfItem(atPath: url.path))?[.size] as? NSNumber)?.int64Value ?? 0
    }

    /// T3-pre (build 65, the gain sweep): the free space where `folder` is - or would be (its
    /// nearest folder that exists: the recordings folder is only made at the first recording), in
    /// bytes; nil = it can't be read. The figure Finder calls "available": it counts what macOS
    /// clears by itself when an app needs the room (caches ...) - the one Apple asks an app to
    /// check before a big file the user asked for (volumeAvailableCapacityForImportantUsage).
    static func freeBytes(_ folder: URL) -> Int64? {
        var url = folder
        while !FileManager.default.fileExists(atPath: url.path) && url.pathComponents.count > 1 {
            url = url.deletingLastPathComponent()
        }
        return (try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey]))?
            .volumeAvailableCapacityForImportantUsage
    }

    /// The default folder: ~/Music/HiDef Radio.
    static var defaultFolder: URL { URL.musicDirectory.appending(path: "HiDef Radio", directoryHint: .isDirectory) }

    /// The recordings folder: the one chosen in Settings, else the default.
    static func folder() -> URL {
        let path = UserDefaults.standard.string(forKey: Prefs.recFolder) ?? ""
        return path.isEmpty ? defaultFolder : URL(filePath: path, directoryHint: .isDirectory)
    }

    static func what() -> What {
        What(rawValue: UserDefaults.standard.string(forKey: Prefs.recWhat) ?? "") ?? .audio
    }

    /// The IQ limit, seconds (Settings.recIqLimitS; 60 unless chosen otherwise, 0 = none).
    static func iqLimitS() -> Int {
        let v = UserDefaults.standard.object(forKey: Prefs.recIqLimit) as? Int ?? Prefs.defaultRecIqLimit
        return v >= 0 ? v : Prefs.defaultRecIqLimit
    }

    // engine.h hidef_get_iq_record / hidef_take_iq_record (core's iqrecord.hpp State and Reason);
    // nonisolated: also read on the finishing queue.
    nonisolated static let stateEnded: Int64 = 2
    nonisolated static let reasonByYou = 1
    nonisolated static let reasonLimit = 2
    nonisolated static let reasonWriteFailed = 3
    nonisolated static let reasonTooSlow = 4
}

/// One AAC writer (aacwriter.h), handed to the finishing queue - only that queue uses it then.
private struct WriterRef: @unchecked Sendable {
    let pointer: OpaquePointer
}
