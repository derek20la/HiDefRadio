package io.github.derek20la.hidefradio

/**
 * macOS port, step 2a-2 (build 46): what the engine's gain watchdog did this second, and what the
 * details screen shows about it - hidef_watch_gain()'s answer (hidef_gain_watch in
 * core/include/hidef/engine.h, which explains each value), handed over by
 * RadioEngine.watchGainNative() as a DoubleArray: jni.cpp fills it in this order. A double
 * carries every int, float and millisecond time exactly. Gains in tenths of a dB; -1 = none.
 *
 * Until build 46 the watchdog was Kotlin (GainKeeper.kt) and RadioService / MainActivity read the keeper's state directly; now the engine
 * runs it (Android and the Mac share it) and this is the state it reports.
 */
class GainWatch(v: DoubleArray) {
    /** OFF / RESTARTED / STEADY / CHANGED (below). */
    val action = v[0].toInt()

    // ---- CHANGED: what changed and why (the "Gain watchdog: ..." log line) ----
    val fromTenths = v[1].toInt()
    val toTenths = v[2].toInt()
    /** WHY_RULES / WHY_TRYING / WHY_WALKING / WHY_BER (below). */
    val why = v[3].toInt()

    // ---- the readings it used: exactly what Signal.parse() used to give RadioService ----
    val peakDbfs = v[4].toFloat()
    val merLower = v[5].toFloat()
    val merUpper = v[6].toFloat()
    val ber = v[7].toFloat()

    // ---- what may be remembered (GainMemory stays in the app) ----
    /** This gain has worked a while: GainMemory.set(freqHz, record) - comes once per record. */
    val remember = v[8] != 0.0
    val freqHz = v[9].toInt()
    /** The record to store (1.5.2), or null without [remember]. */
    val record = if (remember) GainRecord.fromInts(IntArray(GainRecord.FIELD_COUNT) { v[20 + it].toInt() }) else null

    // ---- the watchdog's state on this station: MainActivity's "Watchdog" row ----
    val downs = v[10].toInt()
    val ups = v[11].toInt()
    val lastFromTenths = v[12].toInt()   // the last change that stayed (-1 = none) ...
    val lastToTenths = v[13].toInt()
    val lastAtMs = v[14].toLong()        // ... and when (SystemClock.elapsedRealtime())
    val tries = v[15].toInt()            // MER tries (FM) / BER tries (AM) ...
    val kept = v[16].toInt()             // ... and how many were kept
    val tryingToTenths = v[17].toInt()   // a try runs now: the gain being tried (-1 = none)
    val walking = v[18] != 0.0           // ... and it is rule 4's walk (no HD sync)
    val berTrying = v[19] != 0.0         // ... or the AM BER try

    companion object {
        // action (engine.h: HIDEF_WATCH_...)
        const val OFF = 0            // not watching (gain set by hand, not streaming): started over
        const val RESTARTED = 1      // a new tune: started over, watching from the next second
        const val STEADY = 2         // watched, the gain stays
        const val CHANGED = 3        // the gain was changed (already set)

        // why (engine.h: HIDEF_WHY_...)
        const val WHY_RULES = 0      // the peak rules, or a try that ended
        const val WHY_TRYING = 1     // a MER try starts
        const val WHY_WALKING = 2    // no HD sync: walking down (rule 4)
        const val WHY_BER = 3        // AM, high BER: trying lower
    }
}
