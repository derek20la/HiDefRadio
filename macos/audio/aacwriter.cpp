// aacwriter.cpp - recording what you hear as an AAC file (macOS port, step 2f): AacWriter.kt for
// the Mac. What it does and why .aac: aacwriter.h.
//
// Threads:
//   - the audio output's pull thread: hidef_mac_aac_feed() - copies a chunk into the queue under
//     a short lock, never waits for the encoder (ArrayBlockingQueue.offer in AacWriter.kt);
//   - the writer's own thread: encodeLoop() - takes chunks off the queue and gives them to
//     ExtAudioFileWrite, which encodes (Apple's AAC encoder) and writes the file;
//   - whoever finishes it (the app, on a queue of its own): hidef_mac_aac_finish() - the thread
//     writes what is left, then ExtAudioFileDispose encodes the last frames and closes the file.

#include "aacwriter.h"

#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unistd.h>        // unlink
#include <vector>

namespace {

constexpr double SAMPLE_RATE = 44100;     // the engine's audio (engine.h) - nothing is resampled
constexpr UInt32 BIT_RATE = 128000;       // about 1 MB a minute (AacWriter.kt BIT_RATE)
constexpr size_t QUEUE_CHUNKS = 256;      // ~12 s of audio waiting, at most (AacWriter.kt)

}  // namespace

struct HidefAacWriter {
    ExtAudioFileRef file = nullptr;
    std::mutex lock;                                  // guards queue and running
    std::condition_variable wake;
    std::deque<std::vector<int16_t>> queue;
    bool running = true;
    std::atomic<bool> failed{false};
    std::atomic<int64_t> dropped{0};
    std::thread thread;

    void encodeLoop();
};

// The writer's thread: chunks in, encoded frames out - until finish() and an empty queue.
void HidefAacWriter::encodeLoop() {
    for (;;) {
        std::vector<int16_t> chunk;
        {
            std::unique_lock<std::mutex> g(lock);
            wake.wait(g, [this] { return !queue.empty() || !running; });
            if (queue.empty()) return;                // finishing, and everything is written
            chunk = std::move(queue.front());
            queue.pop_front();
        }
        if (failed) continue;                         // (the app stops it at its next watch)
        AudioBufferList list;
        list.mNumberBuffers = 1;
        list.mBuffers[0].mNumberChannels = 2;
        list.mBuffers[0].mDataByteSize = (UInt32)(chunk.size() * sizeof(int16_t));
        list.mBuffers[0].mData = chunk.data();
        if (ExtAudioFileWrite(file, (UInt32)(chunk.size() / 2), &list) != noErr) failed = true;
    }
}

HidefAacWriter *hidef_mac_aac_start(const char *path, int *err) {
    if (err) *err = 0;
    // The file: AAC-LC, 44.1 kHz, stereo, as an ADTS stream (.aac).
    AudioStreamBasicDescription aac = {};
    aac.mFormatID = kAudioFormatMPEG4AAC;
    aac.mFormatFlags = kMPEG4Object_AAC_LC;
    aac.mSampleRate = SAMPLE_RATE;
    aac.mChannelsPerFrame = 2;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(path),
                                                           (CFIndex)std::strlen(path), false);
    ExtAudioFileRef file = nullptr;
    OSStatus e = url ? ExtAudioFileCreateWithURL(url, kAudioFileAAC_ADTSType, &aac, nullptr,
                                                 kAudioFileFlags_EraseFile, &file)
                     : (OSStatus)-1;
    if (url) CFRelease(url);
    if (e != noErr || file == nullptr) {
        if (err) *err = 1;
        return nullptr;
    }

    // What we hand it: the engine's audio - 16-bit signed, interleaved stereo, 44.1 kHz.
    AudioStreamBasicDescription pcm = {};
    pcm.mFormatID = kAudioFormatLinearPCM;
    pcm.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    pcm.mSampleRate = SAMPLE_RATE;
    pcm.mChannelsPerFrame = 2;
    pcm.mBitsPerChannel = 16;
    pcm.mBytesPerFrame = 4;
    pcm.mFramesPerPacket = 1;
    pcm.mBytesPerPacket = 4;
    bool ok = ExtAudioFileSetProperty(file, kExtAudioFileProperty_ClientDataFormat, sizeof pcm, &pcm) == noErr;

    // 128 kbit/s, constant (Android: KEY_BIT_RATE) - set on the file's own converter, then the
    // converter told to take the new settings (ConverterConfig = NULL). The bit rate is best
    // effort (the encoder's own default is close); the client format and the config must work.
    AudioConverterRef converter = nullptr;
    UInt32 size = sizeof converter;
    if (ok && ExtAudioFileGetProperty(file, kExtAudioFileProperty_AudioConverter, &size, &converter) == noErr
           && converter != nullptr) {
        UInt32 mode = kAudioCodecBitRateControlMode_Constant;
        AudioConverterSetProperty(converter, kAudioCodecPropertyBitRateControlMode, sizeof mode, &mode);
        UInt32 rate = BIT_RATE;
        AudioConverterSetProperty(converter, kAudioConverterEncodeBitRate, sizeof rate, &rate);
        CFArrayRef config = nullptr;
        ok = ExtAudioFileSetProperty(file, kExtAudioFileProperty_ConverterConfig, sizeof config, &config) == noErr;
    }
    if (!ok) {
        ExtAudioFileDispose(file);
        unlink(path);                                 // an empty file helps nobody
        if (err) *err = 2;
        return nullptr;
    }

    auto *w = new HidefAacWriter;
    w->file = file;
    w->thread = std::thread([w] { w->encodeLoop(); });
    return w;
}

void hidef_mac_aac_feed(HidefAacWriter *w, const int16_t *values, int count) {
    if (w == nullptr || count <= 0 || w->failed) return;
    {
        std::lock_guard<std::mutex> g(w->lock);
        if (!w->running) return;
        if (w->queue.size() >= QUEUE_CHUNKS) {        // the encoder fell behind: drop, never wait
            w->dropped++;
            return;
        }
        w->queue.emplace_back(values, values + count);
    }
    w->wake.notify_one();
}

bool hidef_mac_aac_finish(HidefAacWriter *w) {
    if (w == nullptr) return true;
    {
        std::lock_guard<std::mutex> g(w->lock);
        w->running = false;
    }
    w->wake.notify_all();
    w->thread.join();                                 // everything queued is written
    if (ExtAudioFileDispose(w->file) != noErr) w->failed = true;   // the last frames, and close
    const bool ok = !w->failed;
    delete w;
    return ok;
}

bool hidef_mac_aac_failed(const HidefAacWriter *w) {
    return w != nullptr && w->failed.load();
}

int64_t hidef_mac_aac_dropped(const HidefAacWriter *w) {
    return w != nullptr ? w->dropped.load() : 0;
}
