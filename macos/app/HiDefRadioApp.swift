// HiDefRadioApp.swift - HiDef Radio for the Mac: the app itself (macOS port, step 2b).
//
// A SwiftUI app around the same engine the Android app uses (core/, through its plain-C API
// engine.h), with the audio output the command-line radio uses (macos/audio/macaudio.h). The
// files:
//   - HiDefRadioApp.swift  the app: its one window, and quitting properly (this file);
//   - Radio.swift          the radio - RadioService's job on Android: the engine queue, tuning,
//                          the once-a-second readings and gain watchdog, the 2 s alignment;
//   - Signal.swift         the signal details and the programs, read as the Android app reads them;
//   - Details.swift        what the details table and the signal line say (MainActivity's, ported);
//   - RadioView.swift      the window: the tablet's two panes - the radio | the signal details;
//   - SettingsView.swift   the Settings window (⌘,): the source, the gain, "HD Radio";
//   - GainMemory.swift     the auto gain that worked on each station, remembered (build 49);
//   - Stations.swift       the built-in FCC station list: who is licensed where (step 2c);
//   - LogoCache.swift      every station logo received, saved with its owner (step 2d-2);
//   - Favorite.swift       one favorite, and the list as text (Android's Preset.kt; step 2e-1);
//   - Favorites.swift      your favorites, saved (Android's Presets.kt; step 2e-1);
//   - ProgramWish.swift    tuning to a favorite's HD2+: when to switch (Android's ProgramWish.kt);
//   - NowPlaying.swift     Control Center's Now Playing and the media keys (Android's media
//                          notification and MediaSession; step 2e-3);
//   - Recorder.swift       recording - ⏺: audio (.aac) and / or IQ (.cu8) (Android's Recorder.kt;
//                          step 2f; the AAC writer is macos/audio/aacwriter.cpp).

import AppKit
import SwiftUI

/// 2e-2: the Radio menu - Previous / Next Favorite (Android: ⏮ ⏭ in its notification and on
/// headsets, RadioService.skipPreset), ⌘← / ⌘→ as in Apple's Music app (Derek: "Mac standard";
/// the known trade-off: while a text field is being edited, the menu's shortcut wins over its
/// "start / end of line"). Greyed while the radio is off - Android ignores ⏮ ⏭ then.
struct RadioCommands: Commands {
    let radio: Radio

    var body: some Commands {
        CommandMenu("Radio") {
            // 2e-3: ⏸ / ▶, as the window's button and ⏯ (no shortcut of its own - the space bar
            // is Start / Stop; F8 and Control Center are ⏯). Play while off starts the radio.
            Button(radio.isOn && !radio.paused ? "Pause" : "Play") { radio.togglePause() }
            Divider()
            Button("Previous Favorite") { radio.skipFavorite(forward: false) }
                .keyboardShortcut(.leftArrow, modifiers: .command)
                .disabled(!radio.isOn)
            Button("Next Favorite") { radio.skipFavorite(forward: true) }
                .keyboardShortcut(.rightArrow, modifiers: .command)
                .disabled(!radio.isOn)
            Divider()
            // 2f: ⏺ (the window's button) - ⌘R; greyed while off (no recording on a radio that is off).
            Button(radio.recorder.recording ? "Stop Recording" : "Start Recording") { radio.toggleRecording() }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(!radio.isOn)
        }
    }
}

@main
struct HiDefRadioApp: App {
    // AppKit's side of the app (below): quitting.
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate

    var body: some Scene {
        // One radio, one window (Window, not WindowGroup: File > New would make a second one).
        Window("HiDef Radio", id: "radio") {
            RadioWindow(radio: Radio.shared)
        }
        // Build 56: the window keeps to the content's minimum AND maximum (RadioWindow's frames),
        // so on a large screen it can't grow into mostly empty space (it was .contentMinSize).
        .windowResizability(.contentSize)
        .commands { RadioCommands(radio: Radio.shared) }       // 2e-2: the Radio menu

        // 2b-3: HiDef Radio > Settings… (⌘,) and the ⚙ beside the HD buttons.
        Settings {
            SettingsView()
        }
    }
}

/// Quitting must close the dongle properly, or it stays busy until it is unplugged - the same
/// rule as the command-line radio's Ctrl-C. Closing the window quits too: one window, one radio.
@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    func applicationWillTerminate(_ notification: Notification) {
        NowPlaying.shared.clear()        // 2e-3: Control Center's Now Playing (and the media keys) go
        Radio.shared.shutDown()          // waits until the engine has let go of the dongle
    }
}
