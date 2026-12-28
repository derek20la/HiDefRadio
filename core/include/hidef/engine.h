// engine.h - the HiDef Radio engine's plain-C API (macOS port, step 0b).
//
// ONE engine (core/src/engine.cpp and the DSP headers next to it), built by every app shell:
//   - Android: app/src/main/cpp/jni.cpp turns each Kotlin `external fun xyzNative` of
//     RadioEngine.kt into the call below of the same name in snake_case, without "Native"
//     (getSignalNative -> hidef_get_signal), and the result back into a Java type.
//   - macOS: the command-line radio (step 1) and later the SwiftUI app call these directly.
//   - The desktop harness (tools/harness) calls them too.
// Until 0b these functions were the JNI functions themselves, inside the engine.
//
// The rules every shell follows (they are the ones the Android app has always followed):
//   - One radio per process: plain functions, no handle - the engine's state is global.
//   - The control calls (open, start, stop, the set_* calls), hidef_measure_alignment()
//     (every 2 s while streaming) and hidef_watch_gain() (every second while the radio is on;
//     it may set the gain) come from ONE thread, Android's "engine thread". Audio is
//     pulled with hidef_read_audio() on a thread of its own. The readings (get_*, is_*) are
//     polled about once a second and may come from any thread.
//   - Text comes back as a UTF-8 C string the engine allocated (malloc); the caller frees it
//     with hidef_free(). It is NULL only if memory ran out. The arrays that come back
//     allocated (gain steps, logo and art bytes) are freed the same way.
//   - Gains are in tenths of a dB (297 = 29.7 dB), frequencies in Hz.
//
// Plain C (C99): bool, int, int64_t, float, char *. Swift imports it as it is.
#ifndef HIDEF_ENGINE_H
#define HIDEF_ENGINE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Frees anything the engine handed out: text, gain steps, logo / art bytes. NULL is fine.
void hidef_free(void *p);

// "Hello from C++ - nrsc5 <version>": asking nrsc5 for its version proves the library linked
// in. (Kotlin: stringFromJNI.)
char *hidef_hello(void);

// The engine's version and build number, e.g. "1.4.2 (build 44)" - from version.properties at
// the top of the repo, the same numbers the apps show. A constant text: NOT freed.
const char *hidef_version(void);

// ---- the sample source: one at a time -------------------------------------------------------

// Opens the RTL-SDR dongle from a USB file descriptor (Android: UsbDeviceConnection's fd) and
// reports what it found (Kotlin shows it under "Show debug info"), or why it failed.
// "librtlsdr: already open" if a source is open. (Kotlin: openDongleNative.)
char *hidef_open_usb_fd(int fd);

// Connects to an rtl_tcp server instead of a dongle. Blocks for up to ~8 s if the server doesn't
// answer, so not on a UI thread. Returns the report, or why it failed. (Kotlin: openTcpNative.)
// turn = what hidef_cancel_open() returned when this connection was asked for.
char *hidef_open_tcp(const char *host, int port, int turn);

// Makes every hidef_open_tcp() of an earlier turn give up at once (Stop, another station): one that
// is waiting for the server, and one that is still in line on the engine thread. Returns the turn
// for the next one. Any thread. (Kotlin: cancelOpenNative.)
int hidef_cancel_open(void);

#ifndef __ANDROID__
// Not on Android, which gets the dongle from the system as a file descriptor (above).
// Opens dongle number `index` (0 = the first, numbered as hidef_list_dongles() lists them) the
// usual way, through libusb. The same report as hidef_open_usb_fd. (macOS port, 0b-3.)
char *hidef_open_usb_index(int index);
// The dongles librtlsdr can see, one line each: "index<TAB>manufacturer<TAB>product<TAB>serial"
// ("" = none). For the Mac app's dongle list ("hidefradio --list").
char *hidef_list_dongles(void);
#endif

// Closes the source (stops the stream first if it is running). On Android it must run before
// the UsbDeviceConnection (the fd) is closed. (Kotlin: closeDongleNative.)
void hidef_close_dongle(void);

bool hidef_is_dongle_open(void);            // a source is open (USB or rtl_tcp)

// ---- the stream -------------------------------------------------------------------------------

