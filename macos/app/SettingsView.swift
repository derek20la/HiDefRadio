// SettingsView.swift - the Settings window (⌘,) (macOS port, step 2b-3): where the samples come
// from, the gain, and "HD Radio" - the Android app's Settings for the few the Mac has so far. The
// rest stays at the Americas' defaults (TuneSettings in Radio.swift).
//
// When a change takes effect - as on Android:
//   - "HD Radio": at once, faded (hidef_set_audio_source);
//   - a manual gain: at once, no gap (hidef_set_gain); back to Automatic: a new tune (the gain
//     search runs before the stream starts). Build 48: picked from the tuner's own steps - a menu
//     and - / + - instead of build 47's slider (Derek didn't like its look);
//   - the source (dongle / rtl_tcp server): at the next Start.

import AppKit                               // 2f: NSOpenPanel, NSWorkspace
import SwiftUI
import UniformTypeIdentifiers               // 2e-2: .plainText - the favorites file

/// The settings' names in UserDefaults, and their defaults (the window and Radio.swift share them).
enum Prefs {
    static let freqHz = "freqHz"            // the last station (Radio)
    static let program = "program"          // 2e-1: ... and its program, 0 = HD1 (RadioService's "program")
    static let favorites = "favorites"      // 2e-1: the favorites, as Android's text (Favorites.swift)
    static let source = "source"            // "usb" or "tcp"
    static let dongle = "dongle"            // the dongle's number (as hidef_list_dongles numbers them)
    static let tcpServer = "tcpServer"      // "host:port" of an rtl_tcp server
    static let tcpRecent = "tcpRecent"      // 1.5.2: the last servers that connected (RecentServers.swift)
    static let gainAuto = "gainAuto"        // true = automatic: the gain search at each tune + the watchdog
    static let gainTenths = "gainTenths"    // the manual gain, tenths of a dB (one of the tuner's steps)
    static let gainSteps = "gainSteps"      // the last dongle's gain steps (Radio.gainSteps)
    static let gainRecords = "gainRecords"  // 1.5.2: frequency -> the auto gain that worked, with its levels (GainMemory)
    static let gainMemory = "gainMemory"    // builds 49 to 1.5.1: the gain alone - only removed now (GainMemory)
    static let gainQuality = "gainQuality"  // ... and its HD quality - likewise
    static let hdRadio = "hdRadio"          // 2 = Auto (the blend), 0 = Digital only, 1 = Analog only
    static let recWhat = "recWhat"          // 2f: what ⏺ records - "audio" (default) / "iq" / "both"
    static let recFolder = "recFolder"      // 2f: the recordings folder's path ("" = ~/Music/HiDef Radio)
    static let recIqLimit = "recIqLimit"    // 2f: IQ stops after this many seconds; 0 = no limit
    static let recGainLog = "recGainLog"    // 1.5.2: a gain log (.txt) next to each recording; off by default
    static let programNames = "programNames"  // build 68: your program names, "95500000_1" -> "Deep Tracks"
    static let appearance = "appearance"    // build 68: "system" (default) / "light" / "dark" (Appearance)
    static let detailsOpen = "detailsOpen"  // build 70: the signal details panel is out (Android's details_open)
    // Build 73: Android's settings the Mac lacked (Settings.kt's keys and values; defaults as there).
    static let hdMismatch = "hdMismatch"    // "hd" (default) / "analog": the HD is another station's (11d)
    static let fmStereo = "fmStereo"        // "auto" (default) / "mono" / "stereo" (11b; C-QUAM AM too)
    static let amBandwidth = "amBandwidth"  // the analog AM audio bandwidth, Hz: 3000 / 5000 (default) / 8000 / 10000
    static let amDeemph = "amDeemph"        // NRSC-1 de-emphasis on analog AM, on by default (build 21)
    static let pauseStop = "pauseStop"      // stop after paused for this many minutes, 5 (default); 0 = never
    static let mediaButtons = "mediaButtons"  // "all" (default) / "playpause" / "none" (Android 9j)
    static let band = "band"                // build 74: FmBand's rawValue - "americas" (default) / "world" / "japan" / "brazil"
    static let welcomeShown = "welcomeShown"  // build 77: Getting Started was shown by itself once (Android's welcome card)
    static let defaultSource = "usb"
    static let defaultGainTenths = 297      // 29.7 dB, one of the R820T / R828D steps
    static let defaultHdRadio = 2
    static let defaultRecIqLimit = 60       // 2f: Android's default
}

