// RadioView.swift - the window (macOS port, steps 2b-2 / 2b-3): the Android tablet layout's two
// panes (layout-sw600dp-w720dp/activity_main.xml) - left the radio, right the signal details,
// always open, with a thin line between them. Build 70: the details are a panel that slides out
// at the window's right edge (Apple's inspector) - shown or hidden with a click on the signal line
// (as on Android's phone) or View > Show / Hide Signal Details (⌥⌘I); closed, the window is just
// the radio.
//
// Done since: favorites, logos and album art, recording (⏺); the gain sweep (build 65) and the
// debug text with the speed test (build 66) have windows of their own (SweepWindow.swift,
// DebugWindow.swift); and build 67 brought Android's "other station's HD" notice, under the
// signal line (OtherStationNotice in Details.swift). The tablet's left pane is complete.

import AppKit
import os                                   // build 72: PanelResize's log
import SwiftUI

struct RadioWindow: View {
    /// The radio (@Observable): SwiftUI redraws whatever reads a value that changed.
    let radio: Radio
    /// Build 72: the radio pane's largest width and the window's largest content height (the
    /// frames below; PanelResize keeps the window within them too).
    static let paneMaxWidth: CGFloat = 640
    static let maxHeight: CGFloat = 820
    /// Build 65: for closing the Gain Sweep window (66: and Debug Info) along with this one (below).
    @Environment(\.dismissWindow) private var dismissWindow
    /// Build 70: the signal details panel is out - remembered (Android: KEY_DETAILS_OPEN); out the
    /// first time, as the details always were. The signal line and the View menu share it.
    @AppStorage(Prefs.detailsOpen) private var detailsOpen = true
    /// Build 71: the radio pane's and the details panel's widths as laid out now - so the window
    /// can grow or shrink by exactly the panel when it comes or goes (PanelResize).
    @State private var paneWidth: CGFloat = 0
    @State private var panelWidth: CGFloat = 460                // (the panel's ideal until measured)
    /// Build 72: the window was fitted to the panel once at launch (macOS reopens it at the size it
    /// was left at - with the panel in, maybe much too wide: Derek's build 71 test).
    @State private var fittedAtLaunch = false

    var body: some View {
        // Build 56: limits as well as minimums - on a large screen a maximized (zoomed) window
        // would otherwise be mostly empty space. The window follows them (HiDefRadioApp:
        // .windowResizability(.contentSize)), so the green button zooms to at most this.
        // Build 69: the radio at least 560 wide (was 470) - build 68's VFD row (the VFD ~266 pt, the
        // four large buttons ~185, the gaps) needs ~550 with the padding; at 505 the VFD's digits
        // wrapped onto two lines (Derek's screenshot, the window at its least width).
        // Build 70 (Derek): the details slide out (.inspector, macOS 14's own trailing panel) - so
        // the window can be the radio alone, 560 ... 640 wide; with the panel out it is wider by
        // the panel's width, 420 ... 600 (the details' widths since 2b-3). macOS widens the window
        // for the panel when the screen has room, else the panel takes it from the window.
        RadioPane(radio: radio)
            .frame(minWidth: 560, maxWidth: RadioWindow.paneMaxWidth, maxHeight: .infinity, alignment: .topLeading)
            .background(WidthReader { width in
                paneWidth = width
                if !fittedAtLaunch && width > 0 {
                    fittedAtLaunch = true
                    let open = detailsOpen, panel = panelWidth
                    Task { @MainActor in
                        PanelResize.resize(open: open, paneWidth: width, panelWidth: panel, why: "launch")
                    }
                }
            })
            .inspector(isPresented: $detailsOpen) {
                DetailsPane(radio: radio)
                    .inspectorColumnWidth(min: 420, ideal: 460, max: 600)
                    .background(WidthReader { width in
                        guard width > 0 else { return }
                        panelWidth = width
                        // Build 72: dragged wider or narrower - the window's largest size follows.
                        if detailsOpen { PanelResize.limit(open: true, panelWidth: width, clamping: false) }
                    })
            }
            // Build 71 (Derek: with the panel in, the window kept its width - the radio pane, at
            // most 640, sat in the middle of empty space): macOS lowers the window's largest width
            // when the panel goes, but doesn't shrink a window that is already wider. So the window
            // is resized here - by the panel's width, the radio pane keeping its own (PanelResize).
            .onChange(of: detailsOpen) { _, open in
                // Build 72: closing waits until the panel has slid away - while it is still in the
                // layout, the window's least width is the pane's + the panel's (560 + 460 = 1020),
                // and macOS put the window straight back to that (the log: 640 asked, 1020 a
                // second later). Opening goes at once (it only widens).
                let pane = paneWidth, panel = panelWidth
                Task { @MainActor in
                    if !open { try? await Task.sleep(for: .milliseconds(450)) }
                    PanelResize.resize(open: open, paneWidth: pane, panelWidth: panel)
                }
            }
        // Build 68 (Derek's polish notes: plan around the smallest screen, and the largest window):
        // at least 640 pt of content (668 with the title bar) - the smallest Mac macOS 14 runs on
        // shows 1280 x 800 pt, ~700 under the menu bar and above the Dock, so the window fits there
        // whole, and its proportions are measured at that size (the album art ~2.5 x a favorite
        // tile). At most 820: there everything has its full size (the art its 320 - HD pictures
        // are small, ~200-300 px, larger would only blur), and a taller window would only add an
        // empty band. (Was 560 ... 920.) The first launch opens at the least height
        // (HiDefRadioApp: .defaultSize).
        // Build 69: 990 wide at least (was 920) - the two panes' least widths, 560 + 420, and the
        // line; still well inside the smallest Mac's 1280. Build 70: the widths come from the two
        // parts above now (the panel in or out); only the heights are set here.
        .frame(minHeight: 640, maxHeight: RadioWindow.maxHeight)
        .background(WindowReader { TypeToTune.window = $0 })   // build 68: type a digit to tune
        .onAppear {
            TypeToTune.install()
            // Build 77 (gap 3; Android: the welcome card at the first start, MainActivity): the
            // Getting Started text (Settings > About's, AboutView) once, by itself, at the first
            // launch - remembered (Prefs.welcomeShown), so never again by itself. Help > Getting
            // Started, and Settings > About, show it whenever you like.
            if !UserDefaults.standard.bool(forKey: Prefs.welcomeShown) {
                UserDefaults.standard.set(true, forKey: Prefs.welcomeShown)
                radio.welcomeOpen = true
            }
        }
        .sheet(isPresented: Binding(get: { radio.welcomeOpen }, set: { radio.welcomeOpen = $0 })) {
            AboutSheet(page: .gettingStarted)
        }
        // Build 65: closing the radio window quits the app (AppDelegate: after the LAST window) -
        // so an open Gain Sweep window goes with it, or it would keep the app (and the radio) on.
        // Build 66: the Debug Info window too.
        .onDisappear {
            dismissWindow(id: "sweep")
            dismissWindow(id: "debug")
        }
    }
}

// ======================================= the left pane =======================================

/// The radio: ❮ VFD ❯ and Start / Stop, the station field, the HD buttons and ⚙, the big picture
/// (2d: album art or logo), the station (with the small logo beside it while the art shows) and
/// the song, the signal line.
struct RadioPane: View {
    let radio: Radio
    /// 2e-1: the favorite - build 68: or the program - being renamed (the sheet shows while set).
    @State private var renaming: RenameRequest?
    /// Build 68: the pointer is over the VFD (its glow - vfdButton).
    @State private var vfdHover = false
    /// Build 70: the signal details panel is out (RadioWindow's; the signal line toggles it).
    @AppStorage(Prefs.detailsOpen) private var detailsOpen = true

