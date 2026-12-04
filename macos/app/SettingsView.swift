// SettingsView.swift - the Settings window (⌘,) (macOS port, step 2b-3): where the samples come
// from, the gain, and "HD Radio" - the Android app's Settings for the few the Mac has so far. The
// rest stays at the Americas' defaults (TuneSettings in Radio.swift).
//
// When a change takes effect - as on Android:
//   - "HD Radio": at once, faded (hidef_set_audio_source);
//   - a manual gain: at once, no gap (hidef_set_gain) - when the slider is let go; back to
//     Automatic: a new tune (the gain search runs before the stream starts);
//   - the source (dongle / rtl_tcp server): at the next Start.

import SwiftUI

/// The settings' names in UserDefaults, and their defaults (the window and Radio.swift share them).
enum Prefs {
    static let freqHz = "freqHz"            // the last station (Radio)
    static let source = "source"            // "usb" or "tcp"
    static let dongle = "dongle"            // the dongle's number (as hidef_list_dongles numbers them)
    static let tcpServer = "tcpServer"      // "host:port" of an rtl_tcp server
    static let gainAuto = "gainAuto"        // true = automatic: the gain search at each tune + the watchdog
    static let gainDb = "gainDb"            // the manual gain, dB
    static let hdRadio = "hdRadio"          // 2 = Auto (the blend), 0 = Digital only, 1 = Analog only
    static let defaultSource = "usb"
    static let defaultGainDb = 29.7
    static let defaultHdRadio = 2
}

struct SettingsView: View {
    @AppStorage(Prefs.source) private var source = Prefs.defaultSource
    @AppStorage(Prefs.dongle) private var dongle = 0
    @AppStorage(Prefs.tcpServer) private var tcpServer = ""
    @AppStorage(Prefs.gainAuto) private var gainAuto = true
    @AppStorage(Prefs.gainDb) private var gainDb = Prefs.defaultGainDb
    @AppStorage(Prefs.hdRadio) private var hdRadio = Prefs.defaultHdRadio
    /// hidef_list_dongles()'s lines: "index<TAB>maker<TAB>product<TAB>serial".
    @State private var dongles: [String] = []
    @State private var looking = false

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
                    HStack {
                        // Applied when let go: one gain change, not one per step of the drag.
                        Slider(value: $gainDb, in: 0...49.6, step: 0.1) { editing in
                            if !editing { Radio.shared.gainChanged() }
                        }
                        Text(String(format: "%.1f dB", gainDb))
                            .monospacedDigit()
                            .frame(width: 64, alignment: .trailing)
                    }
                    Text("The tuner uses its nearest step.").font(.caption).foregroundStyle(.secondary)
                }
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

    /// Asks the engine which dongles are plugged in.
    private func look() async {
        looking = true
        dongles = await Radio.shared.dongleList()
        looking = false
    }
}
