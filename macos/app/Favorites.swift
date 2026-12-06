// Favorites.swift - your list of favorites, saved (macOS port, step 2e-1): the Android app's
// Presets.kt, line for line, its notes carried over.
//
// Saved in the app's settings (UserDefaults, key Prefs.favorites) as the very text
// Favorite.encodeList() makes - Android's SharedPreferences "presets" / "list" hold the same - so
// a list exported from the phone reads the same here (Import, 2e-2).
//
// Called on the main thread (Radio), like Android's from MainActivity.

import Foundation

/// Milestone 9e step 1: your list of favorites. The order of the list = the order of the tiles
/// on screen (13a: change it by dragging a tile).
///
/// Every function reads the list, changes it and saves it again - the list is
/// tiny, so that's quick and keeps things simple.
enum Favorites {
    static func load() -> [Favorite] {
        Favorite.decodeList(UserDefaults.standard.string(forKey: Prefs.favorites) ?? "")
    }

    private static func store(_ list: [Favorite]) {
        UserDefaults.standard.set(Favorite.encodeList(list), forKey: Prefs.favorites)
    }

    /// Build 22: puts a whole list in place of yours (Import favorites -> "Replace my list").
    static func replaceAll(_ list: [Favorite]) { store(list) }

    /// Build 22: adds the favorites you don't have yet; returns how many were added.
    @discardableResult
    static func addNew(_ list: [Favorite]) -> Int {
        let current = load()
        let merged = Favorite.merge(current, list)
        if merged.count != current.count { store(merged) }
        return merged.count - current.count
    }

    /// Where freqHz + program is in the list, or -1 if it isn't a favorite.
    static func indexOf(_ freqHz: Int, _ program: Int) -> Int {
        load().firstIndex { $0.matches(freqHz, program) } ?? -1
    }

    /// Adds a favorite at `index` (default: at the end). Replaces an old one for the same station + program.
    static func add(_ favorite: Favorite, at index: Int = -1) {
        var list = load().filter { !$0.matches(favorite.freqHz, favorite.program) }
        if (0...list.count).contains(index) { list.insert(favorite, at: index) } else { list.append(favorite) }
        store(list)
    }

    static func remove(_ index: Int) {
        var list = load()
        guard list.indices.contains(index) else { return }
        list.remove(at: index)
        store(list)
    }

    /// Your name for a favorite ("" = back to the automatic name).
    static func rename(_ index: Int, _ name: String) {
        var list = load()
        guard list.indices.contains(index) else { return }
        list[index].name = name.trimmingCharacters(in: .whitespacesAndNewlines)
        store(list)
    }

    /// 13a: moves the favorite at `from` to position `to` (a tile was dragged there).
    static func moveTo(_ from: Int, _ to: Int) {
        let list = load()
        let moved = Favorite.move(list, from, to)
        if moved != list { store(moved) }
    }

    /// While we're tuned to a favorite, keep its call sign and program name up
    /// to date. (9e step 2: step 1 only filled in EMPTY names, so KYSR HD2
    /// saved early stayed "Top 40" - the program type that arrives first -
    /// instead of "TikTok Radio", the station's name that arrives later.)
    ///   label  = the program's name right now
    ///   sure   = true if label is a real name (the station's SIG name, or - on Android -
    ///            yours), false if it's just the program type ("Top 40").
    ///            A type only fills an empty label; it never replaces a name.
    /// Your own favorite name (Rename) is never touched.
    static func refresh(_ freqHz: Int, _ program: Int, station: String, label: String, sure: Bool) {
        var list = load()
        guard let i = list.firstIndex(where: { $0.matches(freqHz, program) }) else { return }
        let p = list[i]
        let newLabel: String
        if Favorite.blank(label) { newLabel = p.label }
        else if sure { newLabel = label }
        else { newLabel = Favorite.blank(p.label) ? label : p.label }
        // M12 step 2: HD info for this frequency -> it isn't an analog-only station (any more).
        var newP = p
        newP.station = Favorite.blank(station) ? p.station : station
        newP.label = newLabel
        newP.analog = false
        if newP != p {
            list[i] = newP
            store(list)
        }
    }

    /// M12 step 2: an analog-only favorite that was saved before RDS had named the station
    /// (or while it only had a scrolling PS) gets the name once RDS gives one.
    static func refreshAnalog(_ freqHz: Int, _ name: String) {
        if Favorite.blank(name) { return }
        var list = load()
        guard let i = list.firstIndex(where: { $0.analog && $0.matches(freqHz, 0) }),
              Favorite.blank(list[i].station) else { return }
        list[i].station = name
        store(list)
    }
}