    // 2e-1: the Android app's colours (colors.xml): the ★ of a favorite, a tile's edge, and the
    // thick edge of the tile you're listening to.
    // (fileprivate: FavoriteTile, below, uses the two edges)
    fileprivate static let starOn = Color(red: 1.0, green: 0xC1 / 255.0, blue: 0x07 / 255.0)              // #FFC107
    fileprivate static let tileEdge = Color(white: 0x80 / 255.0).opacity(0x55 / 255.0)                     // #55808080
    fileprivate static let tileCurrent = Color(red: 0x4D / 255.0, green: 0xF5 / 255.0, blue: 0xD2 / 255.0) // #4DF5D2

    // Build 68 (Derek's polish notes): the pane is measured at the smallest window - 640 pt of
    // content, what the smallest Mac macOS 14 runs on (1280 x 800 pt) leaves room for - where the
    // album art should still be about 2.5 times a favorite tile's height. So the station field row
    // is gone (the VFD opens it - vfdButton), the tiles are smaller (FavoriteTile), and the gaps
    // and the padding went from 14 / 20 to 10 / 16.
    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            header
            programRow
            // Build 56: everything below the HD buttons, as the tablet's ScrollView. While it all
            // fits, the picture takes the room that is left (build 54); when not even the rest
            // fits - a short window, a long song title wrapping, the notice, an error line - that
            // part scrolls instead of being cut off (build 53's clipping), with the tablet's 320 pt
            // picture. (ViewThatFits takes the first that fits; the picture's ideal height is 0
            // in the first, so only the rest decides.)
            ViewThatFits(in: .vertical) {
                below(scrolls: false)
                // 1.5.2: out to the pane's edges, the content in by as much - so this ScrollView
                // doesn't cut off the favorites' arrows, which are in the pane's margin.
                ScrollView(.vertical) { below(scrolls: true).padding(.horizontal, RadioPane.margin) }
                    .padding(.horizontal, -RadioPane.margin)
            }
            Text(footer)
                .accessibilityHidden(footer == " ")
                .font(.caption)
                .foregroundStyle(.tertiary)
                .lineLimit(1)
        }
        .padding(RadioPane.margin)
        .sheet(item: $renaming) { request in                    // 2e-1 / 68: Rename…
            RenameSheet(request: request) { name in
                if let name {
                    switch request.target {
                    case .favorite(let index): radio.renameFavorite(at: index, to: name)
                    case .program(let hz, let number): radio.renameProgram(freqHz: hz, number: number, to: name)
                    }
                }
                renaming = nil
            }
        }
    }

    /// ❮ [VFD] ❯ ... Start / Stop - the tablet's header. Build 68 (Derek's polish notes 2 and 3):
    /// ❮ VFD ❯ centred in the room before ⏸ and Stop (two equal Spacers - centred in the whole pane
    /// it would run into ⏸ Stop at the pane's least width), and the buttons in Apple's large size,
    /// so they stand up next to the VFD's ~90 pt panel.
    private var header: some View {
        HStack(spacing: 14) {
            Spacer(minLength: 0)
            Button { radio.step(-1) } label: { Image(systemName: "chevron.left") }
                .help("One channel down")
                .accessibilityLabel("Frequency down one channel")   // 1.5.2: VoiceOver said "Back"
            vfdButton
            Button { radio.step(+1) } label: { Image(systemName: "chevron.right") }
                .help("One channel up")
                .accessibilityLabel("Frequency up one channel")     // ("Forward")
            Spacer(minLength: 0)
            // 2e-3: ⏸ / ▶ (Android 9h: in the VFD row) - ⏸ while the sound plays, ▶ while paused
            // or off (▶ then starts the radio). Pause keeps the station running; Stop lets go.
            // Build 72 (Derek: line ⏸ Stop up over ⏺ ⚙): two columns - ⏸ over ⏺ and Stop over ⚙,
            // each column one width (RadioPane.narrowButton / wideButton), the same gap in both
            // rows (buttonGap) and the same large size, so the edges line up exactly.
            HStack(spacing: RadioPane.buttonGap) {
                let playing = radio.isOn && !radio.paused
                Button { radio.togglePause() } label: {
                    Image(systemName: playing ? "pause.fill" : "play.fill")
                        .frame(width: RadioPane.narrowButton)
                }
                .help(playing ? "Pause" : "Play")
                .accessibilityLabel(playing ? "Pause the radio" : "Play the radio")
                // Build 75 (Derek: "as is standard for all computers"): Space = play / pause, as in
                // Music, QuickTime and the Mac's other media apps - it was Start / Stop (on the
                // button below), which let go of the dongle. Space while off starts the radio, as
                // ▶ does (Radio.play). On the window's button, not in the Radio menu: a shortcut
                // here acts only while the radio window has the keyboard, and the places where a
                // space is typed - the rename sheet, the VFD popup, Settings - are windows of
                // their own, so a space typed there stays a space.
                .keyboardShortcut(.space, modifiers: [])
                // Stop keeps its button (and Start, while off) - no shortcut.
                Button { if radio.isOn { radio.turnOff() } else { radio.turnOn() } } label: {
                    Text(radio.isOn ? "Stop" : "Start")
                        .frame(width: RadioPane.wideButton)
                }
                .accessibilityLabel(radio.isOn ? "Stop the radio" : "Start the radio")
            }
        }
        .controlSize(.large)
    }

    // Build 72: the two button columns at the right of the VFD row and the HD row - ⏸ over ⏺, Stop
    // over ⚙ - their labels' widths ("Start" is the widest word) and the gap between them.
    static let narrowButton: CGFloat = 20
    static let wideButton: CGFloat = 36
    static let buttonGap: CGFloat = 8
    /// The room round the pane's content; the favorites' arrows are in it (FavoritesStrip).
    static let margin: CGFloat = 16

    /// Build 68: the VFD is how you type a station - Android's "tap the frequency display to type
    /// in a station" (the field row under it is gone: ~40 pt more for the album art at the smallest
    /// window). What says "click me", without touching the VFD's own look: while the pointer is
    /// over it the pointing hand and a faint glow in the VFD's own colour round the panel; the
    /// tooltip; Radio > Tune to Station… (⌘L); and typing a digit into the window opens it too, with
    /// that digit (TypeToTune). The popup: StationEntry.
    private var vfdButton: some View {
        Button { radio.stationEntry = "" } label: { vfd }
            .buttonStyle(.plain)
            .overlay(RoundedRectangle(cornerRadius: 10)
                .strokeBorder(RadioPane.vfdOn.opacity(vfdHover ? 0.6 : 0), lineWidth: 1.5))
            .animation(.easeOut(duration: 0.15), value: vfdHover)
            .onHover { inside in
                vfdHover = inside
                if inside { NSCursor.pointingHand.push() } else { NSCursor.pop() }
            }
            .help("Click to type a station (⌘L)")
            .accessibilityLabel("Station frequency, \(Radio.frequencyText(radio.displayFreqHz))")   // (the tooltip says what it does)
            .popover(isPresented: Binding(get: { radio.stationEntry != nil },
                                          set: { if !$0 { radio.stationEntry = nil } }),
                     arrowEdge: .bottom) {
                StationEntry(radio: radio)
            }
    }

    // The VFD's colours (vfd_on / vfd_ghost): lit segments, and unlit ones just visible behind
    // them, like a real vacuum fluorescent display's dark segments.
    private static let vfdOn = Color(red: 0.45, green: 0.95, blue: 0.85)
    private static let vfdGhost = Color(red: 0.45, green: 0.95, blue: 0.85).opacity(0.10)

    /// The VFD - the Android tablet's (layout-sw600dp-w720dp's vfd_panel, MainActivity's
    /// showFrequency / showVfdLights; build 56, before it the system's monospaced font at 44):
    /// two copies of the digits on top of each other, in the Android app's own LED font, DSEG7
    /// Classic Bold - "888.8" unlit behind, the frequency lit in front, so lit and unlit digits
    /// are the same segments. In DSEG7 "!" is a blank digit and "." takes no room, so 99.1 is
    /// written "!99.1" and lines up with "888.8"; AM 740 is "!740" over "8888"; 9i: "87.75" goes
    /// over "88.88". Beside them "● HD" - the stereo dot and the HD light, each lit or unlit -
    /// above the unit. The tablet's sizes: digits 56, "HD" and the unit 16, the digits padded 4,
    /// the panel 6 / 12, corners 10. The dot is a size smaller than "HD" (Derek, 2026-12-05; on
    /// Android it is the letters' size). Colours as before.
    private var vfd: some View {
        let hz = radio.displayFreqHz                                          // 2e-2: where ⌘← ⌘→ is heading
        let am = hz < Radio.amBelowHz
        let text = am ? "\(hz / 1000)" : Details.mhzText(hz)                  // RadioService.formatMhz
        let width = am ? 4 : 5                                                // padStart(4 / 5, '!')
        let digits = String(repeating: "!", count: max(0, width - text.count)) + text
        let ghost = am ? "8888" : (text.split(separator: ".").last?.count == 2 ? "88.88" : "888.8")
        let font = Font.custom(RadioPane.vfdFont, fixedSize: 56)
        return HStack(alignment: .center, spacing: 0) {
            ZStack(alignment: .leading) {                                      // (a FrameLayout)
                Text(ghost).foregroundStyle(RadioPane.vfdGhost).padding(4)
                Text(digits).foregroundStyle(RadioPane.vfdOn).padding(4)
            }
            .font(font)
            VStack(alignment: .leading, spacing: 0) {
                HStack(alignment: .center, spacing: 4) {
                    Text("●")
                        .font(.system(size: 11, weight: .bold))
                        .foregroundStyle(radio.stereoLit ? RadioPane.vfdOn : RadioPane.vfdGhost)
                    Text("HD")
                        .font(.system(size: 16, weight: .bold))
                        .foregroundStyle(radio.signal.synced ? RadioPane.vfdOn : RadioPane.vfdGhost)
                }
                Text(am ? "kHz" : "MHz")
                    .font(.system(size: 16))
                    .foregroundStyle(RadioPane.vfdOn)
            }
            .fixedSize()                                                      // one line each (build 7)
            .padding(.leading, 6)
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 12)
        .background(RoundedRectangle(cornerRadius: 10).fill(Color(white: 0.06)))
        // Build 69: always its own size - never squeezed by a row that is short of room (build 68's
        // least window width made SwiftUI wrap "105.1" into "10" over "5.1").
        .fixedSize()
    }

    /// Build 56: the PostScript name of the Android app's dseg7_classic_bold.ttf - bundled in
    /// Contents/Resources/fonts/ and registered through Info.plist's ATSApplicationFontsPath.
    private static let vfdFont = "DSEG7Classic-Bold"

    /// One button per program on the air: HD1, HD2 ... (the playing one highlighted), and ⚙.
    /// 2f: ⏺ and its timer before ⚙, as on the tablet (rec_time, record_button, settings_button).
    /// Build 68 (Android's updateProgramButtons): each button has the program's name under "HD2"
    /// (Radio.programLabel - yours, else the station's), and if any has one, all are two lines
    /// tall so the row lines up; right-click = Rename… (Android: a long press). When the names
    /// don't fit the pane's width (many programs, a narrow window), the plain "HD1 HD2 ..." row.
    /// ⏺ and ⚙ (Derek's polish note 1): both ordinary buttons of one size, their symbols large.
    private var programRow: some View {
        let labels = radio.programs.map { radio.programLabel($0) }
        return HStack(spacing: 8) {
            ViewThatFits(in: .horizontal) {
                programButtons(labels, named: labels.contains { !$0.isEmpty })
                programButtons(labels, named: false)
                // 1.5.2: not even those fit (8 programs): they scroll, and ⏺ and ⚙ keep their place.
                ScrollView(.horizontal, showsIndicators: false) { programButtons(labels, named: false) }
            }
            Spacer(minLength: 0)
            recordTimer
            // Build 72: ⏺ under ⏸ and ⚙ under Stop - the VFD row's two columns (header): the same
            // widths, gap and large size. (Off: no ⏺, and ⚙ stays under Start.)
            HStack(spacing: RadioPane.buttonGap) {
                recordButton
                SettingsLink {
                    Image(systemName: "gearshape")
                        .imageScale(.large)
                        .frame(width: RadioPane.wideButton)
                }
                .help("Settings")
                .accessibilityLabel("Settings")                 // 1.5.2: VoiceOver said "Gear Shape"
            }
            .controlSize(.large)
        }
        .frame(minHeight: 24)
    }

    /// The HD buttons - named = "HD2" with the name under it (a long one ends in "…").
    private func programButtons(_ labels: [String], named: Bool) -> some View {
        HStack(spacing: 6) {
            ForEach(Array(radio.programs.enumerated()), id: \.element.id) { i, p in
                Button { radio.setProgram(p.number) } label: {
                    VStack(spacing: 0) {
                        Text("HD\(p.number + 1)")
                            .font(.callout.weight(.semibold))
                        if named {
                            Text(labels[i].isEmpty ? " " : labels[i])
                                .font(.caption)
                                .lineLimit(1)
                                .truncationMode(.tail)
                        }
                    }
                    .frame(maxWidth: 110)
                    .fixedSize(horizontal: !named, vertical: false)
                }
                .buttonStyle(ProgramButtonStyle(selected: playing(p)))
                .help(labels[i].isEmpty ? "HD\(p.number + 1)" : "HD\(p.number + 1) · \(labels[i])")
                // 1.5.2: which one plays was only its colour; and the name also when it isn't shown.
                .accessibilityLabel(labels[i].isEmpty ? "HD\(p.number + 1)" : "HD\(p.number + 1), \(labels[i])")
                .accessibilityAddTraits(playing(p) ? .isSelected : [])
                .contextMenu {
                    Button("Rename…") {
                        renaming = .program(radio.freqHz, p, current: labels[i])
                    }
                }
            }
            if radio.isOn && radio.signal.analogProgram { analogButton(named: named) }
        }
    }

    private func playing(_ p: ProgramInfo) -> Bool { p.number == radio.program && !radio.analogSelected }

    /// 1.5.2: the analog here is another station than the HD: a button of its own after the HD's -
    /// "99.9 ABCD", or "99.9 analog" (two lines when theirs have two). No Rename….
    private func analogButton(named: Bool) -> some View {
        let mhz = Details.mhzText(radio.freqHz)
        let name = radio.signal.analogName
        let spoken = name.isEmpty ? "Analog station, \(mhz)" : "Analog station, \(name), \(mhz)"
        return Button { radio.selectAnalog() } label: {
            VStack(spacing: 0) {
                Text(named ? mhz : "\(mhz) \(name.isEmpty ? "analog" : name)")
                    .font(.callout.weight(.semibold))
                    .lineLimit(1)
                if named {
                    Text(name.isEmpty ? "analog" : name)
                        .font(.caption)
                        .lineLimit(1)
                        .truncationMode(.tail)
                }
            }
            .frame(maxWidth: named ? 110 : nil)
            .fixedSize(horizontal: !named, vertical: false)
        }
        .buttonStyle(ProgramButtonStyle(selected: radio.analogSelected))
        .help(name.isEmpty ? "The analog here is another station" : "The analog here is another station: \(name)")
        .accessibilityLabel(spoken)
        .accessibilityAddTraits(radio.analogSelected ? .isSelected : [])
    }

    /// 2f: ⏺ - only while the radio is on (Derek, Android: no record button on a radio that is
    /// off). Always red, so it reads as "record"; while recording a red ■ (click = stop) with the
    /// time beside it - "0:42", or "0:42 / 1:00" while only IQ records with a limit
    /// (MainActivity.updateRecordButton). The time ticks on its own (TimelineView, once a second).
    /// Build 72: the time is recordTimer, outside ⏺'s column, so the columns stay put.
    @ViewBuilder private var recordButton: some View {
        if radio.isOn {
            let recorder = radio.recorder
            // Build 68 (polish note 1: "a tad bigger"): an ordinary button like ⚙ beside it, the
            // symbol large - it was a bare symbol at text size, a dot next to ⚙'s button.
            // Build 72: as wide as ⏸ above it (RadioPane.narrowButton).
            Button { radio.toggleRecording() } label: {
                Image(systemName: recorder.recording ? "stop.fill" : "record.circle.fill")
                    .imageScale(.large)
                    .foregroundStyle(.red)
                    .frame(width: RadioPane.narrowButton)
            }
            .help(recorder.recording ? "Stop recording" : "Record")
            .accessibilityLabel(recorder.recording ? "Stop recording" : "Record")   // 1.5.2: not just "Stop"
        }
    }

    /// 2f: while recording, the time before ⏺ - "0:42", or "0:42 / 1:00" while only IQ records with
    /// a limit.
    @ViewBuilder private var recordTimer: some View {
        let recorder = radio.recorder
        if radio.isOn && recorder.recording {
            TimelineView(.periodic(from: .now, by: 1)) { _ in
                let elapsed = Recorder.clock(max(0, Radio.nowMs() - recorder.startMs) / 1000)
                let limit = recorder.iqLimit
                Text(recorder.iqOnly && limit > 0 ? "\(elapsed) / \(Recorder.clock(Int64(limit)))" : elapsed)
                    .font(.callout.monospacedDigit())
                    .foregroundStyle(.red)
                    .accessibilityLabel("Recording time \(elapsed)")
            }
        }
    }

    /// 2e-1: which favorite is playing (radio off: the station and program from last time);
    /// -1 = none (MainActivity's currentIndex).
    /// 1.5.2: none on the analog's own button (the program is 0 then, but that is HD1's favorite).
    private var currentFavorite: Int {
        radio.analogSelected ? -1 : radio.favorites.firstIndex { $0.matches(radio.freqHz, radio.program) } ?? -1
    }

    /// 2e-1: the favorites strip (MainActivity.updatePresets, the tablet's preset_scroll): one tile
    /// per favorite in a row that scrolls sideways - click = tune (frequency AND program), drag a
    /// tile onto another's place = move it there (13a), right-click = Rename… / Delete (Android's
    /// hold menu) - FavoritesStrip. No favorites yet: the hint instead.
    @ViewBuilder private var favoritesRow: some View {
        if radio.favorites.isEmpty {
            Text("No favorites yet. Click ☆ next to the station name to add one.")
                .font(.body)                                    // build 77: 13 pt, as the other lines (was 12)
                .foregroundStyle(.secondary)
        } else {
            FavoritesStrip(radio: radio, playing: currentFavorite, menu: favoriteMenu)
        }
    }

    /// Right-click on a tile: MainActivity.showPresetMenu - its title, Rename / Delete, and (with
    /// more than one favorite) the tip that the order can be changed (13a step 2: shown every time,
    /// so it can't be missed). 1.5.2: Move Left / Move Right too - without the mouse (move(+1) = one
    /// place to the right; FavoritesStrip).
    @ViewBuilder private func favoriteMenu(_ index: Int, _ f: Favorite, move: @escaping (Int) -> Void) -> some View {
        Text("\(f.freqText) · \(f.title)")
        Divider()
        Button("Rename…") { renaming = .favorite(index, f) }
        Button("Delete") { radio.removeFavorite(at: index) }
        if radio.favorites.count > 1 {
            Divider()
            Button("Move Left") { move(-1) }
                .disabled(index == 0)
            Button("Move Right") { move(+1) }
                .disabled(index == radio.favorites.count - 1)
            Text("To change the order, drag a tile.")
        }
    }

    /// Build 56: the part below the HD buttons - favorites, picture, station and song, the signal
    /// line, an error, the notice. scrolls = inside the ScrollView (the body's fallback).
    @ViewBuilder private func below(scrolls: Bool) -> some View {
        VStack(alignment: .leading, spacing: 10) {             // build 68: was 14
            favoritesRow
            picture(scrolls: scrolls)
            nowPlaying
            signalBox
            // Build 67: the HD here is another station's (Android's other_hd_notice, under the
            // signal line).
            if let other = OtherStationNotice.make(running: radio.isOn, s: radio.signal) {
                otherStation(other)
            }
            if let problem = radio.problem {
                Text(problem).foregroundStyle(.red)
            }
            if let notice = radio.notice {                      // 2e-1: Android's Toast / Snackbar
                HStack(spacing: 10) {
                    Text(notice.text)
                    if notice.undo != nil {
                        Button("Undo") { radio.undoRemove() }
                    }
                    // 2f: a saved recording - the Finder, with the file(s) selected.
                    if !notice.files.isEmpty {
                        Button("Show in Finder") {
                            NSWorkspace.shared.activateFileViewerSelecting(notice.files)
                        }
                    }
                }
                .font(.body)                                    // build 77: 13 pt, as the other lines (was 12)
            }
            if !scrolls {
                Spacer(minLength: 0)
                    .layoutPriority(-1)         // build 54: the free room goes to the picture first
            }
        }
    }

    /// 2d: the big picture - the album art, else the logo (Radio.updatePictures()), scaled to fit
    /// and centred; no picture: no room taken. Build 54: it takes the room the pane has LEFT - at
    /// most 320 tall (the tablet's now_image), less in a smaller window - so the VFD, the station,
    /// the song and the signal line fit. (Build 53's fixed 320 made the pane taller than the
    /// window: SwiftUI centred it and cut off both ends.) The Spacer below gives way first (its
    /// lower layoutPriority), or it would take the free room and squeeze the picture to 0.
    /// Build 56: its ideal height is 0, so it never decides whether the part fits (ViewThatFits);
    /// scrolls = the fallback that scrolls - there, the tablet's fixed 320.
    @ViewBuilder private func picture(scrolls: Bool) -> some View {
        if let image = radio.bigPicture {
            let shown = Image(nsImage: image)
                .resizable()
                .interpolation(.high)
                .scaledToFit()
                // (the small logo is there only while the big picture is album art)
                .accessibilityLabel(radio.smallLogo != nil ? "Album art" : "Station picture")
            if scrolls {
                shown.frame(maxWidth: .infinity).frame(height: 320)
            } else {
                shown.frame(maxWidth: .infinity, minHeight: 0, idealHeight: 0, maxHeight: 320)
            }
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
                        .accessibilityLabel("Station logo")
                }
                Text(stationName.isEmpty ? " " : stationName).font(.title.bold())
                Spacer()
                // 2e-1: the star - ★ (gold) if what you're hearing is a favorite, else ☆; a click
                // adds it or removes it (MainActivity's preset_star / togglePreset).
                let isFavorite = currentFavorite >= 0
                let starLabel = radio.analogSelected ? "Favorites: not available for the analog station yet"
                    : isFavorite ? "Remove from favorites" : "Add to favorites"
                Button { radio.toggleFavorite() } label: {
                    Text(isFavorite ? "★" : "☆")
                        .font(.title)
                        .foregroundStyle(isFavorite ? RadioPane.starOn : Color.primary)
                }
                .buttonStyle(.plain)
                .help(starLabel)
                .accessibilityLabel(starLabel)                  // 1.5.2: not "black star"
                .popover(isPresented: Binding(get: { radio.starTip }, set: { radio.starTip = $0 }), arrowEdge: .bottom) {
                    Text(Radio.starTipText).padding(12)
                        .accessibilityHidden(true)              // (announced: Radio.toggleFavorite)
                }
            }
            // 2e-3: why it's silent, under the station name (Android 9h's status hint,
            // hint_paused) - only while paused.
            if radio.paused {
                Text("⏸ Paused").foregroundStyle(.secondary).accessibilityLabel("Paused")
                // Build 75 (gap 7; Android 9h: hint_stops_in under hint_paused): how long until
                // Settings' "Stop the radio after pausing for" stops it - in whole minutes, rounded
                // up, never "0 min" (as MainActivity). Counted down once a second (TimelineView:
                // the window redraws by itself, not only when a reading comes). No line on "Never".
                if let stopsAt = radio.pauseStopsAt {
                    TimelineView(.periodic(from: .now, by: 1)) { context in
                        let minutes = max(1, Int((stopsAt.timeIntervalSince(context.date) / 60).rounded(.up)))
                        Text("The radio turns off in \(minutes) min").foregroundStyle(.secondary)
                    }
                }
            }
            // (an empty line only keeps its place - VoiceOver skips it)
            Text(programLine.isEmpty ? " " : programLine).foregroundStyle(.secondary)
                .accessibilityHidden(programLine.isEmpty)
            Text(song.title.isEmpty ? " " : song.title).font(.title3)
                .accessibilityHidden(song.title.isEmpty)
            Text(song.artist.isEmpty ? " " : song.artist).foregroundStyle(.secondary)
                .accessibilityHidden(song.artist.isEmpty)
        }
    }

    /// The ● and the signal line (SignalLine, MainActivity's updateSignal()). Build 70: a click
    /// shows or hides the signal details panel - Android's phone (MainActivity: "Tap the signal
    /// line = open/close the details"); the pointing hand and the tooltip say so. (View > Show /
    /// Hide Signal Details, ⌥⌘I, does the same - HiDefRadioApp.)
    private var signalBox: some View {
        let line = SignalLine.make(running: radio.isOn, s: radio.signal, weak: radio.weak)
        return Button { withAnimation { detailsOpen.toggle() } } label: {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                Text("●").foregroundStyle(RadioPane.color(line.tone))
                    .accessibilityHidden(true)                  // 1.5.2: the line says it in words
                // Build 77 (Derek: the smaller lines all one size): 13 pt, as the program line,
                // the artist, "⏸ Paused" and the red line - it was 12 (.callout). The digits
                // stay fixed-width, so the numbers don't jiggle as they change.
                Text(line.text).font(.body.monospacedDigit())
            }
            .contentShape(Rectangle())                          // the whole line takes the click
        }
        .buttonStyle(.plain)
        .onHover { inside in
            if inside { NSCursor.pointingHand.push() } else { NSCursor.pop() }
        }
        .help(detailsOpen ? "Click to hide the signal details (⌥⌘I)" : "Click to show the signal details (⌥⌘I)")
    }

    /// Build 67: the "other station's HD" notice (OtherStationNotice) - the signal line's amber ⚠
    /// (Android: the whole line in signal_holding), the sentence in the normal colour so it reads
    /// easily, and the action as a small button (Radio.listenToOtherStation).
    private func otherStation(_ notice: OtherStationNotice) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill")
                .foregroundStyle(RadioPane.color(.holding))
                .accessibilityLabel("Warning")
            Text(notice.text)
            Button(notice.button) { radio.listenToOtherStation() }
                .controlSize(.small)
        }
        .font(.body)                                            // build 77: 13 pt, as the lines above (was 12)
    }

    static func color(_ tone: SignalLine.Tone) -> Color {
        switch tone {
        case .off: return .secondary
        case .good: return .green
        case .holding: return .orange
        case .lost: return .red
        }
    }

    // Build 77 (gap 2 of the Android ↔ Mac comparison): the station, program and song lines
    // follow MainActivity.updateNowPlaying (M12 step 2) rule for rule. What RDS says is shown
    // when there is no HD here at all (an analog-only station, or the HD hasn't come yet) - or
    // when the analog you hear is ANOTHER station's than the HD on this frequency (the HD's name,
    // program and song aren't this one's): rdsMode. Otherwise the HD's - also while Auto plays an
    // HD station's own analog (before the blend, in a dropout). Until build 76 the Mac decided by
    // "the analog plays" alone, so it (a) named the HD's station on another station's analog,
    // (b) showed no slogan while there was no song, (c) had no song from a scrolling PS (build
    // 37), (d) showed RDS text instead of the HD program and song while Auto played the analog.

    /// The analog heard is another station's than the HD here (Signal.otherHd: RDS's PI against
    /// the HD's call sign, confirmed by the audio). (Radio.updatePictures uses the same rule.)
    private var otherAnalog: Bool {
        radio.isOn && radio.hearsOther
    }

    /// RDS's lines count: no HD station here (yet), or another station's analog.
    private var rdsMode: Bool {
        let s = radio.signal
        return radio.isOn && ((s.station.isEmpty && radio.programs.isEmpty) || otherAnalog)
    }

    /// The HD program playing - nil in rdsMode, and until the programs are known.
    private var shownProgram: ProgramInfo? {
        rdsMode ? nil : radio.programs.first { $0.number == radio.program }
    }

    /// The station: the HD's call sign; else the name RDS gives (Signal.rdsName: its call letters,
    /// or a PS that has stood still a while and never scrolls); else the frequency - "99.1 FM",
    /// "1260 AM" (build 72: while off, and until a name comes). On another station's analog: that
    /// station's RDS name, else its call letters as the HD side found them (hdSameCall), never the
    /// HD's. (Build 77: the PS now waits until it has stood still, as Android's - it was shown
    /// at once, unless seen scrolling.)
    private var stationName: String {
        let s = radio.signal
        let names = radio.isOn && radio.analogSelected ? [s.analogName]                 // 1.5.2
            : otherAnalog ? [s.rdsName, s.hdSameCall] : [s.station, s.rdsName]
        return names.first { !$0.isEmpty } ?? Details.bandText(radio.freqHz)
    }

    /// "HD1 · Top 40" - the program's name as on the HD button: yours first, else the station's,
    /// else its type (Radio.programLabel; build 68, MainActivity 9b step 3b). An RDS station:
    /// "FM · Religious talk", its program type (rdsTypeLine - RDS is on FM only), if it sends one.
    private var programLine: String {
        if rdsMode {
            let type = Details.ptyName(radio.signal.rdsPty, rbds: radio.rbds)
            return type.isEmpty ? "" : "FM · \(type)"
        }
        guard let p = shownProgram else { return "" }
        let label = radio.programLabel(p)
        return "HD\(p.number + 1)" + (label.isEmpty ? "" : " · \(label)")
    }

    /// The song: the HD program's title over its artist. No song (yet) -> the station's slogan,
    /// unless it is just the call sign again. An RDS station: what it says over RDS (rdsLine1 /
    /// rdsLine2: its tagged song, else a song scrolled through its PS, else its RadioText) - never
    /// the other station's HD slogan. (Android shows the radio-off message here; the Mac has its
    /// red line for that.)
    private var song: (title: String, artist: String) {
        let s = radio.signal
        if let p = shownProgram, !p.title.isEmpty || !p.artist.isEmpty { return (p.title, p.artist) }
        if rdsMode { return (s.rdsLine1, s.rdsLine2) }
        return (s.slogan != s.station ? s.slogan : "", "")
    }

    /// What opening the source reported, and the audio gaps (the command-line radio's "gaps").
    /// Build 72: shortened to the dongle (or the rtl_tcp server) and its tuner - "RTLSDRBlog Blog
    /// V4  ·  Rafael Micro R828D" - which fits at the least width; it was cut off at every width.
    /// The rest (librtlsdr's "opened OK", the serial number, the gain steps, the audio gaps) is in
    /// Debug Info. A report that is a problem ("No dongle open ...") shows as it is.
    private var footer: String {
        let parts = radio.sourceReport.split(separator: "\n").compactMap { piece -> String? in
            var line = String(piece).trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("librtlsdr:") || line.hasPrefix("Gain steps") { return nil }
            if line.hasPrefix("Tuner: ") { line.removeFirst("Tuner: ".count) }
            if line.hasPrefix("rtl_tcp: connected to ") { line = "rtl_tcp " + line.dropFirst("rtl_tcp: connected to ".count) }
            line = line.replacingOccurrences(of: #"\s*\((serial [^)]*|as the server reports it)\)"#, with: "",
                                             options: .regularExpression)
            return line.isEmpty ? nil : line
        }
        return parts.isEmpty ? " " : parts.joined(separator: "  ·  ")
    }
}

