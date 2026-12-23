package io.github.derek20la.hidefradio

/**
 * The radio "engine": every function that is written in C/C++ (core/src/engine.cpp, reached through app/src/main/cpp/jni.cpp).
 *
 * Milestone 8a: these used to live inside MainActivity. They are moved here, into
 * a Kotlin `object` (a single shared instance), so that ANY part of the app can use
 * them - next step: a background Service that keeps the radio playing with the
 * screen off.
 *
 * `external` = "implemented in C/C++". JNI finds each one by its full name, e.g.
 * Kotlin RadioEngine.openDongleNative  <->  C++ Java_io_github_derek20la_hidefradio_RadioEngine_openDongleNative
 */
object RadioEngine {

    init {
        // Load libhidefradio.so (our C++ code + all the libraries) once.
        System.loadLibrary("hidefradio")
    }

    /**
     * A native method that is implemented by the 'hidefradio' native library,
     * which is packaged with this application.
     */
    external fun stringFromJNI(): String

    /** Opens the dongle in librtlsdr using Android's fd. Returns a status message. */
    external fun openDongleNative(fd: Int): String

    /** Closes the dongle in librtlsdr (call before closing the UsbDeviceConnection). */
    external fun closeDongleNative()

    /** True if librtlsdr has the dongle open. */
    external fun isDongleOpenNative(): Boolean

    /**
     * Tunes, sets gain + sample rate, starts nrsc5 and the streaming thread.
     * gainTenthsDb: 0 = 0.0 dB, 496 = 49.6 dB; negative = automatic (nrsc5-style).
     * hintTenthsDb (M10c): automatic only - the gain that worked on this
     * frequency last time (GainMemory); tried first, used if it still fits. -1 = none.
     * (Build 39, FM: it is where the quality sweep starts - doAutoGainFm in engine.cpp.)
     * hintQualityTenths (build 39a, FM): GainMemory.quality() for that gain - if it was tested,
     * one look decides whether it is still good (no search). -1 = not known.
     */
    external fun startStreamNative(freqHz: Int, gainTenthsDb: Int, hintTenthsDb: Int, hintQualityTenths: Int): String

    /** What nrsc5 has decoded so far: sync, MER/BER, station name, song... */
    external fun getStatusNative(): String

    /** Copies decoded audio into buffer (waits up to timeoutMs). Returns values copied. */
    external fun readAudioNative(buffer: ShortArray, timeoutMs: Int): Int

    /** Audio values waiting in the native ring buffer (88,200 = 1 second). */
    external fun getAudioBufferedNative(): Int

    /** Audio values thrown away because the ring buffer was full. */
    external fun getAudioDroppedNative(): Long

    /** Stops streaming and waits for the streaming thread to end. */
    external fun stopStreamNative()

    /** Total bytes received so far (2 bytes per sample). */
    external fun getStreamBytesNative(): Long

    /** True while samples are flowing. */
    external fun isStreamingNative(): Boolean

    /** Signal level of the latest block of samples (0 = nothing, ~128 = max). */
    external fun getSignalLevelNative(): Float

    // ---- Milestone 9b: programs (HD1 ... HD8) ----

    /** Play program [program] (0 = HD1 ... 7 = HD8). Fades over smoothly (9b step 3). */
    external fun setProgramNative(program: Int)

    /** The program being played (0 = HD1). Goes back to 0 on every tune. */
    external fun getProgramNative(): Int

    /**
     * The programs on the air: one line each, TAB-separated
     * (number, type, SIG name, artist, title). Use Program.parseList() on it.
     */
    external fun getProgramsNative(): String

    // ---- Milestone 9d: signal details ----

    /**
     * Signal details for the now-playing screen, as "key=value" lines
     * (synced, mode, merLower, merUpper, ber, berAvg, berMin, berMax, kbps,
     * crcErrors, gainDb, peakDbfs, syncMs, audioMs, station, slogan ...).
     * "synced" already includes the 1.5 s grace period after a sync loss.
     */
    external fun getSignalNative(): String

    // ---- Milestone 9d step 3: pictures ----

    /** Goes up whenever any logo or album art changes (or on a retune). */
    external fun getPictureGenNative(): Int

    /** The logo file (PNG/JPEG bytes) of [program] (else the station-wide one), or null. */
    external fun getLogoNative(program: Int): ByteArray?

    /** The album art that goes with [program]'s current song, or null. */
    external fun getArtNative(program: Int): ByteArray?

    // ---- Milestone 9e step 2: settings ----

    /**
     * Manual gain, changed while playing (no retune). 197 = 19.7 dB; the tuner
     * uses its nearest step. Returns the gain now set, or -1 if the dongle isn't open.
     */
    external fun setGainNative(gainTenthsDb: Int): Int

    // ---- Milestone 10c: gain watchdog (in the engine since build 46: watchGainNative) ----

