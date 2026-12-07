// Radio.swift - the radio: what RadioService does on Android (macOS port, step 2b-2).
//
// It opens the dongle, tunes, switches programs, stops - and once a second, while the radio is
// on, reads the signal details and the programs for the window and runs the engine's gain
// watchdog; every 2 s it lets the engine measure the analog-vs-HD alignment (the blend needs it).
//
// THREADS - engine.h's rules, the ones the Android app follows:
//   - the main thread (@MainActor): this class's state, the window, and the readings once a
//     second (hidef_get_signal / hidef_get_programs - any thread may read them);
//   - ONE serial queue, `engine` - Android's "engine thread": every control call (open, tune,
//     program, stop), the 2 s alignment and the 1 s gain watchdog (it sets the gain). The engine
//     never gets two control calls at once, and a slow tune (the gain search) never stops the
//     window. Each job reports back to the main thread with Task { @MainActor in ... };
//   - macaudio's pull thread and Core Audio's thread: the audio (macos/audio/macaudio.h).
// A job waiting on the queue for a tune that has since been replaced (or for a radio that has
// since been stopped) skips itself: `seq` counts the tunes and stops (Android's retuneSeq).

import AppKit                           // 2d: NSImage, for the logos and album art
import Foundation
import Observation
import os
import CHidef

@MainActor @Observable
final class Radio {
    /// The one radio (one dongle, one engine per process - engine.h).
    static let shared = Radio()

    // ---- what the window shows (main thread) ----
    /// On: a source is open (or opening) and a station plays (or is being tuned).
    private(set) var isOn = false
    /// 2f: recording - ⏺ (Recorder.kt; RadioService.recorder).
    let recorder = Recorder()
    /// 2e-3: ⏸ - on, but silent: the station keeps running, so ▶ is live at once (Android:
    /// RadioService.paused, AudioPlayer.paused; the audio side is hidef_mac_audio_set_paused).
    private(set) var paused = false
    /// A tune waits for or runs on the engine queue (Android: RadioService.retuning).
    private(set) var retuning = false
    /// The station, in Hz (kept for the next start, like Android's "the station from last time").
    private(set) var freqHz: Int
    /// The program playing: 0 = HD1 (the engine's numbering); back to HD1 on every tune - but for
    /// a favorite's (2e-1). While a favorite's program is awaited (the wanted program) this already
    /// says that one, so the window shows the right favorite, logo and button straight away
    /// (RadioService.currentProgram()). Remembered across launches (Prefs.program).
    private(set) var program = 0
    /// The signal details, read once a second (Signal.none while off or tuning).
    private(set) var signal = Signal.none
    /// The programs on the air (the HD1 / HD2 ... buttons).
    private(set) var programs: [ProgramInfo] = []
    /// What opening the dongle reported, and the last tune's one-line report.
    private(set) var sourceReport = ""
    private(set) var tuneReport = ""
    /// Why the radio isn't playing (nil = nothing wrong).
    private(set) var problem: String?
    /// The gain watchdog's last answer (for the details' Watchdog row, 2b-3). nil until the first.
    private(set) var gainWatch: GainWatch?
    /// Times Core Audio found no audio ready while playing (macaudio's gap count).
    private(set) var gaps: UInt64 = 0
    /// 2b-3: why a synced station is "weak" - "audio errors" / "no audio yet" - or nil
    /// (MainActivity.weakReason()). For the signal line and the Sync row.
    private(set) var weak: String?
    /// 2b-3: the VFD's stereo dot: what you HEAR is stereo (MainActivity.stereoHeard()).
    private(set) var stereoLit = false
    /// Build 48: the tuner's gain steps (tenths of a dB, low to high) for the Settings' gain menu -
    /// asked from the engine each time a dongle opens (hidef_get_gain_steps) and remembered for
    /// when the radio is off. Before the first open: the R820T / R828D list (the V4's tuner).
    private(set) var gainSteps: [Int]
    /// Build 49: for how many stations an auto gain is remembered (GainMemory) - for Settings.
    private(set) var rememberedGains = GainMemory.count()
    /// 2d: the big picture - the album art, else the program's logo (nil = none) - and the small
    /// logo next to the station name, only while the album art has the big spot (updatePictures()).
    private(set) var bigPicture: NSImage?
    private(set) var smallLogo: NSImage?
    /// 2d: what the pictures were made from (MainActivity's shownPicturesKey), so the engine is
    /// asked and they are decoded again only when something changed.
    @ObservationIgnored private var shownPicturesKey = ""
    /// 2d-2: the saved logos (LogoCache) for Settings: how many, and their size in bytes.
    private(set) var savedLogoCount = LogoCache.count()
    private(set) var savedLogoBytes = LogoCache.bytes()
    /// 2d-2: RadioService's two - the picture gen the logos were last saved for (-1 = never), and
    /// the "frequency / owner / code" last written into the logo file names.
    @ObservationIgnored private var savedPictureGen = -1
    @ObservationIgnored private var savedOwnerKey = ""
    /// 2d-2: the logo files are compared, written and counted here - off the main thread, one job
    /// at a time.
    @ObservationIgnored private let files = DispatchQueue(label: "io.github.derek20la.hidefradio.files", qos: .utility)
    /// 2e-1: the favorites (Favorites.swift); the saved logo of each, by Favorite.key, decoded
    /// only when the list or LogoCache.version changes (Android's tile key); and the note shown
    /// for a few seconds after adding or removing one - with Undo after a removal (Android's
    /// Toast and Snackbar).
    private(set) var favorites = Favorites.load()
    private(set) var favoriteLogos: [String: NSImage] = [:]
    private(set) var notice: FavoriteNotice?
    @ObservationIgnored private var favoriteLogosVersion = -1
    @ObservationIgnored private var noticeTask: Task<Void, Never>?
    /// 2e-1: RadioService's wanted program - the program a favorite asked for, played as soon as
    /// the station has it (-1 = not waiting); checked 5 times a second (wantedTimer).
    @ObservationIgnored private var wantedProgram = -1
    @ObservationIgnored private var wantedSinceMs: Int64 = 0
    @ObservationIgnored private var wantedTimer: Timer?
    /// 2e-2: Previous / Next Favorite (⌘← ⌘→) pressed: where we're about to tune (0 = nothing
    /// pending), and which favorite that is (-1 = a channel step); the retune waits skipDelay for
    /// more presses (RadioService's pendingFreqHz / pendingProgram / pendingIndex / skipTuner).
    private(set) var pendingFreqHz = 0
    @ObservationIgnored private(set) var pendingProgram = 0     // (2e-3: NowPlaying reads them)
    @ObservationIgnored private(set) var pendingIndex = -1
    @ObservationIgnored private var skipTimer: Timer?
    private static let skipDelay = 0.6                          // s - SKIP_DELAY_MS (M10a)