// ================================ the VFD row's parts (build 68) ================================

/// An HD button: the accent colour filled for the program playing, a faint fill for the others -
/// the look of Apple's bordered / prominent buttons, drawn here because those are one line tall
/// on the Mac, and a named button has two ("HD2" over "Magic").
struct ProgramButtonStyle: ButtonStyle {
    let selected: Bool

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .padding(.horizontal, 10)
            .padding(.vertical, 4)
            .foregroundStyle(selected ? Color.white : Color.primary)
            .background(RoundedRectangle(cornerRadius: 6, style: .continuous)
                .fill(selected ? Color.accentColor : Color.primary.opacity(0.08)))
            .opacity(configuration.isPressed ? 0.7 : 1)
            .contentShape(RoundedRectangle(cornerRadius: 6, style: .continuous))
    }
}

/// The VFD's popup (build 68; it replaces the station field row): type a station - 95.5 (MHz) or
/// 1260 (kHz) - and Return or Tune; one that isn't a station beeps and stays (as the field did).
/// Esc or a click elsewhere closes it. The digit that opened it (TypeToTune) comes in
/// Radio.stationEntry and is already there - with the cursor after it, not selected (or the next
/// digit would replace it).
/// Build 74 (Derek: after Return it stayed open; a click elsewhere closed it for a moment, then it
/// came back): the field wrote straight into Radio.stationEntry - which also means "open" - and a
/// text field writes its text once more when it stops being edited, as the popup closes: so it
/// opened itself again. The text is the popup's own now; stationEntry only opens it (with its first
/// character) and is set to nil to close it.
struct StationEntry: View {
    let radio: Radio
    @FocusState private var focused: Bool
    @State private var text = ""
    /// 1.5.2: the popup's own window, once it is in one (ready()).
    @State private var window: NSWindow?
    /// Build 74: why the last try wasn't a station of the region (Android's bad_frequency Toast).
    @State private var problem: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 8) {
                TextField("95.5 or 1260", text: $text)
                    .frame(width: 140)
                    .focused($focused)
                    .accessibilityLabel("FM in MHz or AM in kHz")   // (the popup is "Station frequency": ready())
                    .onSubmit(tune)                 // Return (not also a default button: it would tune twice)
                    .onChange(of: text) { problem = nil }
                Button("Tune", action: tune)
            }
            if let problem {
                Text(problem)
                    .font(.caption)
                    .foregroundStyle(.red)
                    .frame(width: 210, alignment: .leading)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(12)
        .onAppear {
            text = radio.stationEntry ?? ""         // "" - or the digit typed into the window
        }
        .background(WindowReader { found in
            guard let found, found !== window else { return }
            Task { await ready(found) }                 // (not during the view update)
        })
    }

    /// 1.5.2: the keyboard goes to the field once the popup's window is on the screen. Asked for in
    /// onAppear - before that - it was sometimes lost: the radio window kept the keyboard, and
    /// VoiceOver found nothing to type into (mostly after another window had been used).
    private func ready(_ popup: NSWindow) async {
        window = popup
        // What VoiceOver says first: "In Station frequency popover" - without a name of its own the
        // popup went by the field's gray example, "In 95.5 or 1260 popover".
        popup.setAccessibilityLabel("Station frequency")
        popup.setAccessibilityTitle("Station frequency")
        for _ in 0..<50 where !popup.isVisible {
            try? await Task.sleep(for: .milliseconds(10))
        }
        guard popup.isVisible else { return }           // (closed again already)
        popup.makeKey()
        focused = true
        // Focusing selects the whole text; put the cursor at its end instead (a moment later, once
        // the field editor has it) - in this window, never in another one's field.
        try? await Task.sleep(for: .milliseconds(50))
        if let editor = popup.firstResponder as? NSTextView {
            editor.setSelectedRange(NSRange(location: editor.string.utf16.count, length: 0))
        }
    }

    private func tune() {
        guard let hz = Radio.parseFrequency(text) else {
            NSSound.beep()
            let why = FmBand.current().badFrequencyText       // "Enter FM 87.75–107.9 MHz, or AM ..."
            problem = why
            AccessibilityNotification.Announcement(why).post()  // 1.5.2: VoiceOver reads it too
            return
        }
        radio.stationEntry = nil                    // closes the popup
        radio.tune(hz)
    }
}

