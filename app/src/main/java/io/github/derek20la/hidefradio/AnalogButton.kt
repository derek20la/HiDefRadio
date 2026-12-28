package io.github.derek20la.hidefradio

/**
 * 1.5.2: the analog's own button. The analog and the HD on one frequency can be two different
 * stations; then the analog gets a button after HD1, HD2 ... (engine: mismatch.hpp). This file
 * is what the button does to a screen reader: ONE announcement when it appears, once per tune,
 * and one when it goes by itself while you were listening to it. Plain logic, no Android in it
 * (the Mac's is AnalogButton.swift, line for line).
 */
class AnalogNews {
    enum class Event { APPEARED, GONE }

    private var hz = 0
    private var tunedMs = 0L
    private var told = false                    // the announcement of this tune is made
    private var wasSelected = false

    /** With every reading of the signal while the radio plays - outside Auto too, or a change of the setting isn't seen. */
    fun update(freqHz: Int, s: Signal): Event? = update(freqHz, s.tunedMs, s.auto, s.analogProgram, s.analogSelected)

    fun update(freqHz: Int, tunedMs: Long, auto: Boolean, button: Boolean, selected: Boolean): Event? {
        if (freqHz != hz || tunedMs < this.tunedMs) {               // another tune: nothing told yet
            told = false
            wasSelected = false
        }
        hz = freqHz
        this.tunedMs = tunedMs
        // (Leaving Auto takes the button away too, but that was you, in Settings.)
        val gone = wasSelected && !button && auto
        wasSelected = selected
        if (gone) return Event.GONE
        if (!button || told) return null
        told = true
        return Event.APPEARED
    }
}