    // ---- the engine queue and its bookkeeping ----
    @ObservationIgnored private let engine = DispatchQueue(label: "io.github.derek20la.hidefradio.engine",
                                                           qos: .userInitiated)
    /// Goes up with every tune and with Stop: a queued job for an older one skips itself.
    @ObservationIgnored private let seq = OSAllocatedUnfairLock(initialState: 0)
    /// The watchdog's call waits for or runs on the engine queue: no second one meanwhile.
    @ObservationIgnored private var gainBusy = false
    @ObservationIgnored private var timer: Timer?
    @ObservationIgnored private var ticks = 0
    @ObservationIgnored private let log = Logger(subsystem: "io.github.derek20la.hidefradio.mac", category: "radio")
    /// 2b-3: when the last tune was asked for (nowMs) - "sound after" counts from here.
    @ObservationIgnored private var tuneStartMs: Int64 = 0
    /// 2b-3: weakReason()'s memory - the CRC error count last second, and when it last went up.
    @ObservationIgnored private var lastCrcErrors = 0
    @ObservationIgnored private var crcErrorAtMs: Int64 = -1

    private static let freqKey = Prefs.freqHz              // UserDefaults: the last station
    static let defaultFreqHz = 101_100_000                 // the Android app's first station
    // MainActivity's "weak" limits: CRC errors in the last 5 s, or synced 5 s (AM: 10 s) without audio.
    private static let weakHoldMs: Int64 = 5_000
    private static let weakNoAudioMs = 5_000
    private static let weakNoAudioAmMs = 10_000            // 9c: AM's first audio comes ~6-7 s after sync
    /// RDS program-type names: North America's (RBDS) - the Mac uses the Americas' settings so far.
    let rbds = true
    // = engine.cpp: below this the engine plays AM. nonisolated: a constant, read from any thread
    // (frequencyText / parseFrequency).
    nonisolated static let amBelowHz = 30_000_000

    /// librtlsdr's gain table for the Rafael Micro R820T / R828D tuners (r82xx_gains): the RTL-SDR
    /// Blog V3 / V4 and most dongles - 29 steps, 0.0 to 49.6 dB. Only until a dongle has said its own.
    static let r82xxGainSteps = [0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254,
                                 280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496]

    private init() {
        let saved = UserDefaults.standard.integer(forKey: Radio.freqKey)
        freqHz = saved > 0 ? saved : Radio.defaultFreqHz
        let steps = UserDefaults.standard.array(forKey: Prefs.gainSteps) as? [Int] ?? []
        gainSteps = steps.isEmpty ? Radio.r82xxGainSteps : steps
        program = UserDefaults.standard.integer(forKey: Prefs.program)    // 2e-1: ... and its program
        updatePictures()                        // 2d-2: off at launch -> the last station's saved logo
        // 2f: the recorder's messages ("Saved 3.2 MB: ...") in the notice line, with Show in Finder
        // (Android: a long Toast) - a little longer than the favorites' 4 s, to read the name.
        recorder.onMessage = { [weak self] text, files in
            self?.showNotice(FavoriteNotice(text: text, files: files, seconds: 8))
        }
        refreshFavoriteLogos(force: true)       // 2e-1: the tiles' logos
    }

    // ====================================== on / off ======================================

    /// Opens the dongle and Core Audio and tunes to `freqHz` (RadioService.startRadio()).
    func turnOn() {
        guard !isOn else { return }
        isOn = true
        retuning = true
        problem = nil
        setPaused(false)                                        // 2e-3: Start = sound
        signal = .none
        savedOwnerKey = ""                                      // 2d-2: as RadioService.startStream()
        let hz = freqHz
        let wanted = program                                    // 2e-1: the program from last time
        let settings = TuneSettings.current()
        let hint = Radio.gainHint(hz, settings)                 // build 49: the remembered gain
        let source = SourceChoice.current()                     // 2b-3: Settings - a dongle or rtl_tcp
        tuneStartMs = Radio.nowMs()
        let my = seq.withLock { $0 += 1; return $0 }
        engine.async { [seq, self] in
            let report = source.open()
            guard hidef_is_dongle_open() else {
                Task { @MainActor in self.failed("No dongle open. \(report)") }
                return
            }
            let err = hidef_mac_audio_open()
            guard err == 0 else {
                hidef_close_dongle()
                Task { @MainActor in self.failed("Core Audio output failed (\(err)).") }
                return
            }
            let steps = Radio.tunerGainSteps()                  // build 48: for the Settings' gain menu
            // Not stopped or retuned meanwhile? (A newer tune queued after this job tunes itself.)
            let tuned = seq.withLock({ $0 }) == my ? Radio.startStream(hz, settings, hint) : ""
            // 2e-1 (RadioService.restartStream, 10b step 2): the program from last time - e.g. a
            // favorite's HD2 - selected right away (the engine starts on HD1); wantProgram watches.
            if !tuned.isEmpty && wanted > 0 { hidef_set_program(Int32(wanted)) }
            if !tuned.isEmpty { hidef_mac_audio_start() }
            Task { @MainActor in self.opened(report, steps: steps, tuned: tuned, seq: my) }
        }
        startTimer()
        wantProgram(wanted)                                     // 2e-1: as RadioService.startPlaying()
        NowPlaying.shared.claim()                               // 2e-3: Control Center + the media keys
        NowPlaying.shared.update(self)
    }

    private func opened(_ report: String, steps: [Int], tuned: String, seq my: Int) {
        sourceReport = report
        log.info("\(report, privacy: .public)")
        if !steps.isEmpty && steps != gainSteps {               // (an rtl_tcp server may have none)
            gainSteps = steps
            UserDefaults.standard.set(steps, forKey: Prefs.gainSteps)
        }
        tunedDone(tuned, seq: my)
    }

    /// The engine queue: the open dongle's gain steps, tenths of a dB, low to high ([] = none).
    nonisolated private static func tunerGainSteps() -> [Int] {
        var count: Int32 = 0
        guard let p = hidef_get_gain_steps(&count) else { return [] }
        defer { hidef_free(p) }
        return (0..<Int(count)).map { Int(p[$0]) }
    }

    private func failed(_ text: String) {
        isOn = false
        retuning = false
        problem = text
        stopTimer()
        log.error("\(text, privacy: .public)")
    }

    /// Stops the stream and the audio and closes the dongle (RadioService.stopRadio()).
    func turnOff() {
        guard isOn else { return }
        isOn = false
        retuning = false
        stopTimer()
        cancelWish()                            // 2e-1: no wanted program while off
        clearPendingSkip()                      // 2e-2: nor a pending ⌘← ⌘→
        seq.withLock { $0 += 1 }                 // jobs still waiting for the old station skip themselves
        signal = .none
        programs = []
        gainWatch = nil
        weak = nil
        stereoLit = false
        setPaused(false)                        // 2e-3: (RadioService.stopEverything)
        recorder.stop()                         // 2f: a recording going on is saved
        updatePictures()                        // 2d: off -> no pictures from the air, only the saved logo
        engine.async { Radio.closeAll() }
        NowPlaying.shared.update(self)          // 2e-3: stays - paused - so ▶ can start it again
    }

