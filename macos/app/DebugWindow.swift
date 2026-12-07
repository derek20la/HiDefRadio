// DebugWindow.swift - the Debug Info window (macOS port, build 66): Radio > Debug Info (⌥⌘I until
// build 70, which gave those keys to the signal details panel).
//
// What the Android app shows behind "Show debug info" (MainActivity.showDebug /
// RadioService.statusText, and the Speed test button of build 12), in a window of its own - like
// the Gain Sweep's, so the radio window's layout stays as it is:
//   - THE DEBUG TEXT, read again once a second while the window is open: the engine's "Hello"
//     line (it proves the libraries linked in) and its version; what opening the source and the
//     last tune reported; the samples a second (the last second, and the average since the stream
//     started), the MB received and the signal level; nrsc5's own status text; the audio line -
//     playing / paused / buffering, the engine's audio buffer, the gaps (Core Audio found nothing
//     ready) and the values dropped (the engine's ring was full). Android's battery line has no
//     Mac counterpart here (its BatteryMeter reads the phone's battery current).
//   - THE SPEED TEST, a section of its own under the text (so its progress shows without
//     scrolling): Run Speed Test - the engine records 10 s of the station, then works through it
//     flat out on a thread of its own while the radio plays on; the progress and then the result
//     (how many ms of work a second of radio takes, the demodulator and the HD decoder) come with
//     the same once-a-second reading.
//   - COPY ALL: the text and the speed test's result to the clipboard - Android's long press on
//     the debug text (build 36), for pasting into a message. The text can be selected too.
// The look (Apple's HIG, not the tablet): a tool window that can be resized, the text in a
// monospaced font on the text background, the buttons bottom right.
// Threads: the readings (hidef_get_*, hidef_is_*) may come from any thread (engine.h) - they are
// taken here, on the main thread; starting the speed test goes through the engine queue (Radio).

import AppKit
import SwiftUI
import CHidef

struct DebugWindow: View {
    /// The radio (@Observable): on / off, tuning, paused, the reports.
    let radio: Radio
    /// The debug text and the speed test's text, as last read (once a second).
    @State private var text = ""
    @State private var speedTest = ""
    /// A speed test is under way (its button greyed - Android's showSpeedTestBusy).
    @State private var speedBusy = false
    /// The last reading's byte count and time, for "Last second" (RadioService's lastBytes /
    /// lastTimeMs).
    @State private var lastBytes: Int64 = 0
    @State private var lastMs: Int64 = 0

    var body: some View {
        VStack(spacing: 0) {
            ScrollView {
                Text(text)
                    .font(.system(size: 11, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .topLeading)
                    .padding(12)
            }
            .background(Color(nsColor: .textBackgroundColor))

            Divider()

            VStack(alignment: .leading, spacing: 10) {
                Text("Speed Test")
                    .font(.headline)
                if speedTest.isEmpty {
                    Text("Measures how much work this Mac does for a second of radio: it records 10 s of the station playing, then runs it through the demodulator and the HD decoder as fast as it can. The radio plays on.")
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                } else {
                    Text(speedTest)
                        .font(.system(size: 11, design: .monospaced))
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
                HStack {
                    if let why = whyNot {
                        Text(why)
                            .foregroundStyle(.secondary)
                    }
                    Spacer()
                    Button("Copy All") { copyAll() }
                    Button("Run Speed Test") { runSpeedTest() }
                        .disabled(whyNot != nil || speedBusy)
                }
            }
            .padding(16)
        }
        .frame(minWidth: 520, idealWidth: 600, minHeight: 420, idealHeight: 640)
        // Once a second while the window is open (the task ends when it closes).
        .task {
            while !Task.isCancelled {
                read()
                try? await Task.sleep(for: .seconds(1))
            }
        }
    }

    /// Why Run Speed Test is greyed (nil = it isn't): the engine needs a station playing.
    private var whyNot: String? {
        if !radio.isOn { return "Start the radio first." }
        if radio.retuning { return "Waiting for the station to play…" }
        return nil
    }

    // ---- the readings ----

    /// Reads everything again (once a second, and right after a speed test is started).
    private func read() {
        text = debugText()
        speedTest = takeText(hidef_get_speed_test())
        speedBusy = hidef_is_speed_test_busy()
    }

    /// RadioService.statusText(), for the Mac: one block, the parts separated by blank lines.
    private func debugText() -> String {
        // "Last second": the bytes since the last reading (2 per sample). A smaller count than
        // last time = a new stream started (its count begins at 0): no figure for that second.
        let now = Radio.nowMs()
        let bytes = hidef_get_stream_bytes()
        let seconds = Double(now - lastMs) / 1000
        let perSecond = lastMs > 0 && seconds > 0 && bytes >= lastBytes ? Double(bytes - lastBytes) / 2 / seconds : 0
        lastBytes = bytes
        lastMs = now

        var parts = [takeText(hidef_hello()) + "\nHiDef Radio " + String(cString: hidef_version())]
        parts.append(radio.sourceReport.isEmpty ? "No source opened yet." : radio.sourceReport)
        guard radio.isOn else {
            parts.append("Radio off.")
            return parts.joined(separator: "\n\n")
        }
        if !radio.tuneReport.isEmpty { parts.append(radio.tuneReport) }
        if radio.retuning {
            parts.append("Tuning…")
            return parts.joined(separator: "\n\n")
        }
        guard hidef_is_streaming() else {
            parts.append("Stream stopped.")
            return parts.joined(separator: "\n\n")
        }
        // The average since the stream started (Radio notes when a tune is done).
        let totalSeconds = Double(now - radio.streamStartMs) / 1000
        let average = totalSeconds > 0 ? Double(bytes) / 2 / totalSeconds : 0
        parts.append(String(format: "Last second: %.3f M samples/s\nAverage: %.4f M samples/s\nTotal received: %.1f MB\nSignal level: %.1f",
                            perSecond / 1e6, average / 1e6, Double(bytes) / 1e6, hidef_get_signal_level()))
        parts.append(takeText(hidef_get_status()))
        // The audio: the engine's ring (88,200 values = 1 s of 44.1 kHz stereo), Core Audio's gaps
        // (macaudio), the values the ring dropped.
        let state = radio.paused ? "PAUSED (tuner still running)" : radio.soundMs < 0 ? "buffering..." : "PLAYING"
        parts.append(String(format: "Audio: %@, buffer %.1f s, gaps %llu, dropped %lld", state,
                            Double(hidef_get_audio_buffered()) / 88_200, hidef_mac_audio_gaps(), hidef_get_audio_dropped()))
        return parts.joined(separator: "\n\n")
    }

    // ---- the buttons ----

    /// Run Speed Test: started on the engine queue (Radio.startSpeedTest); its progress comes with
    /// the next readings - one at once, so the button greys without waiting a second.
    private func runSpeedTest() {
        Task {
            _ = await radio.startSpeedTest()        // (1 / 2 can't be: the button is greyed then)
            read()
        }
    }

    /// Copy All: the debug text and the speed test's text, as plain text (Android: a long press).
    private func copyAll() {
        let all = speedTest.isEmpty ? text : text + "\n\n" + speedTest
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(all, forType: .string)
    }
}