// A remembered auto gain (1.5.2 S5; core/src/gainrecord.hpp): what an app stores per frequency -
// these 8 ints, in this order. Levels in tenths of a dB; HIDEF_GAIN_RECORD_NONE = no value.
enum { HIDEF_GAIN_RECORD_VERSION = 2, HIDEF_GAIN_RECORD_NONE = -10000 };
typedef struct hidef_gain_record {
    int version;                // HIDEF_GAIN_RECORD_VERSION; anything else = no record
    int gain;                   // the gain
    int car, rms;               // the carrier and the whole signal at that gain (dBFS)
    int snr;                    // with HD: how far its sidebands stood out of the noise
    int clipHi;                 // the highest gain that didn't clip
    int knee;                   // where the carrier stopped following the gain
    int hasHd;                  // 1 = HD was in sync
} hidef_gain_record;

// Tunes to freqHz, sets the gain and sample rate, starts nrsc5 and the streaming thread.
// gainTenthsDb: 0 = 0.0 dB, 496 = 49.6 dB; negative = automatic (the auto-gain search).
// remembered: automatic only - the record hidef_watch_gain() gave for this frequency last time
// (each app's GainMemory). Two short looks decide whether it still fits; if not, the full search
// runs. NULL, or a version other than HIDEF_GAIN_RECORD_VERSION = nothing remembered.
// Returns a one-line report, or why it failed. (Kotlin: startStreamNative.)
char *hidef_start_stream(int freqHz, int gainTenthsDb, const hidef_gain_record *remembered);

void hidef_stop_stream(void);               // stops and waits for the streaming thread to end
bool hidef_is_streaming(void);              // true while samples are flowing
int64_t hidef_get_stream_bytes(void);       // bytes received so far (2 per sample)
float hidef_get_signal_level(void);         // the latest block's level: 0 = nothing, ~128 = max

// What nrsc5 has decoded so far: sync, MER / BER, station name, song ... (readable text).
char *hidef_get_status(void);

// The programs on the air: one line each, TAB-separated (number, type, name, artist, title).
char *hidef_get_programs(void);
// The signal details as "key=value" lines (synced, mode, merLower, merUpper, ber, kbps,
// gainDb, peakDbfs, station ...): what the app's details screen and the harness read.
char *hidef_get_signal(void);

// ---- programs, audio and the blend --------------------------------------------------------------

void hidef_set_program(int program);        // 0 = HD1 ... 7 = HD8; fades over smoothly
// 1.5.2: play the analog as a station of its own. Only while getSignal says analogProgram=1 (the analog on
// this frequency is another station than the HD) and the source is Auto; else it returns false and changes
// nothing. analogSelected=1 while it plays; hidef_set_program() goes back to an HD program (HD1 too).
bool hidef_select_analog(void);
int hidef_get_program(void);                // back to 0 on every tune

// Copies up to `capacity` audio values (16-bit, stereo L R pairs, 44.1 kHz) into `out`. If
// none are ready, waits up to timeoutMs for some. Returns how many values were copied
// (0 = none). Called by the audio pull thread only.
int hidef_read_audio(int16_t *out, int capacity, int timeoutMs);
int hidef_get_audio_buffered(void);         // audio values waiting (88,200 = 1 second)
int64_t hidef_get_audio_dropped(void);      // values thrown away because the ring was full

// Which audio to play: 0 = digital only (HD), 1 = analog only, 2 = auto (the blend: analog at
// once, HD1 when it is good and aligned). Works live, faded in.
void hidef_set_audio_source(int source);
// When the HD can't be time-aligned with the analog: true = play the HD anyway.
void hidef_set_blend_unmatched(bool playHd);
void hidef_set_stereo_mode(int mode);       // RadioEngine.kt's numbers (auto / mono ...)
void hidef_set_deemphasis(int us);          // FM de-emphasis in microseconds (75 in the US)
void hidef_set_enhanced_audio(int on);      // P3 audio: decode the AM HD enhanced layer too (on in all builds from 1.5.1)
void hidef_set_am_bandwidth(int hz);        // the analog AM audio bandwidth
void hidef_set_am_deemphasis(bool on);

// One alignment measurement (analog vs HD), if it is time and there is enough audio: call it
// every 2 s from the control thread while streaming - the blend needs it. Takes ~10-40 ms.
// 0 = nothing measured this time, 1 = a result was accepted, 2 = no match.
int hidef_measure_alignment(void);