    /// Quitting: as turnOff(), but it waits until the engine has let go of the dongle - or the
    /// dongle stays busy for the next program that wants it.
    func shutDown() {
        recorder.stopForQuit()                  // 2f: the files complete before the dongle closes
        stopTimer()
        seq.withLock { $0 += 1 }
        engine.sync { Radio.closeAll() }
    }

    /// The engine queue: everything closed, in the safe order (the audio first, the dongle last).
    nonisolated private static func closeAll() {
        hidef_mac_audio_stop()
        hidef_stop_stream()
        hidef_close_dongle()
        hidef_mac_audio_close()
    }

    // ====================================== tuning ======================================

    /// Another station (RadioService.tune()): only the stream restarts, the dongle stays open.
    /// While off it only changes the station (and program) for the next start.
    /// 2e-1: wanted = the program to play (a favorite can be HD2); ❮ ❯ and typed stations always
    /// start on HD1. A new station always starts on HD1, and HD2 only "exists" once the station's
    /// signal has been decoded, so the wish is remembered and the program switched as soon as it
    /// is on the air (wantProgram). The same station: just the program, no retune.
    func tune(_ hz: Int, program wanted: Int = 0) {
        clearPendingSkip()                                      // 2e-2: this tune beats a pending ⌘← ⌘→
        if isOn && paused { play() }                            // 2e-3: changing station = you want to hear it
        defer { NowPlaying.shared.update(self) }                // 2e-3: the new station (or "tuning…")
        let sameStation = isOn && hz == freqHz
        freqHz = hz
        program = wanted
        UserDefaults.standard.set(hz, forKey: Radio.freqKey)
        UserDefaults.standard.set(wanted, forKey: Prefs.program)   // 2e-1 (RadioService.saveProgram)
        guard isOn else {
            updatePictures()                                    // (off: that station's saved logo)
            return
        }
        if sameStation {
            wantProgram(wanted)                                 // 9e: same station -> just switch program
            updatePictures()
            return
        }
        restartStream(program: wanted)
        wantProgram(wanted)
    }

    /// Build 58: the stream started again on freqHz (RadioService.restartStream): the auto-gain
    /// search (if the gain is Automatic), the stream, the audio - on the engine queue, the dongle
    /// stays open. Was the second half of tune(); taken out because tune() leaves the same station
    /// alone since 2e-1 (only its program changes), so gainChanged() - which needs exactly that
    /// restart, on the same station - calling tune(freqHz) did nothing (build 57's test).
    /// wanted = the program selected right after the tune; the caller then calls wantProgram().
    private func restartStream(program wanted: Int) {
        let hz = freqHz
        recorder.stop()                                         // 2f: a recording is one station - saved now
        retuning = true
        signal = .none
        programs = []
        gainWatch = nil
        savedOwnerKey = ""                                      // 2d-2: as RadioService.startStream()
        updatePictures()                                        // 2d: the old station's pictures go (2d-2:
                                                                // the new one's saved logo comes at once)
        let settings = TuneSettings.current()
        let hint = Radio.gainHint(hz, settings)                 // build 49: the remembered gain
        tuneStartMs = Radio.nowMs()
        let my = seq.withLock { $0 += 1; return $0 }
        engine.async { [seq, self] in
            guard seq.withLock({ $0 }) == my else { return }    // a newer tune is waiting: skip this one
            hidef_mac_audio_stop()                              // stop playing the old station ...
            hidef_stop_stream()                                 // ... and its stream
            let tuned = Radio.startStream(hz, settings, hint)
            // 2e-1 (RadioService.restartStream, 10b step 2): a favorite's program selected right
            // away (the engine starts on HD1); wantProgram watches whether it comes.
            if wanted > 0 { hidef_set_program(Int32(wanted)) }
            hidef_mac_audio_start()
            Task { @MainActor in self.tunedDone(tuned, seq: my) }
        }
    }

    private func tunedDone(_ report: String, seq my: Int) {
        guard seq.withLock({ $0 }) == my else { return }       // another tune came meanwhile: still tuning
        retuning = false
        tuneReport = report
        if !report.isEmpty { log.info("\(report, privacy: .public)") }
        // Build 50: the first reading at once - not up to a second later, with "Tuning…" meanwhile.
        if isOn { readSignal() }
    }

    /// The readings (any thread may take them - engine.h): the signal details and the programs.
    private func readSignal() {
        signal = Signal.parse(takeText(hidef_get_signal()))
        programs = ProgramInfo.parse(takeText(hidef_get_programs()))
        updatePictures()                                        // 2d (after the signal: otherHd / analog)
        refreshFavorites()                                      // 2e-1 (MainActivity.updatePresets)
        NowPlaying.shared.update(self)                          // 2e-3 (only sent when it changed)
        recorder.watch()                                        // 2f: the IQ limit, a failed write
    }

    /// One channel down / up (❮ ❯).
    func step(_ direction: Int) {
        tune(Radio.stepped(freqHz, direction > 0))
    }

    /// One channel down / up from hz (FmBand.step; 2e-2: also Previous / Next Favorite with no
    /// favorites): 200 kHz on FM (the Americas' odd tenths, 87.9 ... 107.9 MHz), 10 kHz on AM
    /// (530 ... 1700 kHz); round the dial at the ends.
    nonisolated static func stepped(_ hz: Int, _ forward: Bool) -> Int {
        let direction = forward ? 1 : -1
        if hz < amBelowHz {
            var next = hz + direction * 10_000
            if next > 1_700_000 { next = 530_000 } else if next < 530_000 { next = 1_700_000 }
            return next
        }
        var next = hz + direction * 200_000
        if next > 107_900_000 { next = 87_900_000 } else if next < 87_900_000 { next = 107_900_000 }
        return next
    }

    /// HD1 ... HD8 (0 ... 7). The engine fades over. (2e-1, RadioService.selectProgram: a click
    /// beats a wanted program; 9e: remembered for next time.)
    func setProgram(_ p: Int) {
        guard isOn, !retuning else { return }
        cancelWish()
        program = p
        UserDefaults.standard.set(p, forKey: Prefs.program)
        updatePictures()                                        // 2d: that program's pictures, at once
        engine.async { hidef_set_program(Int32(p)) }
    }

    /// What a tune hands the engine as the gain to try first (RadioService.startStream()): on
    /// Automatic, the gain remembered for this frequency (GainMemory; -1 = none), with what is known
    /// about it (FM: tested, and how good its HD was then; -1 = nothing). A manual gain: none.
    private static func gainHint(_ hz: Int, _ s: TuneSettings) -> GainHint {
        guard s.gainTenthsDb < 0 else { return GainHint(tenths: -1, quality: -1) }
        let tenths = GainMemory.get(hz)
        return GainHint(tenths: tenths, quality: tenths >= 0 ? GainMemory.quality(hz, tenths) : -1)
    }

