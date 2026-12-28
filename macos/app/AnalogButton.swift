// AnalogButton.swift - 1.5.2: the analog's own button, for a screen reader (Android's AnalogButton.kt,
// line for line).
//
// The analog and the HD on one frequency can be two different stations; then the analog gets a button
// after HD1, HD2 ... (engine: mismatch.hpp; RadioView.programButtons). VoiceOver is told ONCE per tune
// when it appears, and when it goes by itself while you were listening to it.

struct AnalogNews {
    enum Event { case appeared, gone }

    private var hz = 0
    private var tunedMs = 0
    private var told = false                    // the announcement of this tune is made
    private var wasSelected = false

    /// With every reading of the signal, while the radio plays.
    mutating func update(freqHz: Int, tunedMs ms: Int, auto: Bool, button: Bool, selected: Bool) -> Event? {
        if freqHz != hz || ms < tunedMs {                       // another tune: nothing told yet
            told = false
            wasSelected = false
        }
        hz = freqHz
        tunedMs = ms
        // (Leaving Auto takes the button away too, but that was you, in Settings.)
        let gone = wasSelected && !button && auto
        wasSelected = selected
        if gone { return .gone }
        if !button || told { return nil }
        told = true
        return .appeared
    }
}