// ---- the station's identity (before a tune; any thread) -----------------------------------------

// The FCC call signs licensed on the frequency about to be tuned, separated by spaces; known =
// the list exists for this frequency. NULL = none.
void hidef_set_channel_calls(const char *calls, bool known);
// The owner of the saved logo for this frequency (its name, letters and digits) and its RDS
// code (-1 = not known). NULL / "" = nothing remembered.
void hidef_set_hd_owner(const char *name, int pi);

// ---- gain -----------------------------------------------------------------------------------

// A manual gain, changed while playing (no retune); the tuner uses its nearest step. Returns
// the gain now set (tenths of a dB), or -1 if no source is open.
int hidef_set_gain(int gainTenthsDb);
// Like hidef_set_gain, but it is the gain watchdog moving the AUTO gain: the gain stays "auto"
// in the details. Live, no gap; control thread only. Returns the gain now set, or -1.
int hidef_set_auto_gain(int gainTenthsDb);
// The loudest peak (dBFS) since the last call, then starts over. -99 = no samples.
float hidef_take_peak_max(void);
// The tuner's gain steps (tenths of a dB, low to high), allocated: *count = how many. NULL
// (and 0) if no source is open. Free with hidef_free().
int *hidef_get_gain_steps(int *count);

// ---- the gain watchdog (macOS port, step 2a-2) ----------------------------------------------
//
// While you listen, the watchdog keeps adjusting the AUTO gain: down when the dongle clips or
// overloads, up in a fade, and by trying a neighbouring gain while HD is marginal - rules W1-W5 in
// core/src/gainwatch.hpp. A gain you set by hand is left alone. Since 1.5.2 it runs by itself on
// the streaming thread, once per second of samples; hidef_watch_gain() reports what it did.
//
// Call hidef_watch_gain() once a second while the radio is on, from the control thread (the
// gain is already set). nowMs = any steady millisecond clock (Android: SystemClock.elapsedRealtime());
// the same clock every time - the answer's lastAtMs is on it too.

// What one call did (hidef_gain_watch.action).
enum {
    HIDEF_WATCH_OFF = 0,        // not watching: a gain set by hand, the tuner's AGC, not streaming
                                // (the watchdog starts over - as on a new station)
    HIDEF_WATCH_RESTARTED = 1,  // a new tune since the last call: started over, watching from the
                                // next call on (the first reading would be part old station)
    HIDEF_WATCH_STEADY = 2,     // watched: the gain stays
    HIDEF_WATCH_CHANGED = 3     // the gain was changed: fromTenths -> toTenths (it is already set)
};
// Why it changed (hidef_gain_watch.why) - the same order of checks as the app's old log line.
enum {
    HIDEF_WHY_RULES = 0,        // the peak rules (overload / quiet), or a try that ended
    HIDEF_WHY_TRYING = 1,       // a MER try starts: a neighbouring gain for ~5 s, kept if better
    HIDEF_WHY_WALKING = 2,      // no HD sync since the tune: walking down a step at a time (rule 4)
    HIDEF_WHY_BER = 3           // AM, high BER: trying lower (rule 3 on AM)
};

// The answer. Gains in tenths of a dB; -1 = none.
typedef struct hidef_gain_watch {
    int action;                 // HIDEF_WATCH_...
    // ---- action CHANGED: what changed and why (the app's log line) ----
    int fromTenths, toTenths;
    int why;                    // HIDEF_WHY_...
    // ---- the readings this call used (STEADY / CHANGED; peakDbfs always) ----
    // Exactly the values the app used to parse from hidef_get_signal()'s text: MER and BER
    // rounded as that text prints them.
    float peakDbfs;             // the loudest peak of the last second (-99 = no samples)
    float merLower, merUpper;   // dB (FM; 0 = none yet)
    float ber;                  // 0..1 (-1 = none yet)
    // ---- what the app may remember (its own storage: Android's GainMemory) ----
    // remember = the auto gain has been steady and unclipped on freqHz for 20 s: store record for
    // freqHz (1.5.2 S5). Comes once, and again only when the gain or the levels have changed.
    bool remember;
    int freqHz;
    hidef_gain_record record;   // (version 0 without remember)
    // ---- the watchdog's state, for the details' "Watchdog" row (on this station) ----
    // Build 97: the check after the HD lock (stage 2) counts in here too, its tries and what it kept.
    int downs, ups;             // changes that stayed, down / up
    int lastFromTenths, lastToTenths;   // the last change that stayed (-1 = none) ...
    int64_t lastAtMs;           // ... and when (on nowMs's clock)
    int tries, kept;            // MER tries (FM) / BER tries (AM), and how many were kept
    int tryingToTenths;         // a try runs now: the gain being tried (-1 = no try)
    bool walking;               // that try is rule 4's walk down (no HD sync)
    bool berTrying;             // that try is the AM BER try
} hidef_gain_watch;