    /// Settings: forget every remembered gain (Android's Settings > Storage > Clear saved data).
    func forgetGains() {
        GainMemory.clear()
        rememberedGains = 0
    }

    /// 2d-2: Settings: delete every saved logo (Android's Settings > Storage > Clear saved data).
    /// On the files queue, after any save still waiting there. (A station you're listening to
    /// sends its logos again, so those come back by themselves.)
    func forgetLogos() {
        files.async { [self] in
            LogoCache.clear()
            Task { @MainActor in self.logosCounted(0, 0) }
        }
    }

    /// The engine queue: the settings and the stream, in RadioService.startStream()'s order.
    /// Returns the tune's one-line report.
    nonisolated private static func startStream(_ hz: Int, _ s: TuneSettings, _ hint: GainHint) -> String {
        hidef_set_audio_source(s.source)
        hidef_set_blend_unmatched(s.unmatchedPlaysHd)
        hidef_set_stereo_mode(s.stereoMode)
        hidef_set_deemphasis(s.deemphasisUs)
        hidef_set_am_bandwidth(s.amBandwidthHz)
        hidef_set_am_deemphasis(s.amDeemphasis)
        // 13b (step 2c): who is licensed on this frequency - the built-in FCC list (Stations.swift),
        // FM only, as RadioService (Android: in the Americas region only - the Mac always is). nil =
        // the list can't be read ("", false): the engine then works without it.
        let calls = Stations.isAm(hz) ? nil : Stations.callsOn(hz)
        hidef_set_channel_calls(calls ?? "", calls != nil)
        // Build 10 (step 2d-2): and whose HD the saved logo of this frequency belongs to (its file
        // name carries the station's name and its own RDS code) - so a different RDS code here is
        // recognised as another station's analog at once. AM: none, as RadioService.
        let owner = Stations.isAm(hz) ? nil : LogoCache.owner(hz)
        hidef_set_hd_owner(owner?.name ?? "", owner.flatMap { Int32($0.pi, radix: 16) } ?? -1)
        // Build 49: with the remembered gain (-1 / -1 = none: the full gain search runs).
        return takeText(hidef_start_stream(Int32(hz), s.gainTenthsDb, Int32(hint.tenths), Int32(hint.quality)))
    }

    // ====================================== once a second ======================================

    private func startTimer() {
        timer?.invalidate()
        ticks = 0
        // On the main run loop, so its block runs on the main thread.
        timer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { _ in
            MainActor.assumeIsolated { Radio.shared.everySecond() }
        }
    }

    private func stopTimer() {
        timer?.invalidate()
        timer = nil
    }

    private func everySecond() {
        guard isOn else { return }
        ticks += 1
        gaps = hidef_mac_audio_gaps()
        if !retuning {                                          // (Signal.none until it's tuned)
            readSignal()
            watchGain()
            if ticks % 2 == 0 { measureAlignment() }           // RadioService's alignWatcher: every 2 s
            if ticks % 2 == 0 { saveNewLogos() }               // 2d-2: its notification updater: every 2 s
        }
        weak = weakReason(signal)                               // 2b-3 (also while tuning: it starts over)
        stereoLit = stereoHeard(signal)
    }

    /// MainActivity.weakReason() (M10c step 3): why a synced station is "weak", or nil. Synced only
    /// means the HD signal was found; the sound can still be missing or break up. So: damaged audio
    /// packets (CRC errors) in the last 5 s, or synced a while and still no audio. (Not BER alone.)
    private func weakReason(_ s: Signal) -> String? {
        // CRC errors only count up; a smaller number = another station or program -> start over.
        let now = Radio.nowMs()
        if s.crcErrors > lastCrcErrors { crcErrorAtMs = now }
        else if s.crcErrors < lastCrcErrors { crcErrorAtMs = -1 }
        lastCrcErrors = s.crcErrors
        if !s.synced || s.holding { return nil }
        if crcErrorAtMs >= 0 && now - crcErrorAtMs < Radio.weakHoldMs { return "audio errors" }
        let noAudioMs = s.am ? Radio.weakNoAudioAmMs : Radio.weakNoAudioMs
        if s.audioMs < 0 && s.syncMs >= 0 && s.tunedMs - s.syncMs > noAudioMs { return "no audio yet" }
        return nil
    }

    /// MainActivity.stereoHeard() (build 21): the VFD's stereo dot - lit while what you HEAR is
    /// stereo: analog FM / AM stereo playing (at least half), or a stereo HD program in sync;
    /// unchanged during a 0.5 s crossfade, so it doesn't flicker when the blend moves.
    private func stereoHeard(_ s: Signal) -> Bool {
        if !isOn { return false }
        if s.auto && (s.blendState == "toHd" || s.blendState == "toAnalog") { return stereoLit }
        if s.analog { return s.am ? s.amStereoPct >= 50 : s.fmStereoPct >= 50 }
        return s.synced && s.hdStereo
    }

    /// 2b-3: the details' "sound after": from asking for the station until it played (stopping the
    /// old one, the gain search, the pre-buffer) - RadioService.soundMs(). -1 = not yet.
    var soundMs: Int {
        let started = hidef_mac_audio_started_ms()
        return !retuning && started > 0 && started >= tuneStartMs ? Int(started - tuneStartMs) : -1
    }

    /// The gain watchdog (engine.h, hidef_watch_gain; RadioService.watchGain()): a control call,
    /// so it runs on the engine queue - one at a time, and not for a station that's gone.
    private func watchGain() {
        guard !gainBusy else { return }
        gainBusy = true
        let my = seq.withLock { $0 }
        engine.async { [seq, self] in
            let answer: GainWatch? = seq.withLock({ $0 }) == my ? Radio.watchOnce() : nil
            Task { @MainActor in self.gainWatched(answer) }
        }
    }

    nonisolated private static func watchOnce() -> GainWatch {
        var w = hidef_gain_watch()
        hidef_watch_gain(Radio.nowMs(), &w)
        return GainWatch(w)
    }

    /// What the watchdog did: a change is logged (the Android app's "Gain watchdog: ..." line), and
    /// a gain that has worked a while is remembered for this station (build 49; RadioService did
    /// GainMemory.set the same way). The engine says so every second while it holds; GainMemory
    /// writes only what changed.
    private func gainWatched(_ answer: GainWatch?) {
        gainBusy = false
        guard let w = answer, isOn else { return }
        gainWatch = w
        if w.action == Int(HIDEF_WATCH_CHANGED) {
            log.info("Gain watchdog: \(w.changeLine, privacy: .public)")
        }
        if w.remember && GainMemory.set(w.freqHz, w.rememberTenths, w.rememberQuality) {
            rememberedGains = GainMemory.count()
            log.info("Remembered \(Double(w.rememberTenths) / 10, format: .fixed(precision: 1)) dB for \(w.freqHz) Hz")
        }
    }

