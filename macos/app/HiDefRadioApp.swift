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
//   - ProgramWish.swift    tuning to a favorite's HD2+: when to switch (Android's ProgramWish.kt).

import AppKit
import SwiftUI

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
        Radio.shared.shutDown()          // waits until the engine has let go of the dongle
    }
}