/// Build 68: typing a digit or "." into the radio window opens the VFD's popup with it, so you can
/// just type "95.5" and Return - as Finder lets you type a name to get to a file. Only the radio
/// window (not Settings or the other windows), only when no text field there has the typing, no
/// sheet is open, and without ⌘ / ⌃ / ⌥ (those are the menus' keys). One AppKit key watcher for
/// the app (NSEvent's local monitor): SwiftUI's own key handling needs the keyboard focus, which
/// nothing in the radio window keeps.
@MainActor
enum TypeToTune {
    /// The radio window (WindowReader, RadioWindow) - the only one this watches.
    static weak var window: NSWindow?
    private static var monitor: Any?

    static func install() {
        guard monitor == nil else { return }
        monitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { event in
            // What's needed of the event, taken here (it isn't Sendable), then decided on the main
            // thread, where AppKit calls this anyway.
            let typed = event.charactersIgnoringModifiers ?? ""
            let plain = event.modifierFlags.intersection([.command, .control, .option]).isEmpty
            let from = event.window.map { ObjectIdentifier($0) }
            let taken = MainActor.assumeIsolated { TypeToTune.opens(typed, plain: plain, from: from) }
            return taken ? nil : event                          // nil = the key is used up here
        }
    }

    private static func opens(_ typed: String, plain: Bool, from: ObjectIdentifier?) -> Bool {
        guard plain, typed.count == 1, "0123456789.".contains(typed),
              let w = window, from == ObjectIdentifier(w),
              w.attachedSheet == nil, !(w.firstResponder is NSText),
              Radio.shared.stationEntry == nil else { return false }
        Radio.shared.stationEntry = typed
        return true
    }
}