    /// One alignment measurement (engine.h): the blend needs it. On the engine queue, in line
    /// with the tunes.
    private func measureAlignment() {
        let my = seq.withLock { $0 }
        engine.async { [seq] in
            guard seq.withLock({ $0 }) == my, hidef_is_streaming() else { return }
            _ = hidef_measure_alignment()
        }
    }

    /// The watchdog's clock (and the Watchdog row's "42 s ago"): milliseconds since the Mac
    /// started, not counting sleep - one steady clock (Android: SystemClock.elapsedRealtime()).
    nonisolated static func nowMs() -> Int64 {
        Int64(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1_000_000)
    }

    // ====================================== pictures (2d) ======================================

    /// MainActivity.updatePictures() (9d step 3): the big picture = the album art, else the
    /// program's logo, else the logo saved from last time (LogoCache, 2d-2), else nothing; the
    /// small logo next to the station name only shows while the album art has the big spot.
    /// Asked with every reading, and at once on a tune, a program switch, Stop and at launch. The
    /// engine is asked for the pictures - and they are decoded - only when the key changes:
    /// hidef_get_picture_gen() goes up whenever a logo or album art arrives (or on a retune), and
    /// the key also holds the program, the frequency and LogoCache.version (a logo saved).
    /// Radio off: the saved logo of the program you listened to last (remembered across launches,
    /// Prefs.program - since 2e-1, as on Android).
    private func updatePictures() {
        // Mac: the engine's pictures only once a tune is done - while it runs (on the engine
        // queue), the engine may still hold the old station's until the new stream starts.
        let live = isOn && !retuning
        // M12 step 2: hearing the analog while the HD here is ANOTHER station's -> that
        // station's logo and album art would be the wrong pictures: none.
        let otherAnalog = live && signal.otherHd && signal.analog
        // Build 10: and the logo SAVED for this frequency only while nothing says it is
        // another station's (LogoCache.fits): 91X's analog played under KDSC's saved logo.
        let savedFits = !isOn || LogoCache.fits(freqHz, signal.station, signal.analog, signal.rdsPi)
        let gen = live ? Int(hidef_get_picture_gen()) : -1
        let key = "\(gen)/\(program)/\(freqHz)/\(otherAnalog)/\(savedFits)/\(LogoCache.version)"
        if key == shownPicturesKey { return }
        shownPicturesKey = key

        let art = otherAnalog || !live ? nil : Radio.picture(Radio.pictureBytes(art: true, program))
        // The logo from the air, else the saved one - chosen as bytes, then decoded (as Android:
        // a damaged logo from the air shows nothing, not the saved one).
        let fromAir = otherAnalog || !live ? nil : Radio.pictureBytes(art: false, program)
        let saved = otherAnalog || fromAir != nil || !savedFits ? nil : LogoCache.load(freqHz, program)
        let logo = Radio.picture(fromAir ?? saved)
        bigPicture = art ?? logo
        smallLogo = art != nil ? logo : nil
    }

    /// The engine's album art (art = true) or logo for `program` - hidef_get_art / hidef_get_logo:
    /// the PNG or JPEG file's bytes, allocated (freed here with hidef_free). nil = none.
    private static func pictureBytes(art: Bool, _ program: Int) -> Data? {
        var size: Int32 = 0
        let p = art ? hidef_get_art(Int32(program), &size) : hidef_get_logo(Int32(program), &size)
        guard let bytes = p else { return nil }
        defer { hidef_free(bytes) }
        guard size > 0 else { return nil }
        return Data(bytes: bytes, count: Int(size))
    }

    /// PNG / JPEG bytes -> an image the window can show (nil if none, or the file is damaged -
    /// Android's BitmapFactory gives null then too).
    private static func picture(_ bytes: Data?) -> NSImage? {
        bytes.flatMap { NSImage(data: $0) }
    }

    /// RadioService.saveNewLogos() (decision 17): every program's logo saved in LogoCache, so it
    /// can be shown straight away next time (and on the presets, 2e). Every 2 s while tuned;
    /// does nothing unless the pictures changed. Mac: the logos are taken here on the main
    /// thread, where a finished tune is known (everySecond calls this only then) - so they are
    /// this frequency's; the files are compared and written on the `files` queue.
    private func saveNewLogos() {
        // Build 10: a logo is saved WITH ITS OWNER in the file name - the HD station's name
        // and, once known, its own RDS code ("91.1-HD1-KDSC-19C2.img") - because a frequency
        // is not a station: 91X's analog played under KDSC's saved logo (2026-10-10).
        let s = signal
        let owner = s.hdOtherName.isEmpty ? s.station : s.hdOtherName
        let ownPi = s.am ? "" : s.hdOwnPi
        let gen = Int(hidef_get_picture_gen())
        var logos: [(program: Int, bytes: Data)] = []
        if gen != savedPictureGen {
            savedPictureGen = gen
            for p in programs {
                guard let bytes = Radio.pictureBytes(art: false, p.number) else { continue }
                logos.append((p.number, bytes))
            }
        }
        // The name or the code became known after the logos were saved (the code takes a few
        // seconds): write it into the file names now. Once per change.
        let key = "\(freqHz)/\(owner)/\(ownPi)"
        let renaming = !owner.isEmpty && key != savedOwnerKey
        if renaming { savedOwnerKey = key }
        guard !logos.isEmpty || renaming else { return }
        let hz = freqHz
        files.async { [self, logos] in                          // (logos: a copy - the job gets it as it is now)
            for logo in logos {
                LogoCache.save(hz, logo.program, logo.bytes, owner, ownPi)   // only writes if it's new
            }
            if renaming { LogoCache.setOwner(hz, owner, ownPi) }
            let count = LogoCache.count(), bytes = LogoCache.bytes()
            Task { @MainActor in self.logosCounted(count, bytes) }
        }
    }

    /// 2d-2: after saving or forgetting logos: Settings' numbers, and the pictures (a logo saved
    /// or deleted changes LogoCache.version, part of their key - while off there is no tick).
    private func logosCounted(_ count: Int, _ bytes: Int) {
        savedLogoCount = count
        savedLogoBytes = bytes
        updatePictures()
        refreshFavoriteLogos(force: false)      // 2e-1: a tile's logo may have come (or gone)
    }

    // ====================================== favorites (2e-1) ======================================

    /// RadioService.wantProgram (9e): play `p` as soon as the station has it on the air - asked
    /// now, then 5 times a second (checkWanted).
    private func wantProgram(_ p: Int) {
        cancelWish()
        wantedProgram = p
        wantedSinceMs = Radio.nowMs()
        checkWanted()
        guard wantedProgram >= 0 else { return }                 // decided at once (HD1, or on the air)
        // On the main run loop, so its block runs on the main thread (as startTimer's).
        wantedTimer = Timer.scheduledTimer(withTimeInterval: 0.2, repeats: true) { _ in
            MainActor.assumeIsolated { Radio.shared.checkWanted() }
        }
    }

    /// Not waiting for a program any more (a click on HD1 ... HD8, Stop, or the wait is over).
    private func cancelWish() {
        wantedTimer?.invalidate()
        wantedTimer = nil
        wantedProgram = -1
    }