    /**
     * macOS port 2a-2: the gain watchdog itself - hidef_watch_gain() (core/include/hidef/engine.h;
     * the rules: core/src/gainkeeper.hpp, the C++ port of the old GainKeeper.kt). Once a second
     * while the radio is on: takes the peak, checks, reads the signal and sets a new AUTO gain
     * itself (live, no gap). Engine thread only. nowMs = SystemClock.elapsedRealtime().
     * The answer as GainWatch reads it (jni.cpp: the order).
     */
    external fun watchGainNative(nowMs: Long): DoubleArray

    // ---- 1.5.2 (build 89): the gain log next to a recording (Recorder.kt, engine.h) ----

    /** A steady millisecond clock (the engine's): read when a recording starts. */
    external fun clockMsNative(): Long

    /** The gain log's first lines: [what] = "Audio" / "IQ" / "Audio and IQ"; [program] 0 = HD1. */
    external fun gainLogHeaderNative(freqHz: Int, station: String, program: Int, what: String): String

    /** The gain changes since the last call as the log's lines, timed from [startMs]; null = none. */
    external fun gainLogTakeNative(startMs: Long): String?

    /** The loudest peak (dBFS) since the last call, then starts over. -99 = no samples. */
    external fun takePeakMaxNative(): Float

    /** The gain steps this dongle's tuner has, in tenths of a dB, low to high. */
    external fun getGainStepsNative(): IntArray

    /**
     * The watchdog moves the AUTO gain (it stays "auto"). Live, no gap.
     * Engine thread only. Returns the gain now set, or -1.
     */
    external fun setAutoGainNative(gainTenthsDb: Int): Int

    // ---- Milestone 11 (11a): analog FM ----

    /**
     * Which audio to play: 0 = digital only (HD, as before), 1 = analog only
     * (our own FM demodulator, mono), 2 = auto (11d: the blend - analog at once,
     * HD1 when it's good and aligned). Works live, faded in. Engine thread.
     */
    external fun setAudioSourceNative(source: Int)

    /**
     * 11d: in Auto, if the HD signal never lines up with the analog (it's another
     * station's HD): true = play the HD anyway, false = stay on the analog.
     */
    external fun setBlendUnmatchedNative(playHd: Boolean)

    /**
     * 11b: the "FM stereo" setting - 0 = auto (stereo when the station sends a
     * pilot, blended to mono as the signal gets noisy, like a car radio - the
     * default), 1 = always mono (skips the L-R work), 2 = always stereo (never
     * blended). Works live. Any thread. 11b step 2: Settings -> "FM stereo".
     */
    external fun setStereoModeNative(mode: Int)

    /**
     * 11b step 2: FM de-emphasis in microseconds - 75 (the Americas, the default)
     * or 50 (the rest of the world). Follows Settings -> Band (region). Works live. Any thread.
     */
    external fun setDeemphasisNative(us: Int)

    /**
     * P3 audio: also decode the AM HD enhanced layer (P3) of a station in full
     * digital bandwidth. On in every build from 1.5.1. Takes effect at the next tune.
     */
    external fun setEnhancedAudioNative(on: Boolean)

    /**
     * Build 19 (the native side is build 18): the analog AM audio bandwidth, 2,000 .. 10,000 Hz
     * (default 5,000), from Settings -> AM audio bandwidth. Works live. Any thread.
     */
    external fun setAmBandwidthNative(hz: Int)

    /**
     * Build 21: NRSC-1 de-emphasis on analog AM - on (the default) takes out the treble boost US
     * AM stations add before transmission, off plays the audio flat. From Settings ->
     * AM de-emphasis. Works live. Any thread. HD audio is never touched.
     */
    external fun setAmDeemphasisNative(on: Boolean)

    /**
     * 1.2: open an rtl_tcp server on the network as the radio's source, instead of a USB dongle
     * (openDongleNative). Blocks for up to ~8 s if the server doesn't answer - call it on the
     * engine thread. Returns the report for the debug text, or why it failed ("rtl_tcp: can't
     * connect to …"); isDongleOpenNative() then says whether it worked. closeDongleNative()
     * closes it, like the dongle.
     */
    external fun openTcpNative(host: String, port: Int, turn: Int): String

    /**
     * 1.5.2: every openTcpNative() asked for until now gives up at once, also one still in line on
     * the engine thread. Returns the turn for the next openTcpNative(). Any thread.
     */
    external fun cancelOpenNative(): Int

    /**
     * 13b: the call letters licensed on the frequency about to be tuned, from the
     * built-in FCC list (Stations.callsOn): "KHYL KWYE KRTH", separated by spaces.
     * [known] = false: there is no list for this frequency (AM, another region,
     * list unreadable) - the native code then works as it did before the list.
     * Used for the call letters of "1xxx" RDS codes and for the "is the HD the
     * same station?" check. Call it BEFORE startStreamNative. Any thread.
     */
    external fun setChannelCallsNative(calls: String, known: Boolean)

