// NowPlaying.swift - Control Center's "Now Playing" and the media keys (macOS port, step 2e-3).
//
// The Mac's counterpart of the Android app's media notification and MediaSession: what RadioService
// does in nowPlaying() (the text), pictureFor() (the picture), updateSession() (handing both to the
// system) and its MediaSession.Callback (the buttons), ported.
//
// macOS sends the media keys - F7 ⏮, F8 ⏯, F9 ⏭ on the keyboard, a press on AirPods or a Bluetooth
// headset, the buttons in Control Center's Now Playing - to ONE app: the one it shows as Now
// Playing. So the two come together: once the radio has been started, this app claims Now Playing
// (MPNowPlayingInfoCenter) and answers the keys (MPRemoteCommandCenter):
//   ⏯ / ▶ / ⏸  -> Radio.togglePause / play / pause (Derek: pause as Android - the station keeps
//                 running silently, so ▶ is live at once; ▶ while off starts the radio)
//   ⏹          -> Stop (Android: onStop = stopEverything)
//   ⏮ / ⏭      -> Previous / Next Favorite (the Radio menu's ⌘← / ⌘→; Android: skipPreset)
// It keeps Now Playing while the radio is off (shown paused, with the station you'll start on), so
// ▶ starts the radio again instead of opening Music; quitting gives it up (AppDelegate). At launch
// it doesn't claim it - that would take the keys from Music before you've played anything.

import AppKit
import MediaPlayer

@MainActor
final class NowPlaying {
    static let shared = NowPlaying()

    /// What Control Center shows - Android's NowPlaying: line 1 (the title), line 2 (shown under
    /// it - the "artist"), and the album (Android: for car radios and Bluetooth).
    struct Lines: Equatable {
        var title: String
        var text: String
        var album: String
    }

    /// Claimed: the radio has been started once since launch - Now Playing is ours.
    private var claimed = false
    /// What was last handed to Control Center (Android's shownKey): only send it when it changed.
    private var shownKey = ""
    /// The picture last handed over, and what it was made from (Android's pictureKey / picture).
    private var pictureKey = ""
    private var picture: NSImage?

    private init() {}

    // ================================ the keys ================================