    /// RadioService's wantedChecker: is the wanted program on the air yet? Yes -> switch.
    /// (Build 39b: HD1 at once - it needs no HD; a sub-channel at once too while no program is
    /// known yet, and then we wait for it in silence - ProgramWish.swift has the rules.)
    /// Gives up (and stays on HD1) when the station has been playing for 5 s without it - it
    /// probably isn't broadcasting that program any more - or after 30 s in any case (no signal).
    private func checkWanted() {
        let p = wantedProgram
        guard p >= 0 else { return }
        guard isOn else { cancelWish(); return }
        if retuning { return }                                  // M10b: the new station isn't streaming yet
        // The engine's own program and programs (any thread may read them - engine.h), fresh.
        let playing = Int(hidef_get_program())
        let onAir = ProgramInfo.parse(takeText(hidef_get_programs())).map(\.number)
        let wish = ProgramWish.decide(p, playing, onAir)
        if wish.select { engine.async { hidef_set_program(Int32(p)) } }   // fades like a click
        if wish.done {
            cancelWish()
            log.info("Wanted program HD\(p + 1) is on the air - switched")
            return
        }
        let waitedMs = Radio.nowMs() - wantedSinceMs
        let playingFor = signal.audioMs >= 0 ? signal.tunedMs - signal.audioMs : 0
        if playingFor > Radio.wantedGraceMs || waitedMs > Radio.wantedTimeoutMs {
            // 10b step 2: after a retune the missing program was already selected (silence)
            // -> fall back to HD1, which every HD station has.
            if playing == p { engine.async { hidef_set_program(0) } }
            log.info("HD\(p + 1) not on the air - staying on HD\(playing == p ? 1 : playing + 1)")
            cancelWish()
            program = playing == p ? 0 : playing
            updatePictures()
        }
    }

    // RadioService's: how long to wait for a wanted program (e.g. a favorite's HD2).
    private static let wantedGraceMs = 5_000                    // after the station's audio started
    private static let wantedTimeoutMs: Int64 = 30_000          // in any case

    /// A tile was clicked: tune to its frequency AND program (MainActivity.tunePreset).
    func tuneFavorite(_ f: Favorite) {
        tune(f.freqHz, program: f.program)
    }

    /// The star: save what you're hearing as a favorite, or remove it if it is one
    /// (MainActivity.togglePreset).
    func toggleFavorite() {
        let index = Favorites.indexOf(freqHz, program)
        if index >= 0 {
            removeFavorite(at: index)
            return
        }
        let s = signal
        let current = programs.first { $0.number == program }
        let label = current?.nameFor(s.station) ?? ""
        // M12 step 2: no HD here (no programs, no HD name) -> an analog FM favorite named
        // by RDS: "KKLA / 99.5 FM". (If HD turns up later, Favorites.refresh makes it HD.)
        // Build 19: on AM too - "1260 AM", no name (AM sends no RDS).
        let analog = isOn && ((programs.isEmpty && s.station.isEmpty) || (s.otherHd && s.analog))
        let favorite = analog
            ? Favorite(freqHz: freqHz, program: 0, station: s.rdsName.isEmpty ? s.hdSameCall : s.rdsName, analog: true)
            : Favorite(freqHz: freqHz, program: program, station: s.station, label: label)
        Favorites.add(favorite)
        favoritesChanged()
        showNotice(FavoriteNotice(text: "Added \(favorite.freqText) to favorites"))
    }

    /// Removes a favorite, with Undo for a few seconds (MainActivity.removePreset's Snackbar).
    func removeFavorite(at index: Int) {
        let list = Favorites.load()
        guard list.indices.contains(index) else { return }
        let favorite = list[index]
        Favorites.remove(index)
        favoritesChanged()
        showNotice(FavoriteNotice(text: "Removed \(favorite.freqText) from favorites",
                                  undo: FavoriteNotice.Undo(favorite: favorite, index: index)))
    }

    /// The notice's Undo: put it back where it was.
    func undoRemove() {
        guard let undo = notice?.undo else { return }
        Favorites.add(undo.favorite, at: undo.index)
        favoritesChanged()
        notice = nil
    }

    /// Your name for a favorite ("" = the station's name again).
    func renameFavorite(at index: Int, to name: String) {
        Favorites.rename(index, name)
        favoritesChanged()
    }

    /// 13a: a tile was dragged onto another's place.
    func moveFavorite(from: Int, to: Int) {
        Favorites.moveTo(from, to)
        favoritesChanged()
    }

    /// MainActivity.updatePresets' first half, with every reading: keep the favorite being
    /// listened to up to date - its call sign and program name (9e step 2) - and an analog FM
    /// favorite saved before RDS had named the station (M12 step 2).
    private func refreshFavorites() {
        let s = signal
        // "sure" = the name is a real one (the station's own name for the program - on Android
        // also yours), not just the program type like "Top 40". (M12 step 2: not while the HD
        // here is ANOTHER station's - its name would end up on the analog station's favorite.)
        if !s.station.isEmpty, !s.otherHd, let current = programs.first(where: { $0.number == program }) {
            let label = current.nameFor(s.station)
            Favorites.refresh(freqHz, program, station: s.station, label: label, sure: label != current.type)
        }
        if s.station.isEmpty { Favorites.refreshAnalog(freqHz, s.rdsName) }
        let list = Favorites.load()
        if list != favorites { favorites = list }
        refreshFavoriteLogos(force: false)
    }

    /// 2e-2: Previous / Next Favorite (⌘← ⌘→ - Android: ⏮ ⏭, RadioService.skipPreset): the
    /// previous / next favorite in the order of the tiles (wrapping around). Not on a favorite
    /// right now -> Next = the first, Previous = the last. No favorites at all -> the previous /
    /// next channel, like ❮ ❯. The retune waits skipDelay for more presses; meanwhile the VFD
    /// already shows where we're going (displayFreqHz). Off: nothing (the menu is greyed too).
    func skipFavorite(forward: Bool) {
        guard isOn else { return }
        let list = favorites
        if list.isEmpty {
            let from = pendingFreqHz > 0 ? pendingFreqHz : freqHz
            pendingFreqHz = Radio.stepped(from, forward)
            pendingProgram = 0
            pendingIndex = -1
        } else {
            let from = pendingFreqHz > 0 ? pendingIndex : (list.firstIndex { $0.matches(freqHz, program) } ?? -1)
            let size = list.count
            let to: Int
            if from < 0 || from >= size { to = forward ? 0 : size - 1 }
            else if forward { to = (from + 1) % size }
            else { to = (from - 1 + size) % size }
            pendingIndex = to
            pendingFreqHz = list[to].freqHz
            pendingProgram = list[to].program
        }
        log.info("Skip \(forward ? "next" : "previous", privacy: .public) -> \(self.pendingFreqHz) Hz, HD\(self.pendingProgram + 1)")
        skipTimer?.invalidate()
        // On the main run loop, so its block runs on the main thread (as startTimer's).
        skipTimer = Timer.scheduledTimer(withTimeInterval: Radio.skipDelay, repeats: false) { _ in
            MainActor.assumeIsolated { Radio.shared.skipNow() }
        }
        NowPlaying.shared.update(self)                          // 2e-3: "… · tuning…"
    }