    /**
     * Build 10: what the app remembers about the HD station on the frequency about to be
     * tuned - the owner written into its saved logo's file name (LogoCache.owner): the HD
     * station's name as stored ("KDSC") and its own RDS code (0x19C2; -1 = not known).
     * "" and -1 = nothing remembered. With it the native code knows from the first second
     * that a different RDS code on this frequency is ANOTHER station's analog (91X on
     * KDSC's 91.1). Call it BEFORE startStreamNative, like setChannelCallsNative. Any thread.
     */
    external fun setHdOwnerNative(name: String, pi: Int)

    /**
     * 11c: one alignment measurement (analog vs HD1 time offset and loudness)
     * if it's time and there is enough audio - see aligner.hpp. Takes 10-40 ms
     * -> engine thread only. Returns 0 = nothing measured, 1 = a result was
     * accepted, 2 = no match. The results come back through getSignalNative()
     * (Signal.alignState etc.) and Logcat ("Alignment: ...").
     */
    external fun measureAlignmentNative(): Int

    /**
     * Build 12: the speed test - "how much work is one second of radio on this phone?".
     * Records 10 s of the station being played, then runs the FM demodulator and the HD
     * decoder over that recording flat out on a thread of its own (the radio plays on).
     * Flat out, the phone uses a fast core at full speed, so the result is the same every
     * time - which the "N % CPU" lines in the signal details are not. Returns at once:
     * 0 = started, 1 = one is already under way, 2 = the radio is not playing.
     */
    external fun startSpeedTestNative(): Int

    /** Build 12: "" = no speed test yet; else its progress, or its result (several lines). */
    external fun getSpeedTestNative(): String

    /** Build 12: a speed test is recording or working right now. */
    external fun isSpeedTestBusyNative(): Boolean

    // ---- 1.3 (build 34): IQ recording (cpp/iqrecord.hpp; Recorder.kt runs it) ----

    /**
     * Starts recording the raw IQ samples into [fd] - a file opened for writing
     * (ParcelFileDescriptor.detachFd(): from now on the native side owns it and closes it).
     * [maxSeconds] <= 0 = no limit. 0 = recording; 1 = the radio isn't streaming;
     * 2 = a recording is already going on; 3 = not enough memory. Any thread.
     */
    external fun startIqRecordNative(fd: Int, maxSeconds: Int): Int

    /**
     * Ends the IQ recording and waits until its file is complete and closed (up to a few
     * tenths of a second - NOT on the main thread). Then call takeIqRecordNative().
     */
    external fun stopIqRecordNative()

    /** [state, bytes written]: state 0 = idle, 1 = recording, 2 = ended (take it). Any thread. */
    external fun getIqRecordNative(): LongArray

    /**
     * An ended IQ recording: [bytes in the file, why it ended] - 1 you stopped it, 2 the
     * limit, 3 couldn't write, 4 storage too slow, 5 the radio stopped / another station.
     * null = nothing has ended. Frees the recorder for the next one.
     */
    external fun takeIqRecordNative(): LongArray?

    // ---- T3-pre (build 64): the gain sweep - engine.h hidef_sweep_..., core/src/sweep.hpp ----
    // All on the engine thread (they set the gain, start IQ files). RadioService drives it.

    /** Free space a sweep of the station playing needs, bytes (FM ~536 MB, AM ~774 MB). */
    external fun sweepBytesNeededNative(): Long

    /** 0 = started; 1 = not streaming; 2 = a sweep runs; 3 = an IQ recording is going on. */
    external fun sweepStartNative(): Int

    /**
     * The step's files (asked for by the tick): open for writing, detached - the native side owns
     * both from here and closes them. 0 = taken; 1 = none were asked for (both closed anyway).
     */
    external fun sweepFilesNative(iqFd: Int, csvFd: Int): Int

    /** Once a second while a sweep runs: what to do and the progress (RadioService.SweepTick). */
    external fun sweepTickNative(): String

    /** Ends a sweep now (Cancel, Stop, another station). False = none was running. */
    external fun sweepCancelNative(): Boolean

    // Gain test 1.5.2 (dev branch): the plans - 0 Standard, 1 Dense, 2 Latency, 3 Light
    // (engine.h HIDEF_SWEEP_PLAN_...) - and a step's third file (the pre-scan / the gain log).

    /** Free space this plan needs for the station playing, bytes. */
    external fun sweepPlanBytesNative(plan: Int): Long

    /** About how long this plan takes for the station playing, seconds. */
    external fun sweepPlanSecondsNative(plan: Int): Int

    /** sweepStartNative with a plan. */
    external fun sweepStartPlanNative(plan: Int): Int

    /** sweepFilesNative with the third file too (-1 = none). */
    external fun sweepFilesLogNative(iqFd: Int, csvFd: Int, logFd: Int): Int
}
