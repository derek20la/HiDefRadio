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
//   - The control calls (open, start, stop, the set_* calls) and hidef_measure_alignment()
//     (every 2 s while streaming) come from ONE thread, Android's "engine thread". Audio is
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
char *hidef_open_tcp(const char *host, int port);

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

// Tunes to freqHz, sets the gain and sample rate, starts nrsc5 and the streaming thread.
// gainTenthsDb: 0 = 0.0 dB, 496 = 49.6 dB; negative = automatic (the auto-gain search).
// hintTenthsDb: automatic only - the gain that worked on this frequency last time
// (GainMemory), tried first and used if it still fits; -1 = none. hintQualityTenths (FM): how
// good that gain was, so one look can decide; -1 = not known.
// Returns a one-line report, or why it failed. (Kotlin: startStreamNative.)
char *hidef_start_stream(int freqHz, int gainTenthsDb, int hintTenthsDb, int hintQualityTenths);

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