// The watchdog, once a second (see above). Fills *out; returns true if the gain was changed.
bool hidef_watch_gain(int64_t nowMs, hidef_gain_watch *out);

// ---- the gain log (1.5.2, build 89: Settings > Recording > "Save a gain log with recordings") ----
//
// Every write to the tuner's gain, whoever made it - a tune and each of its search's bursts, a gain
// set by hand, the watchdog - is queued here, with why (1.5.2 S1, C4: one choke point in the engine,
// applyTunerGainLogged; a search's pick is queued even when the gain stays the same). A change of
// mode (auto / manual) alone is queued too. Read-only: nothing here changes a gain. The queue keeps
// the last 128; older ones drop out.

// Why (hidef_gain_change.cause), each with its words in the log.
enum {
    HIDEF_GAIN_WATCHDOG = 0,    // the watchdog, no finer reason known   "watchdog"
    HIDEF_GAIN_CLIP = 1,        // the converter clipped -> down         "clipping"
    HIDEF_GAIN_NEAR_TOP = 2,    // loud, near the top -> down            "near the top"
    HIDEF_GAIN_QUIET_UP = 3,    // quiet for a while -> up               "too quiet (up)"
    HIDEF_GAIN_SYNC_WALK = 4,   // no HD sync since the tune -> down     "no-sync walk down"
    HIDEF_GAIN_BACK = 5,        // a try or walk didn't help -> back     "walk back"
    HIDEF_GAIN_TRY = 6,         // a MER (FM) or BER (AM) try            "MER/BER try"
    HIDEF_GAIN_HAND = 7,        // set by hand (hidef_set_gain)          "set by hand"
    HIDEF_GAIN_TUNE = 8,        // a new tune with a gain given          "new tune"
    // 1.5.2 S1 (GAIN-DESIGN section 3); the new search's reasons arrive with S2 and later
    HIDEF_GAIN_SEARCH = 9,      // one burst of the tune's search        "tune search"
    HIDEF_GAIN_PICK = 10,       // the gain the search ends on           "tune search pick"
    HIDEF_GAIN_REM_CHECK = 11,  // the remembered gain, checked          "remembered check"
    HIDEF_GAIN_REM_OK = 12,     // ... and kept                          "remembered verified"
    HIDEF_GAIN_REM_REJECT = 13, // ... and not kept                      "remembered rejected"
    HIDEF_GAIN_KNEE = 14,       // AM: one gain lower, after the lock    "AM knee check"
    HIDEF_GAIN_TRIM = 15,       // the one decoded check after the lock  "stage 2 trim"
    HIDEF_GAIN_OVERLOAD = 16,   // overloaded -> down                    "overload down"
    HIDEF_GAIN_MODE = 17,       // only the mode changed                 "mode Auto" / "mode Manual"
    HIDEF_GAIN_SWEEP = 18       // the gain sweep (test builds)          "gain sweep"
};

typedef struct hidef_gain_change {
    int64_t atMs;               // when, on hidef_clock_ms()'s clock
    int fromTenths, toTenths;   // tenths of a dB; -1 = no tuner gain (tuner AGC, direct sampling)
    int cause;                  // HIDEF_GAIN_...
    bool fromAuto, autoGain;    // before / after the change: auto gain (true) or manual (false)
    char metrics[64];           // 1.5.2 S1: the figures behind it ("car=-24.1 rms=-12.3"), or ""
} hidef_gain_change;