/// Build 71: the radio window follows the details panel - narrower by the panel's width when it
/// slides in (closes), wider by it when it slides out, so the radio pane keeps its width and there
/// is no empty space round it. The left edge stays put; a window that would run past the screen's
/// right edge moves left instead. Not in full screen (the screen decides the size there).
@MainActor
enum PanelResize {
    private static let log = Logger(subsystem: "io.github.derek20la.hidefradio.mac", category: "window")

    /// The radio window - TypeToTune's, else found by its title.
    private static var window: NSWindow? {
        TypeToTune.window ?? NSApp.windows.first { $0.title == "HiDef Radio" }
    }

    /// try = this call's attempt: if the window isn't at the width a moment later (something still
    /// held it - see RadioWindow), one more try.
    static func resize(open: Bool, paneWidth: CGFloat, panelWidth: CGFloat, why: String = "panel", try attempt: Int = 1) {
        guard let window else {
            log.error("PanelResize (\(why, privacy: .public)): no window")
            return
        }
        let content = window.contentRect(forFrameRect: window.frame)
        let target = open ? paneWidth + panelWidth : paneWidth
        // Build 72's check: what it sees, and the width a second later (did something put it back?).
        log.info("PanelResize (\(why, privacy: .public)): open \(open), pane \(Int(paneWidth)), panel \(Int(panelWidth)), content \(Int(content.width)) -> \(Int(target)), full screen \(window.styleMask.contains(.fullScreen))")
        limit(open: open, panelWidth: panelWidth, clamping: false)     // build 72: its largest size
        guard paneWidth > 0, !window.styleMask.contains(.fullScreen), abs(content.width - target) > 1 else { return }
        var frame = window.frameRect(forContentRect: NSRect(x: content.minX, y: content.minY,
                                                            width: target, height: content.height))
        if let screen = window.screen?.visibleFrame, frame.maxX > screen.maxX {
            frame.origin.x = max(screen.minX, screen.maxX - frame.width)
        }
        resizing = true                                         // (clamp() keeps out of the animation)
        window.setFrame(frame, display: true, animate: true)
        Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(600))
            resizing = false
            guard let w = PanelResize.window else { return }
            let now = w.contentRect(forFrameRect: w.frame).width
            log.info("PanelResize (\(why, privacy: .public)): try \(attempt), 0.6 s later content \(Int(now))")
            if abs(now - target) > 1 && attempt < 2 {
                resize(open: open, paneWidth: paneWidth, panelWidth: panelWidth, why: why, try: attempt + 1)
            }
        }
    }

    // ---- build 72: the window's largest size ----
    //
    // With the panel, macOS forgot how large the window may get (the frames in RadioWindow): the green
    // button / a double-click on the title bar zoomed it across the whole screen, the radio pane in
    // the middle of empty bands (Derek's screenshot). So it is set here - the radio pane's largest,
    // plus the panel's width while it is out; the height's 820 - and a window that got larger anyway
    // is brought back.

    /// The largest content width now.
    private static var maxWidth: CGFloat = RadioWindow.paneMaxWidth
    /// A resize of ours is animating (clamp() waits for it).
    private static var resizing = false
    private static var watching = false

    /// Sets the window's largest size for the panel in / out (open) - also from RadioWindow when the
    /// panel is dragged wider or narrower; clamping = bring the window within it now.
    static func limit(open: Bool, panelWidth: CGFloat, clamping: Bool = true) {
        maxWidth = RadioWindow.paneMaxWidth + (open ? panelWidth : 0)
        guard let window else { return }
        window.contentMaxSize = NSSize(width: maxWidth, height: RadioWindow.maxHeight)
        if !watching {
            watching = true
            // A zoom (or anything else that resizes it): checked after each resize, and at the end
            // of a drag of its edge.
            for name in [NSWindow.didResizeNotification, NSWindow.didEndLiveResizeNotification] {
                NotificationCenter.default.addObserver(forName: name, object: window, queue: .main) { _ in
                    MainActor.assumeIsolated { PanelResize.clamp() }
                }
            }
        }
        if clamping { clamp() }
    }

    /// A window larger than its largest - after a zoom - back to it, the top-left corner staying.
    /// Not during a drag of its edge (at its end), our own animation, or full screen.
    private static func clamp() {
        guard let window, !resizing, !window.inLiveResize, !window.styleMask.contains(.fullScreen) else { return }
        let content = window.contentRect(forFrameRect: window.frame)
        guard content.width > maxWidth + 1 || content.height > RadioWindow.maxHeight + 1 else { return }
        let size = NSSize(width: min(content.width, maxWidth), height: min(content.height, RadioWindow.maxHeight))
        // (AppKit's y goes up: keeping the top means moving the bottom up by what the height loses.)
        let kept = NSRect(x: content.minX, y: content.minY + (content.height - size.height),
                          width: size.width, height: size.height)
        log.info("PanelResize: \(Int(content.width)) x \(Int(content.height)) is larger than the layout - back to \(Int(size.width)) x \(Int(size.height))")
        window.setFrame(window.frameRect(forContentRect: kept), display: true, animate: false)
    }
}

