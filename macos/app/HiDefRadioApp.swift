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
//   - AnalogButton.swift   what VoiceOver is told about the analog's own button (1.5.2);
//   - ProgramWish.swift    tuning to a favorite's HD2+: when to switch (Android's ProgramWish.kt);
//   - NowPlaying.swift     Control Center's Now Playing and the media keys (Android's media
//                          notification and MediaSession; step 2e-3);
//   - Recorder.swift       recording - ⏺: audio (.aac) and / or IQ (.cu8) (Android's Recorder.kt;
//                          step 2f; the AAC writer is macos/audio/aacwriter.cpp);
//   - SweepWindow.swift    the gain sweep's window, Radio > Gain Sweep… (T3-pre, build 65; the
//                          sweep itself runs in Radio.swift, the plan in core/src/sweep.hpp);
//   - DebugWindow.swift    the Debug Info window, Radio > Debug Info: Android's debug text and
//                          its speed test (build 66);
//   - ProgramNames.swift   names you give to HD programs (Android's ProgramNames.kt; build 68);
//   - AboutView.swift      Settings > About's texts and their sheet - license, notices (build 73);
//   - FmBand.swift         the band of your region: channels, typing, de-emphasis (Android's FmBand.kt; 74);
//   - LocalNetwork.swift   rtl_tcp on the home network: its failure messages, the Local Network and
//                          VPN hints (Android's LocalNetwork.kt and vpnHint; build 77).

import AppKit
import SwiftUI

/// 2e-2: the Radio menu - Previous / Next Favorite (Android: ⏮ ⏭ in its notification and on
/// headsets, RadioService.skipPreset), ⌘← / ⌘→ as in Apple's Music app (Derek: "Mac standard";
/// the known trade-off: while a text field is being edited, the menu's shortcut wins over its
/// "start / end of line"). Greyed while the radio is off - Android ignores ⏮ ⏭ then.
struct RadioCommands: Commands {
    let radio: Radio
    /// Build 65: opens (or brings forward) the Gain Sweep window.
    @Environment(\.openWindow) private var openWindow
    /// Build 70: the signal details panel is out (RadioWindow's - the same setting).
    @AppStorage(Prefs.detailsOpen) private var detailsOpen = true