    /// The first Start: claim Now Playing and answer the media keys (MediaSession.Callback).
    /// The handlers may be called on any thread, so each only hands the job to the main thread.
    func claim() {
        guard !claimed else { return }
        claimed = true
        let keys = MPRemoteCommandCenter.shared()
        _ = keys.playCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.play() }
            return .success
        }
        _ = keys.pauseCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.pause() }
            return .success
        }
        _ = keys.togglePlayPauseCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.togglePause() }
            return .success
        }
        _ = keys.stopCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.turnOff() }
            return .success
        }
        _ = keys.nextTrackCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.skipFavorite(forward: true) }
            return .success
        }
        _ = keys.previousTrackCommand.addTarget { @Sendable _ in
            Task { @MainActor in Radio.shared.skipFavorite(forward: false) }
            return .success
        }
        // Live radio: no seeking, no "skip 15 s" (Android: no duration -> no progress bar).
        keys.changePlaybackPositionCommand.isEnabled = false
        keys.skipForwardCommand.isEnabled = false
        keys.skipBackwardCommand.isEnabled = false
        keys.seekForwardCommand.isEnabled = false
        keys.seekBackwardCommand.isEnabled = false
        applyMediaButtons()                                     // build 73
    }

    /// Build 73: Settings' "Media keys" (Android 9j, "Physical media buttons", RadioService's
    /// onMediaButtonEvent): "all" - the radio answers them all; "playpause" - only ⏯ (no station
    /// changes, no Stop); "none" - none, so they go to the next app that wants them (e.g. Music).
    /// On a Mac the same commands also drive Control Center's Now Playing buttons (on Android the
    /// notification's buttons always work) - the setting's help says so. The radio window's own
    /// buttons and menus always work.
    func applyMediaButtons() {
        let mode = UserDefaults.standard.string(forKey: Prefs.mediaButtons) ?? "all"
        let keys = MPRemoteCommandCenter.shared()
        let playPause = mode != "none", all = mode == "all"
        keys.playCommand.isEnabled = playPause
        keys.pauseCommand.isEnabled = playPause
        keys.togglePlayPauseCommand.isEnabled = playPause
        keys.stopCommand.isEnabled = all
        keys.nextTrackCommand.isEnabled = all
        keys.previousTrackCommand.isEnabled = all
    }

    /// Quitting: Now Playing is given up (AppDelegate.applicationWillTerminate).
    func clear() {
        guard claimed else { return }
        let center = MPNowPlayingInfoCenter.default()
        center.nowPlayingInfo = nil
        center.playbackState = .stopped
    }

    // ================================ what it shows ================================

    /// Hands Control Center the text, the picture and playing / paused (updateSession) - only
    /// when one of them changed. Called by Radio: every reading (once a second), and at Start,
    /// Stop, a tune, ⏸ / ▶ and a ⌘← ⌘→ press.
    func update(_ radio: Radio) {
        guard claimed else { return }
        let playing = radio.isOn && !radio.paused
        let lines = NowPlaying.lines(radio)
        let image = pictureFor(radio)
        let key = [lines.title, lines.text, lines.album, pictureKey, playing ? "1" : "0"].joined(separator: "\n")
        guard key != shownKey else { return }
        shownKey = key

        var info: [String: Any] = [
            MPMediaItemPropertyTitle: lines.title,
            MPMediaItemPropertyArtist: lines.text,
            MPMediaItemPropertyAlbumTitle: lines.album,
            MPNowPlayingInfoPropertyIsLiveStream: true,                   // live: no progress bar
            MPNowPlayingInfoPropertyMediaType: MPNowPlayingInfoMediaType.audio.rawValue,
            MPNowPlayingInfoPropertyPlaybackRate: playing ? 1.0 : 0.0,
        ]
        if let image {
            // Build 60: @Sendable, or it crashes. MediaPlayer calls this handler on its own queue
            // (`*/accessQueue`, MPMediaItemArtwork.jpegDataWithSize), and a closure written here,
            // in a @MainActor method, is main-actor-isolated by Swift 6, with a check that stops
            // the app when it runs anywhere else - build 59 crashed at Start (STATUS.md).
            // @Sendable = no isolation, callable on any queue; it only returns the NSImage, which
            // is Sendable. (The media-key handlers above are @Sendable for the same reason.)
            info[MPMediaItemPropertyArtwork] = MPMediaItemArtwork(boundsSize: image.size) { @Sendable _ in image }
        }
        let center = MPNowPlayingInfoCenter.default()
        center.nowPlayingInfo = info
        // The Mac (unlike iOS) needs to be told - and paused, not stopped, while the radio is off:
        // "stopped" would let Now Playing go to another app, and ▶ with it.
        center.playbackState = playing ? .playing : .paused
    }

    /// The picture (pictureFor): while a ⌘← ⌘→ press waits, the saved logo of where it's heading
    /// (LogoCache), decoded only when that changes; otherwise the window's big picture - album
    /// art, else the logo from the air, else the saved logo (Radio.updatePictures already chose
    /// it, and leaves it out when the analog is another station's HD - Android's PICTURE_NONE).
    private func pictureFor(_ radio: Radio) -> NSImage? {
        if radio.pendingFreqHz > 0 {
            let key = "cache/\(radio.pendingFreqHz)/\(radio.pendingProgram)/\(LogoCache.version)"
            if key != pictureKey {
                pictureKey = key
                picture = LogoCache.load(radio.pendingFreqHz, radio.pendingProgram).flatMap { NSImage(data: $0) }
            }
            return picture
        }
        picture = radio.bigPicture
        pictureKey = picture.map { "live/\(ObjectIdentifier($0).hashValue)" } ?? "none"
        return picture
    }

    /// The text - RadioService.nowPlaying(), "song first" (Derek's choice, M10a):
    ///   Bulletproof                      no song yet:  KRTH 101.1 HD2
    ///   La Roux · KRTH 101.1 HD2                       Top 40
    /// While a ⌘← ⌘→ press waits, the favorite it's heading to; while the radio is off (Mac
    /// only - Android's notification goes then), the station it will start on.
    static func lines(_ radio: Radio) -> Lines {
        if radio.pendingFreqHz > 0 {
            let hz = radio.pendingFreqHz
            let list = radio.favorites
            let f = list.indices.contains(radio.pendingIndex) ? list[radio.pendingIndex] : nil
            // (No favorites: a channel step - Android's "99.5 HD1"; on AM the Mac says "1260 AM".)
            let freq = f?.freqText
                ?? (hz < Radio.amBelowHz ? Details.bandText(hz) : "\(Details.mhzText(hz)) HD\(radio.pendingProgram + 1)")
            let title = nonBlank(f?.title) ?? freq
            return Lines(title: title, text: "\(freq) · tuning…", album: freq)
        }
        if !radio.isOn {
            let f = radio.favorites.first { $0.matches(radio.freqHz, radio.program) }
            let freq = f?.freqText ?? Details.bandText(radio.freqHz)
            let title = nonBlank(f?.title) ?? freq
            return Lines(title: title, text: title == freq ? "" : freq, album: freq)
        }

        let s = radio.signal
        let callSign = s.station
        // M12 step 2: an analog-only station (no HD at all), or the analog while the HD here is
        // another station's -> what the station says over RDS:
        //   Vogue                          no tagged song:  KKLA 99.5 FM
        //   Madonna · KRTH 101.1 FM                         99.5 Find Hope Here! KKLA
        // Build 19: AM too (analog AM: no RDS, so the frequency is the name - "1260 AM").
        let noHd = callSign.isEmpty && radio.programs.isEmpty
        if noHd || radio.hearsOther {
            let rdsName = radio.analogSelected ? s.analogName : s.rdsName.isEmpty ? s.hdSameCall : s.rdsName   // (analogSelected: 1.5.2)
            let station = [rdsName, Details.bandText(radio.freqHz)].filter { !isBlank($0) }.joined(separator: " ")
            let type = Details.ptyName(s.rdsPty, rbds: radio.rbds)
            let album = type.isEmpty ? station : "\(station) · \(type)"
            if !isBlank(s.rdsTitle) {
                return Lines(title: s.rdsTitle,
                             text: isBlank(s.rdsArtist) ? station : "\(s.rdsArtist) · \(station)", album: album)
            }
            // Build 37: the song a station scrolls through its PS, put back together.
            if !isBlank(s.rdsPsText) { return Lines(title: s.rdsPsText, text: station, album: album) }
            return Lines(title: station, text: s.rdsRt.isEmpty ? type : s.rdsRt, album: album)
        }

        let number = radio.program                              // Android's currentProgram()
        let program = radio.programs.first { $0.number == number }
        let mhz = Details.mhzText(radio.freqHz)
        let station = callSign.isEmpty ? "\(Details.bandText(radio.freqHz)) HD\(number + 1)"   // 9c: "1260 AM HD1"
                                       : "\(callSign) \(mhz) HD\(number + 1)"
        // Android: ProgramNames.label - a name you gave the program wins (on the Mac since build 68).
        let name = program.map { ProgramNames.label(radio.freqHz, $0, station: callSign) } ?? ""
        let album = name.isEmpty ? station : "\(station) · \(name)"
        let songTitle = (program?.title ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        let artist = (program?.artist ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        if !songTitle.isEmpty {
            return Lines(title: songTitle, text: artist.isEmpty ? station : "\(artist) · \(station)", album: album)
        }
        if !artist.isEmpty { return Lines(title: artist, text: station, album: album) }
        return Lines(title: station, text: !name.isEmpty ? name : (s.slogan != callSign ? s.slogan : ""), album: album)
    }

    /// Kotlin's isBlank: empty or only white space.
    private static func isBlank(_ s: String) -> Bool { s.allSatisfy(\.isWhitespace) }

    /// Kotlin's ifBlank { null }.
    private static func nonBlank(_ s: String?) -> String? {
        guard let s, !isBlank(s) else { return nil }
        return s
    }
}
