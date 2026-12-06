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
    /// 2e-1: the favorite being renamed (the rename sheet shows while this is set).
    @State private var renaming: RenameRequest?

    // 2e-1: the Android app's colours (colors.xml): the ★ of a favorite, a tile's edge, and the
    // thick edge of the tile you're listening to.
    // (fileprivate: FavoriteTile, below, uses the two edges)
    fileprivate static let starOn = Color(red: 1.0, green: 0xC1 / 255.0, blue: 0x07 / 255.0)              // #FFC107
    fileprivate static let tileEdge = Color(white: 0x80 / 255.0).opacity(0x55 / 255.0)                     // #55808080
    fileprivate static let tileCurrent = Color(red: 0x4D / 255.0, green: 0xF5 / 255.0, blue: 0xD2 / 255.0) // #4DF5D2

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            header
            stationField
            programRow
            favoritesRow
            picture
            nowPlaying
            signalBox
            if let problem = radio.problem {
                Text(problem).foregroundStyle(.red)
            }
            if let notice = radio.notice {                      // 2e-1: Android's Toast / Snackbar
                HStack(spacing: 10) {
                    Text(notice.text)
                    if notice.undo != nil {
                        Button("Undo") { radio.undoRemove() }
                    }
                }
                .font(.callout)
            }
            Spacer(minLength: 0)
                .layoutPriority(-1)             // build 54: the free room goes to the picture first
            Text(footer)
                .font(.caption)
                .foregroundStyle(.tertiary)
                .lineLimit(1)
        }
        .padding(20)
        .sheet(item: $renaming) { request in                    // 2e-1: Rename…
            RenameFavoriteSheet(request: request) { name in
                if let name { radio.renameFavorite(at: request.index, to: name) }
                renaming = nil
            }
        }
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

    /// 2e-1: which favorite is playing (radio off: the station and program from last time);
    /// -1 = none (MainActivity's currentIndex).
    private var currentFavorite: Int {
        radio.favorites.firstIndex { $0.matches(radio.freqHz, radio.program) } ?? -1
    }

    /// 2e-1: the favorites strip (MainActivity.updatePresets, the tablet's preset_scroll): one tile
    /// per favorite in a row that scrolls sideways - click = tune (frequency AND program), drag a
    /// tile onto another's place = move it there (13a), right-click = Rename… / Delete (Android's
    /// hold menu). No favorites yet: the hint instead.
    @ViewBuilder private var favoritesRow: some View {
        if radio.favorites.isEmpty {
            Text("No favorites yet. Click ☆ next to the station name to add one.")
                .font(.callout)
                .foregroundStyle(.secondary)
        } else {
            let playing = currentFavorite
            ScrollViewReader { scroller in
                ScrollView(.horizontal, showsIndicators: false) {
                    HStack(spacing: 8) {
                        ForEach(Array(radio.favorites.enumerated()), id: \.element.key) { i, f in
                            FavoriteTile(favorite: f, logo: radio.favoriteLogos[f.key], playing: i == playing)
                                .id(f.key)
                                .onTapGesture { radio.tuneFavorite(f) }
                                .help("\(f.freqText) · \(f.title)")
                                .contextMenu { favoriteMenu(i, f) }
                                .draggable(f.key)
                                .dropDestination(for: String.self) { keys, _ in
                                    guard let key = keys.first,
                                          let from = radio.favorites.firstIndex(where: { $0.key == key }) else { return false }
                                    radio.moveFavorite(from: from, to: i)
                                    return true
                                }
                        }
                    }
                    .padding(2)                                 // room for the playing tile's 2 pt edge
                }
                // When you switch to another favorite, make sure its tile can be seen - but only
                // then, so you can still scroll freely (MainActivity's scrolledToIndex).
                .onChange(of: playing >= 0 ? radio.favorites[playing].key : nil) { _, key in
                    if let key { withAnimation { scroller.scrollTo(key, anchor: .center) } }
                }
                .onAppear {
                    if playing >= 0 { scroller.scrollTo(radio.favorites[playing].key, anchor: .center) }
                }
            }
        }
    }

    /// Right-click on a tile: MainActivity.showPresetMenu - its title, Rename / Delete, and (with
    /// more than one favorite) the tip that the order can be changed (13a step 2: shown every time,
    /// so it can't be missed).
    @ViewBuilder private func favoriteMenu(_ index: Int, _ f: Favorite) -> some View {
        Text("\(f.freqText) · \(f.title)")
        Divider()
        Button("Rename…") { renaming = RenameRequest(index: index, favorite: f) }
        Button("Delete") { radio.removeFavorite(at: index) }
        if radio.favorites.count > 1 {
            Divider()
            Text("To change the order, drag a tile.")
        }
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
                Spacer()
                // 2e-1: the star - ★ (gold) if what you're hearing is a favorite, else ☆; a click
                // adds it or removes it (MainActivity's preset_star / togglePreset).
                let isFavorite = currentFavorite >= 0
                Button { radio.toggleFavorite() } label: {
                    Text(isFavorite ? "★" : "☆")
                        .font(.title)
                        .foregroundStyle(isFavorite ? RadioPane.starOn : Color.primary)
                }
                .buttonStyle(.plain)
                .help(isFavorite ? "Remove from favorites" : "Add to favorites")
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

// ======================================= favorites (2e-1) =======================================

/// One favorite's tile - the Android app's res/layout/item_preset.xml, at its sizes:
///   ┌────────┐
///   │ [logo] │   the saved logo (LogoCache), or, if there's none yet, the call sign in big letters
///   │ KRTH   │   the title (your name / program name / call sign)
///   │101.1 HD1│  the frequency and program
///   └────────┘
/// 96 wide, 6 inside, the picture 52 tall, rounded 10; the tile you're listening to gets the
/// thick (2) coloured edge, the others a thin grey one.
struct FavoriteTile: View {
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
                        .font(.system(size: 18, weight: .bold))
                        .lineLimit(1)
                        .minimumScaleFactor(0.6)                // (Android clips a long one)
                        .opacity(0.5)
                }
            }
            .frame(maxWidth: .infinity)
            .frame(height: 52)
            Text(favorite.title)
                .font(.system(size: 13, weight: .bold))
                .lineLimit(1)
                .truncationMode(.tail)
                .padding(.top, 4)
            Text(favorite.freqText)
                .font(.system(size: 12))
                .lineLimit(1)
                .opacity(0.7)
        }
        .padding(6)
        .frame(width: 96)
        .background(RoundedRectangle(cornerRadius: 10).fill(Color.primary.opacity(0.04)))
        .overlay(RoundedRectangle(cornerRadius: 10)
            .strokeBorder(playing ? RadioPane.tileCurrent : RadioPane.tileEdge, lineWidth: playing ? 2 : 1))
        .contentShape(RoundedRectangle(cornerRadius: 10))      // the whole tile takes the click
    }
}