/// Build 68 (Derek's polish note 4): Settings > Appearance - System (the default: the Mac's own
/// setting, System Settings > Appearance, followed live), Light or Dark, for every window of the
/// app at once (NSApp.appearance; nil = the system's). Android's Settings > Display > Theme has
/// "Dark gray" and "True black" too - a phone's OLED choice, with no Mac counterpart. The VFD's
/// and the favorites' colours stay the same in all three, as on Android.
@MainActor
enum Appearance {
    static func current() -> String {
        UserDefaults.standard.string(forKey: Prefs.appearance) ?? "system"
    }

    static func apply(_ value: String) {
        switch value {
        case "light": NSApp.appearance = NSAppearance(named: .aqua)
        case "dark": NSApp.appearance = NSAppearance(named: .darkAqua)
        default: NSApp.appearance = nil
        }
    }
}

struct SettingsView: View {
    @AppStorage(Prefs.source) private var source = Prefs.defaultSource
    @AppStorage(Prefs.dongle) private var dongle = 0
    @AppStorage(Prefs.tcpServer) private var tcpServer = ""
    @AppStorage(Prefs.tcpRecent) private var tcpRecent = ""             // 1.5.2 (RecentServers.swift)
    @State private var recentPick: String?
    private var recentServers: [String] { RecentServers.list(tcpRecent) }
    @AppStorage(Prefs.gainAuto) private var gainAuto = true
    @AppStorage(Prefs.gainTenths) private var gainTenths = Prefs.defaultGainTenths
    @AppStorage(Prefs.hdRadio) private var hdRadio = Prefs.defaultHdRadio
    @AppStorage(Prefs.appearance) private var appearance = "system"     // build 68
    // Build 73: Android's settings the Mac lacked (defaults as Settings.kt's).
    @AppStorage(Prefs.hdMismatch) private var hdMismatch = "hd"
    @AppStorage(Prefs.fmStereo) private var fmStereo = "auto"
    @AppStorage(Prefs.amBandwidth) private var amBandwidth = 5000
    @AppStorage(Prefs.amDeemph) private var amDeemph = true
    @AppStorage(Prefs.pauseStop) private var pauseStop = 5
    @AppStorage(Prefs.mediaButtons) private var mediaButtons = "all"
    @AppStorage(Prefs.band) private var band = FmBand.americas.rawValue     // build 74
    /// Build 73: About's texts shown in a sheet (nil = none).
    @State private var aboutPage: AboutPage?
    @AppStorage(Prefs.recWhat) private var recWhat = Recorder.What.audio.rawValue      // 2f
    @AppStorage(Prefs.recFolder) private var recFolder = ""                           // 2f
    @AppStorage(Prefs.recIqLimit) private var recIqLimit = Prefs.defaultRecIqLimit     // 2f
    @AppStorage(Prefs.recGainLog) private var recGainLog = false                          // 1.5.2
    /// hidef_list_dongles()'s lines: "index<TAB>maker<TAB>product<TAB>serial".
    @State private var dongles: [String] = []
    @State private var looking = false
    /// Build 49: the "Forget remembered gains?" question is showing.
    @State private var askingToForget = false
    /// 2d-2: the "Forget saved logos?" question is showing.
    @State private var askingToForgetLogos = false
    /// 2e-2: Export / Import favorites - the Save and Open panels showing, the file being saved,
    /// the favorites read from a file while the question about them shows, the last result line.
    @State private var exporting = false
    @State private var exportFile: FavoritesFile?
    @State private var importing = false
    @State private var importAsk: [Favorite]?
    @State private var favoritesResult: String?

