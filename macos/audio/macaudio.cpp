// macaudio.cpp - the Mac's audio output (macOS port, step 2b-1; see macaudio.h for how it plays).
// Moved here from macos/cli/hidefradio.cpp (step 1b) as it was, so the command-line radio and the
// SwiftUI app play through the same code.
//
// THREADS:
//   - the control thread: open / close, start / stop (the pull thread);
//   - the pull thread: pullLoop() - the only caller of hidef_read_audio(); writes into the ring;
//   - Core Audio's thread: playCallback() - reads from the ring; never waits, never calls the engine.

#include "macaudio.h"
#include "aacwriter.h"          // 2f: the recording tap

#include "hidef/engine.h"

#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>             // 2f: the tap
#include <thread>
#include <time.h>          // clock_gettime_nsec_np (2b-3)
#include <vector>

namespace {

constexpr int SAMPLE_RATE = 44100;                       // the engine's audio (engine.h)
constexpr int PREBUFFER_VALUES = SAMPLE_RATE * 2 / 4;    // 0.25 s, stereo (AudioPlayer.kt)
constexpr int READ_VALUES = 4096;                        // per read, ~46 ms (AudioPlayer.kt)
constexpr int READ_TIMEOUT_MS = 200;                     // (AudioPlayer.kt)
constexpr size_t RING_VALUES = 65536;                    // ~0.74 s; a power of two (see Ring)
constexpr int QUEUE_BUFFERS = 3;                         // Core Audio's buffers ...
constexpr int QUEUE_FRAMES = 1024;                       // ... of ~23 ms each

// A single-producer / single-consumer ring of audio values: the pull thread writes, Core Audio's
// thread reads, and neither ever waits for the other. `written` and `read` only ever grow (they
// wrap around after 2^64 values - never); a value's slot is its count modulo RING_VALUES. Each
// side changes only its own counter, so no lock is needed: release / acquire make the values
// written into a slot visible before the counter that announces them.
struct Ring {
    int16_t values[RING_VALUES];
    std::atomic<uint64_t> written{0};     // changed by the pull thread only
    std::atomic<uint64_t> read{0};        // changed by Core Audio's thread only
    std::atomic<bool> flush{false};       // the control thread asks Core Audio's thread to drop all
};
Ring g_ring;
std::atomic<bool> g_playing{false};       // the pre-buffer is done: an empty ring is now a gap
std::atomic<uint64_t> g_gaps{0};          // Core Audio callbacks that found the ring short
std::atomic<int64_t> g_startedMs{0};      // 2b-3: when g_playing became true (CLOCK_UPTIME_RAW ms), 0 = not yet
std::atomic<bool> g_paused{false};        // 2e-3: ⏸ - play at volume 0 (set by the app, any thread)
float g_volume = 1.0f;                    // 2e-3: the volume the last buffer ended at - Core Audio's thread only
// 2f: the recording the pull thread feeds (aacwriter.h; nullptr = none), and the lock that lets
// hidef_mac_audio_set_tap() wait for a feed in progress - so a writer taken off can be finished.
std::mutex g_tapLock;
HidefAacWriter *g_tap = nullptr;

// 2b-3: milliseconds on the clock the app uses too (Radio.nowMs()).
int64_t uptimeMs() { return (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000); }

// Core Audio's thread: fill one buffer from the ring, silence for whatever is missing.
void playCallback(void *, AudioQueueRef queue, AudioQueueBufferRef buffer) {
    int16_t *out = static_cast<int16_t *>(buffer->mAudioData);
    const size_t want = buffer->mAudioDataBytesCapacity / sizeof(int16_t);
    uint64_t r = g_ring.read.load(std::memory_order_relaxed);
    const uint64_t w = g_ring.written.load(std::memory_order_acquire);
    if (g_ring.flush.exchange(false)) r = w;                  // a retune: drop the old station
    const size_t have = (size_t)(w - r);
    const size_t n = have < want ? have : want;
    for (size_t i = 0; i < n; i++) out[i] = g_ring.values[(r + i) % RING_VALUES];
    if (n < want) {
        std::memset(out + n, 0, (want - n) * sizeof(int16_t));
        if (g_playing.load(std::memory_order_relaxed)) g_gaps++;
    }
    g_ring.read.store(r + n, std::memory_order_release);
    // 2e-3: ⏸ / ▶ (Android: AudioPlayer.paused -> AudioTrack.setVolume(0)). The ring was read as
    // always above - the station keeps going, so ▶ is live at once - and is played here at the
    // volume asked for: a change fades across this one buffer (~23 ms), so it doesn't click; then
    // 0 while paused, and 1 (the values untouched) while playing.
    const float target = g_paused.load(std::memory_order_relaxed) ? 0.0f : 1.0f;
    if (target != g_volume || target == 0.0f) {
        const size_t frames = want / 2;                       // stereo: left, right, left, ...
        for (size_t f = 0; f < frames; f++) {
            const float v = g_volume + (target - g_volume) * (float)(f + 1) / (float)frames;
            out[2 * f] = (int16_t)(out[2 * f] * v);
            out[2 * f + 1] = (int16_t)(out[2 * f + 1] * v);
        }
        g_volume = target;
    }
    buffer->mAudioDataByteSize = (UInt32)(want * sizeof(int16_t));
    AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
}

// The pull thread: AudioPlayer.kt's playLoop, writing into the ring instead of an AudioTrack.
std::atomic<bool> g_pulling{false};
std::thread g_puller;

void pullLoop() {
    // Pre-buffer: wait until 0.25 s of audio is saved up in the engine, so small gaps in the
    // radio data don't cause clicks.
    while (g_pulling && hidef_get_audio_buffered() < PREBUFFER_VALUES)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    if (!g_pulling) return;
    g_playing = true;
    g_startedMs = uptimeMs();                                  // 2b-3: "sound after"
    std::vector<int16_t> chunk(READ_VALUES);
    while (g_pulling) {
        const int n = hidef_read_audio(chunk.data(), READ_VALUES, READ_TIMEOUT_MS);
        if (n <= 0) continue;                                   // nothing in 200 ms
        // 2f: recording? A copy goes to the AAC writer (AudioPlayer.kt: tap?.invoke) - here,
        // before the ⏸ volume (playCallback), so a recording keeps going while paused.
        {
            std::lock_guard<std::mutex> g(g_tapLock);
            if (g_tap != nullptr) hidef_mac_aac_feed(g_tap, chunk.data(), n);
        }
        // Wait while the ring has no room - the blocking write(): it paces this loop to the
        // speed Core Audio plays at.
        while (g_pulling) {
            const uint64_t w = g_ring.written.load(std::memory_order_relaxed);
            const uint64_t r = g_ring.read.load(std::memory_order_acquire);
            if (RING_VALUES - (size_t)(w - r) >= (size_t)n) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (!g_pulling) break;
        const uint64_t w = g_ring.written.load(std::memory_order_relaxed);
        for (int i = 0; i < n; i++) g_ring.values[(w + (uint64_t)i) % RING_VALUES] = chunk[(size_t)i];
        g_ring.written.store(w + (uint64_t)n, std::memory_order_release);
    }
}

// Core Audio's output queue: 44.1 kHz, 16-bit, stereo. Opened once and left running; it plays
// silence whenever the ring is empty (before the first station, during a retune).
AudioQueueRef g_queue = nullptr;

}  // namespace

int hidef_mac_audio_open(void) {
    if (g_queue != nullptr) return 0;                          // already playing
    AudioStreamBasicDescription format{};
    format.mSampleRate = SAMPLE_RATE;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    format.mChannelsPerFrame = 2;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = 4;
    format.mFramesPerPacket = 1;
    format.mBytesPerPacket = 4;
    // nullptr run loop = the callback runs on a thread of Core Audio's own.
    OSStatus s = AudioQueueNewOutput(&format, playCallback, nullptr, nullptr, nullptr, 0, &g_queue);
    if (s != noErr) { g_queue = nullptr; return (int)s; }
    for (int i = 0; i < QUEUE_BUFFERS && s == noErr; i++) {
        AudioQueueBufferRef b = nullptr;
        s = AudioQueueAllocateBuffer(g_queue, QUEUE_FRAMES * 4, &b);
        if (s == noErr) playCallback(nullptr, g_queue, b);      // silence to begin with, queued
    }
    if (s == noErr) s = AudioQueueStart(g_queue, nullptr);
    if (s != noErr) {                                          // (2b-1: nothing left half open)
        AudioQueueDispose(g_queue, true);
        g_queue = nullptr;
        return (int)s;
    }
    return 0;
}

void hidef_mac_audio_close(void) {
    if (g_queue == nullptr) return;
    AudioQueueStop(g_queue, true);                             // true = at once
    AudioQueueDispose(g_queue, true);
    g_queue = nullptr;
}

void hidef_mac_audio_start(void) {
    hidef_mac_audio_stop();                                    // (only if one still runs)
    g_startedMs = 0;                                           // not playing this station yet
    g_pulling = true;
    g_puller = std::thread(pullLoop);
}

void hidef_mac_audio_stop(void) {
    if (!g_puller.joinable()) return;
    g_pulling = false;
    g_puller.join();
    g_playing = false;
    g_ring.flush = true;
}

uint64_t hidef_mac_audio_gaps(void) {
    return g_gaps.load();
}

int64_t hidef_mac_audio_started_ms(void) {
    return g_startedMs.load();
}

// 2e-3: ⏸ / ▶ - only a flag; Core Audio's callback fades to it (above).
void hidef_mac_audio_set_paused(int paused) {
    g_paused.store(paused != 0, std::memory_order_relaxed);
}

// 2f: the recording the pull thread feeds from now on (aacwriter.h).
void hidef_mac_audio_set_tap(HidefAacWriter *w) {
    std::lock_guard<std::mutex> g(g_tapLock);
    g_tap = w;
}
