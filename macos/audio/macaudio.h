// macaudio.h - the Mac's audio output (macOS port, step 2b-1): plays the engine's audio through
// Core Audio. Shared by the command-line radio (macos/cli/hidefradio.cpp, where it was written in
// step 1) and the SwiftUI app (macos/app), so it is written once.
//
// How it plays (the job of Android's AudioPlayer.kt + AudioTrack):
//   - a pull thread runs AudioPlayer.kt's loop: wait until 0.25 s of audio is saved up in the
//     engine, then read 4,096 values at a time with a 200 ms timeout (hidef_read_audio - it is
//     the only caller) into a ring buffer, waiting while the ring is full (AudioTrack's blocking
//     write(): it paces the loop to the speed Core Audio plays at);
//   - Core Audio's own thread (an AudioQueue callback) only copies from the ring, and plays
//     silence when the ring is empty - counted as a gap. It never waits and never calls the
//     engine, so a slow moment in the engine can't make Core Audio stutter.
// Core Audio is given the engine's 44.1 kHz 16-bit stereo and converts it to the Mac's own rate.
//
// Plain C (C99), so Swift imports it as it is. Every call but hidef_mac_audio_gaps() comes from
// the control thread - the one that tunes (engine.h's rules).
#ifndef HIDEF_MACAUDIO_H
#define HIDEF_MACAUDIO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opens Core Audio's output and starts it, playing silence until there is audio. Once, before the
// first station; it is left running (silence before the first station and during a retune).
// 0 = playing; otherwise Core Audio's error code (an OSStatus) - nothing is left open then.
int hidef_mac_audio_open(void);

// Stops Core Audio's output at once and closes it - at the very end, after
// hidef_mac_audio_stop(). Safe to call when it isn't open.
void hidef_mac_audio_close(void);

// Starts the pull thread: right after a tune (hidef_start_stream). If one is still running it is
// stopped first.
void hidef_mac_audio_start(void);

// Stops the pull thread (it returns within the 200 ms read timeout) and has Core Audio drop what
// is still in the ring (the old station): before a retune and before hidef_stop_stream().
void hidef_mac_audio_stop(void);

// 2e-3: ⏸ / ▶ (Android: AudioPlayer.paused). Paused (non-zero): Core Audio keeps taking the
// station's audio from the ring as always - the pull thread and the engine don't notice, nothing
// old piles up, so ▶ is live at once - but plays it at volume 0; a change fades over one buffer
// (~23 ms). It stays as set across stations and open / close: the app sets it back to 0 at
// Start and Stop. Any thread (it only sets a flag).
void hidef_mac_audio_set_paused(int paused);
// How many times Core Audio found the ring short while playing (a gap: some silence played) -
// since hidef_mac_audio_open(). Any thread.
uint64_t hidef_mac_audio_gaps(void);

// When this pull thread's pre-buffer was done and the station began to play: milliseconds on the
// CLOCK_UPTIME_RAW clock (since the Mac started, not counting sleep - the app's Radio.nowMs()),
// 0 = not yet. For the details' "sound after" (step 2b-3; Android: AudioPlayer.startedAtMs).
// Any thread.
int64_t hidef_mac_audio_started_ms(void);

#ifdef __cplusplus
}
#endif

#endif // HIDEF_MACAUDIO_H
