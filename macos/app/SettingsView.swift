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

import SwiftUI

/// The settings' names in UserDefaults, and their defaults (the window and Radio.swift share them).
enum Prefs {
    static let freqHz = "freqHz"            // the last station (Radio)
    static let program = "program"          // 2e-1: ... and its program, 0 = HD1 (RadioService's "program")
    static let favorites = "favorites"      // 2e-1: the favorites, as Android's text (Favorites.swift)
    static let source = "source"            // "usb" or "tcp"
    static let dongle = "dongle"            // the dongle's number (as hidef_list_dongles numbers them)
    static let tcpServer = "tcpServer"      // "host:port" of an rtl_tcp server
    static let gainAuto = "gainAuto"        // true = automatic: the gain search at each tune + the watchdog
    static let gainTenths = "gainTenths"    // the manual gain, tenths of a dB (one of the tuner's steps)
    static let gainSteps = "gainSteps"      // the last dongle's gain steps (Radio.gainSteps)
    static let gainMemory = "gainMemory"    // build 49: frequency -> the auto gain that worked (GainMemory)
    static let gainQuality = "gainQuality"  // build 49: frequency -> gain * 1000 + its HD quality (GainMemory)
    static let hdRadio = "hdRadio"          // 2 = Auto (the blend), 0 = Digital only, 1 = Analog only
    static let defaultSource = "usb"
    static let defaultGainTenths = 297      // 29.7 dB, one of the R820T / R828D steps
    static let defaultHdRadio = 2
}

struct SettingsView: View {
    @AppStorage(Prefs.source) private var source = Prefs.defaultSource
    @AppStorage(Prefs.dongle) private var dongle = 0
    @AppStorage(Prefs.tcpServer) private var tcpServer = ""
    @AppStorage(Prefs.gainAuto) private var gainAuto = true
    @AppStorage(Prefs.gainTenths) private var gainTenths = Prefs.defaultGainTenths
    @AppStorage(Prefs.hdRadio) private var hdRadio = Prefs.defaultHdRadio
    /// hidef_list_dongles()'s lines: "index<TAB>maker<TAB>product<TAB>serial".
    @State private var dongles: [String] = []
    @State private var looking = false
    /// Build 49: the "Forget remembered gains?" question is showing.
    @State private var askingToForget = false
    /// 2d-2: the "Forget saved logos?" question is showing.
    @State private var askingToForgetLogos = false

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
                } else {
                    TextField("Server", text: $tcpServer, prompt: Text("192.168.1.20:1234"))
                }
            } header: {
                Text("Source")
            } footer: {
                Text("Takes effect at the next Start.").font(.caption).foregroundStyle(.secondary)
            }

            Section("Gain") {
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
                                .disabled(stepIndex <= 0)
                            Button { moveGain(+1) } label: { Image(systemName: "plus") }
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

            Section("HD Radio") {
                Picker("HD Radio", selection: $hdRadio) {
                    Text("Auto - the analog at once, the HD when it is good").tag(2)
                    Text("Digital only").tag(0)
                    Text("Analog only").tag(1)
                }
                .pickerStyle(.radioGroup)
                .labelsHidden()
                .onChange(of: hdRadio) { Radio.shared.hdRadioChanged() }
            }
        }
        .formStyle(.grouped)
        .frame(width: 480)
        .task { await look() }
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
