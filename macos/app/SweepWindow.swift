// SweepWindow.swift - the gain sweep's window (macOS port, T3-pre, build 65): Radio > Gain Sweep….
//
// On Android the sweep is a button next to the Speed test, under "Show debug info"; on the Mac it
// has a small window of its own, so the radio window's layout stays as it is (Derek, 2026-12-07).
// From the top:
//   - what a sweep does (a few lines);
//   - Station: the station it would sweep - while one runs, the station it sweeps;
//   - Space:   what it needs (the engine's figure for the station playing) and what is free;
//   - Folder:  the recordings folder (Settings > Recording) and Show in Finder;
//   - the sweep: while it runs a bar (step / steps) and the progress line "3 / 8 - 14.4 dB -
//     recording, 12 s left"; after it, how it ended (or why it couldn't start), with Show in
//     Finder for the files it kept;
//   - Run Sweep (Return) / Cancel Sweep, bottom right - greyed, with the reason, while the radio is
//     off or still tuning.
// The sweep itself runs in Radio.swift ("the gain sweep"); this window only shows it and starts /
// cancels it. Closing the window doesn't stop a sweep - Radio > Gain Sweep… brings it back, and
// the end is also said in the radio window's notice line.
// The look (Apple's HIG, not the Android tablet): Apple's own controls in a small window of a fixed
// size; the labels right-aligned with a colon, their values beside them (a Mac form's layout); the
// action button bottom right. None of the radio window's VFD styling - it's a tool window.

import AppKit
import SwiftUI

/// Gain test 1.5.2 (dev branch): the sweep's plans (engine.h HIDEF_SWEEP_PLAN_..., core/src/sweep.hpp),
/// in the Plan pop-up's order. The raw values are the engine's numbers.
enum SweepPlan: Int, CaseIterable, Identifiable {
    case standard = 0, light = 3, dense = 1, latency = 2
    var id: Int { rawValue }
    var title: String {
        switch self {
        case .standard: "Standard"
        case .light: "Light"
        case .dense: "Dense"
        case .latency: "Latency"
        }
    }
    /// What it records - the line under the pop-up.
    var about: String {
        switch self {
        case .standard: "Auto, then six fixed gains and the first one again: 8 IQ files."
        case .light: "Auto, a quick clip check of every gain, then 7 gains in a shuffled order and a reference gain twice: 10 IQ files."
        case .dense: "Auto, a quick clip check of every gain, then all 14 gains in a shuffled order and a reference gain 4 times: 19 IQ files."
        case .latency: "Auto for 10 s, then one 30 s IQ file that switches between two gains every 2 s, with a log of every switch."
        }
    }
}

struct SweepWindow: View {
    /// The radio (@Observable): the sweep's state and the station.
    let radio: Radio
    /// The recordings folder setting ("" = the default, ~/Music/HiDef Radio): read in spaceKey,
    /// so the Folder and Space lines follow a change in Settings at once.
    @AppStorage(Prefs.recFolder) private var folderSetting = ""
    /// The Space line: what a sweep of the station playing needs, bytes (0 = not known: the radio
    /// is off or tuning) - and what is free in the folder (nil = can't tell).
    @State private var need: Int64 = 0
    @State private var free: Int64?
    /// 1.5.2: the plan chosen (kept for the next time) and about how long it takes, seconds (0 = not
    /// known: the radio is off or tuning).
    @AppStorage("sweepPlan") private var plan = SweepPlan.standard.rawValue
    @State private var seconds = 0

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Records the station playing at Auto and at fixed gains: an IQ file for each step, with a .csv of the signal figures. The plan sets which gains, and how long it takes.")
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            Grid(alignment: .leadingFirstTextBaseline, horizontalSpacing: 8, verticalSpacing: 10) {
                GridRow {
                    label("Plan:")
                    VStack(alignment: .leading, spacing: 4) {
                        Picker("Plan", selection: $plan) {
                            ForEach(SweepPlan.allCases) { Text($0.title).tag($0.rawValue) }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .fixedSize()
                        .accessibilityLabel("Plan")
                        .disabled(radio.sweeping)                   // (a running sweep keeps its plan)
                        Text(planText)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                GridRow {
                    label("Station:")
                    Text(stationText)
                }
                GridRow {
                    label("Space:")
                    Text(spaceText)
                        .foregroundStyle(tooLittleSpace ? Color.red : Color.primary)
                }
                GridRow {
                    label("Folder:")
                    VStack(alignment: .leading, spacing: 4) {
                        HStack(spacing: 8) {
                            Text(folderText)
                                .lineLimit(1)
                                .truncationMode(.middle)
                                .help(folder.path)                  // the whole path on hover
                            Button("Show in Finder") { showFolder() }
                                .controlSize(.small)
                        }
                        Text("Change it in Settings > Recording.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
            }

            Divider()

            // The sweep: running, or how the last one went. A fixed least height, so the window
            // doesn't jump when the progress turns into the result.
            Group {
                if radio.sweeping {
                    progress
                } else if let result = radio.sweepResult {
                    resultView(result)
                } else {
                    Text("Not running.")
                        .foregroundStyle(.secondary)
                }
            }
            .frame(maxWidth: .infinity, minHeight: 40, alignment: .topLeading)

            HStack {
                if let why = whyNot {
                    Text(why)
                        .foregroundStyle(.secondary)
                }
                Spacer()
                if radio.sweeping {
                    Button("Cancel Sweep") { radio.cancelSweep() }
                        .disabled(radio.sweepEnding)                // (it's stopping already)
                } else {
                    Button("Run Sweep") { radio.startSweep(plan: plan) }
                        .keyboardShortcut(.defaultAction)           // Return - the blue button
                        .disabled(whyNot != nil)
                }
            }
        }
        .padding(20)
        .frame(width: 460)
        // The Space line read again when anything it depends on changes (and at the window's open).
        .task(id: spaceKey) { await readSpace() }
    }

    // ---- the parts ----

    /// A form label: right-aligned in its column, before its value.
    private func label(_ text: String) -> some View {
        Text(text)
            .gridColumnAlignment(.trailing)
    }

    /// While it runs: the bar (the steps done; moving to and fro while it starts or stops) and
    /// the progress line.
    private var progress: some View {
        VStack(alignment: .leading, spacing: 6) {
            if let s = radio.sweepStatus, !radio.sweepEnding {
                ProgressView(value: Double(s.step), total: Double(max(s.steps, 1)))
                Text(s.text)
                    .monospacedDigit()                              // the seconds don't jiggle
            } else {
                ProgressView()
                    .progressViewStyle(.linear)
                Text(radio.sweepEnding ? SweepStatus.Texts.stopping : SweepStatus.Texts.starting)
            }
        }
    }

    /// How the last sweep ended - or why it couldn't start (with a warning sign) - and its files.
    private func resultView(_ r: SweepResult) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            if r.problem {
                Image(systemName: "exclamationmark.triangle.fill")
                    .foregroundStyle(.yellow)
            }
            Text(r.text)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 8)
            if !r.files.isEmpty {
                Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting(r.files) }
                    .controlSize(.small)
            }
        }
    }

