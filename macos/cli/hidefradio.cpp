// hidefradio.cpp - HiDef Radio on the Mac, from the command line (macOS port, step 1b).
//
//   hidefradio --list                 the RTL-SDR dongles this Mac can see
//   hidefradio 95.5                   FM 95.5 MHz: HD Radio with the blend (Auto), HD1
//   hidefradio 1260k                  AM 1260 kHz (the V4's upconverter is handled by its driver)
//   options:  -d N        dongle number (from --list; default 0)
//             -p N        HD program 1-8 (default 1 = HD1)
//             -s auto|hd|analog       what to play (default auto = the blend, as the app)
//             -g auto|29.7            the tuner gain: auto (the app's search) or dB
//             --tcp host:port         an rtl_tcp server instead of a dongle
//             -v          show the engine's log lines (stderr)
//             --version
//   while it plays (type, then Enter):  1-8 = HD program,  f 101.1 / f 1260k = another station,
//                                       d = all signal details,  q = quit (or Ctrl-C)
//
// It is a thin shell around the engine's plain-C API (core/include/hidef/engine.h), doing what the
// Android app's Kotlin does around the same engine, in the same order:
//   - before every tune: the settings, with the app's defaults (Settings.kt; the Americas
//     region), then hidef_start_stream() - RadioService.startStream();
//   - every 2 s while streaming: hidef_measure_alignment() - RadioService's alignWatcher (the
//     blend needs it);
//   - the audio: AudioPlayer.kt's loop - wait for 0.25 s of audio, then read 4,096 values at a
//     time with a 200 ms timeout - into a ring buffer that Core Audio plays from;
//   - every second: hidef_watch_gain() - RadioService's gainWatcher, the live gain watchdog (in
//     the engine since step 2a-2, build 46; left out of step 1). A gain change is printed.
// Left out (PLAN.md): remembered gains (what the watchdog says may be remembered is not stored
// on the Mac yet), the FCC call-letter list, logos and album art, recording.
//
// THREADS - the same rules as on Android:
//   - main thread = the "engine thread": every control call (open, tune, program, stop), the
//     2 s alignment call, the 1 s gain watchdog (it sets the gain), the status line, the typed
//     commands. One thread, so the engine never
//     gets two control calls at once.
//   - pull thread: AudioPlayer's loop. It is the only caller of hidef_read_audio(), and it waits
//     while the ring is full - the job AudioTrack's blocking write() does on Android.
//   - Core Audio's thread (the AudioQueue callback): only copies from the ring, and plays silence
//     when the ring is empty (counted as a gap). It never waits and never calls the engine, so
//     a slow moment in the engine can't make Core Audio stutter.
// Core Audio is given the engine's 44.1 kHz 16-bit stereo and converts it to the Mac's own rate.

#include "hidef/engine.h"

#include <AudioToolbox/AudioToolbox.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace {

// ============================== the settings ==============================

// The app's defaults (Settings.kt), for the Americas region; -s / -g / -p change three of them.
struct Options {
    int freqHz = -1;              // the station (Hz)
    int program = 0;              // 0 = HD1 ... 7 = HD8 (the engine's numbering; -p is 1-8)
    int source = 2;               // 2 = auto (the blend), 0 = digital only (HD), 1 = analog only
    int gainTenthsDb = -1;        // -1 = auto: the engine's gain search at every tune
    int dongle = 0;               // -d: the dongle's number in --list
    std::string tcp;              // --tcp host:port; empty = a USB dongle
    bool verbose = false;         // -v: the engine's log lines on stderr
};
constexpr bool UNMATCHED_PLAYS_HD = true;    // Settings.unmatchedPlaysHd: default "play the HD"
constexpr int STEREO_AUTO = 0;               // Settings.stereoMode: default auto
constexpr int DEEMPHASIS_US = 75;            // FmBand.AMERICAS
constexpr int AM_BANDWIDTH_HZ = 5000;        // Settings.amBandwidthHz: default 5000
constexpr bool AM_DEEMPHASIS = true;         // Settings.amDeemphasis: default on
constexpr int AM_BELOW_HZ = 30000000;        // = engine.cpp: below this the engine plays AM

// Our own messages go here: the real stderr, kept before (without -v) fd 2 is pointed at
// /dev/null to hide the engine's log lines, which it prints on stderr (log.hpp).
FILE *g_err = stderr;

// "95.5" / "101.1" = MHz (FM); "1260k" = kHz (AM). The frequency in Hz, or -1.
int parseFrequency(const std::string &text) {
    char *end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || !(v > 0)) return -1;
    const std::string unit(end);
    if (unit == "k" || unit == "K") return (int)std::lround(v * 1e3);
    if (unit.empty() && v < 1000) return (int)std::lround(v * 1e6);
    return -1;                                // "1260" without k, "95.5x" ...
}

