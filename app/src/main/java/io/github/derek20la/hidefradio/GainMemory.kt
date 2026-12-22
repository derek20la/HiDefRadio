package io.github.derek20la.hidefradio

import android.content.Context

/**
 * Remembered auto-gain record (version 2) for a single frequency.
 *
 * All gain and RF level fields are stored as integers in tenths of a dB
 * (e.g. 297 = 29.7 dB, -142 = -14.2 dBFS), matching core/src/gainrecord.hpp.
 * [knee] and [snr] (when [hasHd] is false) use [NONE] (-10000) when absent.
 */
data class GainRecord(
    val gain: Int,
    val car: Int,
    val rms: Int,
    val snr: Int,
    val clipHi: Int,
    val knee: Int,
    val hasHd: Boolean,
) {
    /** Serializes as 8 ints in gainrecord::Record order, with version 2 first. */
    fun toInts(): IntArray = intArrayOf(
        VERSION,
        gain,
        car,
        rms,
        snr,
        clipHi,
        knee,
        if (hasHd) 1 else 0,
    )

    companion object {
        const val VERSION = 2
        const val NONE = -10000
        const val FIELD_COUNT = 8

        /** Reconstructs a version-2 [GainRecord] from 8 ints, or null if malformed / wrong version. */
        fun fromInts(ints: IntArray): GainRecord? {
            if (ints.size != FIELD_COUNT) return null
            if (ints[0] != VERSION) return null
            val hd = ints[7]
            if (hd != 0 && hd != 1) return null
            return GainRecord(
                gain = ints[1],
                car = ints[2],
                rms = ints[3],
                snr = ints[4],
                clipHi = ints[5],
                knee = ints[6],
                hasHd = hd == 1,
            )
        }
    }
}

/**
 * Per-frequency remembered auto-gain records (version 2, SharedPreferences "gain_records").
 *
 * When a tune stays stable and unclipped in Auto mode for 20 s, the native engine produces a
 * full [GainRecord] (gain, 20 s mean carrier/RMS/SNR, dynamic clip ceiling, carrier knee, and
 * HD flag) and the app stores it under the station's frequency in Hz as 8 semicolon-separated
 * integers. On the next Auto tune to that frequency, stage 1 runs a 2-burst fast verify against
 * the record and skips the full scan if the RF levels, linearity, and HD presence still match;
 * otherwise it rejects the record and runs a fresh full scan.
 *
 * Legacy version-1 files ("gain_memory" and "gain_quality") are never read or counted; entries
 * in them are cleaned up as frequencies are saved, forgotten, or cleared.
 */
object GainMemory {
    private const val PREFS = "gain_records"
    private const val OLD_PREFS_MEMORY = "gain_memory"
    private const val OLD_PREFS_QUALITY = "gain_quality"

    private fun encode(record: GainRecord): String =
        record.toInts().joinToString(";")

    private fun decode(raw: String?): GainRecord? {
        if (raw.isNullOrEmpty()) return null
        val parts = raw.split(';')
        if (parts.size != GainRecord.FIELD_COUNT) return null
        val ints = IntArray(GainRecord.FIELD_COUNT)
        for (i in parts.indices) {
            val v = parts[i].toIntOrNull() ?: return null
            ints[i] = v
        }
        return GainRecord.fromInts(ints)
    }

    private fun removeLegacy(context: Context, key: String) {
        val oldMem = context.getSharedPreferences(OLD_PREFS_MEMORY, Context.MODE_PRIVATE)
        if (oldMem.contains(key)) oldMem.edit().remove(key).apply()
        val oldQual = context.getSharedPreferences(OLD_PREFS_QUALITY, Context.MODE_PRIVATE)
        if (oldQual.contains(key)) oldQual.edit().remove(key).apply()
    }

    /** Returns the version-2 remembered record for [freqHz], or null if absent or malformed. */
    fun get(context: Context, freqHz: Int): GainRecord? {
        val key = freqHz.toString()
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val raw = try {
            prefs.getString(key, null)
        } catch (_: ClassCastException) {
            null
        }
        return decode(raw)
    }

    /**
     * Stores [record] for [freqHz] (writing only if different) and removes any legacy v1 entry
     * for [freqHz]. Returns true if a write occurred.
     */
    fun set(context: Context, freqHz: Int, record: GainRecord): Boolean {
        val key = freqHz.toString()
        removeLegacy(context, key)
        val encoded = encode(record)
        val prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
        val existing = try {
            prefs.getString(key, null)
        } catch (_: ClassCastException) {
            null
        }
        if (existing == encoded) return false
        prefs.edit().putString(key, encoded).apply()
        return true
    }

    /** Forgets [freqHz]'s remembered record (and any legacy v1 entries) so Auto scans afresh. */
    fun forget(context: Context, freqHz: Int) {
        val key = freqHz.toString()
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().remove(key).apply()
        removeLegacy(context, key)
    }

    /** Number of frequencies with a valid version-2 remembered record (legacy v1 is not counted). */
    fun count(context: Context): Int {
        val all = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).all
        var n = 0
        for (value in all.values) {
            if (decode(value as? String) != null) n++
        }
        return n
    }

    /** Forgets all remembered records and empties both legacy v1 preference files. */
    fun clear(context: Context) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().clear().apply()
        context.getSharedPreferences(OLD_PREFS_MEMORY, Context.MODE_PRIVATE).edit().clear().apply()
        context.getSharedPreferences(OLD_PREFS_QUALITY, Context.MODE_PRIVATE).edit().clear().apply()
    }
}