// A steady millisecond clock (never jumps): the one atMs is on. Read it when a recording starts.
int64_t hidef_clock_ms(void);
// Takes up to max queued changes, oldest first, into out[]; returns how many (0 = none). They
// leave the queue. Any thread.
int hidef_take_gain_changes(hidef_gain_change *out, int max);
// The gain now set and its mode, for a log's first lines: *autoGain = auto (true) / manual.
// Returns tenths of a dB, -1 = no tuner gain.
int hidef_get_gain_now(bool *autoGain);

// THE FILE'S TEXT, made here so every app writes the same file (the app only writes it out, a
// line at a time, flushed). No place, no device, no serial goes in - nothing the app doesn't pass.
// The header: what is being recorded (freqHz; station = the call sign or "", program 0 = HD1 - only
// HD2 and up are named; what = "Audio" / "IQ" / "Audio and IQ"), the app version, the gain now.
// Allocated, ends in an empty line; free with hidef_free().
char *hidef_gain_log_header(int freqHz, const char *station, int program, const char *what);
// 1.5.2 S1 (C4): the header also ends with the last tune's own lines (its search's bursts and pick),
// logged at 0.0s - they happened before the recording started.
// The queued changes as the file's lines ("  12.4s  33.8 -> 28.0 dB  clipping\n" ...), timed
// from startMs (hidef_clock_ms() when the recording started; earlier ones at 0.0s); takes them from
// the queue. NULL if there were none. Free with hidef_free(). Before a recording starts, call it
// once and drop the answer: what is queued from before is not this recording's (the last tune's
// lines come with the header). If the header had no station, the first call after the name arrives
// adds "   7.0s  Station: <name>" (once per recording).
char *hidef_gain_log_take(int64_t startMs);

// ---- pictures -------------------------------------------------------------------------------

// Goes up whenever any logo or album art changes (or on a retune): poll it, fetch on a change.
int hidef_get_picture_gen(void);
// The program's logo (else the station-wide logo) / the album art for the current song, as the
// file's bytes (PNG or JPEG), allocated: *size = how many. NULL (and 0) if there is none.
// Free with hidef_free().
uint8_t *hidef_get_logo(int program, int *size);
uint8_t *hidef_get_art(int program, int *size);

// ---- the IQ recorder ------------------------------------------------------------------------

// Starts recording the raw IQ samples into `fd`, a file open for writing: from here on the
// engine owns it and closes it (even when it doesn't start). maxSeconds <= 0 = no limit.
// 0 = recording; 1 = not streaming; 2 = a recording is already going on; 3 = no memory.
// Any thread.
int hidef_start_iq_record(int fd, int maxSeconds);
// Ends a recording and waits until its file is complete and closed (up to a few tenths of a
// second - not on a UI thread). Then hidef_take_iq_record().
void hidef_stop_iq_record(void);
// out[0] = state (0 idle, 1 recording, 2 ended - take it), out[1] = bytes so far. Any thread.
void hidef_get_iq_record(int64_t out[2]);
// An ended recording: out[0] = bytes in the file, out[1] = why it ended (1 you stopped it,
// 2 the limit, 3 couldn't write, 4 storage too slow, 5 the radio stopped / another station).
// false = nothing has ended. Frees the recorder for the next one.
bool hidef_take_iq_record(int64_t out[2]);

// ---- the gain sweep (T3-pre, build 64; core/src/sweep.hpp) ------------------------------------
//
// One press per station, then it runs by itself: IQ files of the station at Auto (retuned, a
// fresh search) and at six fixed gains, then the first gain again - each with a .csv of the
// radio's figures, one row a second. The plan, the names and the rows: sweep.hpp. The engine sets
// the gains (live), starts and collects each step's IQ file and writes the rows; the app makes the
// files and retunes when asked. All calls from the control thread (the one that tunes). With no
// sweep started, nothing here runs.