/// Which favorite the rename sheet is for: its place in the list, and the favorite itself.
struct RenameRequest: Identifiable {
    let index: Int
    let favorite: Favorite
    var id: String { favorite.key }
}

/// Rename… - MainActivity.showPresetRenameDialog: "Rename 101.1 HD2", the explanation, a field
/// with the tile's name in it (at most 24 characters, MAX_NAME_LENGTH; the call sign as its
/// placeholder), and Station name (= no name of your own) / Cancel / Save.
/// done(nil) = cancelled; done("") = the station's name again; done(name) = your name.
struct RenameFavoriteSheet: View {
    let request: RenameRequest
    let done: (String?) -> Void
    @State private var text: String

    private static let maxNameLength = 24                      // MainActivity.MAX_NAME_LENGTH

    init(request: RenameRequest, done: @escaping (String?) -> Void) {
        self.request = request
        self.done = done
        _text = State(initialValue: request.favorite.title)
    }

    var body: some View {
        let f = request.favorite
        VStack(alignment: .leading, spacing: 12) {
            Text("Rename \(f.freqText)").font(.headline)
            Text("Your name for this favorite. Leave it empty to use the station's name.")
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            TextField(f.station.isEmpty ? f.freqText : f.station, text: $text)
                .onSubmit { done(text) }
                .onChange(of: text) { _, t in
                    if t.count > RenameFavoriteSheet.maxNameLength { text = String(t.prefix(RenameFavoriteSheet.maxNameLength)) }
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