    // ================================ ⏺ (2f) ================================

    /// ⏺ / ⌘R: stop the recording going on, or start what Settings > Recording says, and say so
    /// ("⏺ Recording IQ - stops after 60 s") - MainActivity.onRecordButton / startRecording and
    /// RadioService.startRecording. Only while the radio is on (Derek: no record button on a
    /// radio that is off).
    func toggleRecording() {
        guard isOn else { return }
        if recorder.recording {
            recorder.stop()                                     // "Saved ..." comes when the file is done
            return
        }
        let what = Recorder.what()
        let problem = recorder.start(what, hz: freqHz, station: signal.station, program: max(program, 0),
                                     playing: !retuning && hidef_is_streaming())
        showNotice(FavoriteNotice(text: problem ?? Recorder.startedText(what, Recorder.iqLimitS()),
                                  seconds: problem != nil ? 8 : 4))
    }

    // ================================ ⏸ / ▶ (2e-3) ================================

    /// ⏸: silence the radio but keep the tuner running, so ▶ is instantly live (RadioService.pause).
    /// Stop is still the way to let go of the dongle.
    func pause() {
        guard isOn, !paused else { return }
        setPaused(true)
        log.info("Paused")
        NowPlaying.shared.update(self)
    }

    /// ▶: sound on again (RadioService.play); while the radio is off, it starts it (Android 9h:
    /// the ▶ button starts the radio) - also ▶ in Control Center or on the keyboard after a Stop.
    func play() {
        guard isOn else { turnOn(); return }
        guard paused else { return }
        setPaused(false)
        log.info("Play")
        NowPlaying.shared.update(self)
    }

    /// The ⏸ / ▶ button, the Radio menu's Pause / Play, and ⏯ (RadioService.togglePause).
    func togglePause() {
        if isOn && !paused { pause() } else { play() }
    }

    /// The flag and the audio output's switch, together (any thread may set the switch; it only
    /// fades the sound - Core Audio's callback, macaudio.cpp).
    private func setPaused(_ on: Bool) {
        paused = on
        hidef_mac_audio_set_paused(on ? 1 : 0)
    }

    /// The wait is over: tune to where the presses led (RadioService's skipTuner).
    private func skipNow() {
        let hz = pendingFreqHz
        let p = pendingProgram
        clearPendingSkip()
        if hz > 0 { tune(hz, program: p) }
    }

    private func clearPendingSkip() {
        skipTimer?.invalidate()
        skipTimer = nil
        pendingFreqHz = 0
        pendingIndex = -1
    }

    /// The frequency for the VFD: where a ⌘← ⌘→ press is about to take us, or else the
    /// station we're on (RadioService.displayFreqHz).
    var displayFreqHz: Int { pendingFreqHz > 0 ? pendingFreqHz : freqHz }

    /// 2e-2: the list was changed outside the window (Settings' Import favorites): show it.
    func reloadFavorites() {
        favoritesChanged()
    }

    /// After any change to the list: show it.
    private func favoritesChanged() {
        favorites = Favorites.load()
        refreshFavoriteLogos(force: true)
    }

    /// The tiles' saved logos (LogoCache) - decoded again only for a changed list or a newly
    /// saved logo (LogoCache.version), as Android's tile key.
    private func refreshFavoriteLogos(force: Bool) {
        let version = LogoCache.version
        guard force || version != favoriteLogosVersion else { return }
        favoriteLogosVersion = version
        var logos: [String: NSImage] = [:]
        for f in favorites {
            if let bytes = LogoCache.load(f.freqHz, f.program), let image = NSImage(data: bytes) {
                logos[f.key] = image
            }
        }
        favoriteLogos = logos
    }

    /// The note under the radio for a few seconds (Android: a Toast, or a Snackbar with Undo).
    private func showNotice(_ n: FavoriteNotice) {
        notice = n
        noticeTask?.cancel()
        noticeTask = Task { [weak self] in
            try? await Task.sleep(for: .seconds(n.seconds))
            guard !Task.isCancelled else { return }
            self?.notice = nil
        }
    }

    // ====================================== settings (2b-3) ======================================

    /// Settings: "HD Radio" changed - live, faded in (as the Android setting).
    func hdRadioChanged() {
        guard isOn else { return }
        let source = TuneSettings.current().source
        engine.async { hidef_set_audio_source(source) }
    }

    /// Settings: the gain changed (RadioService.applyGain). A manual gain is set live, no gap
    /// (hidef_set_gain). Back to Automatic: the auto-gain measures before the stream starts
    /// (engine.cpp), so the stream restarts on the same station - about 3 s of silence - and
    /// keeps the program you were on (Android: currentProgram(); here `program`, which is also
    /// the one being waited for while a favorite's HD2+ hasn't come yet).
    /// Build 58: this restarts the stream itself; until build 57 it called tune(freqHz), which
    /// since 2e-1 does nothing on the same station - so Automatic never took effect while playing.
    func gainChanged() {
        guard isOn else { return }
        let gain = TuneSettings.current().gainTenthsDb
        if gain >= 0 {
            engine.async { _ = hidef_set_gain(gain) }
        } else {
            let keep = program
            restartStream(program: keep)
            wantProgram(keep)
        }
    }

    /// Settings: the dongles librtlsdr can see, one "index<TAB>maker<TAB>product<TAB>serial" line
    /// each (hidef_list_dongles) - asked on the engine queue, in line with the control calls.
    func dongleList() async -> [String] {
        await withCheckedContinuation { done in
            engine.async {
                let text = takeText(hidef_list_dongles())
                done.resume(returning: text.split(separator: "\n").map(String.init))
            }
        }
    }

    // ====================================== for the window ======================================

    /// 95500000 -> "95.5 MHz", 1260000 -> "1260 kHz".
    nonisolated static func frequencyText(_ hz: Int) -> String {
        hz < amBelowHz ? "\(hz / 1000) kHz" : String(format: "%.1f MHz", Double(hz) / 1e6)
    }

    /// What you type: "95.5" = MHz (FM), "1260" or "1260k" = kHz (AM). nil = not a station.
    nonisolated static func parseFrequency(_ text: String) -> Int? {
        var t = text.trimmingCharacters(in: .whitespaces).lowercased()
        let saysKhz = t.hasSuffix("k") || t.hasSuffix("khz")
        if t.hasSuffix("khz") { t.removeLast(3) } else if t.hasSuffix("mhz") { t.removeLast(3) } else if t.hasSuffix("k") { t.removeLast() }
        guard let v = Double(t.trimmingCharacters(in: .whitespaces)), v > 0 else { return nil }
        if !saysKhz && v >= 87.5 && v <= 108 { return Int((v * 1e6).rounded()) }        // FM
        if v >= 520 && v <= 1710 { return Int((v * 1e3).rounded()) }                    // AM
        return nil
    }
}

