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
    /// T3-pre (build 65): the gain sweep - the Gain Sweep window (SweepWindow.swift) shows these.
    /// Going on (RadioService.sweepOn: false again the moment it is cancelled or over) ...
    private(set) var sweepOn = false
    /// ... ending: cancelled or over, but the engine's last word and the clean-up (empty files
    /// deleted, the radio back on your gain) haven't come yet - no new sweep and no ⏺ until then ...
    private(set) var sweepEnding = false
    /// ... its last tick - the step, the gain, what it's doing (nil = none yet: "starting") ...
    private(set) var sweepStatus: SweepStatus?
    /// ... the station it sweeps ("101.1 FM · KRTH"), taken at the start ...
    private(set) var sweepStation = ""
    /// ... and how the last one ended, or why it couldn't start (nil = no sweep yet).
    private(set) var sweepResult: SweepResult?
    /// A tick waits for or runs on the engine queue: no second one meanwhile (RadioService.sweepBusy).
    @ObservationIgnored private var sweepBusy = false
    /// Its files' names start with this (Recorder.baseName at the start), in this folder ...
    @ObservationIgnored private var sweepBase = ""
    @ObservationIgnored private var sweepFolder: URL?
    /// ... and these are every file it made so far - the empty ones are deleted at the end.
    @ObservationIgnored private var sweepFiles: [URL] = []
    /// 2e-3: ⏸ - on, but silent: the station keeps running, so ▶ is live at once (Android:
    /// RadioService.paused, AudioPlayer.paused; the audio side is hidef_mac_audio_set_paused).
    private(set) var paused = false
    /// Build 75: when the pause timer will stop the radio (updatePauseTimer; nil = no timer: not
    /// paused, or Settings' "Never") - for the window's "The radio turns off in N min" under
    /// "⏸ Paused" (Android 9h: hint_stops_in, from RadioService.stopsInMs()).
    private(set) var pauseStopsAt: Date?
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
    private(set) var signal = Signal.none {
        didSet {                                                // 1.5.2 (off, tuning: false)
            if programCalls == 0 || !signal.analogProgram { analogSelected = signal.analogSelected }
        }
    }
    /// 1.5.2: the analog's own button is the one playing (`program` is 0 then, but HD1 isn't what you
    /// hear). Set by a click at once, and by every reading (the engine can end it).
    private(set) var analogSelected = false
    @ObservationIgnored private var programCalls = 0            // changes of the program not done yet (callEngine)
    /// 1.5.2: the small bubble at the star: the analog station can't be a favorite yet.
    var starTip = false
    @ObservationIgnored private var analogNews = AnalogNews()
    /// The programs on the air (the HD1 / HD2 ... buttons).
    private(set) var programs: [ProgramInfo] = []
    /// What opening the dongle reported, and the last tune's one-line report.
    private(set) var sourceReport = ""
    private(set) var tuneReport = ""
    /// Build 66: when the stream last started (Radio.nowMs()) - the Debug Info window's average
    /// sample rate counts from here, as the engine's byte count starts again with every stream
    /// (RadioService.streamStartMs). Read once a second by that window, not watched.
    @ObservationIgnored private(set) var streamStartMs: Int64 = 0
    /// Why the radio isn't playing (nil = nothing wrong).
    private(set) var problem: String?
    /// Build 75: the source the radio was started from (read from Settings at Start), so a lost
    /// source is named as it was opened - a source changed in Settings meanwhile only counts from
    /// the next Start ("Takes effect at the next Start.").
    @ObservationIgnored private var startedSource = SourceChoice()
    /// 1.5.2: the rtl_tcp server went silent (reconnecting to it: see sourceStalled()).
    @ObservationIgnored private var tcpDown = false             // no connection: restartStream() opens one first
    @ObservationIgnored private var reconnecting = false        // from the stall until samples are back
    @ObservationIgnored private var reconnectTries = 0
    @ObservationIgnored private var reconnectedAtMs: Int64 = 0
    @ObservationIgnored private var reconnectTimer: Timer?
    @ObservationIgnored private var starts = 0                  // counts turnOn(): failed() of an earlier one is old news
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
    /// Build 68: goes up with every program you rename (ProgramNames) - programLabel() reads it,
    /// so whatever shows a program's name is drawn again.
    private(set) var programNamesVersion = 0
    /// Build 68: the VFD's "type a station" popup (RadioView) - nil = closed, else what is typed
    /// so far. Here, not in the view, because ⌘L (the Radio menu) and typing a digit into the
    /// window open it too ("" or the digit typed).
    var stationEntry: String?
    /// Build 77 (gap 3): the Getting Started sheet over the radio window (RadioWindow) - shown by
    /// itself once, at the first launch, as Android's welcome card; and from Help > Getting
    /// Started (HiDefRadioApp). Here, as stationEntry, because the menu opens it too.
    var welcomeOpen = false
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
    /// RDS program-type names: North America's (RBDS) in the Americas, else Europe's (RDS) -
    /// MainActivity.rbds(). Build 74: the region's (FmBand); it was always RBDS.
    var rbds: Bool { FmBand.current() == .americas }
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
        // Build 75: the Mac going to sleep and waking (NSWorkspace's notices, on the main queue).
        // For Derek's sleep / wake test: a line in the log each time, with what the radio was
        // doing; at the wake the pause timer is set again (pauseTimerAfterWake). A source lost
        // in the sleep is found by the once-a-second checkSource(), as any other.
        let center = NSWorkspace.shared.notificationCenter
        center.addObserver(forName: NSWorkspace.willSleepNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { Radio.shared.sleepOrWake(waking: false) }
        }
        center.addObserver(forName: NSWorkspace.didWakeNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { Radio.shared.sleepOrWake(waking: true) }
        }
    }

    /// Build 75: the log's line for the sleep / wake test - "Mac woke: radio playing 99.1 FM HD1,
    /// stream running" - read with: log show --predicate 'subsystem == "io.github.derek20la.hidefradio.mac"'
    private func sleepOrWake(waking: Bool) {
        let state = !isOn ? "off" : retuning ? "tuning" : paused ? "paused" : "playing"
        let stream = hidef_is_streaming() ? "stream running" : "no stream"
        log.info("Mac \(waking ? "woke" : "going to sleep", privacy: .public): radio \(state, privacy: .public) \(Details.bandText(self.freqHz), privacy: .public) HD\(self.program + 1), \(stream, privacy: .public)")
        if waking { pauseTimerAfterWake() }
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
        let hint = Radio.remembered(hz, settings)                // build 49: the remembered gain
        let source = SourceChoice.current()                     // 2b-3: Settings - a dongle or rtl_tcp
        startedSource = source                                  // build 75: for sourceGone()
        tuneStartMs = Radio.nowMs()
        let my = seq.withLock { $0 += 1; return $0 }
        starts += 1
        let start = starts                                      // 1.5.2: for failed()
        let turn = hidef_cancel_open()                          // 1.5.2: Stop makes the connect give up
        engine.async { [seq, streamWatch, self] in
            streamWatch.withLock { $0 = StreamWatch() }         // 1.5.2: checkSource() counts afresh
            let report = source.open(turn: turn)
            guard hidef_is_dongle_open() else {
                // Build 77 (gap 4): an rtl_tcp server that can't be reached says so plainly, with
                // Android's hints - Local Network, a VPN (LocalNetwork.swift); it was "No dongle
                // open. rtl_tcp: can't connect to ...". A USB dongle as before.
                let text = source.tcp ? LocalNetwork.openFailure(report, host: source.host)
                                      : "No dongle open. \(report)"
                Task { @MainActor in self.failed(text, start: start) }
                return
            }
            let err = hidef_mac_audio_open()
            guard err == 0 else {
                hidef_close_dongle()
                Task { @MainActor in self.failed("Core Audio output failed (\(err)).", start: start) }
                return
            }
            if source.tcp { RecentServers.add(host: source.host, port: source.port) }   // 1.5.2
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

    private func failed(_ text: String, start: Int) {
        guard isOn, start == starts else { return }             // 1.5.2: stopped (and started again) meanwhile
        isOn = false
        retuning = false
        problem = text
        AccessibilityNotification.Announcement(text).post()     // 1.5.2: VoiceOver says why it didn't start
        stopTimer()
        log.error("\(text, privacy: .public)")
    }

    /// Stops the stream and the audio and closes the dongle (RadioService.stopRadio()).
    func turnOff() {
        guard isOn else { return }
        cancelSweep(restore: false)             // T3-pre: a gain sweep ends (its files are kept) - queued
                                                // before closeAll below, so its IQ file is complete first
        endReconnecting()                       // 1.5.2
        reconnectTries = 0
        isOn = false
        retuning = false
        stopTimer()
        cancelWish()                            // 2e-1: no wanted program while off
        clearPendingSkip()                      // 2e-2: nor a pending ⌘← ⌘→
        seq.withLock { $0 += 1 }                 // jobs still waiting for the old station skip themselves
        _ = hidef_cancel_open()                     // 1.5.2: a connect still waiting gives up now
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
        endReconnecting()                       // 1.5.2
        seq.withLock { $0 += 1 }
        _ = hidef_cancel_open()                     // 1.5.2: engine.sync below must not wait for a server
        // T3-pre: a gain sweep going on (or ending) - its files as they are now; the engine ends
        // the step's IQ file (hidef_sweep_cancel waits until it is complete) before the dongle closes.
        let sweptFiles = sweepOn || sweepEnding ? sweepFiles : []
        sweepOn = false
        engine.sync {
            _ = hidef_sweep_cancel()            // (nothing happens when no sweep runs)
            Radio.closeAll()
        }
        Radio.deleteEmpty(sweptFiles)           // no endSweep() now - the app is going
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
        reconnectTries = 0                                      // 1.5.2: another station: all tries again
        cancelSweep(restore: false)                             // T3-pre: a sweep is one station (this
                                                                // tune restores the radio anyway)
        restartStream(program: wanted)
        wantProgram(wanted)
    }

    /// Build 58: the stream started again on freqHz (RadioService.restartStream): the auto-gain
    /// search (if the gain is Automatic), the stream, the audio - on the engine queue, the dongle
    /// stays open. Was the second half of tune(); taken out because tune() leaves the same station
    /// alone since 2e-1 (only its program changes), so gainChanged() - which needs exactly that
    /// restart, on the same station - calling tune(freqHz) did nothing (build 57's test).
    /// wanted = the program selected right after the tune; the caller then calls wantProgram().
    /// T3-pre (build 65): autoGain = Auto for this one tune, whatever Settings says - the gain
    /// sweep's step 0 (RadioService.startStream(hz, autoGain)); the next tune follows Settings again.
    private func restartStream(program wanted: Int, autoGain: Bool = false) {
        let hz = freqHz
        recorder.stop()                                         // 2f: a recording is one station - saved now
        retuning = true
        signal = .none
        programs = []
        gainWatch = nil
        savedOwnerKey = ""                                      // 2d-2: as RadioService.startStream()
        updatePictures()                                        // 2d: the old station's pictures go (2d-2:
                                                                // the new one's saved logo comes at once)
        var chosen = TuneSettings.current()
        if autoGain { chosen.gainTenthsDb = -1 }                // T3-pre: -1 = Auto (and the hint below
                                                                // asks GainMemory - just forgotten: none)
        let settings = chosen                                   // (a let: the engine job below takes it)
        let hint = Radio.remembered(hz, settings)                // build 49: the remembered gain
        tuneStartMs = Radio.nowMs()
        let my = seq.withLock { $0 += 1; return $0 }
        let reopen = tcpDown ? startedSource : nil              // 1.5.2: the server went silent: connect first
        var turn: Int32 = 0
        if reopen != nil {
            reconnectTimer?.invalidate()                        // (this is the reconnect now)
            turn = hidef_cancel_open()                          // one for the station before gives up
        }
        engine.async { [seq, streamWatch, self, turn] in
            guard seq.withLock({ $0 }) == my else { return }    // a newer tune is waiting: skip this one
            hidef_mac_audio_stop()                              // stop playing the old station ...
            hidef_stop_stream()                                 // ... and its stream
            if let reopen {
                hidef_close_dongle()
                let report = reopen.open(turn: turn)
                guard seq.withLock({ $0 }) == my else { return }
                let ok = hidef_is_dongle_open()
                Task { @MainActor in self.reopened(ok, report, seq: my) }
                if !ok { return }
            }
            // checkSource() counts afresh: the silence before is not this stream's.
            streamWatch.withLock { $0 = StreamWatch() }
            let tuned = Radio.startStream(hz, settings, hint)
            // 2e-1 (RadioService.restartStream, 10b step 2): a favorite's program selected right
            // away (the engine starts on HD1); wantProgram watches whether it comes.
            if wanted > 0 { hidef_set_program(Int32(wanted)) }
            hidef_mac_audio_start()
            Task { @MainActor in self.tunedDone(tuned, seq: my) }
        }
    }

    // ---- 1.5.2: the rtl_tcp server went silent -> connect again (RadioService.sourceStalled) ----
    //
    // The connection is still open but no samples come (the engine says so after 5 s of nothing):
    // the dead connection is closed at once - a server serves one client - and restartStream()
    // opens a new one, on the station, program and gain setting of the moment. After
    // reconnectWaits.count tries the radio stops with the "Lost the connection" line. While it goes
    // on, retuning is true. Paused: nothing is tried until ▶.

    /// The waits (s) before each try. A connection that then lasts reconnectSteadyMs counts as
    /// good: the next silence gets all the tries again.
    private static let reconnectWaits: [TimeInterval] = [0.5, 2, 5, 10]
    private static let reconnectSteadyMs: Int64 = 30_000

    private func sourceStalled() {
        cancelSweep(restore: false)
        recorder.stop()                                         // a recording ends here, saved - as on a retune
        if !reconnecting {
            if Radio.nowMs() - reconnectedAtMs > Radio.reconnectSteadyMs { reconnectTries = 0 }
            reconnecting = true
            if !paused { sayReconnecting() }
        }
        dropConnection()
        reconnectLater()
        NowPlaying.shared.update(self)
    }

    /// The red line, until samples are back - and VoiceOver says it, once, not on every try.
    private func sayReconnecting() {
        let text = "The rtl_tcp server at \(startedSource.host):\(startedSource.port) stopped sending. Reconnecting…"
        problem = text
        AccessibilityNotification.Announcement(text).post()
    }

    /// Closes the connection and cancels a reconnect that waits or runs.
    private func dropConnection() {
        reconnectTimer?.invalidate()
        seq.withLock { $0 += 1 }
        tcpDown = true
        retuning = true
        signal = .none
        programs = []
        gainWatch = nil
        _ = hidef_cancel_open()
        engine.async {
            hidef_mac_audio_stop()
            hidef_stop_stream()
            hidef_close_dongle()
        }
    }

    private func reconnectLater() {
        if paused { return }                                    // ▶ goes on (play)
        guard reconnectTries < Radio.reconnectWaits.count else {
            sourceLost(ended: false, quietMs: 0)
            return
        }
        let wait = Radio.reconnectWaits[reconnectTries]
        reconnectTries += 1
        log.info("rtl_tcp: reconnecting in \(wait) s (try \(self.reconnectTries))")
        reconnectTimer = Timer.scheduledTimer(withTimeInterval: wait, repeats: false) { _ in
            MainActor.assumeIsolated { Radio.shared.reconnectNow() }
        }
    }

    private func reconnectNow() {
        guard isOn, tcpDown else { return }
        let keep = program
        restartStream(program: keep)
        wantProgram(keep)
    }

    /// The connection for a reconnect was made, or not.
    private func reopened(_ ok: Bool, _ report: String, seq my: Int) {
        guard seq.withLock({ $0 }) == my else { return }        // stopped, paused or retuned meanwhile
        log.info("\(report, privacy: .public)")
        if ok { tcpDown = false } else { reconnectLater() }
    }

    /// Samples again (or the radio stops): the line goes.
    private func endReconnecting() {
        reconnectTimer?.invalidate()
        if reconnecting { problem = nil }
        reconnecting = false
        tcpDown = false
    }

    private func tunedDone(_ report: String, seq my: Int) {
        guard seq.withLock({ $0 }) == my else { return }       // another tune came meanwhile: still tuning
        retuning = false
        tuneReport = report
        streamStartMs = Radio.nowMs()                           // build 66 (Debug Info's average rate)
        if !report.isEmpty { log.info("\(report, privacy: .public)") }
        // Build 50: the first reading at once - not up to a second later, with "Tuning…" meanwhile.
        if isOn { readSignal() }
    }

    /// The readings (any thread may take them - engine.h): the signal details and the programs.
    private func readSignal() {
        signal = Signal.parse(takeText(hidef_get_signal()))
        programs = ProgramInfo.parse(takeText(hidef_get_programs()))
        announceAnalog()                                        // 1.5.2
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
    /// favorites); round the dial at the ends. Build 74: the region's channels (FmBand) - it was the
    /// Americas' alone, 87.9 ... 107.9 MHz in 0.2 and 530 ... 1700 kHz in 10, without 9i's 87.75.
    nonisolated static func stepped(_ hz: Int, _ forward: Bool) -> Int {
        FmBand.current().step(hz, up: forward)
    }

    /// HD1 ... HD8 (0 ... 7). The engine fades over. (2e-1, RadioService.selectProgram: a click
    /// beats a wanted program; 9e: remembered for next time.)
    func setProgram(_ p: Int) {
        guard isOn, !retuning else { return }
        if paused { play() }                                    // (1.5.2, as Android: picking one = you want to hear it)
        cancelWish()
        program = p
        analogSelected = false                                  // 1.5.2
        UserDefaults.standard.set(p, forKey: Prefs.program)
        updatePictures()                                        // 2d: that program's pictures, at once
        callEngine { hidef_set_program(Int32(p)) }
    }

    /// 1.5.2: the analog's own button (RadioService.selectAnalog): play the other station's analog.
    /// It goes through the blend in place of HD1; the HD goes on decoding, so HD1, HD2 ... switch back
    /// at once. (Next launch: HD1 - the button isn't there yet then.)
    func selectAnalog() {
        guard isOn, !retuning, signal.analogProgram else { return }
        if paused { play() }
        cancelWish()                                            // a click beats a wanted program
        program = 0
        analogSelected = true
        UserDefaults.standard.set(0, forKey: Prefs.program)
        updatePictures()
        callEngine { _ = hidef_select_analog() }                // (false = it has just ended: the reading says so)
    }

    /// 1.5.2: a change of the program, on the engine queue, and then a reading at once. Until the last
    /// one waiting is done, a reading may still say what was selected before: it doesn't count
    /// (analogSelected; signal's didSet).
    private func callEngine(_ call: @escaping @Sendable () -> Void) {
        programCalls += 1
        engine.async {
            call()
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    let r = Radio.shared
                    r.programCalls -= 1
                    if r.programCalls == 0, r.isOn, !r.retuning { r.readSignal() }
                }
            }
        }
    }

    /// 1.5.2 (Signal.kt's hearsOther): what you hear is the analog of ANOTHER station than the HD: its
    /// name, song and pictures count, not the HD's. With the analog's own button, that is the one
    /// selected - from the click on, not only once the fade is over.
    var hearsOther: Bool { signal.analogProgram ? analogSelected : signal.otherHd && signal.analog }

    /// 1.5.2: VoiceOver is told when the analog's button appears, and when it goes while it plays
    /// (AnalogButton.swift).
    private func announceAnalog() {
        // (Not while the app is in the background: VoiceOver says nothing from there. It is told after.)
        guard isOn, !retuning, signal.tunedMs > 0, NSApp.isActive else { return }
        let s = signal
        guard let news = analogNews.update(freqHz: freqHz, tunedMs: s.tunedMs, auto: s.auto,
                                           button: s.analogProgram, selected: s.analogSelected) else { return }
        let mhz = Details.mhzText(freqHz)
        switch news {
        case .appeared:
            Radio.announce(s.analogName.isEmpty
                ? "The analog on \(mhz) is another station. It has a button after the HD buttons."
                : "The analog here is another station, \(s.analogName), \(mhz). It has a button after the HD buttons.")
        case .gone:
            Radio.announce("The analog station's button is gone. HD1 is selected.")
        }
    }

    /// VoiceOver says it when it has finished speaking (medium priority); nothing without VoiceOver.
    static func announce(_ text: String) {
        guard let window = TypeToTune.window ?? NSApp.mainWindow else { return }
        NSAccessibility.post(element: window, notification: .announcementRequested,
                             userInfo: [.announcement: text,
                                        .priority: NSAccessibilityPriorityLevel.medium.rawValue])
    }

    /// What a tune hands the engine as the gain to check first (RadioService.startStream()): on
    /// Automatic, the record remembered for this frequency (GainMemory; nil = none). A manual gain: none.
    private static func remembered(_ hz: Int, _ s: TuneSettings) -> GainRecord? {
        s.gainTenthsDb < 0 ? GainMemory.get(hz) : nil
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
    nonisolated private static func startStream(_ hz: Int, _ s: TuneSettings, _ hint: GainRecord?) -> String {
        hidef_set_audio_source(s.source)
        hidef_set_blend_unmatched(s.unmatchedPlaysHd)
        hidef_set_stereo_mode(s.stereoMode)
        hidef_set_deemphasis(s.deemphasisUs)
        hidef_set_enhanced_audio(1)   // P3 audio: the AM enhanced layer (all builds from the 1.5.x beta)
        hidef_set_am_bandwidth(s.amBandwidthHz)
        hidef_set_am_deemphasis(s.amDeemphasis)
        // 13b (step 2c): who is licensed on this frequency - the built-in FCC list (Stations.swift),
        // FM only, as RadioService (Android: in the Americas region only - the Mac always is). nil =
        // the list can't be read ("", false): the engine then works without it.
        // Build 74: and, as Android, in the Americas region only (FmBand) - the list is the FCC's.
        let calls = Stations.isAm(hz) || FmBand.current() != .americas ? nil : Stations.callsOn(hz)
        hidef_set_channel_calls(calls ?? "", calls != nil)
        // Build 10 (step 2d-2): and whose HD the saved logo of this frequency belongs to (its file
        // name carries the station's name and its own RDS code) - so a different RDS code here is
        // recognised as another station's analog at once. AM: none, as RadioService.
        let owner = Stations.isAm(hz) ? nil : LogoCache.owner(hz)
        hidef_set_hd_owner(owner?.name ?? "", owner.flatMap { Int32($0.pi, radix: 16) } ?? -1)
        // Build 49: with the remembered gain (1.5.2: its record; nil = none: the full gain search runs).
        guard var record = hint?.engineRecord else { return takeText(hidef_start_stream(Int32(hz), s.gainTenthsDb, nil)) }
        return takeText(hidef_start_stream(Int32(hz), s.gainTenthsDb, &record))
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
        // T3-pre: a gain sweep's tick - also while tuning (as Android's gainWatcher): on the engine
        // queue it simply waits behind the tune (its own step-0 retune, too); the sweep keeps time
        // with the engine's clock, so a late tick only moves it on a little later.
        if sweepOn { sweepTick() }
        if !retuning {                                          // (Signal.none until it's tuned)
            checkSource()                                       // build 75: unplugged / server gone?
            if reconnecting && hidef_is_streaming() && hidef_get_stream_bytes() > 0 {   // 1.5.2
                log.info("rtl_tcp: samples again (try \(self.reconnectTries))")
                endReconnecting()
                reconnectedAtMs = Radio.nowMs()
            }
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
    /// GainMemory.set the same way). The engine says so once per record (1.5.2).
    private func gainWatched(_ answer: GainWatch?) {
        gainBusy = false
        guard let w = answer, isOn else { return }
        gainWatch = w
        if w.action == Int(HIDEF_WATCH_CHANGED) {
            log.info("Gain watchdog: \(w.changeLine, privacy: .public)")
        }
        if let record = w.record, GainMemory.set(w.freqHz, record) {
            rememberedGains = GainMemory.count()
            log.info("Remembered \(Double(record.gain) / 10, format: .fixed(precision: 1)) dB for \(w.freqHz) Hz")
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

    /// Build 75 (gap 1 of the Android ↔ Mac comparison): the source is gone - the radio stops,
    /// and the red line says why. Android does it in RadioService: its detachReceiver (the system
    /// says the dongle was unplugged -> stopEverything) and its notificationUpdater ("1.2: the
    /// rtl_tcp server went away" -> tcp_lost on screen). The Mac read neither: Signal.sourceLost
    /// was read nowhere, and an unplugged dongle simply went silent with the radio still "on".
    ///
    /// How the Mac knows: the engine's streaming thread ends by itself only when the source does.
    /// A USB dongle: librtlsdr's rtlsdr_read_async() returns once libusb says the device is gone
    /// (or its transfers keep failing - a dongle that stopped answering); rtl_tcp: the source's
    /// stream() returns when the server closes the connection or stops sending (and it sets
    /// Signal.sourceLost - the flag Android reads; the one check here covers both sources). So:
    /// a source is open, and its stream has ended without us stopping it. (The Mac could also ask
    /// IOKit to tell it when a USB device goes - Android's way - but the stream's end says the
    /// same, and it covers rtl_tcp and a dongle that hangs too.)
    ///
    /// Build 76 (Derek's build 75 test: the V4 pulled out, and nothing happened until he tuned to
    /// another station): on the Mac an unplugged dongle does NOT end librtlsdr's stream - its
    /// samples simply stop coming, and rtlsdr_read_async() goes on waiting. Only the next tune
    /// stopped the stream (its restart then failed: "Stream: set_sample_rate FAILED"), and only
    /// then did the ended stream show. So the second sign: the stream runs, but no samples have
    /// come for a while - the engine's byte count (hidef_get_stream_bytes(), the samples received
    /// since this stream started) hasn't grown. A dongle sends ~3 MB a second without a break,
    /// so 3 s of nothing = gone (or hung). rtl_tcp gets 10 s: Wi-Fi can stall for a few seconds
    /// and recover, and a server that went away without closing the connection (switched off,
    /// Wi-Fi gone) is caught this way too - the rtl_tcp source itself only notices a closed one.
    ///
    /// 1.5.2: an rtl_tcp server that is silent for 5 s with its connection open ends the stream too
    /// (iqsource_tcp.hpp, Signal.sourceStalled) - then the radio connects again (sourceStalled())
    /// instead of stopping. The 10 s here are only the safety net behind that.
    ///
    /// Asked once a second, between tunes, on the engine queue: a tune stops the old stream and
    /// starts the new one within ONE job (restartStream, turnOn), so a job here never lands in
    /// the middle of one; and a job queued before a tune or a Stop skips itself (seq). The byte
    /// count is watched there too (streamWatch), when the job runs - so a long job before it (a
    /// gain sweep's step, the gain search at a tune) can't look like a stall: meanwhile the stream
    /// restarted, its count started again from 0, and that counts as "grew".
    private func checkSource() {
        let my = seq.withLock { $0 }
        let quietLimitMs: Int64 = startedSource.tcp ? Radio.tcpQuietMs : Radio.usbQuietMs
        engine.async { [seq, streamWatch, self] in
            guard seq.withLock({ $0 }) == my, hidef_is_dongle_open() else { return }
            let bytes = hidef_get_stream_bytes()
            let now = Radio.nowMs()
            let quietMs = streamWatch.withLock { w -> Int64 in
                if bytes != w.bytes { w.bytes = bytes; w.grewMs = now }
                return now - w.grewMs
            }
            let ended = !hidef_is_streaming()
            guard ended || quietMs >= quietLimitMs else { return }
            let stalled = Signal.parse(takeText(hidef_get_signal())).sourceStalled      // 1.5.2
            Task { @MainActor in self.sourceGone(seq: my, ended: ended, stalled: stalled, quietMs: quietMs) }
        }
    }

    /// Build 76: no samples for this long = the source is gone (checkSource; Radio.nowMs()'s clock,
    /// which doesn't count the Mac's sleep - a wake starts no false alarm by itself).
    private static let usbQuietMs: Int64 = 3_000
    private static let tcpQuietMs: Int64 = 10_000

    /// The engine queue's: the stream's byte count at the last check, and when it last grew.
    private struct StreamWatch: Sendable {
        var bytes: Int64 = -1                                   // -1: no check yet - the first one "grew"
        var grewMs: Int64 = 0
    }
    @ObservationIgnored private let streamWatch = OSAllocatedUnfairLock(initialState: StreamWatch())

    /// checkSource() found the stream ended, or silent: Stop (it closes the source and Core Audio,
    /// saves a recording going on) and say why - the red line, as the failures at Start. Start or
    /// ▶ tries again (and clears the line).
    private func sourceGone(seq my: Int, ended: Bool, stalled: Bool, quietMs: Int64) {
        guard isOn, !retuning, seq.withLock({ $0 }) == my else { return }   // stopped or retuned meanwhile
        if stalled {
            sourceStalled()                                     // 1.5.2
        } else if reconnecting {
            dropConnection()                                    // a reconnect that failed after all
            reconnectLater()
        } else {
            sourceLost(ended: ended, quietMs: quietMs)
        }
    }

    private func sourceLost(ended: Bool, quietMs: Int64) {
        let s = startedSource
        let text: String
        if !s.tcp {
            text = "Lost the RTL-SDR (unplugged, or it stopped answering) - the radio stopped."
        } else if ended || reconnecting {
            text = "Lost the connection to the rtl_tcp server at \(s.host):\(s.port) - the radio stopped."
                 + LocalNetwork.vpnHint()                        // build 77: as Android's tcp_lost + vpnHint
        } else {
            text = "The rtl_tcp server at \(s.host):\(s.port) stopped sending - the radio stopped."
                 + LocalNetwork.vpnHint()
        }
        log.error("Source lost (\(self.reconnecting ? "no reconnect" : ended ? "stream ended" : "no samples for \(quietMs) ms", privacy: .public)): \(text, privacy: .public)")
        turnOff()
        problem = text                                          // (turnOff leaves the red line alone)
        AccessibilityNotification.Announcement(text).post()     // 1.5.2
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
        let otherAnalog = live && hearsOther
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
        // (1.5.2: with the analog selected the engine's program is 0, but HD1 isn't what plays.)
        let playing = analogSelected ? -1 : Int(hidef_get_program())
        let onAir = ProgramInfo.parse(takeText(hidef_get_programs())).map(\.number)
        let wish = ProgramWish.decide(p, playing, onAir)
        if wish.select {
            analogSelected = false                              // 1.5.2
            callEngine { hidef_set_program(Int32(p)) }          // fades like a click
        }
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
            if playing == p { callEngine { hidef_set_program(0) } }
            log.info("HD\(p + 1) not on the air - staying on \(playing < 0 ? "the analog" : "HD\(playing == p ? 1 : playing + 1)")")
            cancelWish()
            program = playing == p ? 0 : max(playing, 0)        // (-1 = the analog: it plays on)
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
        if analogSelected {                                     // 1.5.2: never the HD1 favorite, neither saved nor removed
            starTip = true
            Radio.announce(Radio.starTipText)
            return
        }
        let index = Favorites.indexOf(freqHz, program)
        if index >= 0 {
            removeFavorite(at: index)
            return
        }
        let s = signal
        let current = programs.first { $0.number == program }
        let label = current.map { programLabel($0) } ?? ""             // build 68: your name first
        // M12 step 2: no HD here (no programs, no HD name) -> an analog FM favorite named
        // by RDS: "KKLA / 99.5 FM". (If HD turns up later, Favorites.refresh makes it HD.)
        // Build 19: on AM too - "1260 AM", no name (AM sends no RDS).
        let analog = isOn && ((programs.isEmpty && s.station.isEmpty) || hearsOther)
        let favorite = analog
            ? Favorite(freqHz: freqHz, program: 0, station: s.rdsName.isEmpty ? s.hdSameCall : s.rdsName, analog: true)
            : Favorite(freqHz: freqHz, program: program, station: s.station, label: label)
        Favorites.add(favorite)
        favoritesChanged()
        showNotice(FavoriteNotice(text: "Added \(favorite.freqText) to favorites"))
    }

    static let starTipText = "The analog station can't be saved as a favorite yet."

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

    // ================================ program names (build 68) ================================

    /// The name to show for a program of the station playing (ProgramNames.label - yours first,
    /// else the station's). Reads programNamesVersion, so SwiftUI draws it again after a rename.
    func programLabel(_ p: ProgramInfo) -> String {
        _ = programNamesVersion
        return ProgramNames.label(freqHz, p, station: signal.station)
    }

    /// Right-click on an HD button, Rename… (Android: a long press, MainActivity.showRenameDialog):
    /// your name for program `number` of the station on `freqHz` (the one the sheet was opened
    /// for - you may have tuned away meanwhile); "" = the station's name again.
    func renameProgram(freqHz hz: Int, number: Int, to name: String) {
        ProgramNames.set(hz, number, name)
        programNamesVersion += 1
        log.info("Program name: \(hz) HD\(number + 1) = '\(ProgramNames.get(hz, number) ?? "(the station's)", privacy: .public)'")
        refreshFavorites()                                      // its favorite takes the name (if "sure")
        NowPlaying.shared.update(self)                          // and Control Center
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
            // Build 68 (MainActivity 1666): your name for the program first - and a name of yours
            // is always "sure".
            let label = programLabel(current)
            let sure = ProgramNames.get(freqHz, program) != nil || label != current.type
            Favorites.refresh(freqHz, program, station: s.station, label: label, sure: sure)
        }
        if s.station.isEmpty, !s.analogProgram { Favorites.refreshAnalog(freqHz, s.rdsName) }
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
            let from = pendingFreqHz > 0 ? pendingIndex
                     : analogSelected ? -1                      // 1.5.2: not the HD1 favorite's place
                     : (list.firstIndex { $0.matches(freqHz, program) } ?? -1)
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
        // Build 65: no new recording during a gain sweep (Android too, same build). The sweep uses
        // the engine's IQ recorder: starting ⏺ frees an IQ recording that has ended
        // (Recorder.start's hidef_take_iq_record) - it could take a sweep step's finished file
        // before the sweep collects it - and an IQ recording started while the sweep lets a gain
        // settle would block the next step's file. (Even audio alone: its start does the same
        // freeing, and the sweep's own retunes would end it anyway.)
        if sweeping {
            showNotice(FavoriteNotice(text: SweepStatus.Texts.recordingWaits))
            return
        }
        let what = Recorder.what()
        // 1.5.2: the analog selected -> "99.9FM_analog_...", not the HD station's name
        let heard = !analogSelected ? nil : signal.analogName.isEmpty ? "analog" : signal.analogName
        let problem = recorder.start(what, hz: freqHz, station: signal.station, heard: heard, program: max(program, 0),
                                     playing: !retuning && hidef_is_streaming())
        showNotice(FavoriteNotice(text: problem ?? Recorder.startedText(what, Recorder.iqLimitS()),
                                  seconds: problem != nil ? 8 : 4))
    }

    // ============================ the gain sweep (T3-pre, build 65) ============================
    //
    // RadioService's sweep driver (startSweep / cancelSweep / sweepTick / sweepTicked /
    // openSweepFiles / endSweep), ported. One press per station - Run Sweep in the Gain Sweep window
    // (Radio > Gain Sweep…, SweepWindow.swift) - then it runs by itself: IQ files of this station at
    // Auto (a fresh search) and at six fixed gains, then the first gain again, each with a .csv of
    // the radio's figures, one row a second. core/src/sweep.hpp has the plan, the names and the rows;
    // the engine sets the gains (live), starts and ends each step's IQ file and writes the rows. This
    // app makes the files in the recordings folder, retunes when asked and puts the radio back at
    // the end - all from the once-a-second tick (everySecond), every engine call on the engine queue
    // as engine.h asks. It ends by itself, or on Cancel Sweep, another station (not HD1 -> HD2),
    // Stop, your own gain change (Settings), or Quit (shutDown).

    /// Running, or still ending: the window's Run / Cancel button, and ⏺ waits (toggleRecording).
    var sweeping: Bool { sweepOn || sweepEnding }

    /// Run Sweep (RadioService.startSweep): what can be checked here first - the station playing,
    /// the folder, room for every file (FM ~536 MB, AM ~774 MB: it refuses rather than run out of
    /// space halfway) - then the engine starts it, and the progress comes with the next ticks. A
    /// refusal goes into sweepResult (the window shows it).
    /// Gain test 1.5.2: `plan` = engine.h HIDEF_SWEEP_PLAN_... (the window's Plan pop-up, SweepPlan).
    func startSweep(plan: Int = 0) {
        guard !sweeping else { return }
        // (The window's button is greyed then too; this is for a click that beat a tune.)
        guard isOn, !retuning, hidef_is_streaming() else {
            sweepResult = SweepResult(text: Recorder.Texts.notPlaying, problem: true)
            return
        }
        // The recordings folder - made at the first recording, or now - and its free space.
        let folder = Recorder.folder()
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        } catch {
            sweepResult = SweepResult(text: Recorder.Texts.folderGone, problem: true)
            return
        }
        guard let free = Recorder.freeBytes(folder) else {
            sweepResult = SweepResult(text: Recorder.Texts.folderGone, problem: true)
            return
        }
        // The files' names start with the recording name of this moment (no "_HD2": IQ holds every
        // program): "105.3FM_KIOZ_12-07_1422" + "_sweep3_14.4dB.cu8" (sweep.hpp).
        sweepBase = Recorder.baseName(freqHz, signal.station, 0, Date())
        sweepFolder = folder
        sweepFiles = []
        sweepStation = Radio.stationText(freqHz, signal.station)
        sweepStatus = nil                                       // the window: "Gain sweep starting…"
        sweepResult = nil
        sweepOn = true
        let base = sweepBase
        engine.async { [self] in
            // What the station playing needs (engine.h: a control call, so here on its queue); then
            // the start, unless there isn't room (-1). The ticks queue up behind this job.
            let need = hidef_sweep_plan_bytes(Int32(plan))
            let r = free < need ? -1 : Int(hidef_sweep_start_plan(Int32(plan)))
            Task { @MainActor in self.sweepStarted(r, need: need, free: free, base: base) }
        }
    }

    /// The engine's answer to the start (hidef_sweep_start): 0 = started; 1 = not streaming,
    /// 3 = an IQ recording is going on (2 = a sweep runs: can't be, `sweeping` was checked); -1 =
    /// not enough room. A refusal is shown in the window (Android: a Toast).
    private func sweepStarted(_ r: Int, need: Int64, free: Int64, base: String) {
        log.info("Gain sweep: \(base, privacy: .public), needs \(need) bytes, \(free) free - \(r == 0 ? "started" : "refused (\(r))", privacy: .public)")
        guard r != 0, sweepOn else { return }                   // started - or cancelled meanwhile
        sweepOn = false
        sweepStatus = nil
        let text = r == -1 ? SweepStatus.Texts.noSpace(need, free)
                 : r == 3 ? SweepStatus.Texts.iqBusy : Recorder.Texts.notPlaying
        sweepResult = SweepResult(text: text, problem: true)
    }

    /// Cancel Sweep - or the radio stops, goes to another station, gets a gain from you
    /// (RadioService.cancelSweep): the sweep ends now, and the step's IQ file is ended and kept.
    /// restore = put the radio back on your gain setting (not when it stops or retunes anyway);
    /// message = what to say (nil: "Gain sweep cancelled. ...").
    func cancelSweep(restore: Bool = true, message: String? = nil) {
        guard sweepOn else { return }
        sweepOn = false
        sweepEnding = true                                      // (the window: "Stopping…")
        let text = message ?? SweepStatus.Texts.cancelled
        let files = sweepFiles
        engine.async { [self] in
            _ = hidef_sweep_cancel()                            // ends the step's IQ file - waits a moment
            Task { @MainActor in self.endSweep(text, files: files, restore: restore) }
        }
    }

    /// Once a second (everySecond): the sweep's tick on the engine queue - it moves the sweep on
    /// and says what to do - and its answer back here (RadioService.sweepTick). No `seq` check (as
    /// watchGain has): the sweep's own step-0 retune bumps it, and the tick must still come.
    private func sweepTick() {
        guard sweepOn, !sweepBusy else { return }
        sweepBusy = true
        engine.async { [self] in
            var s = hidef_sweep_status()
            hidef_sweep_tick(&s)
            let status = SweepStatus(s)
            Task { @MainActor in
                self.sweepBusy = false
                if self.sweepOn { self.sweepTicked(status) }    // (not if it was cancelled meanwhile)
            }
        }
    }

    /// What the tick asks for (engine.h HIDEF_SWEEP_...), and the progress (RadioService.sweepTicked).
    private func sweepTicked(_ s: SweepStatus) {
        if s.running { sweepStatus = s }
        switch s.action {
        case Int(HIDEF_SWEEP_OPEN_FILES):
            openSweepFiles(s.name, log: s.logName)
        case Int(HIDEF_SWEEP_RETUNE_AUTO):
            // Step 0: a fresh Auto search - this station's remembered gain forgotten first (and
            // Settings' count with it), then the stream again, in Auto, on the program you're on.
            if GainMemory.forget(freqHz) { rememberedGains = GainMemory.count() }
            let keep = program
            restartStream(program: keep, autoGain: true)
            wantProgram(keep)
        case Int(HIDEF_SWEEP_RESTORE):                          // done, or stopped (the message says which)
            sweepOn = false
            sweepEnding = true
            endSweep(s.message, files: sweepFiles, restore: true)
        default:
            break
        }
    }

    /// The next step's files (RadioService.openSweepFiles): "<base>_<name>.cu8" and a ".csv" of
    /// the same name, made here (O_EXCL: never over another file - " (1)" if a cancelled sweep in
    /// the same minute left one, Recorder.freeURL) and handed to the engine on its queue; it owns
    /// both handles from then on and closes them. (No copies kept open here: Android keeps its own
    /// until the engine is done, because only closing those makes Android note the file's size - a
    /// Mac file's size is right as soon as the engine closes its handle.)
    /// Gain test 1.5.2: `log` = a third file's name ("" = none) - "<base>_<log>.csv", the pre-scan
    /// or the gain log. If it can't be made the sweep goes on without it.
    private func openSweepFiles(_ name: String, log logName: String) {
        guard let folder = sweepFolder else { return }
        let iq = Recorder.freeURL(folder, "\(sweepBase)_\(name)", "cu8")
        let csv = iq.deletingPathExtension().appendingPathExtension("csv")
        let iqFd = open(iq.path, O_WRONLY | O_CREAT | O_EXCL, 0o644)
        if iqFd >= 0 { sweepFiles.append(iq) }
        let csvFd = iqFd >= 0 ? open(csv.path, O_WRONLY | O_CREAT | O_EXCL, 0o644) : -1
        if csvFd >= 0 { sweepFiles.append(csv) }
        guard iqFd >= 0, csvFd >= 0 else {
            // The folder is gone or full (or a .csv of that name is in the way): end it here.
            let err = errno                                     // (before close() can change it)
            if iqFd >= 0 { close(iqFd) }
            log.error("Gain sweep: couldn't create \(iq.lastPathComponent, privacy: .public) / .csv (errno \(err))")
            cancelSweep(message: Recorder.Texts.folderGone)
            return
        }
        var logFd: Int32 = -1
        if !logName.isEmpty {
            let logURL = Recorder.freeURL(folder, "\(sweepBase)_\(logName)", "csv")
            logFd = open(logURL.path, O_WRONLY | O_CREAT | O_EXCL, 0o644)
            if logFd >= 0 { sweepFiles.append(logURL) }
            else { log.error("Gain sweep: couldn't create \(logURL.lastPathComponent, privacy: .public) (errno \(errno))") }
        }
        let thirdFd = logFd
        engine.async { _ = hidef_sweep_files_log(iqFd, csvFd, thirdFd) }
    }

    /// The end (RadioService.endSweep): files that stayed empty deleted, the radio back on your own
    /// gain setting (restore), and the message - in the Gain Sweep window and, for when that is
    /// closed, the radio window's notice line (8 s, with Show in Finder for the files kept).
    private func endSweep(_ message: String, files: [URL], restore: Bool) {
        let kept = Radio.deleteEmpty(files)
        sweepFiles = []
        sweepStatus = nil
        sweepEnding = false
        if restore && isOn {
            let keep = program
            restartStream(program: keep)                        // TuneSettings.current(): your setting
            wantProgram(keep)
        }
        log.info("\(message, privacy: .public)")
        sweepResult = SweepResult(text: message, files: kept)
        showNotice(FavoriteNotice(text: message, files: kept, seconds: 8))
    }

    /// Deletes the files that stayed empty (made, but the sweep ended before they were written);
    /// returns the others.
    @discardableResult
    private static func deleteEmpty(_ files: [URL]) -> [URL] {
        files.filter { url in
            guard Recorder.fileSize(url) == 0 else { return true }
            try? FileManager.default.removeItem(at: url)
            return false
        }
    }

    /// The Gain Sweep window's Space line: what a sweep of the station playing needs, bytes, and
    /// about how long it takes, seconds - for this plan (engine.h - asked on the engine queue, in
    /// line with the tunes; right only while one plays).
    func sweepNeeds(plan: Int) async -> (bytes: Int64, seconds: Int) {
        await withCheckedContinuation { done in
            engine.async {
                done.resume(returning: (hidef_sweep_plan_bytes(Int32(plan)), Int(hidef_sweep_plan_seconds(Int32(plan)))))
            }
        }
    }

    /// "101.1 FM · KRTH" ("101.1 FM" before the name is known) - the Gain Sweep window's station.
    static func stationText(_ hz: Int, _ station: String) -> String {
        Details.bandText(hz) + (station.isEmpty ? "" : " · \(station)")
    }

    // ============================ the speed test (build 66) ============================

    /// Run Speed Test in the Debug Info window (Android: MainActivity's Speed test button ->
    /// startSpeedTestNative, build 12). The engine records 10 s of the station, then works through
    /// it flat out on a thread of its own while the radio plays on; the progress and the result
    /// come with hidef_get_speed_test() (a reading: any thread). Started on the engine queue, in
    /// line with the tunes. Returns 0 = started, 1 = one is under way, 2 = the radio isn't playing.
    func startSpeedTest() async -> Int {
        await withCheckedContinuation { done in
            engine.async { done.resume(returning: Int(hidef_start_speed_test())) }
        }
    }

    // ================================ ⏸ / ▶ (2e-3) ================================

    /// ⏸: silence the radio but keep the tuner running, so ▶ is instantly live (RadioService.pause).
    /// Stop is still the way to let go of the dongle.
    func pause() {
        guard isOn, !paused else { return }
        setPaused(true)
        if tcpDown { dropConnection() }                         // 1.5.2: no reconnecting while paused - ▶ does it
        if reconnecting { problem = nil }                       // ... so the line doesn't say so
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
        if tcpDown {                                            // 1.5.2: the server went silent: connect now
            reconnectTries = 0
            sayReconnecting()
            reconnectNow()
        }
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
        updatePauseTimer()                                      // build 73
    }

    /// Build 73: Settings' "Stop the radio after pausing for" (Android M10a, RadioService's
    /// updatePauseTimer / pauseStopper): while paused the tuner keeps running (so ▶ is live at
    /// once) - after this long the radio stops and lets go of the dongle. Started at ⏸, cancelled
    /// by ▶ or Stop; a change of the setting counts again from that moment.
    @ObservationIgnored private var pauseTimer: Timer?

    func updatePauseTimer() {
        pauseTimer?.invalidate()
        pauseTimer = nil
        pauseStopsAt = nil                                      // build 75: no countdown without a timer
        let minutes = UserDefaults.standard.object(forKey: Prefs.pauseStop) as? Int ?? 5
        guard isOn, paused, minutes > 0 else { return }
        pauseStopsAt = Date().addingTimeInterval(Double(minutes) * 60)   // build 75: the window counts down
        schedulePauseStop(after: Double(minutes) * 60)
    }

    /// The pause timer itself: Stop, `seconds` from now.
    private func schedulePauseStop(after seconds: TimeInterval) {
        pauseTimer?.invalidate()
        // On the main run loop, so its block runs on the main thread (as startTimer's).
        pauseTimer = Timer.scheduledTimer(withTimeInterval: seconds, repeats: false) { _ in
            MainActor.assumeIsolated {
                Radio.shared.log.info("Paused long enough - stopping the radio")
                Radio.shared.turnOff()
            }
        }
    }

    /// Build 75: the Mac woke - the pause timer again, from pauseStopsAt (the wall clock). A Timer
    /// may not count the time the Mac slept (it keeps the Mac's uptime), and then the stop would
    /// come late, with the window stuck at "turns off in 1 min"; so: past the time -> Stop now,
    /// else the time that is really left.
    private func pauseTimerAfterWake() {
        guard isOn, paused, let at = pauseStopsAt else { return }
        let left = at.timeIntervalSinceNow
        if left <= 0 {
            log.info("Woke past the pause's stop time - stopping the radio")
            turnOff()
        } else {
            schedulePauseStop(after: left)
        }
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

    /// Build 73: Settings - the HD mismatch choice, stereo, the AM bandwidth or the AM de-emphasis
    /// changed: all four sent again, live, no restart (RadioService's onSharedPreferenceChanged
    /// sends each on its own; an unchanged value is harmless there too).
    func soundSettingsChanged() {
        guard isOn else { return }
        let s = TuneSettings.current()
        engine.async {
            hidef_set_blend_unmatched(s.unmatchedPlaysHd)
            hidef_set_stereo_mode(s.stereoMode)
            hidef_set_am_bandwidth(s.amBandwidthHz)
            hidef_set_am_deemphasis(s.amDeemphasis)
        }
    }

    /// Build 74: Settings' band region changed - the FM de-emphasis follows at once (RadioService:
    /// KEY_BAND -> setDeemphasisNative); the steps, the typing and RBDS / RDS read it as they go;
    /// the FCC list (Americas only) at the next tune. The station stays (as Android).
    func bandChanged() {
        guard isOn else { return }
        let us = Int32(FmBand.current().deemphasisUs)
        engine.async { hidef_set_deemphasis(us) }
    }

    /// Build 67: the "other station's HD" notice's button (OtherStationNotice; Android's
    /// RadioService.listenToOtherStation, M12 step 2): the HD here is another station's than the
    /// analog - play the OTHER one of the two: its HD alone (as Digital only) while you hear the
    /// analog, else the analog alone (as Analog only). Live, faded in by the engine. A click on
    /// the notice's next button switches back. It lasts until the next stream start (startStream
    /// sets "HD Radio" from Settings again: another station, the Automatic gain, a sweep's
    /// retune) or a change of "HD Radio" in Settings (hdRadioChanged). (Android also keeps the
    /// choice in sourceOverride, but never reads it - not needed here.)
    func listenToOtherStation() {
        guard isOn, !retuning else { return }
        let source: Int32 = signal.analog ? 0 : 1               // 0 = digital only (the HD), 1 = analog only
        log.info("Other station's HD: now playing the \(source == 0 ? "HD" : "analog", privacy: .public)")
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
        cancelSweep(restore: false)                             // T3-pre: your gain wins over a sweep's
        let gain = TuneSettings.current().gainTenthsDb
        if gain >= 0 {
            engine.async { _ = hidef_set_gain(gain) }
        } else if !(paused && tcpDown) {                        // 1.5.2: (no reconnecting while paused; ▶ takes the new setting)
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
        // Build 74: Details.mhzText - two decimals where needed (87.75); "%.1f" said "87.8 MHz".
        hz < amBelowHz ? "\(hz / 1000) kHz" : Details.mhzText(hz) + " MHz"
    }

    /// What you type: "95.5" = MHz (FM), "1260" = kHz (AM); "95.5 MHz", "1260k" and "1260 kHz"
    /// work too (the Mac's own). nil = not a station of the region. Build 74: Android's
    /// FmBand.parseTyped - the region's band, typed FM rounded to 0.05 MHz, AM on its grid, a comma
    /// as the decimal point; it was the Americas' 87.5 ... 108 / 520 ... 1710.
    nonisolated static func parseFrequency(_ text: String) -> Int? {
        var t = text.trimmingCharacters(in: .whitespaces).lowercased()
        for unit in ["khz", "mhz", "k"] where t.hasSuffix(unit) {
            t.removeLast(unit.count)
            break
        }
        return FmBand.current().parseTyped(t)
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
        // Build 73: Android's Settings.unmatchedPlaysHd / stereoMode / amBandwidthHz / amDeemphasis -
        // until now the Mac always used their defaults.
        t.unmatchedPlaysHd = d.string(forKey: Prefs.hdMismatch) != "analog"
        switch d.string(forKey: Prefs.fmStereo) {
        case "mono": t.stereoMode = 1
        case "stereo": t.stereoMode = 2
        default: t.stereoMode = 0
        }
        t.amBandwidthHz = Int32(d.object(forKey: Prefs.amBandwidth) as? Int ?? 5000)
        t.amDeemphasis = d.object(forKey: Prefs.amDeemph) as? Bool ?? true
        t.deemphasisUs = Int32(FmBand.current().deemphasisUs)              // build 74: the region's
        return t
    }

    var unmatchedPlaysHd = true         // Settings.unmatchedPlaysHd: default "play the HD"
    var stereoMode: Int32 = 0           // 0 = auto (blend to mono when noisy), 1 = mono, 2 = stereo
    var deemphasisUs: Int32 = 75        // FmBand.AMERICAS
    var amBandwidthHz: Int32 = 5000     // Settings.amBandwidthHz: default
    var amDeemphasis = true             // Settings.amDeemphasis: default on
}

/// 1.5.2: GainRecord as the engine's hidef_gain_record (engine.h), there and back.
extension GainRecord {
    init?(_ r: hidef_gain_record) {
        self.init(ints: [r.version, r.gain, r.car, r.rms, r.snr, r.clipHi, r.knee, r.hasHd])
    }
    var engineRecord: hidef_gain_record {
        let v = ints
        return hidef_gain_record(version: v[0], gain: v[1], car: v[2], rms: v[3], snr: v[4],
                                 clipHi: v[5], knee: v[6], hasHd: v[7])
    }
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
    /// turn = hidef_cancel_open()'s, from when it was asked for (rtl_tcp only).
    func open(turn: Int32) -> String {
        if tcp {
            if host.isEmpty { return "rtl_tcp: no server set (Settings)" }
            return takeText(hidef_open_tcp(host, port, turn))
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
    // Build 49: what may be remembered (GainMemory) - this gain has worked a while on freqHz
    // (1.5.2: the whole record; nil = nothing to remember now).
    let freqHz: Int
    let record: GainRecord?

    init(_ w: hidef_gain_watch) {
        freqHz = Int(w.freqHz)
        record = w.remember ? GainRecord(w.record) : nil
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

/// T3-pre (build 65): one tick of the gain sweep (hidef_sweep_status in engine.h, which explains
/// each value), copied into a Swift value - Android's SweepTick.
struct SweepStatus: Sendable {
    let action: Int                     // HIDEF_SWEEP_NONE / OPEN_FILES / RETUNE_AUTO / RESTORE
    let running: Bool
    let step: Int, steps: Int           // 0 ... steps - 1, as the files' "sweep0" ... "sweep7"
    let gainTenths: Int                 // the step's gain, tenths of a dB (-1 = Auto)
    let phase: Int                      // HIDEF_SWEEP_IDLE / FILES / RETUNING / RECORDING / SETTLING
    let secondsLeft: Int                // of this step's recording / settling
    let name: String                    // OPEN_FILES: the step's part of the names, "sweep3_14.4dB"
    let message: String                 // RESTORE: what happened ("Gain sweep done: ...")
    let otherTenths: Int                // 1.5.2, Latency's file: the gain toggles to this too (-1 = no)
    let logName: String                 // 1.5.2, OPEN_FILES: a third file's name ("" = none)

    init(_ s: hidef_sweep_status) {
        action = Int(s.action)
        running = s.running
        step = Int(s.step)
        steps = Int(s.steps)
        gainTenths = Int(s.gainTenths)
        phase = Int(s.phase)
        secondsLeft = Int(s.secondsLeft)
        name = SweepStatus.text(s.name)
        message = SweepStatus.text(s.message)
        otherTenths = Int(s.otherTenths)
        logName = SweepStatus.text(s.logName)
    }

    /// A C char array (Swift sees a tuple of CChars) up to its 0, as a String.
    private static func text<T>(_ chars: T) -> String {
        withUnsafeBytes(of: chars) { raw in String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self) }
    }

    /// The progress line, "3 / 8 - 14.4 dB - recording, 12 s left" (RadioService.sweepText,
    /// strings.xml sweep_*): the step counts as the file names do, from sweep0.
    var text: String {
        let gain = gainTenths < 0 ? "Auto"
                 : otherTenths >= 0 ? String(format: "%.1f ↔ %.1f dB", Double(gainTenths) / 10, Double(otherTenths) / 10)
                 : String(format: "%.1f dB", Double(gainTenths) / 10)
        let doing: String
        switch phase {
        case Int(HIDEF_SWEEP_RECORDING): doing = "recording, \(secondsLeft) s left"
        case Int(HIDEF_SWEEP_SETTLING): doing = "settling, \(secondsLeft) s"
        case Int(HIDEF_SWEEP_RETUNING): doing = "retuning in Auto…"
        default: doing = "making the files…"
        }
        return "\(step) / \(steps) - \(gain) - \(doing)"
    }

    /// Android's texts (strings.xml sweep_*; recordingWaits is build 65's, on both).
    enum Texts {
        static let starting = "Gain sweep starting…"
        static let stopping = "Stopping the gain sweep…"
        static let cancelled = "Gain sweep cancelled. The files made so far are kept."
        static let iqBusy = "An IQ recording is going on - stop it first."
        static let recordingWaits = "Recording waits until the gain sweep is over."
        @MainActor static func noSpace(_ need: Int64, _ free: Int64) -> String {
            "Not enough free space for a gain sweep: it needs about \(Recorder.size(need)), and \(Recorder.size(free)) is free."
        }
    }
}

/// T3-pre (build 65): how the last gain sweep ended - or why it couldn't start (problem) - with
/// the files it kept (the Gain Sweep window's Show in Finder).
struct SweepResult: Equatable {
    let text: String
    var files: [URL] = []
    var problem = false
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