// 95500000 -> "95.5 MHz", 1260000 -> "1260 kHz"
std::string frequencyText(int hz) {
    char s[32];
    if (hz < AM_BELOW_HZ) std::snprintf(s, sizeof s, "%d kHz", hz / 1000);
    else std::snprintf(s, sizeof s, "%.1f MHz", hz / 1e6);
    return s;
}

// The engine hands text out malloc'd (engine.h): take it as a std::string and free its copy.
std::string text(char *t) {
    std::string s = t != nullptr ? t : "";
    hidef_free(t);
    return s;
}

// ============================== the audio ==============================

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
    std::vector<int16_t> chunk(READ_VALUES);
    while (g_pulling) {
        const int n = hidef_read_audio(chunk.data(), READ_VALUES, READ_TIMEOUT_MS);
        if (n <= 0) continue;                                   // nothing in 200 ms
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

void startPulling() {
    g_pulling = true;
    g_puller = std::thread(pullLoop);
}

// Stops the pull thread (it returns within the 200 ms read timeout) and has Core Audio drop
// what is still in the ring.
void stopPulling() {
    g_pulling = false;
    if (g_puller.joinable()) g_puller.join();
    g_playing = false;
    g_ring.flush = true;
}

// Core Audio's output queue: 44.1 kHz, 16-bit, stereo. Started once and left running; it plays
// silence whenever the ring is empty (before the first station, during a retune).
AudioQueueRef g_queue = nullptr;

bool startAudio() {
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
    if (s != noErr) { std::fprintf(g_err, "hidefradio: Core Audio output failed (%d)\n", (int)s); return false; }
    for (int i = 0; i < QUEUE_BUFFERS; i++) {
        AudioQueueBufferRef b = nullptr;
        s = AudioQueueAllocateBuffer(g_queue, QUEUE_FRAMES * 4, &b);
        if (s != noErr) { std::fprintf(g_err, "hidefradio: Core Audio buffer failed (%d)\n", (int)s); return false; }
        playCallback(nullptr, g_queue, b);                     // silence to begin with, queued
    }
    s = AudioQueueStart(g_queue, nullptr);
    if (s != noErr) { std::fprintf(g_err, "hidefradio: Core Audio start failed (%d)\n", (int)s); return false; }
    return true;
}

void stopAudio() {
    if (g_queue == nullptr) return;
    AudioQueueStop(g_queue, true);                             // true = at once
    AudioQueueDispose(g_queue, true);
    g_queue = nullptr;
}

// ============================== the radio ==============================

// The settings and the stream, in RadioService.startStream()'s order. On the control thread.
// The pull thread must be stopped (a new tune starts a new one).
void tune(const Options &o, int freqHz, int program) {
    hidef_set_audio_source(o.source);
    hidef_set_blend_unmatched(UNMATCHED_PLAYS_HD);
    hidef_set_stereo_mode(STEREO_AUTO);
    hidef_set_deemphasis(DEEMPHASIS_US);
    hidef_set_am_bandwidth(AM_BANDWIDTH_HZ);
    hidef_set_am_deemphasis(AM_DEEMPHASIS);
    hidef_set_channel_calls("", false);      // no FCC list on the Mac yet (the app: "" / false)
    hidef_set_hd_owner("", -1);              // no saved logos yet (the app: "" / -1)
    std::printf("tuning %s ...\n", frequencyText(freqHz).c_str());
    std::fflush(stdout);
    // -1 / -1: no remembered gain (GainMemory isn't on the Mac yet) - the full search runs.
    std::printf("%s\n", text(hidef_start_stream(freqHz, o.gainTenthsDb, -1, -1)).c_str());
    if (program > 0) hidef_set_program(program);             // the engine starts on HD1
    startPulling();
}

// RadioService.retune()'s order: stop playing, stop the stream, the tune sequence again.
void retune(const Options &o, int freqHz) {
    stopPulling();
    hidef_stop_stream();
    tune(o, freqHz, 0);                      // a new station starts on HD1
}

// hidef_get_signal()'s "key=value" lines -> a map.
std::map<std::string, std::string> signalDetails() {
    std::map<std::string, std::string> kv;
    std::stringstream ss(text(hidef_get_signal()));
    std::string line;
    while (std::getline(ss, line)) {
        const size_t eq = line.find('=');
        if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return kv;
}

// The status line, once a second: station, program, HD sync, blend, MER / BER, gain, gaps.
void printStatus(int freqHz) {
    auto kv = signalDetails();
    auto get = [&](const char *k) { const std::string &v = kv[k]; return v.empty() ? std::string("-") : v; };
    std::string line = frequencyText(freqHz) + "  HD" + std::to_string(hidef_get_program() + 1);
    if (!kv["station"].empty()) line += "  " + kv["station"];
    line += kv["synced"] == "1" ? "  HD sync" : "  no HD";
    line += "  blend " + get("blendState");
    if (freqHz >= AM_BELOW_HZ) line += "  MER " + get("merLower") + "/" + get("merUpper");
    line += "  BER " + get("ber");
    line += "  gain " + get("gainDb") + (kv["gainAuto"] == "1" ? " auto" : "");
    line += "  gaps " + std::to_string(g_gaps.load());
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
}

// RadioService's gainWatcher, once a second (step 2a-2): the engine's gain watchdog - the AUTO
// gain only; it leaves a gain set with -g alone. It sets a new gain itself; here we only print
// the change, like the app's "Gain watchdog: ..." log line (plus where it came from). What it
// says may be remembered is left alone: the Mac has no GainMemory yet (later, with step 2b).
void watchGain() {
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();   // one steady clock, every call
    hidef_gain_watch w;
    if (!hidef_watch_gain(nowMs, &w)) return;       // true = the gain was changed
    const char *why = w.why == HIDEF_WHY_WALKING ? " (no HD sync: walking down)"
                    : w.why == HIDEF_WHY_BER ? " (high BER: trying lower)"
                    : w.why == HIDEF_WHY_TRYING ? " (trying)" : "";
    std::printf("gain watchdog: peak %.1f dBFS, MER %.1f / %.1f, BER %.2f %% -> %.1f dB (was %.1f)%s\n",
                (double)w.peakDbfs, (double)w.merLower, (double)w.merUpper, w.ber * 100.0,
                w.toTenths / 10.0, w.fromTenths / 10.0, why);
}

// Ctrl-C / kill: only a flag here (a signal handler may do almost nothing); the control loop
// sees it within 50 ms and shuts down properly - the dongle must be closed, or it stays busy.
volatile std::sig_atomic_t g_quit = 0;
void onSignal(int) { g_quit = 1; }

void usage(FILE *f) {
    std::fprintf(f,
        "usage: hidefradio --list | --version | [options] <station>\n"
        "  station: 95.5 (MHz, FM) or 1260k (kHz, AM)\n"
        "  -d N  dongle number (--list; default 0)    -p N  HD program 1-8 (default 1)\n"
        "  -s auto|hd|analog  what to play (default auto, the blend)\n"
        "  -g auto|29.7  tuner gain (default auto)    --tcp host:port  an rtl_tcp server\n"
        "  -v  the engine's log lines (stderr)\n"
        "while it plays: 1-8 = HD program, f 101.1 / f 1260k = another station,\n"
        "                d = signal details, q = quit (or Ctrl-C)\n");
}

}  // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);          // a line at a time, also into a pipe or file
    Options o;
    // ---- the command line ----
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "hidefradio: %s needs a value\n", a.c_str()); std::exit(2); }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") { usage(stdout); return 0; }
        if (a == "--version") { std::printf("hidefradio %s\n", hidef_version()); return 0; }
        if (a == "--list") {
            const std::string list = text(hidef_list_dongles());
            if (list.empty()) { std::printf("no RTL-SDR dongle found\n"); return 1; }
            std::stringstream ss(list);
            std::string line;
            while (std::getline(ss, line)) {         // "index<TAB>maker<TAB>product<TAB>serial"
                std::string f[4];
                std::stringstream ls(line);
                for (auto &x : f) std::getline(ls, x, '\t');
                std::printf("%s: %s %s (serial %s)\n", f[0].c_str(), f[1].c_str(), f[2].c_str(), f[3].c_str());
            }
            return 0;
        }
        if (a == "-v") { o.verbose = true; continue; }
        if (a == "-d") { o.dongle = std::atoi(next().c_str()); continue; }
        if (a == "--tcp") { o.tcp = next(); continue; }
        if (a == "-p") {
            const int p = std::atoi(next().c_str());
            if (p < 1 || p > 8) { std::fprintf(stderr, "hidefradio: -p is 1-8 (HD1-HD8)\n"); return 2; }
            o.program = p - 1;
            continue;
        }
        if (a == "-s") {
            const std::string s = next();
            if (s == "auto") o.source = 2;
            else if (s == "hd") o.source = 0;
            else if (s == "analog") o.source = 1;
            else { std::fprintf(stderr, "hidefradio: -s is auto, hd or analog\n"); return 2; }
            continue;
        }
        if (a == "-g") {
            const std::string g = next();
            if (g == "auto") { o.gainTenthsDb = -1; continue; }
            char *end = nullptr;
            const double db = std::strtod(g.c_str(), &end);
            if (end == g.c_str() || *end != 0 || db < 0 || db > 60) {
                std::fprintf(stderr, "hidefradio: -g is auto or a gain in dB, e.g. 29.7\n");
                return 2;
            }
            o.gainTenthsDb = (int)std::lround(db * 10);
            continue;
        }
        if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "hidefradio: unknown option %s\n", a.c_str()); usage(stderr); return 2; }
        o.freqHz = parseFrequency(a);
        if (o.freqHz < 0) { std::fprintf(stderr, "hidefradio: \"%s\" is not a station - e.g. 95.5 or 1260k\n", a.c_str()); return 2; }
    }
    if (o.freqHz < 0) { usage(stderr); return 2; }

    // ---- quiet engine, signals ----
    // The engine logs on stderr (log.hpp). Without -v: keep the real stderr for our own messages
    // (g_err) and point fd 2 at /dev/null.
    if (!o.verbose) {
        const int keep = dup(STDERR_FILENO);
        const int null = open("/dev/null", O_WRONLY);
        if (keep >= 0 && null >= 0) {
            g_err = fdopen(keep, "w");
            setvbuf(g_err, nullptr, _IONBF, 0);
            dup2(null, STDERR_FILENO);
            close(null);
        }
    }
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGPIPE, SIG_IGN);   // second guard: the rtl_tcp socket already has SO_NOSIGPIPE

    // ---- the source ----
    std::string report;
    if (!o.tcp.empty()) {
        const size_t colon = o.tcp.rfind(':');
        const std::string host = o.tcp.substr(0, colon);
        const int port = colon == std::string::npos ? 1234 : std::atoi(o.tcp.c_str() + colon + 1);
        report = text(hidef_open_tcp(host.c_str(), port));
    } else {
        report = text(hidef_open_usb_index(o.dongle));
    }
    std::printf("%s\n", report.c_str());
    if (!hidef_is_dongle_open()) {
        std::fprintf(g_err, "hidefradio: no source open (hidefradio --list shows the dongles)\n");
        return 1;
    }

    // ---- play ----
    if (!startAudio()) { hidef_close_dongle(); return 1; }
    int freqHz = o.freqHz;
    tune(o, freqHz, o.program);
    std::printf("type 1-8 (program), f <station>, d (details) or q, then Enter\n");

    // ---- the control loop: commands, the 2 s alignment call, the status line ----
    using clock = std::chrono::steady_clock;
    auto nextAlign = clock::now() + std::chrono::seconds(2);
    auto nextStatus = clock::now() + std::chrono::seconds(1);
    std::string typed;
    bool stdinOpen = true;                        // false once stdin has ended (e.g. < /dev/null)
    while (!g_quit) {
        pollfd in{STDIN_FILENO, POLLIN, 0};
        if (!stdinOpen) {
            // Nothing more can be typed: just wait the 50 ms (a poll() on an ended stdin would
            // return at once, every time, and spin this loop at full speed).
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        } else if (poll(&in, 1, 50) > 0 && (in.revents & (POLLIN | POLLHUP))) {
            char buf[256];
            const ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
            if (n <= 0) {                         // stdin ended: keep playing, stop reading it
                stdinOpen = false;
            } else {
                typed.append(buf, (size_t)n);
                size_t nl;
                while ((nl = typed.find('\n')) != std::string::npos) {
                    std::string cmd = typed.substr(0, nl);
                    typed.erase(0, nl + 1);
                    while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == ' ')) cmd.pop_back();
                    if (cmd == "q") { g_quit = 1; break; }
                    if (cmd.size() == 1 && cmd[0] >= '1' && cmd[0] <= '8') {
                        hidef_set_program(cmd[0] - '1');
                    } else if (cmd.rfind("f ", 0) == 0) {
                        const int hz = parseFrequency(cmd.substr(2));
                        if (hz < 0) std::fprintf(g_err, "not a station: %s (e.g. f 101.1 or f 1260k)\n", cmd.c_str() + 2);
                        else { freqHz = hz; retune(o, freqHz); nextAlign = clock::now() + std::chrono::seconds(2); }
                    } else if (cmd == "d") {
                        std::printf("---- signal details ----\n%s----\n", text(hidef_get_signal()).c_str());
                    } else if (!cmd.empty()) {
                        std::fprintf(g_err, "commands: 1-8, f <station>, d, q\n");
                    }
                }
            }
        }
        const auto now = clock::now();
        if (now >= nextAlign) {                   // RadioService's alignWatcher
            nextAlign = now + std::chrono::seconds(2);
            if (hidef_is_streaming()) hidef_measure_alignment();
        }
        if (now >= nextStatus) {                  // once a second
            nextStatus = now + std::chrono::seconds(1);
            watchGain();                          // RadioService's gainWatcher (step 2a-2)
            printStatus(freqHz);                  // (after it: the line shows the gain now set)
        }
    }

    // ---- shut down properly: the dongle must be free for the next run ----
    std::printf("stopping ...\n");
    stopPulling();
    hidef_stop_stream();
    hidef_close_dongle();
    stopAudio();
    std::printf("bye\n");
    return 0;
}