/// What a tune sends to the engine (RadioService.startStream()): "HD Radio" and the gain from
/// Settings (2b-3), the rest the app's defaults for the Americas, as hidefradio uses them.
struct TuneSettings: Sendable {
    var source: Int32 = 2               // "HD Radio": 2 = Auto (the blend), 0 = digital only, 1 = analog only
    var gainTenthsDb: Int32 = -1        // -1 = auto (the engine's gain search and watchdog)

    /// As set in the Settings window (SettingsView; nothing set = the defaults).
    static func current() -> TuneSettings {
        let d = UserDefaults.standard
        var t = TuneSettings()
        t.source = Int32(d.object(forKey: Prefs.hdRadio) as? Int ?? Prefs.defaultHdRadio)
        if !(d.object(forKey: Prefs.gainAuto) as? Bool ?? true) {
            t.gainTenthsDb = Int32(d.object(forKey: Prefs.gainTenths) as? Int ?? Prefs.defaultGainTenths)
        }
        return t
    }

    var unmatchedPlaysHd = true         // Settings.unmatchedPlaysHd: default "play the HD"
    var stereoMode: Int32 = 0           // FM stereo: auto (blend to mono when noisy)
    var deemphasisUs: Int32 = 75        // FmBand.AMERICAS
    var amBandwidthHz: Int32 = 5000     // Settings.amBandwidthHz: default
    var amDeemphasis = true             // Settings.amDeemphasis: default on
}

/// Build 49: the gain a tune tries first - the remembered one (tenths of a dB, -1 = none) and its
/// quality note (-1 = nothing known). hidef_start_stream's hintTenthsDb / hintQualityTenths.
struct GainHint: Sendable {
    let tenths: Int
    let quality: Int
}

/// Where the samples come from (Settings, 2b-3): a USB dongle by its number (as
/// hidef_list_dongles() numbers them), or an rtl_tcp server ("host:port", port 1234 if none is
/// given). Read at each Start.
struct SourceChoice: Sendable {
    var tcp = false
    var dongle = 0
    var host = ""
    var port: Int32 = 1234

    static func current() -> SourceChoice {
        let d = UserDefaults.standard
        var c = SourceChoice()
        c.tcp = (d.string(forKey: Prefs.source) ?? Prefs.defaultSource) == "tcp"
        c.dongle = d.object(forKey: Prefs.dongle) as? Int ?? 0
        let server = (d.string(forKey: Prefs.tcpServer) ?? "").trimmingCharacters(in: .whitespaces)
        if let colon = server.lastIndex(of: ":"), let p = Int32(server[server.index(after: colon)...]) {
            c.host = String(server[..<colon])
            c.port = p
        } else {
            c.host = server
        }
        return c
    }

    /// The engine queue: opens it. Returns the engine's report - what it found, or why it failed
    /// (an rtl_tcp server that doesn't answer takes up to ~8 s - engine.h).
    func open() -> String {
        if tcp {
            if host.isEmpty { return "rtl_tcp: no server set (Settings)" }
            return takeText(hidef_open_tcp(host, port))
        }
        return takeText(hidef_open_usb_index(Int32(dongle)))
    }
}

/// The engine's gain watchdog's answer (hidef_gain_watch in engine.h, which explains each value),
/// copied into a Swift value - the Android app's GainWatch.kt. Gains in tenths of a dB; -1 = none.
struct GainWatch: Sendable {
    let action: Int                     // HIDEF_WATCH_OFF / RESTARTED / STEADY / CHANGED
    let fromTenths: Int, toTenths: Int
    let why: Int                        // HIDEF_WHY_RULES / TRYING / WALKING / BER
    let peakDbfs: Float, merLower: Float, merUpper: Float, ber: Float
    let downs: Int, ups: Int
    let lastFromTenths: Int, lastToTenths: Int
    let lastAtMs: Int64                 // on Radio.nowMs()'s clock
    let tries: Int, kept: Int
    let tryingToTenths: Int
    let walking: Bool, berTrying: Bool
    // Build 49: what may be remembered (GainMemory) - remember = this gain has worked a while on freqHz.
    let remember: Bool
    let freqHz: Int, rememberTenths: Int, rememberQuality: Int

    init(_ w: hidef_gain_watch) {
        remember = w.remember
        freqHz = Int(w.freqHz)
        rememberTenths = Int(w.rememberTenths)
        rememberQuality = Int(w.rememberQuality)
        action = Int(w.action)
        fromTenths = Int(w.fromTenths)
        toTenths = Int(w.toTenths)
        why = Int(w.why)
        peakDbfs = w.peakDbfs
        merLower = w.merLower
        merUpper = w.merUpper
        ber = w.ber
        downs = Int(w.downs)
        ups = Int(w.ups)
        lastFromTenths = Int(w.lastFromTenths)
        lastToTenths = Int(w.lastToTenths)
        lastAtMs = w.lastAtMs
        tries = Int(w.tries)
        kept = Int(w.kept)
        tryingToTenths = Int(w.tryingToTenths)
        walking = w.walking
        berTrying = w.berTrying
    }

    /// The Android app's log line for a change: "peak -7.6 dBFS, MER 8.5 / 11.2, BER 0.33 % ->
    /// 2.7 dB (trying)".
    var changeLine: String {
        let reason = why == Int(HIDEF_WHY_WALKING) ? " (no HD sync: walking down)"
                   : why == Int(HIDEF_WHY_BER) ? " (high BER: trying lower)"
                   : why == Int(HIDEF_WHY_TRYING) ? " (trying)" : ""
        return String(format: "peak %.1f dBFS, MER %.1f / %.1f, BER %.2f %% -> %.1f dB", peakDbfs, merLower,
                      merUpper, ber * 100, Double(toTenths) / 10) + reason
    }
}

/// The engine hands out text it allocated (engine.h): take it as a String and free the engine's copy.
/// 2e-1: "Added 101.1 HD2 to favorites" / "Removed 101.1 HD2 from favorites" + Undo (Radio.notice).
/// 2f: also the recorder's messages ("⏺ Recording audio", "Saved 3.2 MB: ..." + Show in Finder).
struct FavoriteNotice: Equatable {
    struct Undo: Equatable {
        let favorite: Favorite
        let index: Int                  // where it was - Undo puts it back there
    }
    let text: String
    var undo: Undo? = nil
    /// 2f: the recorder's messages - the saved files (the notice's Show in Finder button) ...
    var files: [URL] = []
    /// ... and how long it shows (the favorites' notices: 4 s).
    var seconds: Double = 4
}

func takeText(_ p: UnsafeMutablePointer<CChar>?) -> String {
    guard let p else { return "" }
    defer { hidef_free(p) }
    return String(cString: p)
}