    // ---- what they say ----

    /// Why Run Sweep is greyed (nil = it isn't): the radio is off, or a station is still tuning.
    /// (While a sweep runs the button is Cancel Sweep.)
    private var whyNot: String? {
        if radio.sweeping { return nil }
        if !radio.isOn { return "Start the radio first." }
        if radio.retuning { return "Waiting for the station to play…" }
        return nil
    }

    /// 1.5.2: what the plan records, and (once known) about how long it takes.
    private var planText: String {
        let p = SweepPlan(rawValue: plan) ?? .standard
        guard seconds > 0 else { return p.about }
        let minutes = Double(seconds) / 60
        let time = minutes < 1.5 ? "About a minute." : String(format: "About %.0f minutes.", minutes.rounded())
        return p.about + " " + time
    }

    /// The station swept while a sweep runs, else the one the radio is on (its name once known).
    private var stationText: String {
        if radio.sweeping { return radio.sweepStation }
        return Radio.stationText(radio.freqHz, radio.isOn ? radio.signal.station : "")
    }

    /// "Needs about 536 MB · 120 GB free" (off or tuning: just the free space).
    private var spaceText: String {
        var parts: [String] = []
        if need > 0 { parts.append("Needs about \(Recorder.size(need))") }
        if let free { parts.append("\(Recorder.size(free)) free") }
        return parts.isEmpty ? "–" : parts.joined(separator: " · ")
    }

    /// Not enough room: the Space line in red (Run Sweep would say so too).
    private var tooLittleSpace: Bool {
        need > 0 && free.map { $0 < need } == true
    }

    /// The recordings folder (Settings', else the default).
    private var folder: URL { Recorder.folder() }

    /// "~/Music/HiDef Radio".
    private var folderText: String {
        (folder.path as NSString).abbreviatingWithTildeInPath
    }

    // ---- what they do ----

    /// What the Space line depends on: a station playing (and which), a sweep, the folder.
    private var spaceKey: String {
        "\(radio.isOn && !radio.retuning)/\(radio.freqHz)/\(radio.sweeping)/\(folderSetting)/\(plan)"
    }

    /// The Space line's two figures. Not during a sweep: its own step-0 retune would blank the
    /// line for a moment, and the figures from its start are the ones that count; after it, the
    /// free space is read again (the files are there now).
    private func readSpace() async {
        if radio.sweeping { return }
        free = Recorder.freeBytes(folder)
        if radio.isOn && !radio.retuning {
            (need, seconds) = await radio.sweepNeeds(plan: plan)
        } else {
            need = 0; seconds = 0
        }
    }

    /// The folder in Finder - made first if no recording has made it yet.
    private func showFolder() {
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        NSWorkspace.shared.open(folder)
    }
}