    var body: some Commands {
        CommandMenu("Radio") {
            // 2e-3: ⏸ / ▶, as the window's button and ⏯ (F8 and Control Center). Play while off
            // starts the radio. Build 75: the space bar is play / pause now (it was Start / Stop) -
            // the window's ⏸ / ▶ button's shortcut, not this item's: there it acts only while the
            // radio window has the keyboard, so a space typed in the rename sheet, the VFD popup
            // or Settings stays a space (RadioView's header).
            Button(radio.isOn && !radio.paused ? "Pause" : "Play") { radio.togglePause() }
            Divider()
            Button("Previous Favorite") { radio.skipFavorite(forward: false) }
                .keyboardShortcut(.leftArrow, modifiers: .command)
                .disabled(!radio.isOn)
            Button("Next Favorite") { radio.skipFavorite(forward: true) }
                .keyboardShortcut(.rightArrow, modifiers: .command)
                .disabled(!radio.isOn)
            // Build 68: the VFD's "type a station" popup (RadioView.vfdButton) - from the keyboard,
            // and so it can be found in a menu. The radio window first (it may be behind another).
            Button("Tune to Station…") {
                openWindow(id: "radio")
                radio.stationEntry = ""
            }
            .keyboardShortcut("l", modifiers: .command)
            Divider()
            // 2f: ⏺ (the window's button) - ⌘R; greyed while off (no recording on a radio that is off).
            // Build 65: Start greyed during a gain sweep too (Radio.toggleRecording says why);
            // Stop never - a recording from before the sweep can always be ended.
            Button(radio.recorder.recording ? "Stop Recording" : "Start Recording") { radio.toggleRecording() }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(!radio.isOn || (radio.sweeping && !radio.recorder.recording))
            Divider()
            // T3-pre (build 65): the gain sweep's own window (SweepWindow.swift) - always there;
            // the window says when it can't run (the radio off, tuning). Build 68 (Derek's polish
            // note 5): no "…", as Debug Info below - the two windows' items alike.
            // 1.5.1: the gain sweep is in the dev app only (a test tool, of no use to listeners).
            #if HIDEF_DEV
            Button("Gain Sweep") { openWindow(id: "sweep") }
            #endif
            // Build 66: Android's "Show debug info" (DebugWindow.swift) - no "…": it only shows
            // information. Build 70: no shortcut any more - ⌥⌘I went to the signal details panel
            // (below), the Mac's usual keys for an inspector; and Apple's guidelines keep shortcuts
            // for commands used often, which a debug window isn't.
            Button("Debug Info") { openWindow(id: "debug") }
        }
        // Build 70: the signal details panel (RadioView's .inspector) - in the View menu, where Mac
        // apps put Show / Hide panels; ⌥⌘I as Finder's and Pages' "Show Inspector". A click on the
        // signal line does the same.
        CommandGroup(after: .sidebar) {
            Button(detailsOpen ? "Hide Signal Details" : "Show Signal Details") {
                withAnimation { detailsOpen.toggle() }
            }
            .keyboardShortcut("i", modifiers: [.command, .option])
        }
        // Build 77 (gap 3; Derek: "and a menu item to reopen later"): Help > Getting Started - the
        // welcome shown once at the first launch (Radio.welcomeOpen), over the radio window (that
        // window first: it may be behind another). In place of the system's "HiDef Radio Help",
        // which only said that no help is available; the Help menu's search field stays.
        CommandGroup(replacing: .help) {
            Button("Getting Started") {
                openWindow(id: "radio")
                radio.welcomeOpen = true
            }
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
        // Build 68: the first launch opens at the size the layout is measured at - the least
        // height, which fits the smallest Mac macOS 14 runs on (RadioWindow). After that, macOS
        // reopens it at the size it was left at.
        .defaultSize(width: 1040, height: 640)
        .commands { RadioCommands(radio: Radio.shared) }       // 2e-2: the Radio menu

        // T3-pre (build 65): the gain sweep in a window of its own (Radio > Gain Sweep…), so the
        // radio window's layout isn't touched. Not opened at launch (only the first scene is); its
        // content sets its size (.contentSize: no resizing). Closing the radio window closes this
        // one too (RadioWindow), so the app still quits with the radio window.
        #if HIDEF_DEV
        Window("Gain Sweep", id: "sweep") {
            SweepWindow(radio: Radio.shared)
        }
        .windowResizability(.contentSize)
        #endif

        // Build 66: Android's debug text and speed test, in a window of its own (Radio > Debug
        // Info) - resizable (the text can be long), from its content's least size up; it opens at
        // the content's ideal size. Closed with the radio window, as the Gain Sweep's (RadioWindow).
        Window("Debug Info", id: "debug") {
            DebugWindow(radio: Radio.shared)
        }
        .windowResizability(.contentMinSize)

        // 2b-3: HiDef Radio > Settings… (⌘,) and the ⚙ beside the HD buttons.
        Settings {
            SettingsView()
        }
        // Build 78: resizable from the form's least size up (SettingsView's frame), opening at its
        // ideal size, 560 x 640 - it was a fixed 480 wide and short.
        .windowResizability(.contentMinSize)
        .defaultSize(width: 560, height: 640)
    }
}

/// Quitting must close the dongle properly, or it stays busy until it is unplugged - the same
/// rule as the command-line radio's Ctrl-C. Closing the window quits too: one window, one radio.
@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    /// Build 68: Settings > Appearance (System / Light / Dark), before the first window shows.
    func applicationWillFinishLaunching(_ notification: Notification) {
        Appearance.apply(Appearance.current())
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    func applicationWillTerminate(_ notification: Notification) {
        NowPlaying.shared.clear()        // 2e-3: Control Center's Now Playing (and the media keys) go
        Radio.shared.shutDown()          // waits until the engine has let go of the dongle
    }
}