/// Build 71: hands over a view's width whenever it changes (for PanelResize).
struct WidthReader: View {
    let found: (CGFloat) -> Void

    var body: some View {
        GeometryReader { geometry in
            Color.clear
                .onAppear { found(geometry.size.width) }
                .onChange(of: geometry.size.width) { _, width in found(width) }
        }
    }
}

/// Hands over the window a view is in (for TypeToTune) once it is in one.
struct WindowReader: NSViewRepresentable {
    let found: @MainActor (NSWindow?) -> Void

    func makeNSView(context: Context) -> ReaderView {
        let view = ReaderView()
        view.found = found
        return view
    }

    func updateNSView(_ view: ReaderView, context: Context) {}

    final class ReaderView: NSView {
        var found: (@MainActor (NSWindow?) -> Void)?
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            found?(window)
        }
    }
}

// ======================================= favorites (2e-1) =======================================

/// One favorite's tile - the Android app's res/layout/item_preset.xml, at its sizes:
///   ┌────────┐
///   │ [logo] │   the saved logo (LogoCache), or, if there's none yet, the call sign in big letters
///   │ KRTH   │   the title (your name / program name / call sign)
///   │101.1 HD1│  the frequency and program
///   └────────┘
/// 96 wide, 6 inside, the picture 52 tall, rounded 10; the tile you're listening to gets the
/// thick (2) coloured edge, the others a thin grey one.
/// Build 68 (Derek: the album art looked small next to the favorites in the smallest window):
/// ~20 % smaller than Android's - 80 wide, the picture 40 tall, the letters a point smaller.
struct FavoriteTile: View {
    static let width: CGFloat = 80
    let favorite: Favorite
    let logo: NSImage?
    let playing: Bool