// What the app must do now (hidef_sweep_status.action).
enum {
    HIDEF_SWEEP_NONE = 0,
    HIDEF_SWEEP_OPEN_FILES = 1,  // make "<name>.cu8" and "<name>.csv" (name = your recording name +
                                 // "_" + status.name) and hand them over: hidef_sweep_files()
    HIDEF_SWEEP_RETUNE_AUTO = 2, // forget this station's remembered gain, restart the stream in Auto
                                 // (step 0's file starts with that stream)
    HIDEF_SWEEP_RESTORE = 3      // it's over (status.message says how): restart the stream with
                                 // your own gain setting, delete files that stayed empty
};
// Where the sweep is (hidef_sweep_status.phase).
enum {
    HIDEF_SWEEP_IDLE = 0, HIDEF_SWEEP_FILES = 1, HIDEF_SWEEP_RETUNING = 2,
    HIDEF_SWEEP_RECORDING = 3, HIDEF_SWEEP_SETTLING = 4
};
typedef struct hidef_sweep_status {
    int action;                 // HIDEF_SWEEP_NONE / OPEN_FILES / RETUNE_AUTO / RESTORE
    bool running;               // a sweep is going on
    int step, steps;            // the step (0 ... steps - 1) - "3 / 8"
    int gainTenths;             // its gain, tenths of a dB (-1 = Auto)
    int phase;                  // HIDEF_SWEEP_...
    int secondsLeft;            // of this step's recording / settling
    char name[40];              // OPEN_FILES: the step's part of the name, e.g. "sweep3_14.4dB"
    char message[200];          // RESTORE: what happened ("Gain sweep done: ...")
    // 1.5.2:
    int plan;                   // HIDEF_SWEEP_PLAN_...
    int otherTenths;            // Latency's file: the gain toggles between gainTenths and this (-1 = no)
    char logName[48];           // OPEN_FILES: a third file "<name>.csv" too, e.g. "sweepD0_auto_prescan"
                                // or "latency_3.7-14.4dB_gainlog" ("" = none) - hidef_sweep_files_log()
} hidef_sweep_status;

// 1.5.2 (gain test v2.2): which plan (sweep.hpp has them). STANDARD is the plan above; DENSE = Auto,
// a clip-rate pre-scan, 14 grid gains shuffled with a reference gain recorded again 4 times; LATENCY
// = Auto 10 s, then one 30 s file with the gain toggling every 2 s and a log of every gain call;
// LIGHT = Dense with 7 of its gains and 2 references (~4 min, when there's no time for Dense).
enum { HIDEF_SWEEP_PLAN_STANDARD = 0, HIDEF_SWEEP_PLAN_DENSE = 1, HIDEF_SWEEP_PLAN_LATENCY = 2,
       HIDEF_SWEEP_PLAN_LIGHT = 3 };

// Free space a sweep of the station playing needs, bytes (FM ~536 MB, AM ~774 MB) - check first.
int64_t hidef_sweep_bytes_needed(void);
// Starts a sweep of the station playing. 0 = started (call hidef_sweep_tick() once a second from
// now on); 1 = not streaming; 2 = a sweep is running; 3 = an IQ recording is going on.
int hidef_sweep_start(void);
// The files asked for (OPEN_FILES): open for writing; the engine owns both handles from here on
// (and closes them, also when it doesn't take them). 0 = taken; 1 = no files were asked for.
int hidef_sweep_files(int iqFd, int csvFd);
// Once a second while a sweep runs: moves it on and fills *out (what to do, the progress).
void hidef_sweep_tick(hidef_sweep_status *out);
// Ends a sweep now - Cancel, or the app stops / retunes the radio: the step's IQ file is ended and
// kept; nothing more is asked (the app restores the radio itself). False = none was running.
bool hidef_sweep_cancel(void);
// 1.5.2: the same with a plan (the ones above = STANDARD). Bytes and about how many seconds a plan
// takes for the station playing; start one; the files asked for including the third (-1 = none).
int64_t hidef_sweep_plan_bytes(int plan);
int hidef_sweep_plan_seconds(int plan);
int hidef_sweep_start_plan(int plan);
int hidef_sweep_files_log(int iqFd, int csvFd, int logFd);

// ---- the speed test (the app's "Speed test" button) ------------------------------------------

int hidef_start_speed_test(void);           // starts it; what it returns: see engine.cpp
char *hidef_get_speed_test(void);           // the progress line, then the result ("" = none)
bool hidef_is_speed_test_busy(void);

// ---- test switches (the harness; the Android app never calls them) ---------------------------

void hidef_set_clock_correction(bool on);   // off = the analog exactly as demodulated (pre build 6)
void hidef_set_hd_rest(bool on);            // off = nrsc5 gets every block in Auto (pre build 9)
void hidef_set_am_hold(bool on);            // off = the AM blend as in build 42; at the next tune

#ifdef __cplusplus
}
#endif

#endif // HIDEF_ENGINE_H
