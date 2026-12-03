// RadioView.swift - the window (macOS port, step 2b-2): the radio itself - what the Android
// tablet layout's left pane shows at its top. Step 2b-3 turns it into the tablet's two panes
// (the radio | the signal details) and adds the settings.

import AppKit
import SwiftUI

struct RadioView: View {
    /// The radio (@Observable): SwiftUI redraws whatever reads a value that changed.
    let radio: Radio
    /// What is typed into the station field.
    @State private var typed = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            header
            stationField
            programRow
            nowPlaying
            Text(radio.signalLine)
                .font(.callout.monospacedDigit())
                .foregroundStyle(.secondary)
            if let problem = radio.problem {
                Text(problem).foregroundStyle(.red)
            }
            Spacer(minLength: 0)
            Text(radio.sourceReport.isEmpty ? " " : radio.sourceReport.replacingOccurrences(of: "\n", with: "  ·  "))
                .font(.caption)
                .foregroundStyle(.tertiary)
                .lineLimit(1)
        }
        .padding(20)
        .frame(minWidth: 560, minHeight: 340, alignment: .topLeading)
    }

    /// ❮  101.1 MHz  HD  ❯ ... Start / Stop - the tablet's header (the VFD between the chevrons).
    private var header: some View {
        HStack(spacing: 14) {
            Button { radio.step(-1) } label: { Image(systemName: "chevron.left") }
                .help("One channel down")
            Text(Radio.frequencyText(radio.freqHz))
                .font(.system(size: 40, weight: .light, design: .rounded).monospacedDigit())
            // The small "HD": lit while the HD is in sync.
            Text("HD")
                .font(.headline)
                .foregroundStyle(radio.signal.synced ? AnyShapeStyle(.tint) : AnyShapeStyle(.quaternary))
            Button { radio.step(+1) } label: { Image(systemName: "chevron.right") }
                .help("One channel up")
            Spacer()
            Button(radio.isOn ? "Stop" : "Start") {
                if radio.isOn { radio.turnOff() } else { radio.turnOn() }
            }
            .keyboardShortcut(.space, modifiers: [])
        }
    }

    /// Type a station: 95.5 (MHz) or 1260 (kHz), then Return.
    private var stationField: some View {
        HStack {
            TextField("Station: 95.5 or 1260", text: $typed)
                .frame(width: 180)
                .onSubmit(tuneTyped)
            Button("Tune", action: tuneTyped)
        }
    }

    private func tuneTyped() {
        guard let hz = Radio.parseFrequency(typed) else { NSSound.beep(); return }
        typed = ""
        radio.tune(hz)
    }

    /// One button per program on the air: HD1, HD2 ... (the playing one highlighted).
    private var programRow: some View {
        HStack(spacing: 8) {
            ForEach(radio.programs) { p in
                if p.number == radio.program {
                    Button("HD\(p.number + 1)") { radio.setProgram(p.number) }
                        .buttonStyle(.borderedProminent)
                } else {
                    Button("HD\(p.number + 1)") { radio.setProgram(p.number) }
                        .buttonStyle(.bordered)
                }
            }
        }
        .frame(minHeight: 24)
    }

    /// The station, the program's name, the song.
    private var nowPlaying: some View {
        let p = radio.programs.first { $0.number == radio.program }
        return VStack(alignment: .leading, spacing: 4) {
            Text(radio.signal.station.isEmpty ? " " : radio.signal.station)
                .font(.title.bold())
            Text(p?.name ?? " ").foregroundStyle(.secondary)
            Text(p.map { $0.title.isEmpty ? " " : $0.title } ?? " ").font(.title3)
            Text(p.map { $0.artist.isEmpty ? " " : $0.artist } ?? " ").foregroundStyle(.secondary)
        }
    }
}