    /// 1.5.2: "Recent servers" under the Server field - the last ones that connected (Android's
    /// server popup, the Mac's way). Click one = it goes into the field (used at the next Start).
    /// Remove one: swipe left on it (two fingers), right-click > Remove, or select it and press
    /// Delete - no question (it comes back the next time it connects). VoiceOver: "Recent server,
    /// host:port", and a "Remove" action.
    private var recentServerList: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Recent servers")
                .font(.subheadline).foregroundStyle(.secondary)
                .accessibilityAddTraits(.isHeader)
            if recentServers.isEmpty {
                Text("None yet - a server is added here after it connects.")
                    .font(.callout).foregroundStyle(.secondary)
            } else {
            List(selection: $recentPick) {
                ForEach(recentServers, id: \.self) { entry in
                    Text(entry)
                        .tag(entry)
                        .contextMenu { Button("Remove") { removeRecent(entry) } }
                        .swipeActions(edge: .trailing) {
                            Button("Remove", role: .destructive) { removeRecent(entry) }
                        }
                        .accessibilityLabel("Recent server, \(entry)")
                        .accessibilityHint("Puts it in the Server field. To remove it, use the Remove action or press Delete.")
                        .accessibilityAction(named: "Remove") { removeRecent(entry) }
                }
            }
            .listStyle(.bordered(alternatesRowBackgrounds: false))
            .frame(height: CGFloat(recentServers.count) * 24 + 6)
            .scrollDisabled(true)
            .onDeleteCommand { if let pick = recentPick { removeRecent(pick) } }
            .onChange(of: recentPick) { _, pick in if let pick { tcpServer = pick } }
            .onAppear { recentPick = recentServers.contains(tcpServer) ? tcpServer : nil }
            .accessibilityLabel("Recent servers")
            }
        }
    }

    private func removeRecent(_ entry: String) {
        if recentPick == entry { recentPick = nil }
        RecentServers.remove(entry)
        AccessibilityNotification.Announcement("Removed \(entry)").post()
    }

    var body: some View {
        Form {
            Section {
                Picker("Samples from", selection: $source) {
                    Text("USB dongle").tag("usb")
                    Text("rtl_tcp server").tag("tcp")
                }
                .pickerStyle(.radioGroup)
                if source == "usb" {
                    Picker("Dongle", selection: $dongle) {
                        if dongles.isEmpty { Text(looking ? "Looking…" : "None found").tag(dongle) }
                        ForEach(dongles, id: \.self) { line in
                            let f = line.split(separator: "\t", omittingEmptySubsequences: false).map(String.init)
                            Text(f.count >= 4 ? "\(f[0]): \(f[1]) \(f[2]) (serial \(f[3]))" : line)
                                .tag(Int(f.first ?? "") ?? 0)
                        }
                    }
                    Button("Look again") { Task { await look() } }
                        .accessibilityLabel("Look again for dongles")
                } else {
                    TextField("Server", text: $tcpServer, prompt: Text("192.168.1.20:1234"))
                    recentServerList                    // build 94: always there
                }
            } header: {
                Text("Source")
            } footer: {
                // Build 77 (gap 6): Android's help text (setting_source_help), the Mac's way - the
                // network, not the phone's Wi-Fi; macOS 15's Local Network question instead of
                // Android 17's "Nearby devices" (LocalNetwork.swift); no "a dongle plugged in comes
                // first" (on the Mac the source is your choice here).
                Text("rtl_tcp: the dongle sits on another computer or a Raspberry Pi running rtl_tcp, and " +
                     "this Mac gets the samples over your network - the antenna can be anywhere. It needs a " +
                     "steady 24 Mbit/s, so use 5 GHz Wi-Fi or Ethernet. This is the only thing the app uses " +
                     "the network for. From macOS 15 on, macOS asks once whether HiDef Radio may connect to " +
                     "devices on your local network - allow it (later: System Settings > Privacy & " +
                     "Security > Local Network). Takes effect at the next Start.")
                    .font(.caption).foregroundStyle(.secondary)
            }

            // Build 74: Android's "Band (region)" (FmBand.swift) - live: the FM de-emphasis at once,
            // the steps and the typing as they are used, the FCC list at the next tune.
            Section {
                Picker("Band (region)", selection: $band) {
                    ForEach(FmBand.allCases, id: \.self) { Text($0.name).tag($0.rawValue) }
                }
                .onChange(of: band) { Radio.shared.bandChanged() }
            } header: {
                Text("Band")
            } footer: {
                Text("The channels ❮ ❯ step through, the frequencies you can type, the FM de-emphasis (75 µs in " +
                     "the Americas and Brazil, 50 elsewhere) and the program-type names (North America's RBDS or " +
                     "RDS). The built-in station list, the FCC's, is used in the Americas only.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section {
                Toggle("Automatic (a search at each tune, then the watchdog)", isOn: $gainAuto)
                    .onChange(of: gainAuto) { Radio.shared.gainChanged() }
                if !gainAuto {
                    // Build 48: the tuner's own steps - a menu to jump, - / + for one step.
                    HStack {
                        Picker("Gain", selection: $gainTenths) {
                            ForEach(steps, id: \.self) { t in
                                Text(SettingsView.dbText(t)).tag(t)
                            }
                        }
                        .pickerStyle(.menu)
                        ControlGroup {
                            Button { moveGain(-1) } label: { Image(systemName: "minus") }
                                .accessibilityLabel("Gain one step down")      // 1.5.2: VoiceOver said "Remove"
                                .disabled(stepIndex <= 0)
                            Button { moveGain(+1) } label: { Image(systemName: "plus") }
                                .accessibilityLabel("Gain one step up")        // ("Add")
                                .disabled(stepIndex >= steps.count - 1)
                        }
                        .fixedSize()
                        .help("One tuner step down / up")
                    }
                    Text("The tuner's own gain steps (\(steps.count), " +
                         "\(SettingsView.dbText(steps.first ?? 0)) to \(SettingsView.dbText(steps.last ?? 0))).")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            } header: {
                Text("Gain")
            } footer: {
                // Build 77 (gap 6): Android's help text (setting_gain_help); the details' key added.
                Text("Automatic measures the signal when you tune, keeps adjusting while you listen, and " +
                     "remembers what worked for each station. With a manual gain, open the signal details " +
                     "(⌥⌘I) and keep Peak below about −3 dBFS; higher MER is better.")
                    .font(.caption).foregroundStyle(.secondary)
            }
            // Each pick or step is one live gain change (no slider dragging through many).
            .onChange(of: gainTenths) { Radio.shared.gainChanged() }
            // A stored gain that isn't one of THIS dongle's steps: its nearest step.
            .onChange(of: steps) { snapGain() }
            .onAppear { snapGain() }

            // Build 49: GainMemory - Android's Settings > Storage > Clear saved data, for the gains.
            Section {
                LabeledContent("Remembered for", value: stationsText(Radio.shared.rememberedGains))
                Button("Forget remembered gains…") { askingToForget = true }
                    .disabled(Radio.shared.rememberedGains == 0)
                    .confirmationDialog("Forget the gain remembered for \(stationsText(Radio.shared.rememberedGains))?",
                                        isPresented: $askingToForget) {
                        Button("Forget", role: .destructive) { Radio.shared.forgetGains() }
                    } message: {
                        Text("Automatic then searches afresh on every station - and remembers again.")
                    }
            } header: {
                Text("Remembered gains")
            } footer: {
                Text("On Automatic, the gain that worked on a station is remembered, so the next tune there " +
                     "can skip the search.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // 2d-2: LogoCache - Android's Settings > Storage > Clear saved data, for the logos.
            Section {
                LabeledContent("Saved", value: logosText)
                Button("Forget saved logos…") { askingToForgetLogos = true }
                    .disabled(Radio.shared.savedLogoCount == 0)
                    .confirmationDialog("Forget \(logosText)?", isPresented: $askingToForgetLogos) {
                        Button("Forget", role: .destructive) { Radio.shared.forgetLogos() }
                    } message: {
                        Text("A station you listen to sends its logos again - and they are saved again.")
                    }
            } header: {
                Text("Saved logos")
            } footer: {
                Text("Every station logo received is saved, so the next tune there shows it at once.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // 2e-2: favorites to / from a file - Android's Settings > Export / Import favorites
            // (build 22): its file format (Favorite.exportText / importText) and its texts.
            Section {
                Text(exportSummary)
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Button("Export favorites…") { startExport() }
                        .disabled(Radio.shared.favorites.isEmpty)
                    Button("Import favorites…") { importing = true }
                }
                .fileExporter(isPresented: $exporting, document: exportFile, contentType: .plainText,
                              defaultFilename: "HiDefRadio-favorites-\(SettingsView.today()).txt") { result in
                    exported(result)
                }
                .fileImporter(isPresented: $importing, allowedContentTypes: [.plainText, .data]) { result in
                    imported(result)
                }
                .alert("Import favorites", isPresented: askingImport, presenting: importAsk) { incoming in
                    Button("Add new ones") { finishImport(Favorites.addNew(incoming), replaced: false) }
                    Button("Replace my list") {
                        Favorites.replaceAll(incoming)
                        finishImport(incoming.count, replaced: true)
                    }
                    Button("Cancel", role: .cancel) {}
                } message: { incoming in
                    Text(importQuestion(incoming))
                }
                if let line = favoritesResult {
                    Text(line).font(.callout)
                }
            } header: {
                Text("Favorites")
            } footer: {
                Text("Load favorites from a file you exported. Logos come back by themselves the next time " +
                     "each station's HD is received.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Section {
                Picker("HD Radio", selection: $hdRadio) {
                    Text("Auto - the analog at once, the HD when it is good").tag(2)
                    Text("Digital only").tag(0)
                    Text("Analog only").tag(1)
                }
                .pickerStyle(.radioGroup)
                .labelsHidden()
                .onChange(of: hdRadio) { Radio.shared.hdRadioChanged() }
                // Build 73: Android's 11d setting - only Auto blends, so only Auto asks it.
                Picker("If the HD signal is another station's", selection: $hdMismatch) {
                    Text("Play the HD anyway").tag("hd")
                    Text("Stay on analog FM").tag("analog")
                }
                .disabled(hdRadio != 2)
                .onChange(of: hdMismatch) { Radio.shared.soundSettingsChanged() }
            } header: {
                Text("HD Radio")
            } footer: {
                // Build 77 (gap 6): Android's help text (setting_hd_mode_help); "saves battery" said
                // for a Mac, which may be on the mains.
                Text("Auto plays the analog at once and blends to the HD audio when it is good, like a car " +
                     "radio - and back before a dropout. On AM the sound runs about 3 seconds behind live in " +
                     "Auto, so the blend has time to line up. Digital only is HD only (silence without HD). " +
                     "Analog only switches the HD decoder off (less work for the Mac).")
                    .font(.caption).foregroundStyle(.secondary)
            }

            // Build 73: Android's stereo and AM audio settings (its "Reception" section), with its
            // texts; live, as there.
            Section {
                Picker("Stereo", selection: $fmStereo) {
                    Text("Auto (mono when noisy)").tag("auto")
                    Text("Always mono").tag("mono")
                    Text("Always stereo").tag("stereo")
                }
                .onChange(of: fmStereo) { Radio.shared.soundSettingsChanged() }
                Picker("AM audio bandwidth", selection: $amBandwidth) {
                    Text("3 kHz (narrow)").tag(3000)
                    Text("5 kHz").tag(5000)
                    Text("8 kHz").tag(8000)
                    Text("10 kHz (wide)").tag(10000)
                }
                .onChange(of: amBandwidth) { Radio.shared.soundSettingsChanged() }
                Toggle("AM de-emphasis (NRSC)", isOn: $amDeemph)
                    .onChange(of: amDeemph) { Radio.shared.soundSettingsChanged() }
            } header: {
                Text("Sound")
            } footer: {
                // Android's setting_fm_stereo_help, setting_am_bandwidth_help, setting_am_deemph_help.
                Text("Stereo: FM stereo and C-QUAM AM stereo. Auto blends to mono as the signal gets noisy, like a " +
                     "car radio (ST on the signal line = stereo). Always mono cuts the hiss of weak DX stations.\n\n" +
                     "AM audio bandwidth: how much of the AM audio is let through. 5 kHz suits most stations, and HD " +
                     "stations send no more on analog. Wider sounds fuller on a strong station without HD, but lets " +
                     "in more whistles from the stations next door.\n\n" +
                     "AM de-emphasis takes out the treble boost AM stations add before they transmit, like an AM " +
                     "radio built to the NRSC standard: less hiss, and closer to the HD sound when the blend moves. " +
                     "Turn it off for flat audio (some DXers like the extra treble on weak voices).")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // 2f: Settings > Recording (Android's, with its texts; the folder is a Mac difference -
            // a default, ~/Music/HiDef Radio, instead of asking the first time: Recorder.swift).
            Section {
                Picker("⏺ records", selection: $recWhat) {
                    Text("Audio (what you hear)").tag(Recorder.What.audio.rawValue)
                    Text("IQ (the raw samples from the tuner)").tag(Recorder.What.iq.rawValue)
                    Text("Audio and IQ").tag(Recorder.What.both.rawValue)
                }
                .accessibilityLabel("The Record button records")
                LabeledContent("Recordings folder") {
                    Text(folderText)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .help(Recorder.folder().path)
                }
                HStack {
                    Button("Choose…") { chooseRecordingsFolder() }
                        .accessibilityLabel("Choose the recordings folder")
                    Button("Show in Finder") { showRecordingsFolder() }
                        .accessibilityLabel("Show the recordings folder in Finder")
                    if !recFolder.isEmpty {
                        Button("Use ~/Music/HiDef Radio") { recFolder = "" }
                    }
                }
                // 1.5.2 (build 89): a checkbox on the Mac; Android's text.
                Toggle(isOn: $recGainLog) {
                    Text("Save a gain log with recordings")
                    Text("A small text file next to each recording, with the same name: every change of the tuner gain, when, and why.")
                }
                Picker("IQ recording limit", selection: $recIqLimit) {
                    Text("30 seconds").tag(30)
                    Text("60 seconds").tag(60)
                    Text("2 minutes").tag(120)
                    Text("5 minutes").tag(300)
                    Text("15 minutes").tag(900)
                    Text("No limit").tag(0)
                }
            } header: {
                Text("Recording")
            } footer: {
                // Android's setting_rec_help and setting_rec_iq_help ("Tap" -> "Click", ⌘R added).
                Text("Click ⏺ in the radio's window (or ⌘R) to start, and again to stop. Changing station or " +
                     "stopping the radio also ends a recording and saves it. Audio is saved as AAC (.aac), " +
                     "about 1 MB a minute.\n\nIQ files grow rapidly in size: about 180 MB a minute, so an IQ " +
                     "recording stops by itself after the limit above. IQ is saved untouched as .cu8 (8-bit " +
                     "I/Q, 1,488,375 samples a second), which nrsc5 plays back with -r and most SDR programs " +
                     "can open.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // Build 68: Android's Settings > Display > Theme, the Mac's way (Appearance).
            Section {
                Picker("Appearance", selection: $appearance) {
                    Text("System").tag("system")
                    Text("Light").tag("light")
                    Text("Dark").tag("dark")
                }
                .pickerStyle(.segmented)
                .onChange(of: appearance) { Appearance.apply(appearance) }
            } header: {
                Text("Appearance")
            } footer: {
                Text("System follows the Mac's own setting (System Settings > Appearance). The frequency " +
                     "display and the favorites keep their colours in all three.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // Build 73: Android's "Audio" section - the parts a Mac has (its audio focus has no Mac
            // counterpart).
            Section {
                Picker("Stop the radio after pausing for", selection: $pauseStop) {
                    Text("5 minutes").tag(5)
                    Text("15 minutes").tag(15)
                    Text("30 minutes").tag(30)
                    Text("1 hour").tag(60)
                    Text("Never").tag(0)
                }
                .onChange(of: pauseStop) { Radio.shared.updatePauseTimer() }
                Picker("Media keys", selection: $mediaButtons) {
                    Text("Control the radio").tag("all")
                    Text("Play / pause only (no station changes)").tag("playpause")
                    Text("Ignore them").tag("none")
                }
                .onChange(of: mediaButtons) { NowPlaying.shared.applyMediaButtons() }
            } header: {
                Text("Pause and media keys")
            } footer: {
                Text("While paused, the tuner keeps running, so ▶ plays at once; after the time above the radio " +
                     "stops and lets go of the dongle.\n\nMedia keys: the keyboard's ⏯ ⏮ ⏭ keys, headphone " +
                     "buttons, and Control Center's Now Playing. The buttons in the radio's window always work.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            // Build 73: Android's About (9f, 13b, 14c, build 7) - the GPL asks a program to show its
            // license and that it comes with no warranty.
            Section("About") {
                LabeledContent("HiDef Radio", value: About.version)
                Button("Getting Started…") { aboutPage = .gettingStarted }
                LabeledContent("Free software (GNU GPL v3 or later)") {
                    Button("License…") { aboutPage = .license }
                }
                Text("Comes with ABSOLUTELY NO WARRANTY.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                LabeledContent("Source code") {
                    Link("github.com/derek20la/HiDefRadio", destination: About.sourceURL)
                }
                LabeledContent("Open-source licenses") {
                    Button("Show…") { aboutPage = .licenses }
                        .accessibilityLabel("Show the open-source licenses")
                }
                Text("nrsc5, librtlsdr, libusb, FFTW, FAAD2, DSEG font")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                LabeledContent("Privacy policy") {
                    Button("Show…") { aboutPage = .privacy }
                        .accessibilityLabel("Show the privacy policy")
                }
                Text("Collects nothing.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                LabeledContent("Station list", value: About.stationList)
                Text("US, Canada, Mexico. Built in - names stations without going online.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        .formStyle(.grouped)
        .sheet(item: $aboutPage) { page in AboutSheet(page: page) }
        // Build 78 (Derek: "can we enlarge the settings window?"): it was 480 wide, and as short
        // as the system made it (~450), so the long form - Source to About - scrolled most of the
        // way. Now it opens 560 x 640 (the height still fits the smallest Mac macOS 14 runs on, as
        // the radio window's 640), and it can be dragged larger - taller to see more at once,
        // wider for the help texts - or smaller down to 480 x 400 (HiDefRadioApp: .contentMinSize).
        .frame(minWidth: 480, idealWidth: 560, maxWidth: 800, minHeight: 400, idealHeight: 640)
        .task { await look() }
    }

    // ---- the recordings folder (2f) ----

    /// The folder as a short path - "~/Music/HiDef Radio".
    private var folderText: String {
        _ = recFolder                                   // (so the text follows a new choice)
        return (Recorder.folder().path as NSString).abbreviatingWithTildeInPath
    }

    /// Choose… - the Mac's folder panel (Android: its folder picker, rec_choose_folder_title).
    private func chooseRecordingsFolder() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.canCreateDirectories = true
        panel.allowsMultipleSelection = false
        panel.prompt = "Choose"
        panel.message = "Where should recordings go?"
        panel.directoryURL = Recorder.folder()
        if panel.runModal() == .OK, let url = panel.url {
            recFolder = url.path
        }
    }

    /// Show in Finder - the folder (made first if no recording has made it yet).
    private func showRecordingsFolder() {
        let folder = Recorder.folder()
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        NSWorkspace.shared.activateFileViewerSelecting([folder])
    }

    // ---- the gain steps (build 48) ----

    /// The tuner's gain steps, tenths of a dB (Radio.gainSteps: the last dongle's, or R82xx's).
    private var steps: [Int] { Radio.shared.gainSteps }

    /// Where the manual gain is in `steps`: its own step, or the nearest one.
    private var stepIndex: Int {
        steps.indices.min { abs(steps[$0] - gainTenths) < abs(steps[$1] - gainTenths) } ?? 0
    }

    /// - / +: one tuner step down or up.
    private func moveGain(_ by: Int) {
        let i = stepIndex + by
        if steps.indices.contains(i) { gainTenths = steps[i] }
    }

    private func snapGain() {
        if !steps.isEmpty && !steps.contains(gainTenths) { gainTenths = steps[stepIndex] }
    }

    /// 1 -> "1 station", 3 -> "3 stations".
    private func stationsText(_ n: Int) -> String {
        n == 1 ? "1 station" : "\(n) stations"
    }

    /// 2d-2: "12 logos, 310 KB" (the size as Finder writes it); "none" when there are none.
    private var logosText: String {
        let n = Radio.shared.savedLogoCount
        if n == 0 { return "none" }
        let size = ByteCountFormatter.string(fromByteCount: Int64(Radio.shared.savedLogoBytes), countStyle: .file)
        return n == 1 ? "1 logo, \(size)" : "\(n) logos, \(size)"
    }

    // ---- 2e-2: Export / Import favorites (Android's SettingsActivity, build 22) ----

    /// "Save your 12 favorites and their names to a file - to keep, or to bring to another Mac or
    /// phone." (setting_export_summary); none: "You have no favorites to export yet." (export_none -
    /// on the Mac the button is greyed then, instead of Android's message on a tap).
    private var exportSummary: String {
        let n = Radio.shared.favorites.count
        if n == 0 { return "You have no favorites to export yet." }
        return n == 1
            ? "Save your favorite and its name to a file - to keep, or to bring to another Mac or phone."
            : "Save your \(n) favorites and their names to a file - to keep, or to bring to another Mac or phone."
    }

    /// Export favorites…: the file's text now, then the Save panel (with the name ready).
    private func startExport() {
        let list = Favorites.load()
        guard !list.isEmpty else {
            favoritesResult = "You have no favorites to export yet."
            return
        }
        exportFile = FavoritesFile(text: Favorite.exportText(list, SettingsView.today(), SettingsView.versionText()),
                                   count: list.count)
        exporting = true
    }

    /// The Save panel's answer: "Saved 12 favorites." / "Couldn't save the file." (cancelled: nothing).
    private func exported(_ result: Result<URL, Error>) {
        switch result {
        case .success:
            let n = exportFile?.count ?? 0
            favoritesResult = n == 1 ? "Saved 1 favorite." : "Saved \(n) favorites."
        case .failure(let error):
            if (error as? CocoaError)?.code != .userCancelled { favoritesResult = "Couldn't save the file." }
        }
        exportFile = nil
    }

    /// The Open panel's answer: read the file and ask what to do with it - add the ones you don't
    /// have yet (your list stays as it is), or replace your list with the file's. With no
    /// favorites yet, the file's are simply added.
    private func imported(_ result: Result<URL, Error>) {
        guard case .success(let url) = result else {
            if case .failure(let error) = result, (error as? CocoaError)?.code != .userCancelled {
                favoritesResult = "Couldn't read that file."
            }
            return
        }
        let text = SettingsView.readFavoritesFile(url)
        guard let text, let incoming = Favorite.importText(text), !incoming.isEmpty else {
            favoritesResult = text == nil ? "Couldn't read that file." : "That file has no favorites in it."
            return
        }
        if Favorites.load().isEmpty {
            finishImport(Favorites.addNew(incoming), replaced: false)
            return
        }
        importAsk = incoming                                    // -> the question (askingImport)
    }

    /// The question shows while importAsk holds the file's favorites.
    private var askingImport: Binding<Bool> {
        Binding(get: { importAsk != nil }, set: { if !$0 { importAsk = nil } })
    }

    /// "The file has 12 favorites (3 new). Add the new ones to your 9, or replace your list with
    /// the file's?" (import_message)
    private func importQuestion(_ incoming: [Favorite]) -> String {
        let current = Favorites.load()
        let newOnes = Favorite.merge(current, incoming).count - current.count
        let n = incoming.count
        return "The file has \(n) \(n == 1 ? "favorite" : "favorites") (\(newOnes) new). " +
            "Add the new ones to your \(current.count), or replace your list with the file's?"
    }

    /// "3 favorites added." / "Your list now has 12 favorites." - and the window's tiles follow.
    private func finishImport(_ count: Int, replaced: Bool) {
        if replaced {
            favoritesResult = count == 1 ? "Your list now has 1 favorite." : "Your list now has \(count) favorites."
        } else {
            favoritesResult = count == 1 ? "1 favorite added." : "\(count) favorites added."
        }
        importAsk = nil
        Radio.shared.reloadFavorites()
    }

    /// A favorites file's text, or nil if it can't be read. Never more than 1,000,000 bytes (a
    /// favorites file is a few kB; anything bigger is the wrong file - Android's
    /// MAX_IMPORT_BYTES). UTF-8, a bad byte read as "\u{FFFD}" (as Java's decoder does).
    private static func readFavoritesFile(_ url: URL) -> String? {
        let scoped = url.startAccessingSecurityScopedResource()     // (what the Open panel granted)
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            let handle = try FileHandle(forReadingFrom: url)
            defer { try? handle.close() }
            let data = try handle.read(upToCount: maxImportBytes + 1) ?? Data()   // nil = an empty file
            return data.count > maxImportBytes ? nil : String(decoding: data, as: UTF8.self)
        } catch {
            return nil
        }
    }

    private static let maxImportBytes = 1_000_000                   // MAX_IMPORT_BYTES (build 22)

    /// "2026-12-06" - for the file's suggested name and its comment line (Android's today()).
    static func today() -> String {
        let format = DateFormatter()
        format.locale = Locale(identifier: "en_US_POSIX")
        format.dateFormat = "yyyy-MM-dd"
        return format.string(from: Date())
    }

    /// "1.4.2 (build 57)" for the file's comment line (Android's versionText()).
    static func versionText() -> String {
        let info = Bundle.main.infoDictionary
        let version = info?["CFBundleShortVersionString"] as? String ?? "?"
        let build = info?["CFBundleVersion"] as? String ?? "?"
        return "\(version) (build \(build))"
    }

    /// The file Export favorites writes: Favorite.exportText's lines in UTF-8 - plain text, as on
    /// Android, so it opens in any text editor. count = how many favorites (for "Saved 12 ...").
    struct FavoritesFile: FileDocument {
        static let readableContentTypes: [UTType] = [.plainText]
        let text: String
        var count = 0

        init(text: String, count: Int) {
            self.text = text
            self.count = count
        }

        init(configuration: ReadConfiguration) throws {
            text = String(decoding: configuration.file.regularFileContents ?? Data(), as: UTF8.self)
        }

        func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper {
            FileWrapper(regularFileWithContents: Data(text.utf8))
        }
    }

    /// 297 -> "29.7 dB".
    static func dbText(_ tenths: Int) -> String {
        String(format: "%.1f dB", Double(tenths) / 10)
    }

    /// Asks the engine which dongles are plugged in.
    private func look() async {
        looking = true
        dongles = await Radio.shared.dongleList()
        looking = false
    }
}