    var body: some View {
        VStack(spacing: 0) {
            ZStack {
                if let logo {
                    Image(nsImage: logo)
                        .resizable()
                        .interpolation(.high)
                        .scaledToFit()
                } else {
                    Text(favorite.initials)                    // M12 step 2: "FM" for analog
                        .font(.system(size: 15, weight: .bold))
                        .lineLimit(1)
                        .minimumScaleFactor(0.6)                // (Android clips a long one)
                        .opacity(0.5)
                }
            }
            .frame(maxWidth: .infinity)
            .frame(height: 40)
            Text(favorite.title)
                .font(.system(size: 12, weight: .bold))
                .lineLimit(1)
                .truncationMode(.tail)
                .padding(.top, 3)
            Text(favorite.freqText)
                .font(.system(size: 11))
                .lineLimit(1)
                .opacity(0.7)
        }
        .padding(6)
        .frame(width: FavoriteTile.width)
        .background(RoundedRectangle(cornerRadius: 10).fill(Color.primary.opacity(0.04)))
        .overlay(RoundedRectangle(cornerRadius: 10)
            .strokeBorder(playing ? RadioPane.tileCurrent : RadioPane.tileEdge, lineWidth: playing ? 2 : 1))
        .contentShape(RoundedRectangle(cornerRadius: 10))      // the whole tile takes the click
    }
}

/// 1.5.2: the favorites' row, whole tiles only - as many as fit (6 at the pane's least width, 7 at
/// its largest); a tile is never cut off at the edge. Scrolling stops at a tile. More favorites
/// than fit: a slim arrow in the pane's margin on the side where there are more; a click moves the
/// row by as many tiles as are showing. All fit: no arrows, nothing to scroll.
struct FavoritesStrip<Menu: View>: View {
    let radio: Radio
    /// The favorite playing - its place in the list, -1 = none.
    let playing: Int
    /// A tile's right-click menu: its place, the favorite, and what moves it by so many places.
    @ViewBuilder let menu: (Int, Favorite, @escaping (Int) -> Void) -> Menu
    private static var gap: CGFloat { 8 }
    /// The room there is for the row (0 = not measured yet).
    @State private var room: CGFloat = 0
    /// The first tile showing - the ScrollView keeps it up to date; setting it scrolls there.
    @State private var firstKey: String?
    /// The tile Move Left / Right just moved, until it is made sure that it shows.
    @State private var movedKey: String?

    /// How many whole tiles fit.
    private var fit: Int { max(1, Int((room + Self.gap) / (FavoriteTile.width + Self.gap))) }
    /// The first tile's place when the row is scrolled all the way (0 = all fit).
    private var last: Int { room > 0 ? max(0, radio.favorites.count - fit) : 0 }
    /// The first tile showing - its place in the list.
    private var first: Int { min(last, radio.favorites.firstIndex { $0.key == firstKey } ?? 0) }

