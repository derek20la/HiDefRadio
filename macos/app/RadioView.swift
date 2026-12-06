// RadioView.swift - the window (macOS port, steps 2b-2 / 2b-3): the Android tablet layout's two
// panes (layout-sw600dp-w720dp/activity_main.xml) - left the radio, right the signal details,
// always open, with a thin line between them.
//
// Still to come (PLAN.md, "later"): presets, logos and album art, recording, the "other
// station's HD" notice, the debug text and the speed test.

import AppKit
import SwiftUI

struct RadioWindow: View {
    /// The radio (@Observable): SwiftUI redraws whatever reads a value that changed.
    let radio: Radio

    var body: some View {
        HStack(spacing: 0) {
            RadioPane(radio: radio)
                .frame(minWidth: 470, maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            Divider()
            DetailsPane(radio: radio)
                .frame(minWidth: 420, maxWidth: .infinity, maxHeight: .infinity)
        }
        .frame(minWidth: 920, minHeight: 560)
    }
}

// ======================================= the left pane =======================================

/// The radio: ❮ VFD ❯ and Start / Stop, the station field, the HD buttons and ⚙, the big picture
/// (2d: album art or logo), the station (with the small logo beside it while the art shows) and
/// the song, the signal line.
struct RadioPane: View {
    let radio: Radio
    /// What is typed into the station field.
    @State private var typed = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            header
            stationField
            programRow
            picture
            nowPlaying
            signalBox
            if let problem = radio.problem {
                Text(problem).foregroundStyle(.red)
            }
            Spacer(minLength: 0)
                .layoutPriority(-1)             // build 54: the free room goes to the picture first
            Text(footer)
                .font(.caption)
                .foregroundStyle(.tertiary)
                .lineLimit(1)
        }
        .padding(20)
    }

    /// ❮ [VFD] ❯ ... Start / Stop - the tablet's header.
    private var header: some View {
        HStack(spacing: 14) {
            Button { radio.step(-1) } label: { Image(systemName: "chevron.left") }
                .help("One channel down")
            vfd
            Button { radio.step(+1) } label: { Image(systemName: "chevron.right") }
                .help("One channel up")
            Spacer()
            Button(radio.isOn ? "Stop" : "Start") {
                if radio.isOn { radio.turnOff() } else { radio.turnOn() }
            }
            .keyboardShortcut(.space, modifiers: [])
        }
    }

    // The VFD's colours (vfd_on / vfd_ghost): lit segments, and unlit ones just visible behind
    // them, like a real vacuum fluorescent display's dark segments.
    private static let vfdOn = Color(red: 0.45, green: 0.95, blue: 0.85)
    private static let vfdGhost = Color(red: 0.45, green: 0.95, blue: 0.85).opacity(0.10)

    /// The VFD: the digits over their ghosts, and beside them "● HD" (the stereo dot and the HD
    /// light, each lit or unlit) above the unit.
    private var vfd: some View {
        let am = radio.freqHz < Radio.amBelowHz
        let digits = am ? "\(radio.freqHz / 1000)" : String(format: "%.1f", Double(radio.freqHz) / 1e6)
        let font = Font.system(size: 44, weight: .regular, design: .monospaced)
        return HStack(alignment: .center, spacing: 10) {
            ZStack(alignment: .trailing) {
                Text(am ? "8888" : "888.8").foregroundStyle(RadioPane.vfdGhost)
                Text(digits).foregroundStyle(RadioPane.vfdOn)
            }
            .font(font)
            VStack(alignment: .leading, spacing: 2) {
                HStack(spacing: 4) {
                    Text("●").foregroundStyle(radio.stereoLit ? RadioPane.vfdOn : RadioPane.vfdGhost)
                    Text("HD").foregroundStyle(radio.signal.synced ? RadioPane.vfdOn : RadioPane.vfdGhost)
                }
                .font(.system(size: 12, weight: .bold))
                Text(am ? "kHz" : "MHz")
                    .font(.system(size: 14))
                    .foregroundStyle(RadioPane.vfdOn)
            }
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 6)
        .background(RoundedRectangle(cornerRadius: 8).fill(Color(white: 0.06)))
    }

    /// Type a station: 95.5 (MHz) or 1260 (kHz), then Return. (The Mac's own: no touch dial.)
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

    /// One button per program on the air: HD1, HD2 ... (the playing one highlighted), and ⚙.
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
            Spacer()
            SettingsLink { Image(systemName: "gearshape") }
                .help("Settings")
        }
        .frame(minHeight: 24)
    }

    /// 2d: the big picture - the album art, else the logo (Radio.updatePictures()), scaled to fit
    /// and centred; no picture: no room taken. Build 54: it takes the room the pane has LEFT - at
    /// most 320 tall (the tablet's now_image), less in a smaller window - so the VFD, the station,
    /// the song and the signal line always fit. (Build 53's fixed 320 made the pane taller than
    /// the window: SwiftUI centred it and cut off both ends.) The body's Spacer gives way first
    /// (its lower layoutPriority), or it would take the free room and squeeze the picture to 0.
    @ViewBuilder private var picture: some View {
        if let image = radio.bigPicture {
            Image(nsImage: image)
                .resizable()
                .interpolation(.high)
                .scaledToFit()
                .frame(maxWidth: .infinity, minHeight: 0, maxHeight: 320)
        }
    }

    /// The station (2d: with the small logo before it - 44 square, as the tablet's station_logo -
    /// only while album art has the big spot), the program line, the song.
    private var nowPlaying: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(spacing: 12) {
                if let logo = radio.smallLogo {
                    Image(nsImage: logo)
                        .resizable()
                        .interpolation(.high)
                        .scaledToFit()
                        .frame(width: 44, height: 44)
                }
                Text(stationName.isEmpty ? " " : stationName).font(.title.bold())
            }
            Text(programLine.isEmpty ? " " : programLine).foregroundStyle(.secondary)
            Text(song.title.isEmpty ? " " : song.title).font(.title3)
            Text(song.artist.isEmpty ? " " : song.artist).foregroundStyle(.secondary)
        }
    }

    /// The ● and the signal line (SignalLine, MainActivity's updateSignal()).
    private var signalBox: some View {
        let line = SignalLine.make(running: radio.isOn, s: radio.signal, weak: radio.weak)
        return HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text("●").foregroundStyle(RadioPane.color(line.tone))
            Text(line.text).font(.callout.monospacedDigit())
        }
    }

    static func color(_ tone: SignalLine.Tone) -> Color {
        switch tone {
        case .off: return .secondary
        case .good: return .green
        case .holding: return .orange
        case .lost: return .red
        }
    }

    /// The HD station's name, or the analog's from RDS: its call letters, or its PS while that
    /// isn't scrolling text.
    private var stationName: String {
        let s = radio.signal
        if !s.station.isEmpty { return s.station }
        if !s.rdsCall.isEmpty { return s.rdsCall }
        return s.rdsPsChanges < Signal.PS_SCROLLING_CHANGES ? s.rdsPs : ""
    }

    /// "HD1 · Top 40" while the HD plays; "FM · Religious talk" from RDS while the analog plays.
    private var programLine: String {
        let s = radio.signal
        if !s.analog, s.synced, let p = radio.programs.first(where: { $0.number == radio.program }) {
            return "HD\(p.number + 1)" + (p.type.isEmpty ? "" : " · \(p.type)")
        }
        let type = Details.ptyName(s.rdsPty, rbds: radio.rbds)
        return s.analog && !type.isEmpty ? (s.am ? "AM" : "FM") + " · \(type)" : ""
    }

    /// The song: the HD program's, or the analog's from RDS (its title / artist, else its text).
    private var song: (title: String, artist: String) {
        let s = radio.signal
        if !s.analog, let p = radio.programs.first(where: { $0.number == radio.program }) {
            return (p.title, p.artist)
        }
        if !s.rdsTitle.isEmpty { return (s.rdsTitle, s.rdsArtist) }
        return (s.rdsRt, "")
    }

    /// What opening the source reported, and the audio gaps (the command-line radio's "gaps").
    private var footer: String {
        let report = radio.sourceReport.replacingOccurrences(of: "\n", with: "  ·  ")
        return radio.isOn ? "\(report)  ·  audio gaps \(radio.gaps)" : (report.isEmpty ? " " : report)
    }
}

// ======================================= the right pane =======================================

/// The signal details, always open (the tablet's right pane): MainActivity's table, row for row
/// (Details.swift).
struct DetailsPane: View {
    let radio: Radio

    var body: some View {
        let rows = Details.rows(running: radio.isOn, s: radio.signal, freqHz: radio.freqHz, weak: radio.weak,
                                soundMs: radio.soundMs, watch: radio.gainWatch, nowMs: Radio.nowMs(), rbds: radio.rbds)
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                Text("Signal details").font(.headline)
                Grid(alignment: .topLeading, horizontalSpacing: 16, verticalSpacing: 4) {
                    ForEach(rows.indices, id: \.self) { i in
                        GridRow {
                            Text(rows[i].name)
                                .foregroundStyle(.secondary)
                            Text(rows[i].value)
                                .foregroundStyle(rows[i].warning ? Color.red : Color.primary)
                                .fixedSize(horizontal: false, vertical: true)
                                .textSelection(.enabled)
                        }
                    }
                }
                .font(.system(size: 13))
            }
            .padding(20)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }
}
