// aacwriter.h - recording what you hear as an AAC file (macOS port, step 2f): the Mac's
// AacWriter.kt. Part of the Mac's audio output (macos/audio), not the engine.
//
// How it records (Android: AudioPlayer.tap + AacWriter):
//   - the audio output's pull thread (macaudio.cpp) hands every chunk it reads from the engine to
//     the writer set with hidef_mac_audio_set_tap() - a copy into a queue, at once; it never
//     waits (a full queue - 256 chunks, ~12 s - drops the chunk and counts it). It is taken
//     before the ⏸ volume (Core Audio's callback), so a recording keeps going while paused;
//   - the writer's own thread hands the chunks to Apple's AAC encoder (ExtAudioFile) and writes
//     what comes out to the file.
//
// WHY .aac (ADTS) AND NOT .m4a (AacWriter.kt's reason): an .aac file is the encoded frames one
// after the other, each with its own 7-byte header, written straight through - it plays at every
// moment, even if the Mac stops in the middle of a recording (an .m4a needs its table of contents
// written at the END). Format: AAC-LC, 44,100 Hz (the radio's own rate - nothing resampled),
// stereo, 128 kbit/s (constant) - about 1 MB a minute.
//
// Plain C (C99), so Swift imports it as it is (app/CHidef/module.modulemap).
#ifndef HIDEF_AACWRITER_H
#define HIDEF_AACWRITER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// One recording's writer (opaque). Each recording has its own, so a new one can start while the
// last one is still finishing its file.
typedef struct HidefAacWriter HidefAacWriter;

// Creates the file at `path` (replacing one already there - the app picks a free name) and starts
// the writer's thread. NULL = it didn't start: *err = 1 couldn't create the file, 2 the encoder
// refused its settings (nothing is left behind - the file is removed again). Any thread.
HidefAacWriter *hidef_mac_aac_start(const char *path, int *err);

// From now on the audio output's pull thread feeds `w` (NULL = nobody). When this returns, the
// pull thread no longer touches the writer it fed before - so that one may be finished. Any thread.
void hidef_mac_audio_set_tap(HidefAacWriter *w);

// Ends the recording: encodes what is still queued, completes and closes the file, and frees `w`.
// Waits for all of that (a moment) - not on the UI thread. Set the tap to NULL first.
// Returns true if everything was written, false if encoding or writing failed at some point.
bool hidef_mac_aac_finish(HidefAacWriter *w);

// True once the encoder or the file failed: the recording has stopped by itself (the app's
// once-a-second watch asks, as Recorder.kt asks AacWriter.failed). Any thread.
bool hidef_mac_aac_failed(const HidefAacWriter *w);

// Chunks thrown away because the encoder fell behind (should stay 0). Any thread.
int64_t hidef_mac_aac_dropped(const HidefAacWriter *w);

// The pull thread only (macaudio.cpp): one chunk of 16-bit stereo audio, `count` values. Copies;
// never waits.
void hidef_mac_aac_feed(HidefAacWriter *w, const int16_t *values, int count);

#ifdef __cplusplus
}
#endif

#endif // HIDEF_AACWRITER_H