    var body: some View {
        ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: Self.gap) {
                ForEach(Array(radio.favorites.enumerated()), id: \.element.key) { i, f in
                    FavoriteTile(favorite: f, logo: radio.favoriteLogos[f.key], playing: i == playing)
                        .onTapGesture { radio.tuneFavorite(f) }
                        .help("\(f.freqText) · \(f.title)")
                        // For VoiceOver a tile is one button, "its name, 101.1 HD1" - it was three
                        // texts, and nothing said that it can be pressed or which one is playing.
                        .accessibilityElement(children: .ignore)
                        .accessibilityLabel("\(f.title), \(f.freqText)")
                        .accessibilityAddTraits(i == playing ? [.isButton, .isSelected] : .isButton)
                        .accessibilityAction { radio.tuneFavorite(f) }
                        // ... and VoiceOver's own list of actions has the two moves.
                        .accessibilityActions {
                            if i > 0 { Button("Move left") { move(i, by: -1) } }
                            if i < radio.favorites.count - 1 { Button("Move right") { move(i, by: +1) } }
                        }
                        .contextMenu { menu(i, f) { move(i, by: $0) } }
                        .draggable(f.key)
                        .dropDestination(for: String.self) { keys, _ in
                            guard let key = keys.first,
                                  let from = radio.favorites.firstIndex(where: { $0.key == key }) else { return false }
                            radio.moveFavorite(from: from, to: i)
                            return true
                        }
                }
            }
            .scrollTargetLayout()
        }
        .scrollTargetBehavior(.viewAligned)
        .scrollPosition(id: $firstKey, anchor: .leading)       // (without the anchor: only until it can be seen)
        // Exactly the whole tiles; the room left over stays at the right.
        .frame(width: last > 0 ? CGFloat(fit) * (FavoriteTile.width + Self.gap) - Self.gap : nil)
        .overlay(alignment: .leading) {
            if first > 0 { arrow("chevron.compact.left", "Previous favorites", by: -fit).offset(x: -RadioPane.margin) }
        }
        .overlay(alignment: .trailing) {
            if first < last { arrow("chevron.compact.right", "More favorites", by: fit).offset(x: RadioPane.margin) }
        }
        // (minWidth 0: a pane that gets narrower is measured as such, not as wide as the tiles were.)
        .frame(minWidth: 0, maxWidth: .infinity, alignment: .leading)
        .background(WidthReader { width in
            let opening = room == 0
            room = width
            if opening { show(playing) }
        })
        // When you switch to another favorite, make sure its tile can be seen - but only then, so
        // you can still scroll freely (MainActivity's scrolledToIndex).
        .onChange(of: playing >= 0 ? radio.favorites[playing].key : nil) { _, key in
            if key != nil { withAnimation { show(playing) } }
        }
        .onChange(of: radio.favorites.map(\.key)) { old, new in
            // The first tile showing was deleted, or the order changed: the one now in its place is
            // the first, so the row stays where it is.
            if let key = firstKey, !new.isEmpty, let place = old.firstIndex(of: key),
               !new.contains(key) || old.count == new.count {
                firstKey = new[min(place, last)]
            }
            if let key = movedKey, let place = new.firstIndex(of: key) {
                withAnimation { show(place) }
            }
            movedKey = nil
        }
    }

    /// Move Left / Move Right: one place on, still in sight; VoiceOver says where it is now.
    private func move(_ i: Int, by places: Int) {
        let to = i + places
        guard radio.favorites.indices.contains(i), radio.favorites.indices.contains(to) else { return }
        movedKey = radio.favorites[i].key
        radio.moveFavorite(from: i, to: to)
        AccessibilityNotification.Announcement("Moved, now \(to + 1) of \(radio.favorites.count)").post()
    }

    /// Scrolls just far enough that the tile shows - as the first or the last one; not at all if it
    /// shows already.
    private func show(_ i: Int) {
        guard i >= 0, last > 0 else { return }
        if i < first {
            firstKey = radio.favorites[i].key
        } else if i >= first + fit {
            firstKey = radio.favorites[i - fit + 1].key
        }
    }

    /// An arrow: as wide as the margin, as tall as a tile.
    private func arrow(_ symbol: String, _ name: String, by tiles: Int) -> some View {
        Button {
            withAnimation { firstKey = radio.favorites[max(0, min(last, first + tiles))].key }
        } label: {
            Image(systemName: symbol)
                .font(.system(size: 22))
                .foregroundStyle(.secondary)
                .frame(width: RadioPane.margin)
                .frame(maxHeight: .infinity)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(name)
        .accessibilityLabel(name)
    }
}

/// What the rename sheet is for - a favorite (2e-1), or since build 68 a program (Android's long
/// press on an HD button) - with the sheet's texts.
struct RenameRequest: Identifiable {
    enum Target {
        case favorite(index: Int)                     // its place in the list
        case program(freqHz: Int, number: Int)        // the station it was opened for, 0 = HD1
    }
    let target: Target
    let id: String
    let title: String           // "Rename 101.1 HD2"
    let message: String         // what the name is for
    let current: String         // the name now - in the field, to type over
    let placeholder: String     // shown while the field is empty (the station's own name)

    /// MainActivity.showPresetRenameDialog.
    static func favorite(_ index: Int, _ f: Favorite) -> RenameRequest {
        RenameRequest(target: .favorite(index: index), id: "favorite-" + f.key, title: "Rename \(f.freqText)",
                      message: "Your name for this favorite. Leave it empty to use the station's name.",
                      current: f.title, placeholder: f.station.isEmpty ? f.freqText : f.station)
    }

    /// MainActivity.showRenameDialog (3b): "Rename 95.5 HD2" (AM: "Rename 1260 HD1"), strings.xml
    /// rename_message, the name shown now in the field, "HD2" as the placeholder.
    static func program(_ freqHz: Int, _ p: ProgramInfo, current: String) -> RenameRequest {
        let where_ = freqHz < Radio.amBelowHz ? "\(freqHz / 1000)" : Details.mhzText(freqHz)
        return RenameRequest(target: .program(freqHz: freqHz, number: p.number), id: "program-\(freqHz)-\(p.number)",
                             title: "Rename \(where_) HD\(p.number + 1)",
                             message: "Your name for this program. Leave it empty to use the station's name.",
                             current: current, placeholder: "HD\(p.number + 1)")
    }
}

/// Rename… - one sheet for a favorite and a program (Android: two dialogs, the same buttons): the
/// title, the explanation, a field with the name in it (at most 24 characters, MAX_NAME_LENGTH),
/// and Station name (= no name of your own) / Cancel / Save.
/// done(nil) = cancelled; done("") = the station's name again; done(name) = your name.
struct RenameSheet: View {
    let request: RenameRequest
    let done: (String?) -> Void
    @State private var text: String

    init(request: RenameRequest, done: @escaping (String?) -> Void) {
        self.request = request
        self.done = done
        _text = State(initialValue: request.current)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(request.title).font(.headline)
            Text(request.message)
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            TextField(request.placeholder, text: $text)
                .accessibilityLabel("Name")
                .onSubmit { done(text) }
                .onChange(of: text) { _, t in
                    if t.count > ProgramNames.maxLength { text = String(t.prefix(ProgramNames.maxLength)) }
                }
            HStack {
                Button("Station name") { done("") }
                Spacer()
                Button("Cancel", role: .cancel) { done(nil) }
                    .keyboardShortcut(.cancelAction)
                Button("Save") { done(text) }
                    .keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        .frame(width: 380)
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
                Text("Signal details").font(.headline).accessibilityAddTraits(.isHeader)
                Grid(alignment: .topLeading, horizontalSpacing: 16, verticalSpacing: 4) {
                    ForEach(rows.indices, id: \.self) { i in
                        GridRow {
                            Text(rows[i].name)
                                .foregroundStyle(.secondary)
                                .accessibilityHidden(true)      // (read with its value)
                            Text(rows[i].value)
                                .accessibilityLabel("\(rows[i].name), \(rows[i].value)")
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
