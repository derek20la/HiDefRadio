#include "hidef/engine.h"   // 0b: the plain-C API this file implements (app/src/main/cpp/jni.cpp wraps it for Kotlin)
#include "hidef_version.h"  // generated from version.properties: HIDEF_VERSION, HIDEF_BUILD (the version step)
#include <cstdlib>          // malloc / free: the text and arrays handed out through engine.h
#include <cstring>          // memcpy
#include <string>
#include <thread>          // std::thread - the background streaming thread
#include <atomic>          // std::atomic - numbers shared safely between threads
#include <cmath>           // sqrtf
#include <mutex>           // std::mutex - protects the decoder status (Milestone 6)
#include <vector>          // std::vector - gain list / sample buffer (auto-gain)
#include <condition_variable>  // lets the audio reader sleep until audio arrives (Milestone 7)
#include <chrono>          // timeouts
#include <algorithm>       // std::min
#include <cctype>          // std::isalnum, std::toupper (14b step 4)
#include <deque>           // std::deque - recent album art (9d step 3)
#include <memory>          // std::unique_ptr (build 12: the speed test's own demodulator)
#include <cstdio>          // fopen / fscanf (build 12: reading the core's clock speed)
#include <time.h>          // clock_gettime (build 12: the thread's own processor time)
#include <sched.h>         // sched_getcpu (build 12: which core is this thread on?)
#if defined(__APPLE__)
#include <mach/mach.h>     // thread_info (macOS port: the thread's processor time - threadCpuMs)
#include <pthread.h>       // pthread_mach_thread_np
#endif
#include "log.hpp"          // 0b-3: Logcat on Android, stderr elsewhere (was <android/log.h>)

#include "iqsource.hpp"        // build 17: where the samples come from (the "source split")
#include "iqsource_usb.hpp"    // build 17: ... the dongle on the USB port (the only file that calls librtlsdr)
#include "iqsource_tcp.hpp"    // 1.2: ... or on another computer, over the network (rtl_tcp)
#include "fmdemod.hpp"     // M11: our analog FM demodulator
#include "amdemod.hpp"     // 1.1 (build 18): our analog AM demodulator (synchronous detector, C-QUAM)
#include "aligner.hpp"     // M11 (11c): measures the analog-vs-HD time offset and loudness
#include "blend.hpp"       // M11 (11d): the analog <-> HD blend ("HD Radio: Auto")
#include "drift.hpp"            // build 6: the dongle's clock vs the station's (clock correction)
#include "hdsearch.hpp"         // build 9: the HD search rests on a station without HD
#include "stationid.hpp"        // build 10: whose station is this? (RDS codes, call letters, the audio)
#include "iqrecord.hpp"         // 1.3 (build 34): IQ recording - the samples, as they come, into a file
#include "gainscore.hpp"        // build 39: how far the HD sidebands stand out of the noise (the FM auto-gain)
#include "gainkeeper.hpp"       // macOS port 2a-2: the gain watchdog's rules (was the app's GainKeeper.kt)
#include "sweep.hpp"            // T3-pre (build 64): the gain sweep - its plan, names, sequencer, .csv rows

// nrsc5.h is a C header without C++ guards, so tell the C++ compiler
// "these are C functions" (otherwise the linker can't find them).
extern "C" {
#include "nrsc5.h"         // the HD Radio decoder library
}

// Log to Logcat with the tag "HiDefRadio-native"
#define TAG "HiDefRadio-native"
#define LOGI(...) HIDEF_LOGI(TAG, __VA_ARGS__)    // log.hpp (0b-3)
#define LOGE(...) HIDEF_LOGE(TAG, __VA_ARGS__)

// The open sample source, or nullptr if none is open. Only one at a time.
// Build 17: until build 16 this was librtlsdr's own handle (rtlsdr_dev_t *) and the driver
// was called from all over this file. Now every driver call goes through this one object -
// see iqsource.hpp for why, and iqsource_usb.hpp for the dongle itself. Written only by
// openDongleNative / closeDongleNative on the engine thread, with the stream stopped.
static std::unique_ptr<iq::Source> g_src;
// 1.2: held while g_src is set or reset (engine thread) and while the status text asks it what
// it is / whether it was lost (any thread) - so a status call can never meet a source being
// deleted. Everything else uses g_src only on the engine / streaming threads, as before.
static std::mutex g_srcMutex;

// ---- Streaming state (Milestone 4) ----
// HD Radio (nrsc5) needs exactly this sample rate.
static const uint32_t SAMPLE_RATE = 1488375;

static std::thread g_streamThread;               // runs the source's stream() (USB: rtlsdr_read_async)
static std::atomic<bool> g_streaming{false};     // true while samples are flowing
static std::atomic<long long> g_bytes{0};        // total bytes received
// 1.5.2 (the gain sweep's .csv): since the sweep last took them - the bytes, those at 0 or 255
// (clipped), and the sum of (2 x value - 255)^2 (the RMS). Counted for every block (a few integer
// adds); only the sweep reads them.
static std::atomic<unsigned long long> g_lvBytes{0}, g_lvClip{0}, g_lvSq{0};
static std::atomic<float> g_level{0.0f};         // signal level of the latest block
static std::atomic<float> g_peakDbfs{-99.0f};    // peak-to-peak of latest block, dB below full scale
// M10c: the LOUDEST block since Kotlin's gain watchdog last asked
// (takePeakMaxNative). One block is only ~88 ms; the watchdog looks once a
// second and must not miss a short loud moment in between.
static std::atomic<float> g_peakMax{-99.0f};

static void stopStreaming();   // defined further down

// 1.3 (build 34): the IQ recorder (iqrecord.hpp). onSamples() hands it every block while a
// recording is going on; stopStreaming() ends the recording (a new station, the radio off).
static iqrec::Recorder g_iqRec;

// ---- Decoder state (Milestone 6) ----
static nrsc5_t *g_nrsc5 = nullptr;   // the nrsc5 decoder, fed by onSamples()

// Milestone 9b: FM or AM. Only FM for now (AM arrives in 9c), but the MER
// fix below needs to know, because nrsc5 swaps the sideband labels in FM only.
static int g_mode = NRSC5_MODE_FM;          // 9c: set per tune by startStreamNative (AM below AM_BELOW_HZ)
static const int AM_BELOW_HZ = 30000000;

// Milestone 9b: a station can carry up to 8 audio programs:
// program 0 = HD1 (the "MPS"), 1 = HD2 (SPS1) ... 7 = HD8 (SPS7).
static const int MAX_PROGRAMS = 8;

// Everything we know about ONE program.
struct ProgramInfo {
    bool onAir = false;         // true once nrsc5 has seen this program
    int type = -1;              // program type number (-1 = not known yet), e.g. Top 40
    std::string sigName;        // name from the station's SIG table, e.g. "MPS", "SPS1", or a real name
    std::string title, artist;  // now playing (from the ID3 tags)
    long long audioValues = 0;  // 16-bit audio values decoded for this program

    // 9d: audio bit rate, measured like the nrsc5 command-line program does:
    // count the compressed audio (HDC) packets and their bytes; every 32
    // packets, work out the kbps and start counting again.
    long long hdcBytes = 0;     // bytes in the packets counted so far
    int hdcPackets = 0;         // packets counted so far (0..31)
    float kbps = 0;             // latest result (0 = not measured yet)
    long long crcErrors = 0;    // damaged packets since the tune (each = a tiny dropout)
    // Build 21: is this program STEREO? (for the VFD's stereo dot). The HD codec (FAAD2) turns a
    // mono stream into two IDENTICAL channels (output.c, "upMatrix": the same sample written to
    // left and right), so a program whose left and right differ is a stereo one. Counted per
    // decoded frame (countStereoFrame); STEREO_FRAMES of them since the tune = a stereo
    // program, and it stays so until the next tune - like an old radio's stereo lamp, which
    // shows what the station sends, not whether this moment of talk happens to be centred.
    int stereoFrames = 0;
};

// Build 21: the HD program counts as stereo after this many decoded frames (~23 ms each) whose
// left and right differ. Three, so a single odd frame can't light the VFD's stereo dot.
static const int STEREO_FRAMES = 3;

// Build 21: does this decoded HD frame (16-bit stereo, interleaved) carry stereo? A mono program
// comes out of FAAD2 with left == right exactly, and nrsc5's left/right fix and applyHdGain()
// treat both channels the same, so they stay equal. "Differs" = more than 1 % of the sample
// pairs apart by more than 8 LSB (-72 dBFS) - far above rounding, far below any real stereo.
// Silence (zeros) is mono.
static bool countStereoFrame(const int16_t *data, size_t count) {
    size_t pairs = count / 2, apart = 0;
    for (size_t i = 0; i + 1 < count; i += 2) {
        int d = (int)data[i] - (int)data[i + 1];
        if (d > 8 || d < -8) apart++;
    }
    return pairs > 0 && apart * 100 > pairs;
}

// 9d: a moment in time, for "how long since..." (steady = never jumps when
// the phone's clock is changed).
using Clock = std::chrono::steady_clock;

// 9d: milliseconds from `start` until now.
static long long msSince(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
}

// 9d: sync-loss grace period (idea from the SDR# plugin). A weak station can
// lose sync for a split second and get it straight back; we keep SHOWING
// "synced" for this long after a loss, so the display doesn't flicker.
static const long long SYNC_GRACE_MS = 1500;

// P3 line (dev builds, 2026-12-11): the figures nrsc5 sends once per AM frame (8 blocks, ~1.49 s;
// NRSC5_EVENT_AM_FRAME), added up - over the whole tune, and over the last AM_WINDOW frames (~15 s,
// cleared when the sync is lost, so the window never shows an old moment). MER is added as error
// sums, not as dB: 10 log10(symbols / summed error), over all the frames together.
static const int AM_WINDOW = 10;
struct AmFigures {
    int frames = 0, p3Frames = 0;              // AM frames, and those with a P3 frame decoded
    double p1Bits = 0, p1Errors = 0, p3Bits = 0, p3Errors = 0;
    double merErr[4] = {0, 0, 0, 0};           // primary lower, primary upper, secondary, tertiary
    double merCount[4] = {0, 0, 0, 0};
    long long hdrOk[2] = {0, 0}, hdrBad[2] = {0, 0}, pkt[2] = {0, 0}, pktOk[2] = {0, 0};   // [0] P1, [1] P3
    long long p3Enhanced = 0;                  // P3 headers of stream 1 (the enhanced layer)

    void add(const AmFigures &f) {
        frames += f.frames; p3Frames += f.p3Frames;
        p1Bits += f.p1Bits; p1Errors += f.p1Errors; p3Bits += f.p3Bits; p3Errors += f.p3Errors;
        for (int g = 0; g < 4; g++) { merErr[g] += f.merErr[g]; merCount[g] += f.merCount[g]; }
        for (int c = 0; c < 2; c++) { hdrOk[c] += f.hdrOk[c]; hdrBad[c] += f.hdrBad[c]; pkt[c] += f.pkt[c]; pktOk[c] += f.pktOk[c]; }
        p3Enhanced += f.p3Enhanced;
    }
    float merDb(int g) const {                 // -99 = no symbols
        return merCount[g] > 0 && merErr[g] > 0 ? (float)(10.0 * std::log10(merCount[g] / merErr[g])) : -99.0f;
    }
    static float ratio(double n, double d) { return d > 0 ? (float)(n / d) : -1.0f; }   // -1 = nothing yet
};

// What nrsc5 has told us so far. Written by the decoder callback (streaming
// thread), read by getStatusNative() (UI thread) -> protected by g_statusMutex.
struct DecoderStatus {
    bool synced = false;        // locked onto an HD signal right now?
    int syncCount = 0;          // how many times we gained sync
    int merCount = 0;           // M10c step 2: MER readings since tuning (one every ~1.5 s)
    float freqOffsetHz = 0;     // tuning error nrsc5 measured
    float merLower = 0, merUpper = 0;   // modulation error ratio (dB), higher = better
    float ber = -1;             // bit error rate, lower = better (-1 = none yet)
    // 9d: BER statistics since the tune (like nrsc5-dui): average, best, worst.
    double berSum = 0;
    int berCount = 0;
    float berMin = 0, berMax = 0;
    int psmi = 0;               // 9d: service mode number (e.g. 3 = MP3), 0 = not known yet
    long long syncMs = -1;      // 9d: ms from tune to the FIRST sync (-1 = not yet)
    long long audioMs = -1;     // 9d: ms from tune to the first decoded audio (-1 = not yet)
    Clock::time_point lostSyncAt;   // 9d: when sync was last lost (for the grace period)
    std::string stationName;    // e.g. "KIIS"
    std::string slogan;
    ProgramInfo programs[MAX_PROGRAMS];   // 9b: one entry per program (HD1..HD8)
    // P3 line (dev builds, 2026-12-11): AM frame figures - since the tune, and the last AM_WINDOW
    // frames (a ring; amWindowN of them filled, amWindowNext = where the next one goes).
    AmFigures amTotal;
    AmFigures amWindow[AM_WINDOW];
    int amWindowN = 0, amWindowNext = 0;
    bool amP3Now = false;                 // the latest AM frame carried P3
};
static DecoderStatus g_status;
static std::mutex g_statusMutex;

// 9d: when the current tune started (set in startStreamNative), and the gain
// it chose.
// M10b: startStreamNative / setGainNative now run on Kotlin's "engine" thread
// while the screen reads these on the UI thread -> atomics (safe to share).
// The tune time is kept as a plain number (clock ticks), because a
// Clock::time_point can't be atomic.
static std::atomic<long long> g_tuneTicks{(long long)Clock::now().time_since_epoch().count()};
static std::atomic<int> g_gainTenths{-1};      // tuner gain in tenths of a dB (-1 = tuner AGC)
static std::atomic<bool> g_gainAuto{true};     // chosen by our auto-gain (true) or set by hand (false)
// 14c: DIRECT SAMPLING. Dongles with an R820T tuner (the RTL-SDR Blog V3 and its relatives)
// can't tune below about 24 MHz with the tuner. For AM the driver then switches the tuner
// off by itself and feeds the antenna straight into the dongle's converter chip
// (rtlsdr_set_center_freq in librtlsdr.c: "direct sampling", input Q - the one the V3 has
// wired to its antenna socket). The tuner is out of the signal path, so there is NO tuner
// gain to set: no auto-gain search, no watchdog, no manual gain. (The V4 never does this:
// its R828D tuner has a built-in upconverter for AM, and its gain works as usual.)
static std::atomic<bool> g_direct{false};
// Build 32: THE SAME THING OVER rtl_tcp. A V3 behind an rtl_tcp server goes to direct sampling
// on AM by itself too, but the server can't tell us (iqsource_tcp.hpp: directSampling() is always
// false), and the gain commands then do nothing there. The AM auto-gain notices it instead: the
// gains it tried span 20 dB or more and the peaks it measured hardly moved (GAIN_NO_EFFECT_*;
// build 42: doAutoGainAm(), with a look at the tuner's lowest step for it). Then
// it is treated like direct sampling: g_gainTenths = -1 (the Gain row says so, the watchdog stands
// still, nothing goes into GainMemory). Only on the rtl_tcp source AND on AM: on USB the driver
// tells us (g_direct), and on FM the tuner is always in use.
static std::atomic<bool> g_gainNoEffect{false};

// 1.5.2 (build 89): THE GAIN LOG's queue (engine.h: hidef_take_gain_changes). 1.5.2 S1 (C4): EVERY
// write to the tuner's gain goes through applyTunerGainLogged(), which queues it with why - each of
// the search's bursts too, and its pick even when the gain stays the same. noteGain() sets the gain
// shown (g_gainTenths / g_gainAuto) as before; it queues only what no tuner write logged: a change
// of mode, and "no tuner gain" (-1). Read-only for everything else: no decision looks here.
static std::mutex g_gainLogMutex;
static std::deque<hidef_gain_change> g_gainLog;            // oldest first, at most GAIN_LOG_MAX
constexpr size_t GAIN_LOG_MAX = 128;
// The last tune's own lines (its search's bursts and pick), kept apart for the next recording's
// header: they happen before the recording starts (C4). Cleared when a tune starts.
static std::vector<hidef_gain_change> g_gainLogTune;
static bool g_gainLogInTune = false;                      // (under g_gainLogMutex) a tune is running
static std::atomic<int> g_tunerTenths{-1};                // the last gain written to the tuner
static std::atomic<int> g_tunerReason{HIDEF_GAIN_TUNE};   // and why (the header's "Start gain")
static_assert(HIDEF_GAIN_CLIP == gainkeeper::CAUSE_CLIP && HIDEF_GAIN_NEAR_TOP == gainkeeper::CAUSE_NEAR_TOP &&
              HIDEF_GAIN_QUIET_UP == gainkeeper::CAUSE_QUIET_UP && HIDEF_GAIN_SYNC_WALK == gainkeeper::CAUSE_SYNC_WALK &&
              HIDEF_GAIN_BACK == gainkeeper::CAUSE_BACK && HIDEF_GAIN_TRY == gainkeeper::CAUSE_TRY,
              "gainkeeper.hpp's CAUSE_... must match engine.h's HIDEF_GAIN_...");

int64_t hidef_clock_ms(void) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

static void queueGainChange(int from, int to, int cause, bool fromAuto, bool autoGain, const char *metrics) {
    hidef_gain_change c{hidef_clock_ms(), from, to, cause, fromAuto, autoGain, {0}};
    if (metrics != nullptr) snprintf(c.metrics, sizeof(c.metrics), "%s", metrics);
    std::lock_guard<std::mutex> lock(g_gainLogMutex);
    if (g_gainLog.size() >= GAIN_LOG_MAX) g_gainLog.pop_front();
    g_gainLog.push_back(c);
    if (g_gainLogInTune && g_gainLogTune.size() < GAIN_LOG_MAX) g_gainLogTune.push_back(c);
}

// A tune's lines start (clears the last tune's) / end (later lines are not the tune's own).
static void gainLogTune(bool starting) {
    std::lock_guard<std::mutex> lock(g_gainLogMutex);
    if (starting) g_gainLogTune.clear();
    g_gainLogInTune = starting;
}

static void noteGain(int toTenths, bool autoGain, int cause) {
    const int from = g_gainTenths.exchange(toTenths);
    const bool wasAuto = g_gainAuto.exchange(autoGain);
    if (from == toTenths && wasAuto == autoGain) return;
    if (wasAuto != autoGain)        // the gain itself was logged by its tuner write: "28.0 -> 28.0 dB  mode Manual"
        queueGainChange(toTenths < 0 ? from : toTenths, toTenths, HIDEF_GAIN_MODE, wasAuto, autoGain, nullptr);
    else if (toTenths < 0) queueGainChange(from, toTenths, cause, wasAuto, autoGain, nullptr);
    // else: the tuner write that made it was logged by applyTunerGainLogged()
}

// 1.5.2 S1 (C4): THE ONE PLACE the tuner's gain is written. Sets it (the source picks the nearest
// step), reads back the step really set and queues the line, always - even when the gain stays the
// same. Returns setGain()'s answer (0 = done). [metrics]: the figures behind it, or nullptr.
static int applyTunerGainLogged(int tenths, int reason, const char *metrics = nullptr) {
    const int rc = g_src->setGain(tenths);
    const int actual = rc == 0 ? g_src->gain() : tenths;
    const int from = g_tunerTenths.exchange(actual);
    g_tunerReason = reason;
    const bool autoGain = g_gainAuto.load();
    queueGainChange(from, actual, reason, autoGain, autoGain, metrics);
    return rc;
}

int hidef_take_gain_changes(hidef_gain_change *out, int max) {
    if (out == nullptr || max <= 0) return 0;
    std::lock_guard<std::mutex> lock(g_gainLogMutex);
    int n = 0;
    while (n < max && !g_gainLog.empty()) { out[n++] = g_gainLog.front(); g_gainLog.pop_front(); }
    return n;
}

int hidef_get_gain_now(bool *autoGain) {
    if (autoGain != nullptr) *autoGain = g_gainAuto.load();
    return g_gainTenths.load();
}
// M10c: how the auto-gain found its starting gain on this tune.
static std::atomic<bool> g_gainRemembered{false};   // true = the remembered gain was fine (no search)
static std::atomic<int> g_gainSearchMs{-1};         // how long the auto-gain took (-1 = manual gain)
// Build 39: true = this tune's gain was chosen by the FM quality sweep (doAutoGainFm() found HD
// sidebands and picked the gain where they stand out best). The watchdog (GainKeeper.kt) then
// treats that gain as tested: it doesn't climb above it on the peak alone, and only such a gain
// is remembered (GainMemory.kt). False on manual gain and on FM stations without HD.
// Build 42: on AM true whenever doAutoGainAm() chose the gain - by its HD figure, or without HD
// the middle gain. Either way the watchdog must not climb above it because the peak looks quiet
// (on the V4's AM input the peak hardly follows the gain past ~30 dB - that is how the peak rule
// got to 49.6 dB), and GainKeeper.kt's AM rules (its tick's [am]) take care of that.
static std::atomic<bool> g_gainSwept{false};
// Build 39a: ... and how far the HD sideband stood out of the noise at that gain (tenths of a
// dB) - GainMemory keeps it with the gain, so the next tune can tell with ONE look whether the
// gain is still good. g_gainSweptTenths = the gain it belongs to (the watchdog may move on).
static std::atomic<int> g_gainQuality{-1};
static std::atomic<int> g_gainSweptTenths{-1};
// macOS port 2a-2: counts the tunes (hidef_start_stream), so the gain watchdog (hidef_watch_gain)
// sees every new station - even one tuned entirely between two of its once-a-second calls.
static std::atomic<int> g_tuneGen{0};

// M10b: milliseconds since the current tune started.
static long long msSinceTune() {
    return msSince(Clock::time_point(Clock::duration(g_tuneTicks.load())));
}

// Milestone 9b: the program we PLAY (0 = HD1). All programs are decoded;
// only this one's audio goes into the ring buffer. Changed by setProgramNative().
static std::atomic<int> g_program{0};

// ---- Milestone 9d step 3: station logos and album art ----
// Stations send pictures as "LOT" files (complete files, sent piece by piece
// and repeated). nrsc5 tells us, for each file, which SIG service carries it
// and what the station says it is (decision 16):
//   NRSC5_MIME_STATION_LOGO  = the station / program logo
//   NRSC5_MIME_PRIMARY_IMAGE = album art (or an ad picture during breaks)
// The song info (ID3) can point at the picture that goes with it ("XHDR"):
//   param 0 + a LOT number = show that picture, param 1 = no picture (show the logo).
// Kept apart from DecoderStatus because getStatusNative() copies DecoderStatus
// every second, and pictures are big. Protected by g_statusMutex too.
struct Picture {
    int lot = -1;                   // LOT number the station gave the file
    std::string name;               // file name, e.g. "SLKRTH$$...png"
    std::vector<uint8_t> bytes;     // the file itself (PNG or JPEG); empty = none
};

static const int ART_WANT_ANY = -2;     // no XHDR seen yet -> show the newest album art
static const int ART_WANT_NONE = -1;    // station said "no picture" -> show the logo
static const size_t MAX_RECENT_ART = 6; // album art pictures kept per program

struct ProgramPictures {
    Picture logo;                   // this program's logo
    std::deque<Picture> recentArt;  // newest last
    int wantedArt = ART_WANT_ANY;   // ART_WANT_ANY, ART_WANT_NONE, or the LOT number to show
};
static ProgramPictures g_pictures[MAX_PROGRAMS];
static Picture g_stationLogo;           // a logo carried by a DATA service (not tied to one program)
static int g_otherLots = 0;             // LOT files we don't show (weather, traffic, unknown...)
static std::string g_lastLot;           // the latest LOT file, for the debug text

// Goes up by one whenever any picture changes (or we retune). Kotlin checks it
// every second and only fetches the pictures again when it has changed.
static std::atomic<int> g_pictureGen{0};

// Is this file name an iHeart-style logo? (iHeart logo files start with "SL",
// e.g. "SLKRTH$$...png" - a fallback for stations that label logos wrongly.)
static bool looksLikeLogo(const char *name) {
    return name != nullptr && name[0] == 'S' && name[1] == 'L';
}

// 0b (macOS port): text handed out through engine.h - a malloc'd copy of the UTF-8, which the
// caller frees with hidef_free(). Until 0b the entry points made Java strings right here; the
// careful conversion of station text into one (9b's toJString) is now in
// app/src/main/cpp/jni.cpp, used for the same three calls as before.
static char *dupText(const std::string &s) {
    char *p = static_cast<char *>(std::malloc(s.size() + 1));
    if (p != nullptr) std::memcpy(p, s.c_str(), s.size() + 1);
    return p;
}

void hidef_free(void *p) { std::free(p); }

// The version step: "1.4.2 (build 44)" - put together by the compiler from the generated header,
// so it is a constant (nothing to free).
const char *hidef_version(void) { return HIDEF_VERSION " (build " HIDEF_BUILD_TEXT ")"; }

// 1.5.2 (build 89): the gain log's text (engine.h). A gain as the file shows it.
static std::string gainLogGain(int tenths) {
    if (tenths < 0) return "none";                          // tuner AGC / direct sampling
    char b[16];
    snprintf(b, sizeof(b), "%.1f", tenths / 10.0f);
    return b;
}

// 1.5.2: a header written before the station's name arrived (an HD name comes a few seconds
// after the tune) gets it later as one line of the table, "   7.0s  Station: <name>" - see
// hidef_gain_log_take. Set by the header, cleared once that line is written.
static std::atomic<bool> g_gainLogNeedsStation{false};

// 1.5.2 S1 (GAIN-DESIGN section 3): the words for each reason (engine.h's HIDEF_GAIN_...).
static const char *gainLogWhy(const hidef_gain_change &c) {
    static const char *const WHY[] = {"watchdog", "clipping", "near the top", "too quiet (up)",
        "no-sync walk down", "walk back", "MER/BER try", "set by hand", "new tune",
        "tune search", "tune search pick", "remembered check", "remembered verified", "remembered rejected",
        "AM knee check", "stage 2 trim", "overload down", "mode", "gain sweep"};
    if (c.cause == HIDEF_GAIN_MODE) return c.autoGain ? "mode Auto" : "mode Manual";
    return c.cause >= 0 && c.cause <= HIDEF_GAIN_SWEEP ? WHY[c.cause] : "watchdog";
}

// One line: "<t>s  <old> -> <new> dB  <reason>  [metrics]"; before the recording's start = 0.0s.
static std::string gainLogLine(const hidef_gain_change &c, int64_t startMs) {
    const double sec = std::max<int64_t>(0, c.atMs - startMs) / 1000.0;
    const std::string gains = gainLogGain(c.fromTenths) + " -> " + gainLogGain(c.toTenths) + " dB";
    char b[200];
    snprintf(b, sizeof(b), "%7.1fs  %-18s  %s%s%s\n", sec, gains.c_str(), gainLogWhy(c),
             c.metrics[0] != 0 ? "  " : "", c.metrics);
    return b;
}

char *hidef_gain_log_header(int freqHz, const char *station, int program, const char *what) {
    g_gainLogNeedsStation = station == nullptr || station[0] == 0;
    char b[160];
    std::string s = "HiDef Radio gain log\n";
    if (freqHz < AM_BELOW_HZ) snprintf(b, sizeof(b), "Frequency: %d kHz AM", (freqHz + 500) / 1000);
    else snprintf(b, sizeof(b), "Frequency: %.1f MHz FM", freqHz / 1e6);
    s += b;
    if (program > 0) { snprintf(b, sizeof(b), ", HD%d", program + 1); s += b; }
    s += "\n";
    if (station != nullptr && station[0] != 0) { s += "Station: "; s += station; s += "\n"; }
    s += "App: HiDef Radio "; s += hidef_version(); s += "\n";       // "1.5.2 (build 95)"
    if (what != nullptr && what[0] != 0) { s += "Recording: "; s += what; s += "\n"; }
    bool autoGain = true;
    const int gain = hidef_get_gain_now(&autoGain);
    s += "Gain mode: "; s += autoGain ? "Auto" : "Manual"; s += "\n";
    s += "Start gain: ";
    if (gain < 0) s += "none (tuner AGC or direct sampling)";
    else {
        hidef_gain_change last{};
        last.cause = g_tunerReason.load();
        s += gainLogGain(gain) + " dB (" + gainLogWhy(last) + ")";
    }
    s += "\n\n";
    s += "    Time  Gain                Why\n";
    std::vector<hidef_gain_change> tune;                 // C4: the last tune's lines, at 0.0s
    {
        std::lock_guard<std::mutex> lock(g_gainLogMutex);
        tune = g_gainLogTune;
    }
    for (const hidef_gain_change &c : tune) s += gainLogLine(c, INT64_MAX);
    return dupText(s);
}

char *hidef_gain_log_take(int64_t startMs) {
    hidef_gain_change c[GAIN_LOG_MAX];
    const int n = hidef_take_gain_changes(c, (int)GAIN_LOG_MAX);
    std::string name;
    if (g_gainLogNeedsStation) {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        name = g_status.stationName;
    }
    if (n == 0 && name.empty()) return nullptr;
    std::string s;
    for (int k = 0; k < n; k++) s += gainLogLine(c[k], startMs);
    if (!name.empty()) {            // after this batch's changes: they happened before it arrived
        g_gainLogNeedsStation = false;
        const double sec = std::max<int64_t>(0, hidef_clock_ms() - startMs) / 1000.0;
        char b[160];
        snprintf(b, sizeof(b), "%7.1fs  Station: %s\n", sec, name.c_str());
        s += b;
    }
    return dupText(s);
}

// "HD1" .. "HD8"
static std::string hdName(int program) {
    return "HD" + std::to_string(program + 1);
}

// Program type number -> text, e.g. 10 -> "Top 40" (nrsc5's own list).
static std::string typeName(int type) {
    if (type < 0) return "";
    const char *name = nullptr;
    nrsc5_program_type_name((unsigned)type, &name);
    return name ? name : "";
}

// 9d: service mode number -> its usual name. FM: 1 -> "MP1", 3 -> "MP3",
// 11 -> "MP11". AM: 1 -> "MA1", 2 -> "MA3" (AM uses its own numbering).
static std::string modeName(int psmi) {
    if (psmi <= 0) return "";
    if (g_mode == NRSC5_MODE_AM) return psmi == 1 ? "MA1" : psmi == 2 ? "MA3" : "MA?";
    return "MP" + std::to_string(psmi);
}

// 9d: should the screen say "synced"? Yes while really synced, and also for
// SYNC_GRACE_MS after losing it (the grace period).
static bool syncShown(const DecoderStatus &st) {
    if (st.synced) return true;
    return st.syncCount > 0 && msSince(st.lostSyncAt) < SYNC_GRACE_MS;
}

// ---- Audio ring buffer (Milestone 7) ----
// nrsc5 hands us decoded audio (16-bit, stereo interleaved L,R,L,R..., 44,100 Hz)
// on the streaming thread. Kotlin's audio thread takes it out and plays it.
// A "ring" buffer: when the write position reaches the end it wraps to the start.
static const size_t AUDIO_RING_VALUES = 44100 * 2 * 4; // 4 seconds of stereo audio
static std::vector<int16_t> g_ring(AUDIO_RING_VALUES);
static size_t g_ringRead = 0, g_ringWrite = 0, g_ringCount = 0;
static long long g_audioDropped = 0;                   // values thrown away (buffer full)

// 9b step 3: smooth program switching. Instead of emptying the ring (which
// made a 0.5 s gap), we fade the old program OUT over its last 20 ms still in
// the ring, and fade the new program IN over its first 20 ms. Both programs
// are decoded in step, so the new one simply continues where the old one ends.
static const size_t FADE_VALUES = 44100 * 2 * 20 / 1000;   // 20 ms of stereo = 1,764 values
static size_t g_fadeInLeft = 0;                            // new-program values still to fade in
static std::mutex g_audioMutex;
static std::condition_variable g_audioCv;              // "new audio arrived" signal

// ======================= M11 (11a): analog FM =======================
// The same IQ samples that feed nrsc5 also go through our own FM demodulator
// (fmdemod.hpp), on the streaming thread. Its audio (44,100 Hz, float,
// 1.0 = 75 kHz deviation; 11b: STEREO, interleaved L R) lands in a second ring.
// readAudioNative() serves ONE of the two rings, chosen by the "HD Radio" setting (setAudioSourceNative):
//   SOURCE_HD     = digital only (the HD ring, as before; 11d: demodulator + aligner OFF)
//   SOURCE_ANALOG = analog only
//   SOURCE_AUTO   = 11d: the blend (blend.hpp) - analog at once, HD1 when it's
//                  good and aligned; HD2+ play live from the HD ring as always
static const int SOURCE_HD = 0, SOURCE_ANALOG = 1, SOURCE_AUTO = 2;
static std::atomic<int> g_audioSource{SOURCE_HD};
static fm::Demod g_fm;                                    // only the streaming thread touches it (reset before the thread starts)
static const size_t FM_RING_FRAMES = 44100 * 4;           // 4 seconds of audio (11b: stereo frames, 2 values each)
static std::vector<int16_t> g_fmRing(FM_RING_FRAMES * 2);
static size_t g_fmRingRead = 0, g_fmRingWrite = 0, g_fmRingCount = 0;   // in frames
static long long g_fmDropped = 0;
static size_t g_sourceFadeLeft = 0;                       // stereo values still to fade in after a source switch
// Analog level: 1.0 = 75 kHz deviation = "100 % modulation". Stations run their
// peaks right up to (and a bit over) that, so 0.7 keeps them out of the clipper.
// The sign is PLUS: the carrier swinging UP in frequency = a positive audio sample, as the
// FM standard says. (Checked 2026-10-02: in a KLOS 95.5 recording the station at +400 kHz
// in the samples is 95.9, so the dongle's spectrum is the right way up and our
// discriminator's sign is the true one.) Until then this was -0.7, to match nrsc5's HD
// audio - which turned out to be the inverted one: see applyHdGain().
static const float FM_OUTPUT_GAIN = 0.7f;
// Stats for the signal details (written by the streaming thread, read by the UI).
static std::atomic<float> g_fmCarrierDb{-99.0f};          // level of the filtered FM channel (dB, 0 = full scale)
static std::atomic<float> g_fmOffsetHz{0.0f};             // carrier offset the demodulator sees
static std::atomic<float> g_fmQuietDb{-99.0f};            // 9k: FM quieting (noise 60-100 kHz, dB re 75 kHz; lower = better)
// 11b: stereo. The setting (setStereoModeNative) is handed to the demodulator at the
// start of every block on the streaming thread; the demodulator reports back whether a
// 19 kHz pilot is there, how strong (1.0 = 75 kHz deviation, stations send 0.08-0.10)
// and the stereo amount in use (0 = mono ... 1 = full stereo; the blend on noisy signals).
static std::atomic<int> g_stereoMode{fm::STEREO_AUTO};
static std::atomic<int> g_deemphUs{75};                    // 11b step 2: 75 (Americas) or 50 us, by region
static std::atomic<int> g_enhancedAudio{0};                // P3 audio: decode the AM HD enhanced layer
static std::atomic<int> g_fmPilot{0};
static std::atomic<float> g_fmPilotLevel{0.0f};
static std::atomic<float> g_fmStereo{0.0f};
// ======================= 1.1 (build 18): analog AM =======================
// Below 30 MHz the analog side is amdemod.hpp instead of fmdemod.hpp: the same IQ stream, the
// same analog ring (g_fmRing - "the analog ring"), the same clock correction, aligner and blend.
// Until build 17 AM was HD only (decision 14); now the three audio sources work on AM as on FM.
// Output level: 1.0 = 100 % modulation -> 0.5 (a plain AM station modulated to 100 % peaks at
// -6 dBFS; a C-QUAM station's hard-panned sound, which comes out at 2.0, just reaches full
// scale - see amdemod.hpp). The blend's level match does the rest. Only the streaming thread
// touches g_am (reset before the thread starts); the figures for the screen are atomics.
static am::Demod g_am;
static const float AM_OUTPUT_GAIN = 0.5f;
// In Auto on AM the analog plays ~3 s behind live (blend::Blender::setRestartLatency): nrsc5's
// AM audio is IN STEP with the station's analog (KMZT: 0 +- 0.1 s), so the 2 s dropout
// look-ahead needs the room. (FM keeps its 0.3 s: the HD runs 2.5 s ahead there.)
static const long long AM_BLEND_LATENCY_FRAMES = 44100 * 3;
static const double AM_ALIGN_SIGMA_FRAMES = 60.0;          // how much one AM alignment measurement scatters (drift.hpp)
static std::atomic<int> g_amBandwidthHz{am::DEFAULT_BANDWIDTH_HZ};   // setAmBandwidthNative: the audio low-pass
static std::atomic<bool> g_amDeemph{true};                 // build 21: setAmDeemphasisNative - NRSC-1 de-emphasis (on = the app's default)
static std::atomic<int> g_amLocked{0};                     // a carrier is there and the PLL holds it
static std::atomic<float> g_amCarrierDb{-99.0f};           // carrier amplitude, dB re full scale
static std::atomic<float> g_amSnrDb{-99.0f};               // carrier-to-noise in 5 kHz (the AM S-meter)
static std::atomic<float> g_amOffsetHz{0.0f};              // the carrier's distance from the tuned frequency
static std::atomic<int> g_amPilot{0};                      // a C-QUAM 25 Hz pilot is there
static std::atomic<float> g_amPilotLevel{0.0f};            // its level (1.0 = 100 % modulation; nominal 0.04)
static std::atomic<float> g_amStereo{0.0f};                // C-QUAM stereo amount playing (0 mono .. 1 full)
// M12: RDS (rds.hpp, inside the demodulator). The streaming thread copies the decoder's
// status here whenever it changed; the UI reads it in getSignalNative. g_rdsMutex is a
// LEAF lock (never held while taking another).
static std::mutex g_rdsMutex;
static rds::Status g_rds;
static uint32_t g_rdsSerial = 0;                          // streaming thread only: the decoder's change counter last copied
// M12 step 2 / build 10: "is the HD the same station as the analog?" - worked out by
// stationid.hpp (g_ident) from the analog's RDS code, the HD's name (SIS), the FCC list of
// calls licensed on this frequency, and the aligner's attempts. g_ident, g_hdCall and
// g_sameCall are under g_rdsMutex. The answers that other code needs without the lock:
//   g_sameStation  blend::SAME_UNKNOWN / SAME_YES / SAME_NO (kept while the demodulator is
//                  off, e.g. "tap to listen" to the other station's HD)
//   g_contest      ident::CONTEST_NONE / SUSPECTED / CONFIRMED - is another station's analog
//                  on this frequency right now?
//   g_foreign      ... and it is settled: the blend plays the HD alone (blend.hpp)
// 13b: Kotlin (Stations.kt) hands over the calls licensed on the frequency before every
// tune (setChannelCallsNative); build 10: and the owner stored with that frequency's saved
// logo (setHdOwnerNative) - the judge keeps both.
static std::string g_hdCall;                              // the HD station's name as sent ("KSOF-FM")
static std::string g_sameCall;                            // the ANALOG station's name for the screen, when known
static std::atomic<int> g_sameStation{blend::SAME_UNKNOWN};
static ident::Judge g_ident;
static std::atomic<int> g_contest{ident::CONTEST_NONE};
static std::atomic<bool> g_foreign{false};

static std::atomic<int> g_fmLoadPct{0};                   // demodulator: processor time, % of real time
static std::atomic<int> g_hdLoadPct{0};                   // 11d: nrsc5's own decode, the same measure (for comparison)

// ---- Build 12: what "N % CPU" means, and what it does not ----
// Until build 11 the two loads were ELAPSED time: the clock on the wall before and after the
// work, divided by the length of the block. That also counts the moments in which Android
// took the processor away from this thread to run something else.
//
// Now it is the thread's own PROCESSOR time (CLOCK_THREAD_CPUTIME_ID): only the time this
// thread really sat on a core.
//
// It is still NOT a measure of work, and the screen must not pretend it is. A phone has fast
// and slow cores and changes each core's clock speed many times a second to save power. The
// same work takes three to five times longer on a slow core at a low speed than on a fast
// core flat out - seen on the phone with build 9: "demod 10 %" while the HD search kept the
// thread busy, "demod 30-50 %" with the SAME code once the search rested and the phone
// moved the lightly loaded thread to a slow core. So next to the figure the engine now says
// where the thread was: which core, at what speed, and how fast the fastest core can go
// (g_cpuCore, g_cpuMhz, g_cpuMaxMhz).
//
// To compare two builds, use the SPEED TEST further down: it runs the same work flat out,
// which makes the phone use a fast core at full speed, and so gives the same figure every time.
static double threadCpuMs() {
#if defined(__APPLE__)
    // macOS port (the Intel Mac build, before the first Mac beta): asked from the kernel with
    // thread_info - the same figure clock_gettime gives natively, to the microsecond. Not
    // clock_gettime(CLOCK_THREAD_CPUTIME_ID): an Intel build running on Apple silicon through
    // Rosetta 2 got ~1/42 of the real time from it (Apple silicon's 24 MHz timer ticks read as
    // nanoseconds: 500 ms of work measured as 12 ms), so its window said "demod 0 % CPU, HD
    // decode 0 %" while it played. thread_info measured the 500 ms right both natively and under
    // Rosetta (tried 2026-12-07); on a real Intel Mac both are right. Android keeps clock_gettime.
    thread_basic_info_data_t info;
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(pthread_mach_thread_np(pthread_self()), THREAD_BASIC_INFO,
                    (thread_info_t)&info, &count) != KERN_SUCCESS) return 0;
    return (double)(info.user_time.seconds + info.system_time.seconds) * 1000.0
         + (double)(info.user_time.microseconds + info.system_time.microseconds) / 1000.0;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
#endif
}

// One number from a file under /sys/devices/system/cpu/ (kHz for the cpufreq files);
// -1 = not there / not allowed (then the screen simply leaves the line out).
static long readCpuNumber(int core, const char *file) {
    char path[96];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", core, file);
    FILE *f = fopen(path, "r");
    if (f == nullptr) return -1;
    long v = -1;
    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}

// The core the calling thread is on right now and that core's clock speed (MHz; -1 = unknown).
static void whereAmI(int &core, int &mhz) {
#if defined(__linux__)                                // Linux and Android
    core = sched_getcpu();
#else                                                 // 0b-3: macOS has no sched_getcpu -
    core = -1;                                        // "core unknown", which the speed test handles
#endif
    long khz = core >= 0 ? readCpuNumber(core, "cpufreq/scaling_cur_freq") : -1;
    mhz = khz > 0 ? (int)(khz / 1000) : -1;
}

// The top speed of the fastest core (MHz; -1 = unknown). Looked up once.
static int fastestCoreMhz() {
    static std::atomic<int> best{0};                 // 0 = not looked up yet
    int b = best.load();
    if (b != 0) return b;
    long top = -1;
    for (int c = 0; c < 64; c++) {
        long khz = readCpuNumber(c, "cpufreq/cpuinfo_max_freq");
        if (khz < 0 && c >= 8) break;                // (a core that is switched off has no file; look at 8 at least)
        if (khz > top) top = khz;
    }
    b = top > 0 ? (int)(top / 1000) : -1;
    best = b;
    return b;
}

static std::atomic<int> g_cpuCore{-1};                    // the streaming thread's core (the last block's)
static std::atomic<int> g_cpuMhz{-1};                     // ... and its clock speed, averaged over ~1 s
static std::atomic<int> g_cpuMaxMhz{-1};                  // the fastest core's top speed

// 9i: the two loads above are averaged over ~1 s of samples (about 11 blocks).
// One 88 ms block on its own jumped around too much (5 % one second, 26 % the
// next) to compare anything. Used by the streaming thread only; reset in
// startStreamNative before that thread starts.
struct LoadMeter {
    double usedMs = 0, blockMs = 0;
    void reset() { usedMs = blockMs = 0; }
    // Adds one block; publishes the average to `out` once ~1 s has been collected.
    void add(double used, double block, std::atomic<int> &out) {
        usedMs += used;
        blockMs += block;
        if (blockMs >= 1000.0) {
            out = (int)(usedMs / blockMs * 100.0 + 0.5);
            usedMs = blockMs = 0;
        }
    }
};
static LoadMeter g_fmLoad, g_hdLoad;

// Build 12: the same ~1 s averaging for "where was the thread" (streaming thread only).
struct CoreMeter {
    double mhzSum = 0, blockMs = 0; int blocks = 0;
    void reset() { mhzSum = blockMs = 0; blocks = 0; }
    void add(double block) {
        int core, mhz;
        whereAmI(core, mhz);
        if (mhz > 0) { mhzSum += mhz; blocks++; }
        blockMs += block;
        if (blockMs >= 1000.0) {
            g_cpuCore = core;
            g_cpuMhz = blocks > 0 ? (int)(mhzSum / blocks + 0.5) : -1;
            g_cpuMaxMhz = fastestCoreMhz();
            reset();
        }
    }
};
static CoreMeter g_coreMeter;

// ---- M11 (11c): analog <-> HD alignment ----
// The aligner gets a copy of BOTH audio streams (analog from demodAnalog, HD1
// from onNrsc5Event) on the streaming thread and, when Kotlin asks
// (measureAlignmentNative, engine thread, every 2 s), works out how far the
// analog lags the HD and how much louder it is (decision 33). 11d uses that
// to blend. (11c ran the demodulator in every mode for this; since 11d it runs
// only in Auto and Analog only - Digital only is digital only.)
static align::Aligner g_align;
// IQ position (samples since the tune) of the block being processed right now
// (streaming thread only) - the aligner anchors nrsc5's audio pieces to it.
// (11d: g_iqPos is also read by setAudioSourceNative on the engine thread -> atomic.)
static std::atomic<long long> g_iqPos{0};
static long long g_iqBlockStart = 0, g_iqBlockLen = 0;

// ---- Build 6: the dongle's clock against the station's (drift.hpp) ----
// The analog audio is paced by the dongle's crystal, the HD audio by the station's clock.
// With a cheap crystal (50 ppm and more) the two drift apart by frames per second, the
// aligner never sees two measurements agree, and the blend stays on analog for ever. So
// the analog audio that goes to the aligner and the blender passes through a resampler
// first (g_stretch, streaming thread only) which puts it on the station's clock; g_drift
// decides by how much - from the tuning error at first, then from the aligner's own
// measurements. The analog ring ("Analog only") gets the audio as it comes: there is
// nothing to line up there.
// g_slip = the frames the resampler has taken out so far. The time line the aligner and
// the blender count on is "IQ time / 33.75 - g_slip": every IQ position is converted with
// timelineFrame() before it goes to them.
static drift::Stretch g_stretch;
static drift::Tracker g_drift;
static double g_driftRate = 0;                            // streaming thread: the correction for the next block
static double g_idleSlip = 0;                             // streaming thread: frames "taken out" while the demodulator was off
static std::atomic<double> g_slip{0.0};
static bool g_driftWanted = true;                         // setClockCorrectionNative (tests); AM switches the steering off per tune
static std::atomic<int> g_tunedHz{0};                     // the tuned frequency (the tuning error is judged against it)
static std::vector<float> g_fixedAudio;                   // streaming thread: the analog audio on the station's clock
static long long timelineFrame(long long iqSamples) {
    return (long long)std::llround((double)iqSamples / align::IQ_PER_FRAME - g_slip.load());
}

// ---- M11 (11d): the blend ----
// In Auto, both audio streams go into the blender (analog from demodAnalog, HD1
// from onNrsc5Event) and readAudioNative() takes the mixed output from it. It
// has its own lock (a leaf, like the aligner's) and its own wake-up.
static blend::Blender g_blend;

// ---- Build 10: hand the judge's answers on (stationid.hpp) ----
// Called on the streaming thread (every block, and on the HD station-name event) and on the
// engine thread (after an alignment attempt). Needs g_rdsMutex FREE: it takes it, then the
// aligner's and the blend's locks one at a time - all three are leaf locks.
static void applyIdentity() {
    ident::Status id;
    {
        std::lock_guard<std::mutex> lock(g_rdsMutex);
        id = g_ident.status();
        g_sameCall = id.otherName;
    }
    // "Another station" changes what is HEARD only when it is confirmed - or, by the rule
    // since M12, when two different sure calls stand against each other and the aligner
    // has given up finding a match.
    const bool foreign = id.contest == ident::CONTEST_CONFIRMED
                      || (id.contest != ident::CONTEST_NONE && id.strong && g_align.status().state == 3);
    if (g_sameStation.exchange(id.same) != id.same) {
        g_blend.setSameStation(id.same);
        LOGI("Same station? %s", id.same == blend::SAME_YES ? "yes" : id.same == blend::SAME_NO ? "NO - the analog is another station's" : "can't tell");
    }
    if (g_contest.exchange(id.contest) != id.contest)
        LOGI("Another station's analog on this frequency? %s%s%s", id.contest == ident::CONTEST_NONE ? "no" : id.contest == ident::CONTEST_CONFIRMED ? "CONFIRMED" : "suspected - checking the audio",
             id.otherName.empty() ? "" : ": ", id.otherName.c_str());
    if (g_foreign.exchange(foreign) != foreign) {
        g_blend.setAnalogForeign(foreign);
        LOGI("Blend: %s", foreign ? "the analog here is another station - the HD plays alone" : "the analog is this station's - the ordinary blend");
    }
}

// 11d: does the analog demodulator (and with it the aligner + blender) run?
// Only when the analog can be heard: Analog only, or Auto. In Digital only it's
// off (Derek's choice, 11c) - saves 10-20 % of a core.
static bool demodWanted() { return g_audioSource.load() != SOURCE_HD; }

// 12a step 3: and the HD decoder (nrsc5)? Only when the HD can be heard: Digital only, Auto.
// In Analog only it gets no samples at all (Derek: choosing Analog only is
// deliberate) - that saves the 23-34 % of a core nrsc5 burns SEARCHING on a station without
// HD (4-5 % on one it decodes). The mirror image of 11d's "Digital only = demodulator off".
// The streaming thread opens / closes nrsc5 when this changes (onSamples). (Until build 17 AM
// was HD only and the decoder always ran there; since analog AM it follows the setting like FM.)
static bool hdWanted() { return g_audioSource.load() != SOURCE_ANALOG; }
static std::atomic<bool> g_hdOn{false};      // nrsc5 is being fed (for the screen: "HD off")
static bool g_hdOpenFailed = false;          // streaming thread only: don't retry a failed open every block

// Build 9: and in AUTO, on a station that turns out to have no HD? nrsc5 would search for
// ever, at 23-34 % of a core - as much as, or more than, the analog demodulator that makes
// all the sound there. So after 30 s without sync the search RESTS: nrsc5 gets 3 s of
// samples out of every 30, until one of those looks finds HD (hdsearch.hpp has the rule
// and the reasons). While it rests nrsc5 stays open and simply is not fed. Whenever the
// samples start again after a rest - a look, or the listener switching to Digital only -
// it is with a FRESH decoder (close + open, a few allocations), for two reasons found
// with the harness: a decoder that kept its state across the gap synced twice (the first
// time 20 Hz beside the station's real tuning error; it lost that sync two seconds later
// and synced again, and the audio came 1.5 s later than with a fresh one), and a decoder
// that had played audio before the rest went on handing out silent audio pieces from the
// first sample of the look - seconds of zeros at the head of the new stretch of HD audio,
// which the aligner then tried to match with the analog. A fresh decoder says nothing
// until it has real audio, exactly as after a tune - the path every station survey and
// every blend test went down.
// Only in Auto on HD1: in Digital only, on AM and on an HD2+ program there is nothing else
// to hear, so the search runs all the time there, as before.
static hdsearch::Rest g_hdSearch;                          // streaming thread only (reset before it starts)
static int g_hdSyncsSeen = 0;                              // streaming thread only: syncs counted at the last block
static int g_hdRestWas = hdsearch::SEARCHING;              // streaming thread only: for the log
static bool g_hdFed = true;                                // streaming thread only: nrsc5 got the block before this one
static std::atomic<int> g_hdRest{hdsearch::SEARCHING};     // for the screen: searching / resting / looking
static std::atomic<int> g_hdLookInS{0};                    // for the screen: seconds until the next look
static std::atomic<bool> g_hdRestAllowed{true};            // tests only (setHdRestNative)
static std::atomic<bool> g_amHoldAllowed{true};            // build 43, tests only (setAmHoldNative): the AM hold in blend.hpp

// Called from onNrsc5Event (streaming thread): add audio to the ring,
// but only if it belongs to the selected program (9b). The check happens
// INSIDE the lock, so after setProgramNative() returns, not a single value
// of the old program can sneak into the ring.
// ---- HD audio: left/right, polarity and the station's TX digital audio gain ------------------
// Left/right and polarity (2026-10-02, decision 49): stock nrsc5 v3.2.0 (with the FAAD2 "HDC"
// patch) hands out the HD audio with LEFT AND RIGHT SWAPPED and the polarity inverted,
// compared with the same station's analog audio decoded the standard way (measured on 20 Los
// Angeles stations, cross-checked with ngsoftfm and Gqrx - tools/lrcheck): nrsc5's left =
// -(the analog's right), nrsc5's right = -(the analog's left). A station feeds one stereo
// program to both sides and a real HD radio blends between them, so they must agree.
// Until build 28 this function corrected it. Since build 28 OUR nrsc5 does (derek20la/nrsc5,
// branch hidef, "output: HD audio with standard left / right and polarity", in output.c - the
// fault is in the HDC decoding, for every program), so the audio arriving here is already
// the right way round and this function only applies the gain below. The result is bit for
// bit what build 27 played (tools/harness README, "HD audio left / right").
//
// 14a step 2 - the station's "TX digital audio gain": every HD program carries a small
// number in its audio header, -8 ... +7 dB, "the offset to be applied to the digital audio
// level at the receiver to equalize the subjective loudness of the digital and analog
// audio" (NRSC-5, SY_IDD_1017s section 5.2.1.3). nrsc5 reports it (NRSC5_EVENT_AUDIO_SERVICE)
// but does not apply it - that is the receiver's job, so it is done here.
// Most stations send 0. KLOS sends +4: its HD1 came out 4.2 dB quieter than its analog
// until this step (the blend then turned the analog DOWN to match, so KLOS played 4 dB
// quieter than its neighbours). Survey 2026-10-02: KLOS +4, KSBR +2, KCRW HD2 +6.
//
// Called only from the nrsc5 callback (= the streaming thread), so one buffer is enough.
static std::atomic<int> g_hdGainDb[MAX_PROGRAMS];        // dB per program; 0 = none (static = starts at 0)
static std::vector<int16_t> g_hdGained;
static const int16_t *applyHdGain(const int16_t *data, size_t count, unsigned program) {
    int db = program < (unsigned)MAX_PROGRAMS ? g_hdGainDb[program].load() : 0;
    if (db == 0) return data;                       // the usual case: nrsc5's audio exactly as it is
    // dB -> factor: 10^(dB/20). +6 dB doubles the samples, so clamp (a station that asks
    // for gain leaves room for it: KLOS's HD1 peaks at -5 dBFS before its +4 dB).
    g_hdGained.resize(count);
    float k = std::pow(10.0f, (float)db / 20.0f);
    for (size_t i = 0; i < count; i++) {
        float v = (float)data[i] * k;
        g_hdGained[i] = (int16_t)std::lrintf(v > 32767.f ? 32767.f : v < -32768.f ? -32768.f : v);
    }
    return g_hdGained.data();
}

static void pushAudio(int program, const int16_t *data, size_t count) {
    {
        std::lock_guard<std::mutex> lock(g_audioMutex);
        if (program != g_program) return;
        // M11 (11a): while the analog audio plays, the HD audio isn't kept in the
        // ring (it would just pile up 4 s of stale sound). 11d: in Auto, HD1 goes
        // to the blender instead (onNrsc5Event feeds it directly); HD2+ still
        // play live from this ring.
        int src = g_audioSource.load();
        if (src == SOURCE_ANALOG || (src == SOURCE_AUTO && program == 0)) return;
        for (size_t i = 0; i < count; i++) {
            int16_t v = data[i];
            if (g_fadeInLeft > 0) {
                // Fade in: the volume rises from almost 0 to full over FADE_VALUES.
                // (Counted in stereo frames, so left and right get the same volume.)
                size_t frame = (FADE_VALUES - g_fadeInLeft) / 2;
                v = (int16_t)(v * (float)(frame + 1) / (FADE_VALUES / 2));
                g_fadeInLeft--;
            }
            g_ring[g_ringWrite] = v;
            g_ringWrite = (g_ringWrite + 1) % AUDIO_RING_VALUES;
            if (g_ringCount == AUDIO_RING_VALUES) {
                // Full: the reader fell behind -> drop the oldest value.
                g_ringRead = (g_ringRead + 1) % AUDIO_RING_VALUES;
                g_audioDropped++;
            } else {
                g_ringCount++;
            }
        }
    }
    g_audioCv.notify_one();   // wake the reader if it's waiting
}

static void clearAudio() {
    std::lock_guard<std::mutex> lock(g_audioMutex);
    g_ringRead = g_ringWrite = g_ringCount = 0;
    g_audioDropped = 0;
    g_fadeInLeft = 0;
    g_fmRingRead = g_fmRingWrite = g_fmRingCount = 0;    // M11
    g_fmDropped = 0;
    g_sourceFadeLeft = 0;
}

// Streaming thread: one block of analog audio (stereo, interleaved, already scaled and clamped
// to -1..1) from EITHER demodulator goes the same way: into the analog ring (what "Analog only"
// plays), through the clock correction, to the aligner (as mono) and to the blender, and the
// clock correction learns how much to correct in the next block. Shared by the FM and the AM
// path since build 18 (analog AM); the operations and their order are exactly those of the
// FM-only code before it, so the FM audio is bit for bit what build 17 made.
//   offsetHz / stationHz: what the demodulator sees as the carrier's offset, and the tuned
//   frequency - drift.hpp's first guess of the dongle's clock error. AM passes stationHz = 0
//   = no guess: an AM station's own carrier error (the FCC allows +-20 Hz = +-16 ppm at
//   1.26 MHz) swamps the dongle's, so the audio measurements alone decide there.
static void feedAnalog(std::vector<float> &out, double offsetHz, double stationHz, uint32_t len) {
    // Scale and clamp in place (11c: the aligner gets exactly what goes into the ring).
    size_t frames = out.size() / 2;
    {
        std::lock_guard<std::mutex> lock(g_audioMutex);
        for (size_t i = 0; i < frames; i++) {
            g_fmRing[g_fmRingWrite * 2] = (int16_t)(out[2 * i] * 32767.0f);
            g_fmRing[g_fmRingWrite * 2 + 1] = (int16_t)(out[2 * i + 1] * 32767.0f);
            g_fmRingWrite = (g_fmRingWrite + 1) % FM_RING_FRAMES;
            if (g_fmRingCount == FM_RING_FRAMES) {
                g_fmRingRead = (g_fmRingRead + 1) % FM_RING_FRAMES;   // full: drop the oldest
                g_fmDropped++;
            } else {
                g_fmRingCount++;
            }
        }
    }
    // Build 6: from the dongle's clock to the station's (drift.hpp). The aligner and the
    // blender get this corrected audio; a frame more or less than came in now and then.
    g_fixedAudio.clear();
    g_stretch.process(out.data(), frames, g_driftRate, g_fixedAudio);
    size_t fixedFrames = g_fixedAudio.size() / 2;
    const double slip = g_stretch.slip() + g_idleSlip;
    g_slip = slip;
    // 11b: the aligner keeps working on mono (L+R)/2 - the same signal as before stereo,
    // whatever the blend does to L-R (its cross-correlation with HD1 is unchanged).
    static std::vector<float> mono;              // streaming thread only
    mono.resize(fixedFrames);
    for (size_t i = 0; i < fixedFrames; i++) mono[i] = 0.5f * (g_fixedAudio[2 * i] + g_fixedAudio[2 * i + 1]);
    long long timeline = g_align.pushAnalog(mono.data(), fixedFrames);   // 11c (its own lock, taken after ours - never inside)
    g_blend.pushAnalog(g_fixedAudio.data(), fixedFrames);   // 11d (likewise; wakes the reader in Auto). 11b: stereo
    out.clear();
    // ... and how much to correct in the next block.
    g_driftRate = g_drift.update(timeline, slip, offsetHz, stationHz, (double)len / 2.0 / SAMPLE_RATE);
}

// Streaming thread: demodulate one block of samples (analog FM) and queue the audio.
static void demodAnalog(const unsigned char *buf, uint32_t len) {
    const double cpu0 = threadCpuMs();               // build 12: this thread's processor time, not the wall clock
    g_fm.setStereoMode(g_stereoMode.load());         // 11b: the setting (changed from the engine thread)
    g_fm.setDeemphasis(g_deemphUs.load());           // 11b step 2: the region's de-emphasis
    g_fm.processCu8(buf, len);
    std::vector<float> &out = g_fm.audioOut;         // 11b: stereo, interleaved L R
    if (!out.empty()) {
        for (float &v : out) {
            v *= FM_OUTPUT_GAIN;
            if (v > 1.0f) v = 1.0f; else if (v < -1.0f) v = -1.0f;
        }
        g_fmCarrierDb = g_fm.carrierDbfs();
        g_fmOffsetHz = g_fm.freqOffsetHz();
        feedAnalog(out, g_fm.freqOffsetHz(), (double)g_tunedHz.load(), len);
        g_fmQuietDb = g_fm.quietingDb();             // 9k
        g_fmPilot = g_fm.pilot() ? 1 : 0;            // 11b
        g_fmPilotLevel = g_fm.pilotLevel();
        g_fmStereo = g_fm.stereoAmount();
    }
    // M12: RDS - copy the decoder's status when something changed (a few times a second at most).
    // Build 10: the call letters are settled by stationid.hpp (g_ident.onRds puts into
    // now.call what may be shown as the station's name), and every block tells it which
    // station's RDS blocks came in lately - that is what "on the air right now" rests on.
    // Its clock is the samples' own time, so a recording gives the same answers every run.
    {
        const double tNow = (double)g_iqBlockStart / SAMPLE_RATE;
        std::lock_guard<std::mutex> lock(g_rdsMutex);
        if (g_fm.rds().serial() != g_rdsSerial) {
            g_rdsSerial = g_fm.rds().serial();
            rds::Status now = g_fm.rds().status();
            g_ident.onRds(now, tNow);
            if (now.piOk && (!g_rds.piOk || g_rds.pi != now.pi)) LOGI("RDS: PI %04X %s", now.pi, now.call.c_str());
            if (now.psText != g_rds.psText) LOGI("RDS: PS text \"%s\"", now.psText.c_str());   // build 37
            g_rds = now;
        }
        g_ident.tick(tNow, g_fm.rds().lately());
    }
    applyIdentity();                                  // (outside g_rdsMutex)
    if (g_audioSource.load() == SOURCE_ANALOG) g_audioCv.notify_one();
    // Load: processor time spent here vs the time this block of samples represents.
    double blockMs = len / 2.0 / SAMPLE_RATE * 1000.0;
    double usedMs = threadCpuMs() - cpu0;
    if (blockMs > 0) g_fmLoad.add(usedMs, blockMs, g_fmLoadPct);   // 9i: 1 s average
}

// Streaming thread (build 18): the same for analog AM (amdemod.hpp). No RDS, no station
// identity on AM (an AM station sends no RDS; whose HD it is comes from the HD itself).
// hdSynced: is nrsc5 in sync right now? Then this is a hybrid HD station and C-QUAM stereo is
// off (the HD's own carriers sit in the quadrature - amdemod.hpp explains).
static void demodAm(const unsigned char *buf, uint32_t len, bool hdSynced) {
    const double cpu0 = threadCpuMs();
    g_am.setStereoMode(g_stereoMode.load());         // one stereo setting serves FM and AM
    g_am.setBandwidth(g_amBandwidthHz.load());
    g_am.setDeemphasis(g_amDeemph.load());           // build 21: NRSC-1 de-emphasis (the setting)
    g_am.setHdSynced(hdSynced);
    g_am.processCu8(buf, len);
    std::vector<float> &out = g_am.audioOut;
    if (!out.empty()) {
        for (float &v : out) {
            v *= AM_OUTPUT_GAIN;
            if (v > 1.0f) v = 1.0f; else if (v < -1.0f) v = -1.0f;
        }
        g_amCarrierDb = g_am.carrierDbfs();
        g_amOffsetHz = g_am.freqOffsetHz();
        feedAnalog(out, g_am.freqOffsetHz(), 0.0 /* no clock guess from the tuning offset on AM */, len);
        g_amSnrDb = g_am.snrDb();
        g_amLocked = g_am.locked() ? 1 : 0;
        g_amPilot = g_am.pilot() ? 1 : 0;
        g_amPilotLevel = g_am.pilotLevel();
        g_amStereo = g_am.stereoAmount();
    }
    if (g_audioSource.load() == SOURCE_ANALOG) g_audioCv.notify_one();
    double blockMs = len / 2.0 / SAMPLE_RATE * 1000.0;
    double usedMs = threadCpuMs() - cpu0;
    if (blockMs > 0) g_fmLoad.add(usedMs, blockMs, g_fmLoadPct);   // the "demod N %" figure, AM or FM
}

char *hidef_hello(void) {
    // Asking nrsc5 for its version proves the whole library linked in.
    const char *version = nullptr;
    nrsc5_get_version(&version);
    std::string hello = "Hello from C++ - nrsc5 ";
    hello += (version != nullptr) ? version : "?";
    return dupText(hello);
}

// Kotlin (RadioEngine): external fun openDongleNative(fd: Int): String
// Opens the dongle with the fd Android gave us and reports what it found.
// Build 17: the work is iq::UsbSource::open (iqsource_usb.hpp) - the same librtlsdr calls,
// the same text back (Kotlin shows it under "Show debug info").
char *hidef_open_usb_fd(int fd) {
    if (g_src != nullptr) {
        return dupText("librtlsdr: already open");
    }
    std::string report;
    std::unique_ptr<iq::Source> opened = iq::UsbSource::open(fd, &report);   // nullptr if it failed; report says why
    std::lock_guard<std::mutex> lock(g_srcMutex);
    g_src = std::move(opened);
    return dupText(report);
}

#ifndef __ANDROID__
// 0b-3 (macOS port): the Mac opens the dongle by its number, the usual librtlsdr way. (Android
// can't: it gets the dongle from the system as a file descriptor - hidef_open_usb_fd above.)
// The same report, from the same code (iq::UsbSource::opened).
char *hidef_open_usb_index(int index) {
    if (g_src != nullptr) return dupText("librtlsdr: already open");
    std::string report;
    std::unique_ptr<iq::Source> opened = iq::UsbSource::openIndex((uint32_t)index, &report);   // nullptr if it failed
    std::lock_guard<std::mutex> lock(g_srcMutex);
    g_src = std::move(opened);
    return dupText(report);
}

// The dongles librtlsdr can see, one line each (for "hidefradio --list").
char *hidef_list_dongles(void) { return dupText(iq::UsbSource::listDongles()); }
#endif

// Kotlin (RadioEngine): external fun openTcpNative(host: String, port: Int): String
// 1.2: instead of a dongle on the USB port, connect to an rtl_tcp server on the network
// (iq::TcpSource, iqsource_tcp.hpp). Everything after this - startStreamNative, the gain
// calls, closeDongleNative - works the same on either source. Blocks for up to ~8 s if the
// server doesn't answer (connect + its 12-byte greeting), so Kotlin calls it on the engine
// thread. Returns the report (shown under "Show debug info"), or why it failed.
char *hidef_open_tcp(const char *host, int port) {
    if (g_src != nullptr) return dupText("source: already open");
    const std::string hostName = host != nullptr ? host : "";   // 0b: UTF-8, from jni.cpp
    std::string report;
    std::unique_ptr<iq::Source> opened = iq::TcpSource::open(hostName, (int)port, &report);   // nullptr if it failed
    std::lock_guard<std::mutex> lock(g_srcMutex);
    g_src = std::move(opened);
    return dupText(report);
}

// Kotlin (RadioEngine): external fun closeDongleNative()
// Shuts down the source (for the USB dongle: librtlsdr + libusb). Must run BEFORE Kotlin
// closes the UsbDeviceConnection (which closes the fd).
void hidef_close_dongle(void) {
    stopStreaming();   // safety: never close while the streaming thread is running
    std::unique_ptr<iq::Source> old;
    {
        std::lock_guard<std::mutex> lock(g_srcMutex);
        old = std::move(g_src);
    }
    old.reset();       // deleting the source closes it (UsbSource: rtlsdr_close; TcpSource: the socket)
    g_direct = false;   // 14c: the next dongle starts with its tuner in use
    g_gainNoEffect = false;   // build 32: ... and with a gain that works
}


// ======================= Milestone 6: decoding =======================

// 9d step 3: a complete LOT file arrived. Called from onNrsc5Event, with
// g_statusMutex held. Decide what it is and which program it belongs to.
static void onLotFile(const nrsc5_event_t *evt) {
    const char *name = evt->lot.name ? evt->lot.name : "";
    uint32_t mime = evt->lot.component ? evt->lot.component->data.mime : 0;

    // Which program? The file travels inside a SIG service. If that's an
    // AUDIO service (MPS, SPS1...), its audio port is the program number.
    int program = -1;
    const nrsc5_sig_service_t *svc = evt->lot.service;
    if (svc != nullptr && svc->type == NRSC5_SIG_SERVICE_AUDIO && svc->audio_component != nullptr)
        program = svc->audio_component->audio.port;
    if (program >= MAX_PROGRAMS) program = -1;

    bool isArt = (mime == NRSC5_MIME_PRIMARY_IMAGE);
    bool isLogo = (mime == NRSC5_MIME_STATION_LOGO) || (!isArt && looksLikeLogo(name));
    // 11d follow-up (KLOS never showed album art): the song's XHDR names the LOT
    // number of its picture. If a file with that number arrives outside the
    // program's own audio service (a data service, program -1) or with a MIME we
    // don't know, it is still that song's picture - trust the XHDR link.
    if (!isLogo) {
        for (int p = 0; p < MAX_PROGRAMS; p++) {
            if (g_pictures[p].wantedArt >= 0 && g_pictures[p].wantedArt == (int)evt->lot.lot) {
                if (program < 0 || !isArt) LOGI("LOT %u matches %s's XHDR - treating it as album art", evt->lot.lot, hdName(p).c_str());
                program = p;
                isArt = true;
                break;
            }
        }
    }

    Picture pic;
    pic.lot = (int)evt->lot.lot;
    pic.name = name;
    if (evt->lot.data != nullptr && evt->lot.size > 0)
        pic.bytes.assign(evt->lot.data, evt->lot.data + evt->lot.size);

    std::string where = program >= 0 ? hdName(program) : "station";
    char buf[256];
    snprintf(buf, sizeof(buf), "%s %s lot %d \"%s\" %u bytes",
             where.c_str(), isLogo ? "logo" : isArt ? "album art" : "other file",
             pic.lot, name, evt->lot.size);
    g_lastLot = buf;
    LOGI("LOT file: %s (mime %08X)", buf, mime);

    if (pic.bytes.empty()) return;
    if (isLogo) {
        // Only count it as a change if the picture is really different
        // (stations repeat their logo every few minutes).
        Picture &old = program >= 0 ? g_pictures[program].logo : g_stationLogo;
        if (old.bytes != pic.bytes) {
            old = pic;
            g_pictureGen++;
        }
    } else if (isArt && program >= 0) {
        ProgramPictures &pp = g_pictures[program];
        // 11d follow-up (KLOS): its song tags say "no picture" (XHDR param 1) even
        // though album art keeps arriving for the song -> the art was never shown.
        // A station doesn't send a picture for nothing: if the tag said "none" and
        // art arrives (new, or a repeat of one we have), show that one.
        if (pp.wantedArt == ART_WANT_NONE) {
            pp.wantedArt = pic.lot;
            g_pictureGen++;
            LOGI("%s: tag said no picture, but art lot %d arrived - showing it", hdName(program).c_str(), pic.lot);
        }
        for (const Picture &p : pp.recentArt)
            if (p.lot == pic.lot && p.bytes == pic.bytes) return;   // already have it
        pp.recentArt.push_back(pic);
        if (pp.recentArt.size() > MAX_RECENT_ART) pp.recentArt.pop_front();   // forget the oldest
        g_pictureGen++;
    } else {
        g_otherLots++;
    }
}

// 9d step 3: the album art to show for a program right now (nullptr = none).
// Needs g_statusMutex.
static const Picture *chosenArt(int program) {
    const ProgramPictures &pp = g_pictures[program];
    if (pp.wantedArt == ART_WANT_NONE || pp.recentArt.empty()) return nullptr;
    if (pp.wantedArt == ART_WANT_ANY) return &pp.recentArt.back();      // newest
    for (const Picture &p : pp.recentArt)
        if (p.lot == pp.wantedArt) return &p;
    return nullptr;   // the linked picture hasn't arrived yet -> show the logo meanwhile
}

// 9d step 3: the logo for a program: its own, else the station-wide one. Needs g_statusMutex.
static const Picture *chosenLogo(int program) {
    if (!g_pictures[program].logo.bytes.empty()) return &g_pictures[program].logo;
    if (!g_stationLogo.bytes.empty()) return &g_stationLogo;
    return nullptr;
}

// nrsc5 calls this whenever it has news: sync, signal quality, station name,
// song info, audio... It runs on the streaming thread (inside
// nrsc5_pipe_samples_cu8), so we just copy what we need and return quickly.
// Text pointers are only valid during the call, so we copy them to std::string.
static void onNrsc5Event(const nrsc5_event_t *evt, void * /* opaque */) {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    DecoderStatus &st = g_status;

    switch (evt->event) {
        case NRSC5_EVENT_SYNC:
            st.synced = true;
            st.syncCount++;
            st.freqOffsetHz = evt->sync.freq_offset;
            st.psmi = evt->sync.psmi;                         // 9d
            if (st.syncMs < 0) st.syncMs = msSinceTune();   // 9d: first sync only
            LOGI("SYNC (freq offset %.1f Hz, psmi %d) %lld ms after tuning",
                 evt->sync.freq_offset, evt->sync.psmi, msSinceTune());
            break;
        case NRSC5_EVENT_LOST_SYNC:
            st.synced = false;
            st.lostSyncAt = Clock::now();                     // 9d: grace period starts
            st.amWindowN = 0;                                 // P3 line: the window starts again
            st.amWindowNext = 0;
            st.amP3Now = false;
            LOGI("LOST SYNC");
            break;
        case NRSC5_EVENT_MER:
            // MER of each HD sideband, in dB: "lower" = below the carrier, "upper" = above.
            // History: in FM, nrsc5 mirrors the spectrum before decoding (acquire.c,
            // cq15_to_cf_conj), and stock nrsc5 v3.2.0 named the sidebands after the
            // mirrored spectrum - its "lower" was really the sideband ABOVE the carrier.
            // From 9b (2026-10-02) to build 28 this code swapped them back. Since build 29
            // our nrsc5 (derek20la/nrsc5, branch hidef, sync.c) reports the true sides
            // itself, so they are taken as they come - same figures on screen as before.
            // (AM sends no MER event at all; it was never mirrored anyway.)
            st.merLower = evt->mer.lower;
            st.merUpper = evt->mer.upper;
            st.merCount++;          // M10c step 2: tells the gain watchdog "a NEW reading"
            break;
        case NRSC5_EVENT_BER:
            st.ber = evt->ber.cber;
            // 9d: statistics since the tune
            if (st.berCount == 0 || st.ber < st.berMin) st.berMin = st.ber;
            if (st.berCount == 0 || st.ber > st.berMax) st.berMax = st.ber;
            st.berSum += st.ber;
            st.berCount++;
            break;
        case NRSC5_EVENT_AM_FRAME: {
            // P3 line (dev builds, 2026-12-11): one AM frame's figures (see AmFigures).
            AmFigures f;
            f.frames = 1;
            f.p3Frames = evt->am_frame.p3 ? 1 : 0;
            f.p1Bits = evt->am_frame.p1_bits;
            f.p1Errors = evt->am_frame.p1_errors;
            f.p3Bits = evt->am_frame.p3_bits;
            f.p3Errors = evt->am_frame.p3_errors;
            for (int g = 0; g < 4; g++) { f.merErr[g] = evt->am_frame.mer_err[g]; f.merCount[g] = evt->am_frame.mer_count[g]; }
            for (int c = 0; c < 2; c++) {
                f.hdrOk[c] = evt->am_frame.hdr_ok[c];
                f.hdrBad[c] = evt->am_frame.hdr_bad[c];
                f.pkt[c] = evt->am_frame.pkt[c];
                f.pktOk[c] = evt->am_frame.pkt_ok[c];
            }
            f.p3Enhanced = evt->am_frame.p3_enhanced;
            st.amTotal.add(f);
            st.amWindow[st.amWindowNext] = f;
            st.amWindowNext = (st.amWindowNext + 1) % AM_WINDOW;
            if (st.amWindowN < AM_WINDOW) st.amWindowN++;
            st.amP3Now = evt->am_frame.p3 != 0;
            break;
        }
        case NRSC5_EVENT_HDC:
            // 9d: one packet of compressed audio (before decoding). Used for the
            // bit rate, and to count damaged packets (CRC errors).
            if (evt->hdc.program < MAX_PROGRAMS) {
                ProgramInfo &pi = st.programs[evt->hdc.program];
                pi.hdcBytes += (long long)evt->hdc.count;
                pi.hdcPackets++;
                if (evt->hdc.flags & NRSC5_PKT_FLAGS_CRC_ERROR) pi.crcErrors++;
                if (pi.hdcPackets >= 32) {
                    // Each packet holds 2,048 samples of audio = 2048/44100 s.
                    // bits / seconds / 1000 = kbps
                    double seconds = pi.hdcPackets * (double)NRSC5_AUDIO_FRAME_SAMPLES
                                     / NRSC5_SAMPLE_RATE_AUDIO;
                    pi.kbps = (float)(pi.hdcBytes * 8 / seconds / 1000.0);
                    pi.hdcBytes = 0;
                    pi.hdcPackets = 0;
                }
            }
            break;
        case NRSC5_EVENT_STATION_NAME:
            if (evt->station_name.name && st.stationName != evt->station_name.name) {
                st.stationName = evt->station_name.name;
                LOGI("Station name: %s", st.stationName.c_str());
                {   // M12 step 2 / build 10: the judge hears who the HD says it is
                    std::lock_guard<std::mutex> lock(g_rdsMutex);
                    g_hdCall = st.stationName;
                    if (g_mode == NRSC5_MODE_FM) g_ident.onHdName(st.stationName, (double)g_iqBlockStart / SAMPLE_RATE);
                }
                if (g_mode == NRSC5_MODE_FM) applyIdentity();
            }
            break;
        case NRSC5_EVENT_STATION_SLOGAN:
            if (evt->station_slogan.slogan) st.slogan = evt->station_slogan.slogan;
            break;
        case NRSC5_EVENT_AUDIO_SERVICE: {
            // 9b: "program N is on the air, and it's of type X" (from the audio
            // data itself, so it works even when a station sends no SIG table).
            unsigned p = evt->audio_service.program;
            if (p < MAX_PROGRAMS) {
                if (!st.programs[p].onAir) LOGI("Program %s on air", hdName(p).c_str());
                st.programs[p].onAir = true;
                st.programs[p].type = (int)evt->audio_service.type;
                // 14a step 2: the station's TX digital audio gain for this program (see
                // applyHdGain). Outside the standard's -8 ... +7 dB = not a real value: ignore.
                int gain = evt->audio_service.digital_audio_gain;
                if (gain < -8 || gain > 7) gain = 0;
                if (g_hdGainDb[p].exchange(gain) != gain)
                    LOGI("%s: TX digital audio gain %+d dB (set by the station)", hdName(p).c_str(), gain);
            }
            break;
        }
        case NRSC5_EVENT_SIG:
            // 9b: the Station Information Guide - a list of the station's services.
            // Audio services have a name ("MPS", "SPS1", or sometimes a real name)
            // and an audio component whose "port" is the program number.
            for (nrsc5_sig_service_t *s = evt->sig.services; s != nullptr; s = s->next) {
                if (s->type != NRSC5_SIG_SERVICE_AUDIO || s->audio_component == nullptr) continue;
                unsigned p = s->audio_component->audio.port;
                if (p < MAX_PROGRAMS && s->name != nullptr) {
                    st.programs[p].sigName = s->name;
                    LOGI("SIG: %s = \"%s\"", hdName(p).c_str(), s->name);
                }
            }
            break;
        case NRSC5_EVENT_ID3:
            // 9b: remember the song for EVERY program, so switching shows it at once.
            if (evt->id3.program < MAX_PROGRAMS) {
                ProgramInfo &pi = st.programs[evt->id3.program];
                std::string t = evt->id3.title ? evt->id3.title : "";
                std::string a = evt->id3.artist ? evt->id3.artist : "";
                if (t != pi.title || a != pi.artist) {
                    pi.title = t;
                    pi.artist = a;
                    LOGI("%s now playing: %s - %s",
                         hdName(evt->id3.program).c_str(), a.c_str(), t.c_str());
                }
                // 9d step 3: XHDR = which picture goes with this song.
                // param 0 = show LOT number xhdr.lot; param 1 = no picture;
                // param -1 = this ID3 has no XHDR -> keep what we had.
                if (evt->id3.xhdr.mime == NRSC5_MIME_PRIMARY_IMAGE && evt->id3.xhdr.param >= 0) {
                    int want = (evt->id3.xhdr.param == 0 && evt->id3.xhdr.lot >= 0)
                               ? evt->id3.xhdr.lot : ART_WANT_NONE;
                    ProgramPictures &pp = g_pictures[evt->id3.program];
                    if (pp.wantedArt != want) {
                        pp.wantedArt = want;
                        g_pictureGen++;
                        LOGI("%s XHDR: %s", hdName(evt->id3.program).c_str(),
                             want >= 0 ? ("picture lot " + std::to_string(want)).c_str()
                                       : "no picture");
                    }
                }
            }
            break;
        case NRSC5_EVENT_LOT:
            onLotFile(evt);   // 9d step 3: a logo or album art (or something else)
            break;
        case NRSC5_EVENT_AUDIO:
            // Real decoded audio (16-bit stereo, 44,100 Hz). nrsc5 decodes ALL
            // programs; each event says which one this audio belongs to.
            if (evt->audio.program < MAX_PROGRAMS) {
                // The station's TX digital audio gain applied FIRST, so the aligner, the blender
                // and the player all get the same audio (see applyHdGain(); left/right and
                // polarity come right from our nrsc5 since build 28).
                const int16_t *hdAudio = applyHdGain(evt->audio.data, evt->audio.count, evt->audio.program);
                ProgramInfo &pi = st.programs[evt->audio.program];
                if (pi.audioValues == 0)
                    LOGI("First %s audio decoded! %lld ms after tuning",
                         hdName(evt->audio.program).c_str(), msSinceTune());
                if (st.audioMs < 0) st.audioMs = msSinceTune();   // 9d
                pi.onAir = true;
                pi.audioValues += (long long)evt->audio.count;
                // Build 21: stereo or mono (the VFD's stereo dot) - see countStereoFrame().
                if (pi.stereoFrames < STEREO_FRAMES && countStereoFrame(hdAudio, evt->audio.count))
                    if (++pi.stereoFrames == STEREO_FRAMES)
                        LOGI("%s is stereo", hdName(evt->audio.program).c_str());
                // 11c: HD1's audio also goes to the aligner (analog is only ever
                // compared with HD1 - the sub-channels have no analog twin).
                if (evt->audio.program == 0) {
                    long long index = g_align.pushHd(hdAudio, evt->audio.count, timelineFrame(g_iqBlockStart),
                                                     (long long)std::llround(g_iqBlockLen / align::IQ_PER_FRAME));
                    // 11d: ... and to the blender, on the same time line (Auto and Analog only;
                    // in Digital only the demodulator is off, so there is nothing to blend with).
                    if (demodWanted()) g_blend.pushHd(hdAudio, evt->audio.count, index);
                }
                // Milestone 7/9b: keep the selected program's audio for playback
                // (pushAudio ignores the other programs).
                pushAudio((int)evt->audio.program, hdAudio, evt->audio.count);
            }
            break;
        default:
            break;   // lots of other events (images, data...) - ignore for now
    }
}


// ======================= Milestone 6b: auto-gain =======================
// A port of nrsc5's do_auto_gain() (external/nrsc5/src/nrsc5.c). nrsc5 only
// runs it when it controls the dongle itself, which we don't (pipe mode),
// so we do the same thing here, before streaming starts.
//
// Idea: try gains with a "higher or lower?" (binary) search. At each gain,
// grab a short burst of samples and measure how much of the 0..255 range the
// signal uses. Keep the HIGHEST gain whose signal still uses less than half
// the range (below -6 dBFS) - loud enough to rise above the dongle's own
// rounding noise, with room to spare so it never clips.
//
// M10c changes:
//  - The target is now -4 dBFS instead of nrsc5's -6. An 8-bit dongle
//    rounds every sample; the more of the 0..255 range the signal uses, the
//    smaller that rounding noise is compared to the signal -> better MER.
//    (KKGO: nrsc5's rule chose 3.7 dB -> MER 11.7 / 8.2; 8.7 dB with peak
//    -4.5 dBFS gave 14.2 / 11.5.) Kotlin's gain watchdog steps down at once
//    if it ever gets too close to 0 dBFS.
//  - [hintTenths] = the gain that ended up working for this frequency last
//    time (GainMemory.kt), or -1. One quick check at that gain: if the peak
//    is still in a sensible range, use it and skip the search (faster).
//    *usedHint says whether that happened.
//
// Build 39: this was the whole auto-gain on AM only. On FM it is the first step, and the gain
// it finds is then judged by how well the HD sidebands stand out of the noise - see
// doAutoGainFm() below, which has its own copy of the search, burst for burst.
//
// Build 42: and on AM it is gone too. On the V4's HF input "the highest gain that stays under
// -4 dBFS" was the wrong question (XEKAM 950 ended on the top step, 49.6 dB, where its HD doesn't
// decode; KBRT 740 on 25.4, 3 dB short of its best) - see gainscore.hpp's AM part. AM has its own
// search now, doAutoGainAm() below, and the function that was here (doAutoGain(), with its
// measurePeak()) has no caller left, so it went. The rule itself lives on in step 1 of the FM
// search, and so do these numbers:
static const float AUTO_TARGET_DBFS = -4.0f;    // search: highest gain whose peak stays below this
static const float HINT_MAX_DBFS = -1.5f;       // FM: the top of the "competes with the search" range for a remembered
                                                //   gain (see doAutoGainFm(); until build 41 also AM's limit for one)
// Build 32 (rtl_tcp on AM only, see g_gainNoEffect): "the gain has no effect" = the tried gains
// span at least this much ...
static const int   GAIN_NO_EFFECT_SPAN_TENTHS = 200;  // 20 dB (build 42: the AM search looks at the tuner's LOWEST
                                                      // step and its first gain, 25.4 dB on a V4 - see doAutoGainAm())
// ... and the peaks measured at them differ by less than this. A working gain moves the peak
// dB for dB (until the signal clips at 0 dBFS), so 20 dB of gain = some 20 dB of peak. At ONE
// gain the AM band's peak still wobbles from burst to burst: over 5 bursts (one search) KBRT 740
// spreads 0.8 dB (median; 95 % 1.4, worst 1.8), KMZT 1260 3.0 dB (95 % 4.4, worst 5.2) - measured
// on the recordings. 6 dB is above that wobble and far below what a working gain does.
// Build 42: ... below ~25 dB, that is. On the V4's HF input the peak stops following the gain
// somewhere past 28-30 dB (the tuner chain is compressing - gainscore.hpp), so two gains up
// THERE could look like "no effect" on a dongle whose gain works perfectly well. Hence the
// lowest step: from 0 dB to 25 dB even a compressing V4 moves the peak by a lot more than 6 dB.
// A peak this close to full scale is clipping, not "no effect" (the gain may well work, the signal
// is just too strong at every step tried) - not counted either.
static const float GAIN_NO_EFFECT_DB = 6.0f;
static const float GAIN_NO_EFFECT_CLIP_DBFS = -0.5f;
static const int   AUTO_GAIN_NO_EFFECT = -2;          // the AM search's answer for that case

// ======================= Build 39: the FM auto-gain looks at the HD itself =======================
// The peak rule above asks one question: "how loud is it?" (the peak). On FM that is not enough -
// gainscore.hpp tells the story of 103.5 KOST, where the loudest gain that "fits" kills the HD.
// So on FM (only) the search now goes on where the peak rule stops:
//
//  1. WHERE TO START. The gain remembered for this frequency, if there is one and it still
//     shows HD at a sensible level. Otherwise the peak rule's answer (the search above, as it
//     was in doAutoGain() until build 42: the loudest gain the dongle's converter can take).
//  2. IS THERE HD? The burst at the starting gain, through gainscore::measure().
//     If neither sideband looks like HD there, look LOWER (an overloaded tuner can bury the
//     sidebands completely). Build 41: first at the gains the peak search has measured
//     already (free); then on down in 6 dB strides until HD shows, the peak gets quiet
//     (SWEEP_MIN_PEAK_DBFS) or the lowest step is reached. (Builds 39-40 took ONE look, 6 dB
//     down - see "Build 41" below for the night that wasn't enough.) Still nothing: this is
//     a station without HD - keep the peak rule's gain, exactly as before build 39.
//  3. THE WALK. From the starting gain:
//       - UP, one look: at the highest gain that should still fit under the peak target (this
//         gain's peak + the difference in gain). Taken if it does fit, shows HD and is BETTER.
//         (After the peak rule's search there is no such gain - it already found the top.)
//       - DOWN in strides of at least SWEEP_STRIDE_TENTHS (3 dB), until the HD sideband
//         stands less far out of the noise than the best seen so far: FAR less on one
//         stride (SWEEP_SURE_DB), or clearly less (SWEEP_STOP_DB) on two strides running
//         (build 39a: on one, if the peak there is low - see SWEEP_CALM_PEAK_DBFS).
//         On most stations the first stride down is far worse (less gain = more of the
//         dongle's rounding noise) and the walk ends there: two measurements in all, three
//         on a weak station. On a KOST it goes on down to where the HD is best.
//         (Why strides: one tuner step is often just 1 dB, which changes the figure by less
//         than one burst's scatter. 3 dB and more shows. Why two strides: with the tuner
//         overloaded the figure jumps about - two bursts 30 ms apart at ONE gain were seen
//         2.4 dB apart on KOST's 20.7 dB recording - and one unlucky burst must not end the
//         walk on the very station that needs it.)
//     Then take the best - and of the gains within SWEEP_TIE_DB of the best, the LOWEST: it
//     leaves the most room for a signal that gets stronger (a passing car, tropo).
//
// Every measurement is one line in the log. The watchdog's MER tries (GainKeeper.kt) do the
// fine work afterwards, one tuner step at a time.
//
// Build 39a - the same search with fewer measurements. Over rtl_tcp every measurement waits
// 0.12 s for the new gain to reach the server (iqsource_tcp.hpp), so their NUMBER is what a
// tune costs. The first version of build 39 ran the peak search (5) and then measured the HD
// separately (2-4 more; 2-4 for a remembered gain where build 38 needed 1). Now:
//   - ONE kind of burst: the peak search's own (11 ms, first quarter skipped). Each gives the
//     peak AND the HD figure (gainscore::measure on the same samples), so after the peak
//     search most of what the walk wants to know is already there: 0-2 more bursts.
//   - A REMEMBERED gain that was tested (hintQuality >= 0: GainMemory.kt keeps, next to the
//     gain, how far the HD sideband stood out when it was chosen) gets one look, as in build
//     38. If it still shows HD, the peak is sensible and the figure has not dropped by more
//     than HINT_QUALITY_DROP_DB: use it, no search. A gain remembered by build 38 or earlier
//     (hintQuality -1: chosen by its peak alone) is only where the walk starts, as above.
//
// Build 41 - two holes found at a test site (11-20 and 11-23):
//   - "No HD" when there WAS HD, lower down. On 11-20 the tuner was overloaded by strong
//     stations OUTSIDE the 1.5 MHz we look at. The peak we measure only sees what is inside,
//     so it barely moved with the gain: the peak rule picked 40.2 dB (or more), the sidebands
//     were buried there and 6 dB lower, and the search gave up - "no HD sidebands" - while the
//     peak search itself had ALREADY measured 20.7 dB with the HD standing 7.3 dB out of the
//     noise (seen again on KDAY recordings scaled to the same "quiet but overloaded" peaks).
//     Now step 2 uses such a gain if the search has one, and otherwise keeps looking down.
//     What it costs on a station without HD: usually ONE burst more than before (the peak
//     falls 6 dB per stride, so it is under -16 dBFS after a stride or two), about 11 ms on a
//     USB dongle, 0.12 s over rtl_tcp. Only where the peak does not follow the gain at all
//     (that same overload, on a station without HD) does it walk to the lowest step.
//   - A remembered gain accepted while clipping. A remembered gain used to pass with a peak
//     up to -1.5 dBFS (HINT_MAX_DBFS, the AM rule). On 103.5 KOST, 33.8 dB loses the HD
//     altogether, yet one burst there now and then read -2.1 dBFS with the sidebands looking
//     fine (the overloaded figure jumps about), and 33.8 was kept - in 2 of 16 tunes. FM now
//     asks of a remembered gain what the search asks of any gain: a peak under -4 dBFS
//     (HINT_MAX_FM_DBFS). 0 of 16. AM keeps -1.5.
//   - ... but not thrown away either (the LA / KGGI tests later that day). A weak station next to
//     loud ones can be at its best between -4 and -1.5 dBFS: 99.1 KGGI at a test site, best at
//     19.7-20.7 dB with a peak of -2.6 / -1.6 (its neighbours'). Remembered there, the -4 rule
//     made it search every tune - and the peak rule's 14.4 dB (BER 22 %) won, 16 tunes of 16. So
//     such a gain, if its HD still looks as good as when it was remembered, now COMPETES with the
//     search: the search runs as usual, and the remembered gain wins if the search finds no HD
//     at all, or if its HD stands clearly (HINT_RIVAL_MARGIN_DB) farther out of the noise than at
//     the search's choice, on the same sideband. KGGI: kept in 14 of 16 tunes again. 103.5 KOST
//     in LA at gains with no sync at all: still searched, 0 of 16.
static const float HINT_MAX_FM_DBFS = AUTO_TARGET_DBFS;   // build 41: a remembered FM gain must read under this (-4 dBFS) ...
static const float HINT_RIVAL_MARGIN_DB = 1.5f;           // ... or compete with the search (-4 ... -1.5): win by this much
static const float SWEEP_TIE_DB = 0.5f;               // "as good as the best": within this (one burst's scatter is 0.2-1.0 dB)
static const float SWEEP_STOP_DB = 1.5f;              // "clearly worse": two such strides running end the walk down (3 dB less
                                                      //   gain costs 1.5-2.5 dB where the gain is not too high: KGGI 1.5, KDAY 2.2, KKLQ 2.5)
static const float SWEEP_SURE_DB = 3.0f;              // "far worse": one such stride ends it
static const float SWEEP_MIN_PEAK_DBFS = -16.0f;      // don't walk below a peak like this (KOST's best gains had -9 ... -11);
                                                      //   a remembered gain that is this quiet now is not used either
static const int   SWEEP_SECOND_LOOK_TENTHS = 60;     // step 2: each look for HD lower down is this far below the last (6 dB)
static const int   SWEEP_STRIDE_TENTHS = 30;          // step 3: the walk down goes at least this far at a time (3 dB)
static const float SWEEP_CALM_PEAK_DBFS = -8.0f;      // "the tuner is calm": the peak is below this (KOST's jumpy recordings: -3.5 and -1.6)
static const int   SWEEP_REUSE_TENTHS = 25;           // ... and up to this much farther, if that gain was measured already
static const int   SWEEP_MAX_TRIES = 3;               // never more extra bursts than this for the walk (a long flat stretch ends here)
static const float HINT_QUALITY_DROP_DB = 2.0f;       // a remembered gain whose HD figure is this much lower than when it was
                                                      //   chosen is searched again (one burst's scatter is 0.3-0.5 dB; KOST on
                                                      //   the wrong side of its cliff: -5 dB, but jumping about +-1.5)

// Sets [gain] and reads one burst - the same burst nrsc5's search (and our measurePeak(), until
// build 42) reads (1.5.2 S1: whole - readBurst() settles 0.20 s first) - and works out the peak and the HD figure from it. False if the dongle didn't answer.
static bool measureFm(std::vector<uint8_t> &buf, int gain, gainscore::Quality *q) {
    if (applyTunerGainLogged(gain, HIDEF_GAIN_SEARCH) != 0) {
        LOGE("auto-gain: set_tuner_gain(%d) failed", gain);
        return false;
    }
    int n = 0;
    if (!g_src->readBurst(buf.data(), (int)buf.size(), &n) || n < 8 * gainscore::FFT) {
        LOGE("auto-gain: read_sync failed");
        return false;
    }
    // 1.5.2 S1: no "first quarter skipped" any more - readBurst() drops 0.20 s after the gain call (C7)
    *q = gainscore::measure(buf.data(), n / 2, (double)SAMPLE_RATE);
    LOGI("auto-gain: try %.1f dB -> peak %.1f dBFS, HD sidebands %.1f%s / %.1f%s dB over the floor",
         gain / 10.0f, q->peakDbfs, q->lower.overFloorDb, q->lower.hd ? "" : " (not HD)",
         q->upper.overFloorDb, q->upper.hd ? "" : " (not HD)");
    return true;
}

// The FM auto-gain (see above). Returns the chosen gain (tenths of a dB) or -1 on error (like
// doAutoGainAm() below). [hintQuality] = what GainMemory knows about the remembered gain: -1 nothing
// (remembered by an older build), 0 = it was tested, >0 = tested, and the HD figure it had
// then (tenths of a dB). *usedHint = the remembered gain was the one chosen; *swept = HD was
// found and the gain was chosen by its quality (false = no HD: the peak rule's gain);
// *quality = the chosen gain's HD figure (tenths of a dB; 0 if !swept), for GainMemory.
static int doAutoGainFm(float *chosenPeakDbfs, int hintTenths, int hintQuality, bool *usedHint, bool *swept, int *quality) {
    *usedHint = false;
    *swept = false;
    *quality = 0;
    const std::vector<int> gains = g_src->gainSteps();   // the tuner's steps, low to high
    if (gains.empty()) return -1;
    const int count = (int)gains.size();
    g_src->setGainMode(true);                             // manual gain

    // What we know about each step so far.
    std::vector<gainscore::Quality> seen((size_t)count);
    std::vector<bool> measured((size_t)count, false);
    std::vector<uint8_t> buf(128 * 256);                  // as nrsc5's search: ~11 ms
    int tries = 0;
    auto look = [&](int i) {                              // measures step i (once)
        if (measured[(size_t)i]) return true;
        if (!measureFm(buf, gains[(size_t)i], &seen[(size_t)i])) return false;
        measured[(size_t)i] = true;
        tries++;
        return true;
    };
    // Which sideband to judge by: the one that looks like HD; if both do, the stronger one.
    // (The same idea as the watchdog's "which MER": the other side often has a neighbour in it.)
    // -1 = lower, +1 = upper, 0 = no HD here.
    auto hdSide = [&](int i) {
        const gainscore::Quality &q = seen[(size_t)i];
        if (q.lower.hd && (!q.upper.hd || q.lower.overFloorDb >= q.upper.overFloorDb)) return -1;
        return q.upper.hd ? +1 : 0;
    };
    // The step to try below step [at]: at least [drop] lower. If one a little farther down has
    // been measured already, that one (it costs nothing).
    auto below = [&](int at, int drop) {
        int next = at;
        while (next > 0 && gains[(size_t)at] - gains[(size_t)next] < drop) next--;
        for (int i = next; i >= 0 && gains[(size_t)at] - gains[(size_t)i] <= drop + SWEEP_REUSE_TENTHS; i--)
            if (measured[(size_t)i]) return i;
        return next;
    };
    // Build 41 (later): HD "found" at a gain whose peak is under SWEEP_MIN_PEAK_DBFS doesn't count.
    // That quiet, the dongle's own rounding noise is a large part of the floor, and the HD test can
    // be fooled: analog-only 90.3 (recorded Sep 28, levelled to every V4 step) showed "HD" at 16.6 dB
    // with a peak of -22 dBFS - 17 dB below the peak rule's gain - in 2 of 16 tunes of build 41 as
    // first written. The rule was already meant ("the HD would be too weak there to be worth
    // having", step 2 below; the walk in step 3 stops there too) - now the choice keeps to it.
    auto loudEnough = [&](int i) { return seen[(size_t)i].peakDbfs > SWEEP_MIN_PEAK_DBFS; };

    // 1. Where to start: the remembered gain ...
    int start = -1;
    int rival = -1;                                       // build 41: a remembered gain that competes with the search
    float rivalFig = 0.0f;                                //   ... and its HD figure (its own better sideband)
    // Build 41: the remembered gain wins - chosen as if it had passed the test below.
    auto takeRival = [&](const char *why) {
        applyTunerGainLogged(gains[(size_t)rival], HIDEF_GAIN_PICK);
        *chosenPeakDbfs = seen[(size_t)rival].peakDbfs;
        *usedHint = true;
        *swept = true;
        *quality = hintQuality > 0 ? hintQuality : std::max(1, (int)lroundf(rivalFig * 10.0f));
        LOGI("auto-gain: remembered %.1f dB is fine (%s; HD %.1f dB over the floor, peak %.1f dBFS)",
             gains[(size_t)rival] / 10.0f, why, rivalFig, *chosenPeakDbfs);
        return gains[(size_t)rival];
    };
    const auto hintAt = std::find(gains.begin(), gains.end(), hintTenths);
    if (hintTenths >= 0 && hintAt != gains.end()) {
        const int h = (int)(hintAt - gains.begin());
        if (!look(h)) return -1;
        const float peak = seen[(size_t)h].peakDbfs;
        const int s = hdSide(h);
        const float fig = s < 0 ? seen[(size_t)h].lower.overFloorDb : seen[(size_t)h].upper.overFloorDb;
        // Build 41 (later): ... unless there is clearly more to be had higher up. A remembered gain is
        // what was best THEN; 99.1 KGGI remembered 19.7 dB from a a test site evening when its
        // neighbours were loud, and a few hours later 28.0 had room under the peak target and was
        // clearly better (BER 6.6 % against 9.9 % at 22.9, HD audio after 2.6 s against 32 s) - but the
        // remembered gain "still looked fine", so nothing looked higher. Now: if the peak leaves room
        // for at least SWEEP_STRIDE_TENTHS more gain, ONE more burst at the highest gain that should
        // still fit under the target; if the HD there stands clearly (SWEEP_TIE_DB) farther out of
        // the noise, the remembered gain becomes the start of the usual walk (step 3: up, then down
        // in strides) instead of the answer. Costs one burst where there is room (11 ms on a USB
        // dongle, 0.12 s over rtl_tcp), nothing where there isn't.
        bool betterUp = false, lookedUp = false;
        if (hintQuality >= 0 && s != 0 && peak < HINT_MAX_FM_DBFS && peak > SWEEP_MIN_PEAK_DBFS &&
            fig >= hintQuality / 10.0f - HINT_QUALITY_DROP_DB) {
            int up = h;
            while (up + 1 < count && peak + (gains[(size_t)up + 1] - gains[(size_t)h]) / 10.0f < AUTO_TARGET_DBFS) up++;
            if (gains[(size_t)up] - gains[(size_t)h] >= SWEEP_STRIDE_TENTHS) {
                if (!look(up)) return -1;
                lookedUp = true;
                const gainscore::Side &u = s < 0 ? seen[(size_t)up].lower : seen[(size_t)up].upper;
                betterUp = seen[(size_t)up].peakDbfs < AUTO_TARGET_DBFS && u.hd && u.overFloorDb > fig + SWEEP_TIE_DB;
                if (betterUp)
                    LOGI("auto-gain: remembered %.1f dB still fits, but %.1f dB shows better HD (%.1f against %.1f dB over the floor) - walking from the remembered gain",
                         hintTenths / 10.0f, gains[(size_t)up] / 10.0f, u.overFloorDb, fig);
            }
        }
        if (!betterUp && hintQuality >= 0 && s != 0 && peak < HINT_MAX_FM_DBFS && peak > SWEEP_MIN_PEAK_DBFS &&   // build 41: was HINT_MAX_DBFS
            fig >= hintQuality / 10.0f - HINT_QUALITY_DROP_DB) {
            // Build 39a: a tested gain that still looks as it did - no search (the gain is set).
            if (lookedUp) applyTunerGainLogged(hintTenths, HIDEF_GAIN_REM_OK);     // (build 41: the look higher up moved it)
            *chosenPeakDbfs = peak;
            *usedHint = true;
            *swept = true;
            *quality = hintQuality > 0 ? hintQuality : std::max(1, (int)lroundf(fig * 10.0f));   // the mark stays the search's own
            LOGI("auto-gain: remembered %.1f dB is fine (%s sideband %.1f dB over the floor, %.1f when chosen; peak %.1f dBFS)",
                 hintTenths / 10.0f, s < 0 ? "lower" : "upper", fig, hintQuality / 10.0f, peak);
            return hintTenths;
        }
        // Build 41: louder than -4 dBFS but under -1.5, the HD as good as when it was remembered:
        // the search runs as usual, and this gain competes with its result (see above).
        else if (hintQuality >= 0 && s != 0 && peak >= HINT_MAX_FM_DBFS && peak < HINT_MAX_DBFS &&
                 fig >= hintQuality / 10.0f - HINT_QUALITY_DROP_DB) {
            rival = h;
            rivalFig = fig;
            LOGI("auto-gain: remembered %.1f dB reads %.1f dBFS (louder than %.1f) - searching; it competes with the result",
                 hintTenths / 10.0f, peak, HINT_MAX_FM_DBFS);
        }
        if (peak < AUTO_TARGET_DBFS && peak > SWEEP_MIN_PEAK_DBFS && s != 0) start = h;
        else if (rival < 0) LOGI("auto-gain: remembered %.1f dB doesn't fit now - searching", hintTenths / 10.0f);
    }
    const bool fromHint = start >= 0;
    // ... or the peak rule's gain: the "higher or lower?" search (doAutoGain()'s until build 42), step for step,
    // with every burst kept for the walk.
    if (start < 0) {
        int low = 0, high = count - 1, a = 0;
        while (low <= high) {
            const int mid = (low + high) / 2;
            if (!look(mid)) return -1;
            if (seen[(size_t)mid].peakDbfs < AUTO_TARGET_DBFS) { a = mid; low = mid + 1; }   // below the target: try higher
            else high = mid - 1;                                                             // too loud: try lower
            if (high == -1) a = mid;                      // even the lowest gain is loud: use it
        }
        if (!look(a)) return -1;
        const int byPeak = gains[(size_t)a];
        // 2. Is there HD? At that gain - or lower down (build 41, see above).
        if (hdSide(a) != 0) start = a;
        else {
            // (a) A gain below it that the peak search has measured already and that shows HD:
            //     the highest such gain (the walk in step 3 then looks at everything below it).
            for (int i = a - 1; i >= 0 && start < 0; i--)
                if (measured[(size_t)i] && hdSide(i) != 0 && loudEnough(i)) start = i;
            // (b) None: on down, 6 dB at a time, until HD shows. Stop when the peak at the gain
            //     just measured is under SWEEP_MIN_PEAK_DBFS (the HD would be too weak there to
            //     be worth having - and on a station without HD this ends the walk after a stride
            //     or two), or at the lowest step. below() takes a gain measured already if one
            //     is close to the 6 dB mark (it costs nothing; we know it shows no HD).
            for (int at = a; start < 0 && at > 0 && seen[(size_t)at].peakDbfs > SWEEP_MIN_PEAK_DBFS; ) {
                const int lower = below(at, SWEEP_SECOND_LOOK_TENTHS);
                if (!look(lower)) return -1;
                if (hdSide(lower) != 0 && loudEnough(lower)) start = lower;
                at = lower;
            }
            if (start >= 0)
                LOGI("auto-gain: no HD sidebands at %.1f dB (the peak rule's gain) - HD at %.1f dB, walking from there",
                     gains[(size_t)a] / 10.0f, gains[(size_t)start] / 10.0f);
        }
        if (start < 0 && rival >= 0) return takeRival("the search found no HD below it");   // build 41
        if (start < 0) {
            applyTunerGainLogged(byPeak, HIDEF_GAIN_PICK);   // no HD: the peak rule's gain, as before build 39
            *chosenPeakDbfs = seen[(size_t)a].peakDbfs;
            LOGI("auto-gain: no HD sidebands - staying with %.1f dB (peak %.1f dBFS)", byPeak / 10.0f, *chosenPeakDbfs);
            return byPeak;
        }
    }

    // 3. The walk. Judged by one sideband throughout, the one chosen at the start.
    const int sideSign = hdSide(start);
    auto side = [&](int i) -> const gainscore::Side & { return sideSign < 0 ? seen[(size_t)i].lower : seen[(size_t)i].upper; };
    int top = start;                                      // the highest step that may be chosen
    const int triesBefore = tries;
    // Up, one look (from a remembered gain only - the peak search has found the top already):
    // the highest step whose peak should still stay under the target.
    if (fromHint) {
        int up = start;
        while (up + 1 < count &&
               seen[(size_t)start].peakDbfs + (gains[(size_t)up + 1] - gains[(size_t)start]) / 10.0f < AUTO_TARGET_DBFS) up++;
        if (up > start) {
            if (!look(up)) return -1;
            if (seen[(size_t)up].peakDbfs < AUTO_TARGET_DBFS && side(up).hd && side(up).overFloorDb > side(start).overFloorDb) top = up;
        }
    }
    // Build 39a: everything measured so far counts (the peak search has usually been at two or
    // three gains below its answer). [best] = the best figure at or below the top, [choice] =
    // the lowest gain within SWEEP_TIE_DB of it.
    float best = 0.0f;
    int choice = top;
    auto choose = [&]() {
        best = side(top).overFloorDb;
        for (int i = top; i >= 0; i--) if (measured[(size_t)i] && side(i).hd && loudEnough(i)) best = std::max(best, side(i).overFloorDb);
        choice = top;
        for (int i = top; i >= 0; i--) if (measured[(size_t)i] && side(i).hd && loudEnough(i) && side(i).overFloorDb >= best - SWEEP_TIE_DB) choice = i;
    };
    choose();
    // Down in strides from the choice, until a stride is far worse than the best, or clearly
    // worse: once is enough where the tuner is calm (a peak under SWEEP_CALM_PEAK_DBFS - the
    // figure is steady there, +-0.4 dB), twice running where it may be overloaded.
    bool worseBefore = false;
    for (int at = choice; at > 0 && tries - triesBefore < SWEEP_MAX_TRIES && seen[(size_t)at].peakDbfs > SWEEP_MIN_PEAK_DBFS; ) {
        const int next = below(at, SWEEP_STRIDE_TENTHS);
        if (!look(next)) return -1;
        choose();
        const float here = side(next).overFloorDb;
        if (!side(next).hd || here < best - SWEEP_SURE_DB) break;      // no HD left, or far worse: the walk ends
        if (here < best - SWEEP_STOP_DB) {                              // clearly worse:
            if (worseBefore || seen[(size_t)next].peakDbfs < SWEEP_CALM_PEAK_DBFS) break;   // for sure - the walk ends
            worseBefore = true;                                         //   maybe one unlucky burst - one more stride
            at = next;
            continue;
        }
        worseBefore = false;
        at = std::min(next, choice);                                    // (the choice may be a gain measured earlier, lower still)
    }
    const int chosen = choice;
    // Build 41: the remembered (louder) gain wins only if its HD is CLEARLY better - judged on the
    // sideband the walk judged by, like every other comparison here.
    if (rival >= 0 && rival != chosen && side(rival).hd &&
        side(rival).overFloorDb > side(chosen).overFloorDb + HINT_RIVAL_MARGIN_DB) {
        rivalFig = side(rival).overFloorDb;
        return takeRival("clearly better HD than the search's");
    }

    applyTunerGainLogged(gains[(size_t)chosen], HIDEF_GAIN_PICK);
    *chosenPeakDbfs = seen[(size_t)chosen].peakDbfs;
    *usedHint = gains[(size_t)chosen] == hintTenths;
    *swept = true;
    *quality = std::max(1, (int)lroundf(side(chosen).overFloorDb * 10.0f));
    LOGI("auto-gain: chose %.1f dB by HD quality (%s sideband %.1f dB over the floor, peak %.1f dBFS; %d bursts)",
         gains[(size_t)chosen] / 10.0f, sideSign < 0 ? "lower" : "upper", side(chosen).overFloorDb, *chosenPeakDbfs, tries);
    return gains[(size_t)chosen];
}

// ======================= Build 42: the AM auto-gain looks at the HD itself too =======================
// Why, and what "the HD figure" is: gainscore.hpp, its AM part. In short, on the V4 (the dongle
// nearly everyone uses for AM - its R828D has a built-in upconverter for it) the AM band does not
// behave as FM does:
//   - past ~30 dB more gain makes nothing louder (the chain compresses), so the peak never says
//     "enough": tuned to 950 kHz, the peak rule climbed to the top step, 49.6 dB, where XEKAM's HD
//     is 5 dB worse than at 30-38 dB and doesn't decode;
//   - and the loudest thing in our 1.5 MHz can be the V4's own oscillator leaking through (tuned
//     to 740 kHz it sits at -740 kHz, -1 ... -3 dBFS at 28-38 dB). That says "enough" far too early
//     (25.4 dB on 740, 3 dB worse for KBRT's HD than 33.8) and does no harm at those levels.
// So the AM search doesn't ask the peak anything, except whether a gain really clips. It measures
// the HD figure at a handful of gains and takes the best:
//
//  1. THE SWEEP. From AM_SWEEP_LOW_TENTHS (25.4 dB) up to the top step, in strides of at least
//     AM_SWEEP_STRIDE_TENTHS (4 dB) - on a V4: 25.4, 29.7, 33.8, 38.6, 43.4, 49.6. Low to high, one
//     burst each (AM_BURST_BYTES: 55 ms, five times FM's - the AM sidebands are narrow, and a narrow
//     band takes longer to measure as well). It stops early
//       - at a gain that CLIPS (a burst at AM_CLIP_DBFS or louder): higher would only clip more;
//       - once the figure is AM_SURE_DB (3 dB) below the best so far: the top of the hill is behind
//         us (950 on 11-25: 18.5-18.9 dB from 32.8 to 38.6, 13.7 at 49.6);
//       - at AM_NOHD_TENTHS (33.8 dB) if no gain so far looks like HD (see 3).
//  2. FURTHER DOWN, only if
//       (a) even the first gain clips (a strong station close by): on down 6 dB at a time
//           (AM_CLIP_DROP_TENTHS) until a gain doesn't clip, or the lowest step;
//       (b) the figure at the bottom is CLEARLY better (by AM_CLEAR_DB) than at the gain above
//           it - less gain helps, so the tuner is overloaded, as with 103.5 KOST on FM: on down
//           4 dB at a time while that stays true (at most AM_DOWN_MAX more bursts). (Two bursts of
//           the SAME signal differ by up to ~1 dB - XEKAM 950 at 32.8 dB: 18.9 and 18.1 a moment
//           apart - so "a little better" means nothing here.)
//     (A figure that is merely as good lower down is no reason: the plateau is wide - 29.7 to
//     38.6 dB on 950 - and its lower end is close enough to where the dongle's own rounding noise
//     starts to cost.)
//  3. THE CHOICE.
//       HD (at least AM_HD_MIN_GAINS gains look like it, or the only gain that doesn't clip does):
//       the best figure - and of the gains within AM_TIE_DB of it, the LOWEST, which leaves the
//       most room for a band that gets louder (the AM band at night). On the 11-25 ... 11-27
//       recordings: 950 -> 29.7 ... 38.6 (never 49.6), 740 -> 33.8 (not 25.4).
//       No HD (analog only, e.g. 640 KFI): nothing to judge by. The gain closest to
//       AM_NOHD_TENTHS (33.8 dB), the middle of the V4's useful range - best or tied-best for the
//       HD on every one of those recordings, so a sound choice for the analog as well - but never
//       one that clips. (The peak rule took the top step for any station the leak didn't push down.)
//
// No remembered gain on AM: the sweep is quick (~0.5 s on a USB dongle; ~1 s over rtl_tcp, where
// each gain change waits 0.12 s - longer when the samples come late, see the rtl_tcp check
// below), and the right gain changes with the time of day - the AM band is a different place at night. [hintTenths] only goes into the log. Every burst is one line
// in the log too.
//
// The watchdog (GainKeeper.kt) has AM rules to match (build 42): it never climbs above the gain
// chosen here on the peak alone, and it steps down only for a real clip.
static const int   AM_BURST_BYTES = 160 * 1024;       // one burst: 55 ms (1.5.2 S1: all of it - readBurst() settles first)
static const int   AM_SWEEP_LOW_TENTHS = 254;         // the sweep starts at the step nearest this (25.4 dB: KBRT 740 was 3 dB worse
                                                      //   there than at 33.8; no recording was better lower down)
static const int   AM_SWEEP_STRIDE_TENTHS = 40;       // ... and goes up at least this far at a time (4 dB: one burst's figure
                                                      //   scatters +-0.5 dB, the plateau is some 10 dB wide)
static const int   AM_NOHD_TENTHS = 338;              // no HD: the gain closest to this
static const float AM_CLIP_DBFS = -0.5f;              // a burst this loud clips: that gain is out (= GAIN_NO_EFFECT_CLIP_DBFS, and
                                                      //   GainKeeper's AM rule 1). KBRT 740 at 33.8: -1.2 (-0.7 at most) - the leak
static const float AM_TIE_DB = 0.5f;                  // "as good as the best" (= SWEEP_TIE_DB on FM)
static const float AM_SURE_DB = 3.0f;                 // "far worse" - the sweep up ends (= SWEEP_SURE_DB on FM)
static const float AM_CLEAR_DB = 1.5f;                // "clearly better" - step 2b (= SWEEP_STOP_DB, FM's "clearly worse")
static const int   AM_CLIP_DROP_TENTHS = 60;          // step 2a: each look lower is this far down (6 dB, as GainKeeper's CLIP_DROP_TENTHS)
static const int   AM_DOWN_MAX = 3;                   // step 2b: at most this many more bursts
static const int   AM_HD_MIN_GAINS = 2;               // HD = at least this many gains look like it (one lucky burst on a
                                                      //   station without HD is not enough)
static const int   AM_EFFECT_READS = 6;               // build 42b, rtl_tcp: bursts per gain when "no effect" is checked again
                                                      //   (~0.175 s each - the 0.12 s wait + 55 ms: ~1 s per gain)

// Sets [gain], reads one AM burst and works out the peak and the HD figure from it (whole: readBurst()
// settles 0.20 s first, 1.5.2 S1). [lateReads] (build 42b, rtl_tcp): that many bursts are read and thrown away
// first - the samples come late (see doAutoGainAm). False if the dongle didn't answer.
static bool measureAmBurst(std::vector<uint8_t> &buf, int gain, gainscore::AmQuality *q, int lateReads) {
    if (applyTunerGainLogged(gain, HIDEF_GAIN_SEARCH) != 0) {
        LOGE("auto-gain: set_tuner_gain(%d) failed", gain);
        return false;
    }
    int n = 0;
    for (int r = 0; r < lateReads; r++)
        if (!g_src->readBurst(buf.data(), (int)buf.size(), &n)) {
            LOGE("auto-gain: read_sync failed");
            return false;
        }
    if (!g_src->readBurst(buf.data(), (int)buf.size(), &n) || n < (int)buf.size() / 2) {
        LOGE("auto-gain: read_sync failed");
        return false;
    }
    // 1.5.2 S1: no "first quarter skipped" any more - readBurst() drops 0.20 s after the gain call (C7)
    *q = gainscore::measureAm(buf.data(), n / 2, (double)SAMPLE_RATE);
    LOGI("auto-gain (AM): try %.1f dB -> peak %.1f dBFS%s, HD %.1f dB over the floor%s (pieces %.1f / %.1f / %.1f; lower %.1f, upper %.1f)",
         gain / 10.0f, q->peakDbfs, q->peakDbfs >= AM_CLIP_DBFS ? " - clips" : "", q->overFloorDb, q->hd ? "" : " (not HD)",
         q->partDb[0], q->partDb[1], q->partDb[2], q->lowerDb, q->upperDb);
    return true;
}

// The AM auto-gain (see above). Returns the chosen gain (tenths of a dB), -1 on error, or
// AUTO_GAIN_NO_EFFECT ([checkEffect]: rtl_tcp - the gain changes nothing, see g_gainNoEffect).
// *byHd = HD was found and the gain chosen by its figure (false: no HD, the middle gain);
// *quality = that figure (tenths of a dB; 0 without HD).
static int doAutoGainAm(float *chosenPeakDbfs, int hintTenths, bool checkEffect, bool *byHd, int *quality) {
    *byHd = false;
    *quality = 0;
    const std::vector<int> gains = g_src->gainSteps();   // the tuner's steps, low to high
    if (gains.empty()) return -1;
    const int count = (int)gains.size();
    g_src->setGainMode(true);                             // manual gain
    if (hintTenths >= 0)
        LOGI("auto-gain (AM): remembered %.1f dB not used - AM measures on every tune", hintTenths / 10.0f);

    std::vector<gainscore::AmQuality> seen((size_t)count);
    std::vector<bool> measured((size_t)count, false);
    std::vector<uint8_t> buf(AM_BURST_BYTES);
    int tries = 0;
    int lateReads = 0;                                    // build 42b: rtl_tcp samples come late (see below)
    auto look = [&](int i) {                              // measures step i (once)
        if (measured[(size_t)i]) return true;
        if (!measureAmBurst(buf, gains[(size_t)i], &seen[(size_t)i], lateReads)) return false;
        measured[(size_t)i] = true;
        tries++;
        return true;
    };
    auto clips = [&](int i) { return seen[(size_t)i].peakDbfs >= AM_CLIP_DBFS; };
    auto fig = [&](int i) { return seen[(size_t)i].overFloorDb; };
    auto usable = [&](int i) { return measured[(size_t)i] && !clips(i); };
    auto nearest = [&](int tenths) {
        int b = 0;
        for (int i = 1; i < count; i++) if (std::abs(gains[(size_t)i] - tenths) < std::abs(gains[(size_t)b] - tenths)) b = i;
        return b;
    };
    auto below = [&](int at, int drop) {                  // the highest step at least [drop] below step [at] (or step 0)
        int k = at - 1;
        while (k > 0 && gains[(size_t)at] - gains[(size_t)k] < drop) k--;
        return std::max(k, 0);
    };

    // 1. The gains of the sweep: from the one nearest AM_SWEEP_LOW_TENTHS up in strides, and the
    //    top step always (it takes the place of the last stride if that one is closer than a stride).
    std::vector<int> sweep(1, nearest(AM_SWEEP_LOW_TENTHS));
    for (int i = sweep[0] + 1; i < count; i++)
        if (gains[(size_t)i] - gains[(size_t)sweep.back()] >= AM_SWEEP_STRIDE_TENTHS) sweep.push_back(i);
    if (sweep.back() != count - 1) {
        if (sweep.size() > 1 && gains[(size_t)count - 1] - gains[(size_t)sweep.back()] < AM_SWEEP_STRIDE_TENTHS) sweep.back() = count - 1;
        else sweep.push_back(count - 1);
    }

    // Build 32, over rtl_tcp: does the gain do anything at all? Asked of the tuner's lowest step and
    // the sweep's first gain (see GAIN_NO_EFFECT_*). If it doesn't (the server's dongle is in direct
    // sampling), there is nothing to search. The lowest step is not one to choose from - it is
    // forgotten again (and measured anew should step 2 get down there).
    //
    // Build 42b: ... and do the samples come on time? Over Wi-Fi they can arrive well after the
    // server took them - a backlog in the server's and the network's buffers, from a few hundred
    // ms to a second or more, and it comes and goes. Each burst waits only 0.12 s after a gain
    // change (BURST_SETTLE_S, iqsource_tcp.hpp). Build 42 asked with two gains back to back, and
    // with a backlog BOTH bursts still showed the gain from before: a V4 whose gain works fine
    // looked like "no effect" on most tunes of 740 over rtl_tcp (2026-11-28; the replay server
    // reproduces it with --gain-effect 254 --lag 0.5). So now ONE gain change at a time, and we
    // wait for it to show:
    //   - one burst as it comes, before any change (whatever gain was set before: the reference);
    //   - the lowest step, then up to AM_EFFECT_READS bursts (~1 s) until the peak moves 6 dB
    //     (GAIN_NO_EFFECT_DB) away from the reference;
    //   - not moved (the gain before may have been just as quiet - or the samples are more than
    //     ~1 s late): the sweep's first gain, and up to AM_EFFECT_READS bursts until it moves UP
    //     from where the lowest step left it. A move DOWN there is the lowest step's change coming
    //     in late (so the gain works), and then it waits up to AM_EFFECT_READS more for the step up.
    // Not moved in all of that (~2.3 s, once per AM tune): "no effect". Moved: the burst it moved
    // in says how late the samples are, and every burst of the sweep reads that many first
    // (lateReads), so each gain is judged by its own samples, not by the gain before it. With
    // only one change in flight, the first burst that differs can only be that change's.
    if (checkEffect && sweep[0] > 0) {
        auto peakOfBurst = [&](float *p) {
            int n = 0;
            if (!g_src->readBurst(buf.data(), (int)buf.size(), &n) || n < (int)buf.size() / 2) return false;
            tries++;
            const int skip = (n / 4) & ~1;
            *p = gainscore::measureAm(buf.data() + skip, (n - skip) / 2, (double)SAMPLE_RATE).peakDbfs;
            return true;
        };
        float ref = 0.0f, lo, hi;
        if (!peakOfBurst(&ref)) return -1;
        lo = hi = ref;
        int moved = -1, movedPass = -1, read = 1;
        bool lateDown = false;                            // the lowest step's change came only in the second pass
        const int order[2] = {0, sweep[0]};
        for (int pass = 0; pass < 2 && moved < 0; pass++) {
            if (applyTunerGainLogged(gains[(size_t)order[pass]], HIDEF_GAIN_SEARCH) != 0) return -1;
            for (int r = 0, limit = AM_EFFECT_READS; r < limit; r++) {
                float p = 0.0f;
                if (!peakOfBurst(&p)) return -1;
                read++;
                lo = std::min(lo, p);
                hi = std::max(hi, p);
                if (pass == 0) {                          // the only change in flight: either way counts
                    if (std::fabs(p - ref) >= GAIN_NO_EFFECT_DB) { moved = r; movedPass = 0; break; }
                    if (r == limit - 1) ref = p;          // the second pass: away from where this one left it
                } else if (p >= ref + GAIN_NO_EFFECT_DB || p >= GAIN_NO_EFFECT_CLIP_DBFS) {
                    moved = r; movedPass = 1; break;      // UP: the sweep's first gain showing
                } else if (p <= ref - GAIN_NO_EFFECT_DB && !lateDown) {
                    // DOWN: the lowest step's change, still on its way when the first pass gave up -
                    // more than ~1 s late. The gain works; wait as long again for the step up.
                    lateDown = true;
                    ref = p;
                    limit += AM_EFFECT_READS;
                    LOGI("auto-gain (AM): %.1f dB showed only now - the samples come more than a second late", gains[0] / 10.0f);
                }
            }
        }
        if (moved < 0 && lateDown) { moved = 2 * AM_EFFECT_READS - 1; movedPass = 1; }   // works, the step up never showed: wait the most
        // (Two gains less than GAIN_NO_EFFECT_SPAN_TENTHS apart prove nothing either way - a tuner
        // with a narrow range: then the gain is taken to work, as since build 32.)
        const bool span = gains[(size_t)sweep[0]] - gains[0] >= GAIN_NO_EFFECT_SPAN_TENTHS;
        if (moved < 0 && span && hi < GAIN_NO_EFFECT_CLIP_DBFS) {
            LOGI("auto-gain: the gain has no effect (%.1f ... %.1f dB tried, %d bursts, peak %.1f ... %.1f dBFS) - "
                 "the rtl_tcp server's dongle is probably in direct sampling",
                 gains[0] / 10.0f, gains[(size_t)sweep[0]] / 10.0f, read, lo, hi);
            *chosenPeakDbfs = hi;
            return AUTO_GAIN_NO_EFFECT;
        }
        // Moved in the first burst after a DOWN step: nothing late (a burst's peak is its loudest
        // sample, so a burst half old, half new would still have looked loud). Otherwise one more
        // than it took, to be safe - the backlog comes and goes.
        lateReads = moved < 0 ? 0 : (moved == 0 && movedPass == 0) ? 0 : moved + 1;
        if (lateReads > 0)
            LOGI("auto-gain (AM): the samples come late (the gain showed in burst %d after setting %.1f dB) - "
                 "each gain of the sweep waits %d more burst(s)", moved + 1, gains[(size_t)order[movedPass]] / 10.0f, lateReads);
    }

    // 1. (cont.) Low to high, with the early stops.
    const int middle = nearest(AM_NOHD_TENTHS);
    float best = -99.0f;
    bool anyHd = false;
    for (const int i : sweep) {
        if (!look(i)) return -1;
        if (clips(i)) break;                                              // higher only clips more
        anyHd = anyHd || seen[(size_t)i].hd;
        best = std::max(best, fig(i));
        if (anyHd && fig(i) < best - AM_SURE_DB) break;                   // the top of the hill is behind us
        if (!anyHd && gains[(size_t)i] >= gains[(size_t)middle]) break;   // no HD up to the middle: no HD (step 3)
    }

    // 2. Further down? (a) The first gain clips: 6 dB at a time until one doesn't.
    int bottom = sweep[0];
    while (clips(bottom) && bottom > 0) {
        bottom = below(bottom, AM_CLIP_DROP_TENTHS);
        if (!look(bottom)) return -1;
    }
    //    (b) The figure at the bottom is clearly better than at the gain above it: on down while
    //    that stays true. ("Above" = the next gain of the sweep that was measured and doesn't clip.)
    int above = -1;
    for (const int i : sweep) if (i > bottom && usable(i)) { above = i; break; }
    for (int more = 0; more < AM_DOWN_MAX && above >= 0 && bottom > 0 && !clips(bottom) &&
                       seen[(size_t)bottom].hd && fig(bottom) > fig(above) + AM_CLEAR_DB; more++) {
        LOGI("auto-gain (AM): %.1f dB is clearly better than %.1f dB (%.1f against %.1f) - looking lower",
             gains[(size_t)bottom] / 10.0f, gains[(size_t)above] / 10.0f, fig(bottom), fig(above));
        const int next = below(bottom, AM_SWEEP_STRIDE_TENTHS);
        if (!look(next)) return -1;
        above = bottom;
        bottom = next;
    }

    // 3. The choice.
    int usableCount = 0, hdCount = 0;
    best = -99.0f;
    for (int i = 0; i < count; i++) {
        if (!usable(i)) continue;
        usableCount++;
        if (seen[(size_t)i].hd) { hdCount++; best = std::max(best, fig(i)); }
    }
    int choice = -1;
    if (hdCount > 0 && hdCount >= std::min(AM_HD_MIN_GAINS, usableCount)) {
        for (int i = count - 1; i >= 0; i--)                              // the LOWEST gain within AM_TIE_DB of the best
            if (usable(i) && seen[(size_t)i].hd && fig(i) >= best - AM_TIE_DB) choice = i;
        *byHd = true;
        *quality = std::max(1, (int)lroundf(fig(choice) * 10.0f));
        LOGI("auto-gain (AM): chose %.1f dB by HD quality (HD %.1f dB over the floor, the best %.1f; peak %.1f dBFS; %d bursts)",
             gains[(size_t)choice] / 10.0f, fig(choice), best, seen[(size_t)choice].peakDbfs, tries);
    } else if (usableCount > 0) {
        for (int i = 0; i < count; i++)                                   // the usable gain nearest the middle (the lower of two)
            if (usable(i) && (choice < 0 || std::abs(gains[(size_t)i] - AM_NOHD_TENTHS) < std::abs(gains[(size_t)choice] - AM_NOHD_TENTHS)))
                choice = i;
        LOGI("auto-gain (AM): no HD sidebands - %.1f dB, the middle of the range (peak %.1f dBFS; %d bursts)",
             gains[(size_t)choice] / 10.0f, seen[(size_t)choice].peakDbfs, tries);
    } else {
        for (int i = 0; i < count && choice < 0; i++) if (measured[(size_t)i]) choice = i;   // everything clips: the lowest tried
        LOGI("auto-gain (AM): every gain tried clips - %.1f dB, the lowest (peak %.1f dBFS; %d bursts)",
             gains[(size_t)choice] / 10.0f, seen[(size_t)choice].peakDbfs, tries);
    }
    applyTunerGainLogged(gains[(size_t)choice], HIDEF_GAIN_PICK);
    *chosenPeakDbfs = seen[(size_t)choice].peakDbfs;
    return gains[(size_t)choice];
}

// ======================= Milestone 4: streaming =======================

// Forget everything the HD decoder told us (a new tune, or 12a step 3: the HD decoder
// switched off in Analog only - no stale "synced", station name, programs or pictures).
// Takes g_statusMutex.
static void forgetHdStatus() {
    std::lock_guard<std::mutex> lock(g_statusMutex);
    g_status = DecoderStatus();          // forget the previous station
    for (std::atomic<int> &g : g_hdGainDb) g = 0;   // 14a step 2: ... and its TX audio gains
    // 9d step 3: ... and its pictures
    for (ProgramPictures &pp : g_pictures) pp = ProgramPictures();
    g_stationLogo = Picture();
    g_otherLots = 0;
    g_lastLot.clear();
    g_pictureGen++;                      // tells Kotlin "pictures changed"
}

// ---- Build 12: one lock around every nrsc5 open and close ----
// nrsc5_open_pipe and nrsc5_close make and destroy FFTW "plans", and FFTW's planner may be
// used by one thread at a time only. Until build 11 that was true by itself: at any moment
// only one thread opened or closed the decoder. The speed test below opens decoders of its
// own on its own thread, so every open and every close now goes through these two.
// (Running two decoders side by side is fine - each has its own plans and its own state.)
static std::mutex g_hdOpenMutex;                          // LEAF lock: nothing else is taken inside
static int hdOpenPipe(nrsc5_t **st) {
    std::lock_guard<std::mutex> lock(g_hdOpenMutex);
    return nrsc5_open_pipe(st);
}
static void hdClose(nrsc5_t *st) {
    std::lock_guard<std::mutex> lock(g_hdOpenMutex);
    nrsc5_close(st);
}

// ---- Build 12: the speed test ("how much work is one second of radio?") ----
// Why: the "N % CPU" figures on the screen depend on which core the phone happens to use and
// how fast it clocks it (see LoadMeter), so they cannot say whether one build is cheaper than
// another. This can. It records ten seconds of the station being played, and then - on a
// thread of its own, while the radio plays on - runs the two expensive parts over that
// recording as fast as the phone will go:
//   1. the FM demodulator (fmdemod.hpp, with stereo and RDS), a fresh one;
//   2. the HD decoder (nrsc5), a fresh one from a cold start.
// A thread that never pauses is moved to a fast core and that core is clocked up to full
// speed within a fraction of a second; each part is run three times and the BEST run counts,
// so the warm-up and anything else the phone was doing drop out. The result is "milliseconds
// of processor time per second of radio" (10 ms per second = 1 % of that core) - the same
// figure every time for the same code on the same kind of station.
//
// The HD decoder's time is split by what it was doing: DECODING (blocks during which it was
// in sync from start to end) and SEARCHING (not in sync at either end). A station with HD
// gives the first, a station without HD the second - the search is the costlier of the two.
//
// For a fair before / after: the same station, a strong one, and the same HD Radio and FM
// stereo settings both times (stereo costs the demodulator a second filter; the result line
// says which it was). Nothing here touches the radio that is playing: the test has its own
// demodulator and its own decoders, and only READS the samples.
namespace bench {
const double SECONDS = 10.0;                              // length of the recording (30 MB)
const int RUNS = 3;                                       // each part this often; the best counts
const double ENOUGH_S = 3.0;                              // a figure needs this much radio behind it
enum { IDLE = 0, RECORDING, RUNNING, DONE };
}
static std::atomic<int> g_benchState{bench::IDLE};
static std::atomic<int> g_benchStep{0};                   // RUNNING: which of the 2 x RUNS runs is on
static std::mutex g_benchMutex;                           // LEAF lock: the recording and the result text
static std::vector<unsigned char> g_benchIq;              // the recording (streaming thread writes while RECORDING,
static size_t g_benchFill = 0;                            //   the test's thread reads while RUNNING)
static size_t g_benchBlock = 0;                           // the size of the dongle's blocks (bytes)
static int g_benchHz = 0;                                 // what was recorded: the frequency ...
static int g_benchMode = NRSC5_MODE_FM;                   // ... and FM or AM
static std::string g_benchText;                           // the result (DONE)

// Streaming thread, every block: while a test is recording, keep a copy of the samples.
static void benchRecord(const unsigned char *buf, uint32_t len) {
    if (g_benchState.load() != bench::RECORDING) return;  // (the usual case: one atomic read)
    std::lock_guard<std::mutex> lock(g_benchMutex);
    if (g_benchState.load() != bench::RECORDING || g_benchIq.empty()) return;
    if (g_benchFill == 0) g_benchBlock = len;
    size_t n = std::min((size_t)len, g_benchIq.size() - g_benchFill);
    std::copy(buf, buf + n, g_benchIq.begin() + (std::ptrdiff_t)g_benchFill);
    g_benchFill += n;
    if (g_benchFill >= g_benchIq.size()) {
        g_benchHz = g_tunedHz.load();
        g_benchMode = g_mode;
        g_benchStep = 0;
        g_benchState = bench::RUNNING;                    // full: over to the test's thread
    }
}

// What the test's own HD decoder reports (its thread only).
struct BenchHd {
    bool synced = false;
    int syncs = 0;
    long audioFrames = 0;                                 // HD1 audio that came out
};
static void benchHdEvent(const nrsc5_event_t *evt, void *opaque) {
    BenchHd *b = (BenchHd *)opaque;
    if (evt->event == NRSC5_EVENT_SYNC) { b->synced = true; b->syncs++; }
    else if (evt->event == NRSC5_EVENT_LOST_SYNC) b->synced = false;
    else if (evt->event == NRSC5_EVENT_AUDIO && evt->audio.program == 0) b->audioFrames += (long)(evt->audio.count / 2);
}

// "38.2 / 38.9 / 40.1" - all the runs, so one can see how well they agree.
static std::string benchRuns(const double *ms, int n) {
    std::string out;
    char num[32];
    for (int i = 0; i < n; i++) {
        snprintf(num, sizeof(num), "%s%.1f", i ? " / " : "", ms[i]);
        out += num;
    }
    return out;
}

// The test's own thread.
static void benchMain() {
    // 1. Wait for the recording. (The radio was stopped meanwhile? Give up after a while.)
    for (int waitedMs = 0; g_benchState.load() == bench::RECORDING; waitedMs += 50) {
        if (waitedMs > (int)(bench::SECONDS * 1000) + 20000) {
            std::lock_guard<std::mutex> lock(g_benchMutex);
            if (g_benchState.load() != bench::RECORDING) break;       // it filled up this very moment
            std::vector<unsigned char>().swap(g_benchIq);              // give the memory back
            g_benchText = "Speed test: the recording did not finish - is the radio playing? Try again.";
            g_benchState = bench::DONE;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    // From here the recording is ours alone (the streaming thread only writes while RECORDING).
    const unsigned char *iq = g_benchIq.data();
    const size_t total = g_benchIq.size() & ~(size_t)1;
    const size_t block = g_benchBlock >= 2 ? (g_benchBlock & ~(size_t)1) : 262144;
    const double radioS = (double)total / 2.0 / SAMPLE_RATE;
    const bool fm = g_benchMode == NRSC5_MODE_FM;
    double mhzSum = 0; int mhzCount = 0, core = -1;       // where this thread ran
    auto note = [&] { int c, m; whereAmI(c, m); core = c; if (m > 0) { mhzSum += m; mhzCount++; } };

    // 2. The FM demodulator.
    double fmMs[bench::RUNS] = {0};
    double fmBest = -1;
    // Stereo costs the demodulator a second filter (the L-R path), and that path runs
    // whenever any stereo is playing - also while the blend holds it at 20 %. So what the
    // result must say is for how much of the recording it ran, not how wide the stereo was.
    int stereoPct = 0;
    bool pilot = false;
    if (fm) {
        for (int run = 0; run < bench::RUNS; run++) {
            g_benchStep = run + 1;
            std::unique_ptr<fm::Demod> d(new fm::Demod());
            d->setStereoMode(g_stereoMode.load());
            d->setDeemphasis(g_deemphUs.load());
            int blocks = 0, stereoBlocks = 0;
            const double c0 = threadCpuMs();
            for (size_t at = 0; at < total; at += block) {
                d->processCu8(iq + at, std::min(block, total - at));
                d->audioOut.clear();
                blocks++;
                if (d->stereoAmount() > 0.f) stereoBlocks++;
            }
            fmMs[run] = (threadCpuMs() - c0) / radioS;
            if (fmBest < 0 || fmMs[run] < fmBest) fmBest = fmMs[run];
            stereoPct = blocks > 0 ? (int)(100.0 * stereoBlocks / blocks + 0.5) : 0;
            pilot = d->pilot();
            note();
        }
    } else {
        // Build 18: the AM demodulator (amdemod.hpp) the same way. C-QUAM's stereo path only
        // runs on a station that sends the pilot, so the figure says whether it did.
        for (int run = 0; run < bench::RUNS; run++) {
            g_benchStep = run + 1;
            std::unique_ptr<am::Demod> d(new am::Demod());
            d->setStereoMode(g_stereoMode.load());
            d->setBandwidth(g_amBandwidthHz.load());
            d->setDeemphasis(g_amDeemph.load());     // build 21 (a few multiplies a frame - nothing next to the rest)
            int blocks = 0, stereoBlocks = 0;
            const double c0 = threadCpuMs();
            for (size_t at = 0; at < total; at += block) {
                d->processCu8(iq + at, std::min(block, total - at));
                d->audioOut.clear();
                blocks++;
                if (d->stereoAmount() > 0.f) stereoBlocks++;
            }
            fmMs[run] = (threadCpuMs() - c0) / radioS;
            if (fmBest < 0 || fmMs[run] < fmBest) fmBest = fmMs[run];
            stereoPct = blocks > 0 ? (int)(100.0 * stereoBlocks / blocks + 0.5) : 0;
            pilot = d->pilot();
            note();
        }
    }

    // 3. The HD decoder: a fresh one each run, timed block by block.
    double decMs[bench::RUNS] = {0}, seaMs[bench::RUNS] = {0}, allMs[bench::RUNS] = {0};
    double decS = 0, seaS = 0;                            // seconds of radio behind the two figures
    double decBest = -1, seaBest = -1, allBest = -1;
    BenchHd hd;
    bool opened = true;
    for (int run = 0; run < bench::RUNS && opened; run++) {
        g_benchStep = bench::RUNS + run + 1;
        nrsc5_t *n = nullptr;
        if (hdOpenPipe(&n) != 0 || n == nullptr) { opened = false; break; }
        hd = BenchHd();
        nrsc5_set_mode(n, g_benchMode);
        nrsc5_set_callback(n, benchHdEvent, &hd);
        double dec = 0, sea = 0, all = 0, dS = 0, sS = 0;
        for (size_t at = 0; at < total; at += block) {
            const size_t len = std::min(block, total - at);
            const bool before = hd.synced;
            const double c0 = threadCpuMs();
            nrsc5_pipe_samples_cu8(n, iq + at, (unsigned int)len);
            const double used = threadCpuMs() - c0;
            const double s = (double)len / 2.0 / SAMPLE_RATE;
            all += used;
            if (before && hd.synced) { dec += used; dS += s; }
            else if (!before && !hd.synced) { sea += used; sS += s; }
        }
        hdClose(n);
        decS = dS; seaS = sS;
        decMs[run] = dS > 0 ? dec / dS : 0;
        seaMs[run] = sS > 0 ? sea / sS : 0;
        allMs[run] = all / radioS;
        if (dS > 0 && (decBest < 0 || decMs[run] < decBest)) decBest = decMs[run];
        if (sS > 0 && (seaBest < 0 || seaMs[run] < seaBest)) seaBest = seaMs[run];
        if (allBest < 0 || allMs[run] < allBest) allBest = allMs[run];
        note();
    }

    // 4. The result, in words.
    char line[320];
    std::string out;
    if (fm) snprintf(line, sizeof(line), "Speed test: %.1f MHz, %.1f s of radio, best of %d runs\n", g_benchHz / 1e6, radioS, bench::RUNS);
    else snprintf(line, sizeof(line), "Speed test: %d kHz AM, %.1f s of radio, best of %d runs\n", g_benchHz / 1000, radioS, bench::RUNS);
    out += line;
    if (fm) {
        char what[64];
        if (stereoPct > 0) snprintf(what, sizeof(what), "stereo decoder on %d %% of the time", stereoPct);
        else snprintf(what, sizeof(what), "%s", g_stereoMode.load() == fm::STEREO_MONO ? "mono (set to mono)"
                                               : pilot ? "mono (too noisy for stereo)" : "mono (no pilot)");
        snprintf(line, sizeof(line), "FM demodulator: %.1f ms per second of radio, %s (runs: %s)\n", fmBest,
                 what, benchRuns(fmMs, bench::RUNS).c_str());
        out += line;
    } else {
        char what[64];
        if (stereoPct > 0) snprintf(what, sizeof(what), "C-QUAM stereo on %d %% of the time", stereoPct);
        else snprintf(what, sizeof(what), "%s", g_stereoMode.load() == am::STEREO_MONO ? "mono (set to mono)"
                                               : pilot ? "mono (too noisy for stereo)" : "mono (no C-QUAM pilot)");
        snprintf(line, sizeof(line), "AM demodulator: %.1f ms per second of radio, %s (runs: %s)\n", fmBest,
                 what, benchRuns(fmMs, bench::RUNS).c_str());
        out += line;
    }
    if (!opened) {
        out += "HD decoder: could not be opened\n";
    } else {
        bool any = false;
        if (decS >= bench::ENOUGH_S) {
            snprintf(line, sizeof(line), "HD decoder, decoding: %.1f ms per second of radio (in sync for %.1f s; runs: %s)\n",
                     decBest, decS, benchRuns(decMs, bench::RUNS).c_str());
            out += line; any = true;
        }
        if (seaS >= bench::ENOUGH_S) {
            snprintf(line, sizeof(line), "HD decoder, searching: %.1f ms per second of radio (no sync for %.1f s; runs: %s)\n",
                     seaBest, seaS, benchRuns(seaMs, bench::RUNS).c_str());
            out += line; any = true;
        }
        if (!any) {
            snprintf(line, sizeof(line), "HD decoder: %.1f ms per second of radio - the sync came and went (%d times), no clean figure (runs: %s)\n",
                     allBest, hd.syncs, benchRuns(allMs, bench::RUNS).c_str());
            out += line;
        }
    }
    out += "(10 ms per second of radio = 1 % of the core it ran on)\n";
    // Build 14: say which engine this is, so a tester's figures can be read against the right build.
    out += VEC4_NEON ? "NEON: on (arm64 - the FM demodulator, nrsc5 and FFTW use it)\n" : "NEON: off (not an arm64 build)\n";
    const int top = fastestCoreMhz();
    if (mhzCount > 0 && top > 0) {
        const int mhz = (int)(mhzSum / mhzCount + 0.5);
        snprintf(line, sizeof(line), "Ran on core %d at %d of %d MHz%s", core, mhz, top,
                 mhz * 10 >= top * 9 ? "." : " - NOT at full speed: is the phone hot or in battery saver? Run it again.");
        out += line;
    } else {
#if defined(__APPLE__)
        // Build 66 (the Mac's Debug Info window): macOS tells neither the core a thread runs on
        // nor the cores' clock speeds (whereAmI: core -1, no MHz), so the phone's line below read
        // "Ran on core -1 (this phone ...)" there. Android and Linux are compiled as before.
        out += "Ran on this Mac (macOS doesn't say which core or its clock speed).";
#else
        snprintf(line, sizeof(line), "Ran on core %d (this phone does not tell its clock speed).", core);
        out += line;
#endif
    }
    LOGI("%s", out.c_str());
    {
        std::lock_guard<std::mutex> lock(g_benchMutex);
        std::vector<unsigned char>().swap(g_benchIq);     // give the 30 MB back
        g_benchFill = 0;
        g_benchText = out;
        g_benchState = bench::DONE;                       // (the last thing this thread does)
    }
}

// Milestone 6: create the nrsc5 decoder in "pipe" mode (we feed it samples).
// 12a step 3: also when the HD is switched back on in the middle of a stream (on the
// streaming thread then - the only thread that feeds nrsc5). False = it failed.
static bool openHd() {
    if (hdOpenPipe(&g_nrsc5) != 0 || g_nrsc5 == nullptr) {
        g_nrsc5 = nullptr;
        LOGE("nrsc5_open_pipe failed");
        return false;
    }
    nrsc5_set_mode(g_nrsc5, g_mode);         // FM, or AM (9c)
    nrsc5_set_enhanced_audio(g_nrsc5, g_enhancedAudio.load());   // P3 audio (the apps turn it on)
    nrsc5_set_callback(g_nrsc5, onNrsc5Event, nullptr);
    g_hdOn = true;
    return true;
}

// The source calls this every time a block of samples arrives (build 17: iq::Source::stream;
// for the USB dongle that is librtlsdr, about 6 times per second, 262,144 bytes each). It runs on the
// streaming thread, so it must be quick.
//
// Each sample is 2 bytes: I and Q, each 0..255 with "zero" at 127.5.
static void onSamples(unsigned char *buf, uint32_t len, void * /* ctx */) {
    g_bytes += len;
    benchRecord(buf, len);                    // build 12: a speed test is recording? (else one atomic read)
    g_iqRec.push(buf, len);                   // 1.3: an IQ recording is going on? (else one atomic read)

    // Signal level: RMS distance from the center value, 0 (silence) .. ~128.
    // Just a sanity check that the data is real radio noise/signal, not zeros.
    double sumSquares = 0;
    uint8_t minS = 255, maxS = 0;
    unsigned long long clipped = 0, sq = 0;   // 1.5.2: the sweep's clip rate and RMS (g_lvClip, g_lvSq)
    for (uint32_t i = 0; i < len; i++) {
        float v = buf[i] - 127.5f;
        sumSquares += v * v;
        if (buf[i] < minS) minS = buf[i];
        if (buf[i] > maxS) maxS = buf[i];
        const int d = 2 * (int)buf[i] - 255;
        sq += (unsigned long long)(d * d);
        clipped += (buf[i] == 0) | (buf[i] == 255);
    }
    g_lvBytes += len; g_lvClip += clipped; g_lvSq += sq;
    if (len > 0) {
        g_level = sqrtf((float)(sumSquares / len));
        // Same measurement nrsc5's auto-gain uses: 0 dBFS = using the full 0..255 range.
        float peak = 20.0f * log10f((maxS - minS + 1) / 256.0f);
        g_peakDbfs = peak;
        // M10c: remember the loudest block for the gain watchdog. (Only this
        // thread raises it; the watchdog resets it - if both happen at the same
        // moment, one block's value is lost, which doesn't matter.)
        if (peak > g_peakMax.load()) g_peakMax = peak;
    }

    // Milestone 6: hand the samples to nrsc5. It decodes right here, on this
    // thread (nrsc5's own rtl-sdr mode does exactly the same).
    g_iqBlockStart = g_iqPos.load();          // 11c: where this block sits in the IQ stream
    g_iqBlockLen = len / 2;
    // 12a step 3: Analog only -> the HD decoder is off; switched back -> a fresh one (it finds
    // the HD again in ~1-2 s, like a tune; the aligner anchors the new HD audio afresh).
    if (hdWanted()) {
        if (g_nrsc5 == nullptr && !g_hdOpenFailed) {
            if (openHd()) LOGI("HD decoder on");
            else g_hdOpenFailed = true;
        }
    } else if (g_nrsc5 != nullptr) {
        hdClose(g_nrsc5);
        g_nrsc5 = nullptr;
        g_hdOn = false;
        forgetHdStatus();
        g_hdLoadPct = 0;
        g_hdLoad.reset();
        LOGI("HD decoder off (Analog only)");
    }
    // Build 9: does nrsc5 get this block, or is its search resting (hdsearch.hpp)?
    // "In sync" = nrsc5 says so now, or it reported a sync since the last block (one that
    // came and went inside a single block counts too).
    bool hdSynced;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        hdSynced = g_status.synced || g_status.syncCount != g_hdSyncsSeen;
        g_hdSyncsSeen = g_status.syncCount;
    }
    // (Build 18: on AM too, now that AM has an analog side to listen to while the search rests.)
    const bool restApplies = g_nrsc5 != nullptr && g_audioSource.load() == SOURCE_AUTO
                             && g_program.load() == 0 && g_hdRestAllowed.load();
    const double blockAtS = (double)g_iqBlockStart / SAMPLE_RATE;      // seconds of samples since the tune
    const bool feedHd = g_hdSearch.step(blockAtS, restApplies, hdSynced);
    const int hdRest = g_hdSearch.state();
    g_hdRest = hdRest;
    g_hdLookInS = (int)std::ceil(g_hdSearch.lookIn(blockAtS));
    if (feedHd && !g_hdFed && g_nrsc5 != nullptr) {
        // The samples start again after a rest: with a fresh decoder (see g_hdSearch above).
        // What the old one told us stays on the screen - the station's HD name, its
        // programs, its logo.
        hdClose(g_nrsc5);
        g_nrsc5 = nullptr;
        if (!openHd()) { g_hdOpenFailed = true; g_hdOn = false; }
    }
    g_hdFed = feedHd;
    if (hdRest != g_hdRestWas) {
        // Into the first rest, and out of resting for good - not every look (one each 30 s).
        if (hdRest == hdsearch::RESTING && g_hdRestWas == hdsearch::SEARCHING)
            LOGI("HD search rests: no HD for %.0f s - from now a %.0f s look every %.0f s",
                 hdsearch::SEARCH_S, hdsearch::LOOK_S, hdsearch::REST_S + hdsearch::LOOK_S);
        else if (hdRest == hdsearch::SEARCHING)
            LOGI("HD search back on (%s)", hdSynced ? "a look found HD" : "the setting or the program changed");
        g_hdRestWas = hdRest;
    }
    if (g_nrsc5 != nullptr) {
        // 11d: time the HD decode too ("decode N %" next to "demod M %" in the details).
        // (Build 9: a block nrsc5 does not get counts as no time used, so the figure falls
        // to 0 % while the search rests.)
        // Build 12: processor time of this thread, like the demodulator's.
        const double cpu0 = threadCpuMs();
        if (feedHd) nrsc5_pipe_samples_cu8(g_nrsc5, buf, len);
        double blockMs = len / 2.0 / SAMPLE_RATE * 1000.0;
        double usedMs = threadCpuMs() - cpu0;
        if (blockMs > 0) g_hdLoad.add(usedMs, blockMs, g_hdLoadPct);   // 9i: 1 s average
    }
    g_iqPos += len / 2;

    // M11: analog FM too. 11c: also in Digital only, for the aligner.
    // 11d: no longer - Digital only means digital only (the demodulator, the aligner
    // and the blend are off, saving 10-20 % of a core); Auto and Analog only run it.
    // Build 18: and analog AM below 30 MHz (amdemod.hpp), the same way.
    if (demodWanted()) {
        if (g_mode == NRSC5_MODE_FM) demodAnalog(buf, len);
        else demodAm(buf, len, hdSynced);
    } else {
        // Build 6: Digital only - no analog audio, the clock correction's resampler stands
        // still. The dongle's clock keeps drifting from the station's all the same, and the
        // HD audio keeps being anchored on the time line: count the frames the resampler
        // WOULD have taken out, so the time line still fits when the analog comes back.
        g_idleSlip += g_drift.clock() * (double)(len / 2) / align::IQ_PER_FRAME;
        g_slip = g_stretch.slip() + g_idleSlip;
    }
    // Build 12: which core, how fast - read at the END of the block's work. The thread
    // sleeps between blocks and the phone clocks its core up while it works; a reading taken
    // at the start of the work shows the idle speed, not the speed the work was done at.
    if (len > 0) g_coreMeter.add(len / 2.0 / SAMPLE_RATE * 1000.0);
}

// Body of the streaming thread. The source's stream() (USB: rtlsdr_read_async) only returns
// when streaming is cancelled (by us, or because the dongle was unplugged).
static void streamThreadMain() {
    LOGI("streaming thread started");
    int r = g_src->stream(onSamples, nullptr);   // calls onSamples() once per block
    LOGI("%s stream returned %d", g_src->kind(), r);
    g_streaming = false;
}

// ---- T3-pre (build 64): the gain sweep's engine side (sweep.hpp has the plan and the rules) ----
// All of it on the control thread (the apps' engine thread / queue), like the tunes. Nothing here
// runs unless an app started a sweep (hidef_sweep_start): g_sweep stays IDLE, the fds -1.
static sweep::Sequencer g_sweep;
static int g_sweepIqFd = -1;            // the next step's files, handed over by the app ...
static int g_sweepCsvFd = -1;           // ... the .csv stays open while its step records
static bool g_sweepIqOn = false;        // the IQ recorder is busy with the sweep's file
static int g_sweepLogFd = -1;           // 1.5.2: a step's third file (_prescan.csv / _gainlog.csv)
static std::string g_sweepLogPending;   // ... gain log rows made before its file came (call 0)
static double g_lvClipRate = -1, g_lvRmsDbfs = 0;   // 1.5.2: this tick's clip rate and RMS (-1 = none)
static std::string g_watchText = "off"; // what the gain watchdog did last second (the .csv's column)

static int64_t sweepNowMs() {
    return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

// A .csv line; a write that fails closes the .csv (the IQ file matters more - the sweep goes on).
static void sweepCsv(const std::string &text) {
    if (g_sweepCsvFd < 0) return;
    size_t done = 0;
    while (done < text.size()) {
        ssize_t n = ::write(g_sweepCsvFd, text.data() + done, text.size() - done);
        if (n <= 0) { ::close(g_sweepCsvFd); g_sweepCsvFd = -1; return; }
        done += (size_t)n;
    }
}

// 1.5.2: the clip rate and RMS of the samples since the last call (g_lvClipRate / g_lvRmsDbfs).
static void sweepTakeLevels() {
    const unsigned long long bytes = g_lvBytes.exchange(0), clip = g_lvClip.exchange(0), sq = g_lvSq.exchange(0);
    if (bytes == 0) { g_lvClipRate = -1; g_lvRmsDbfs = 0; return; }
    g_lvClipRate = (double)clip / (double)bytes;
    const double rms = std::sqrt((double)sq / (double)bytes) / 255.0;     // 1 = full scale (127.5)
    g_lvRmsDbfs = rms > 0 ? 20.0 * std::log10(rms) : -99.0;
}

// One .csv row: the engine's own signal text (what the apps' details show) and the watchdog's
// last answer, tSeconds into the step's file - and (1.5.2) this tick's clip rate and RMS.
static void sweepCsvRow(double tSeconds) {
    if (g_sweepCsvFd < 0) return;
    char *signal = hidef_get_signal();
    sweepCsv(sweep::csvRow(signal ? signal : "", g_watchText, sweep::clockNow(), tSeconds, g_sweep.step(),
                           g_lvClipRate, g_lvRmsDbfs));
    hidef_free(signal);
}

// 1.5.2: the third file - text written as it comes (a failed write closes it, the sweep goes on);
// gain log rows made before the file was handed over wait in g_sweepLogPending.
static void sweepLog(const std::string &text) {
    if (g_sweepLogFd < 0) { g_sweepLogPending += text; return; }
    size_t done = 0;
    while (done < text.size()) {
        ssize_t n = ::write(g_sweepLogFd, text.data() + done, text.size() - done);
        if (n <= 0) { ::close(g_sweepLogFd); g_sweepLogFd = -1; return; }
        done += (size_t)n;
    }
}
static void sweepCloseLog() {
    if (g_sweepLogFd >= 0) { ::close(g_sweepLogFd); g_sweepLogFd = -1; }
    g_sweepLogPending.clear();
}

// 1.5.2, THE PRE-SCAN (Dense and Latency; sweep.hpp): in step 0's retune, after Auto's own search
// and before the stream starts. One burst at every grid gain, high to low (the AM search's burst:
// 55 ms, the first quarter skipped), then Auto's gain back, the old samples thrown away (~200 ms
// more read and dropped), and the time-to-sync stopwatch moved on by the pre-scan's time - so
// step 0 and its figures are what a normal tune gives. Its result -> the sequencer (the reference /
// the latency gains) and the "_prescan.csv" file.
static const int PRESCAN_BURST_BYTES = 160 * 1024;
static const double PRESCAN_DROP_S = 0.2;
static void sweepPrescan() {
    const Clock::time_point start = Clock::now();
    std::vector<sweep::ScanPoint> scan;
    if (!g_direct.load() && !g_gainNoEffect.load()) {
        std::vector<uint8_t> buf(PRESCAN_BURST_BYTES);
        g_src->setGainMode(true);
        for (const int g : g_sweep.prescanGains()) {
            sweep::ScanPoint p;
            p.gainTenths = g;
            const Clock::time_point t0 = Clock::now();
            int n = 0;
            if (applyTunerGainLogged(g, HIDEF_GAIN_SWEEP) == 0 && g_src->readBurst(buf.data(), (int)buf.size(), &n) && n >= (int)buf.size() / 2) {
                const int skip = 0;               // 1.5.2 S1: readBurst() settles 0.20 s after the gain call (C7)
                unsigned long long clip = 0, sq = 0;
                uint8_t lo = 255, hi = 0;
                for (int i = skip; i < n; i++) {
                    const uint8_t b = buf[(size_t)i];
                    const int d = 2 * (int)b - 255;
                    sq += (unsigned long long)(d * d);
                    clip += (b == 0) | (b == 255);
                    if (b < lo) lo = b;
                    if (b > hi) hi = b;
                }
                const int count = n - skip;
                p.ok = true;
                p.clipRate = (double)clip / count;
                const double rms = std::sqrt((double)sq / count) / 255.0;
                p.rmsDbfs = rms > 0 ? 20.0 * std::log10(rms) : -99.0;
                p.peakDbfs = 20.0 * std::log10((hi - lo + 1) / 256.0);
            }
            p.readMs = (int)msSince(t0);
            scan.push_back(p);
        }
        // Auto's choice back (or the tuner's AGC, if Auto fell back to it), then fresh samples only.
        if (g_gainTenths.load() >= 0) applyTunerGainLogged(g_gainTenths.load(), HIDEF_GAIN_SWEEP);
        else g_src->setGainMode(false);
        g_src->flush();
        // (A read_sync length must be whole USB blocks - a multiple of 16 KB here, as the bursts' -
        // or the dongle stops answering: the first field try lost the dongle on 595,350 bytes.)
        std::vector<uint8_t> drop((size_t)(PRESCAN_DROP_S * SAMPLE_RATE * 2) / 16384 * 16384);
        int n = 0;
        g_src->readBurst(drop.data(), (int)drop.size(), &n);
    }
    const std::string text = g_sweep.setPrescan(scan);
    sweepLog(text);
    sweepCloseLog();
    const sweep::Reference r = g_sweep.reference();
    const sweep::Pair pr = g_sweep.pair();
    const long long took = (long long)(Clock::now() - start).count();
    g_tuneTicks += took;                     // "time to sync" counts from here, as on a normal tune
    LOGI("Gain sweep pre-scan: %d gains in %lld ms; reference %.1f dB (%s, first clip %.1f dB); latency %.1f / %.1f dB",
         (int)scan.size(), (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count(),
         r.gainTenths / 10.0f, sweep::refRuleText(r.rule), r.firstClipTenths / 10.0f, pr.lo / 10.0f, pr.hi / 10.0f);
}

// 1.5.2 (the Latency plan): a gain set by hand, live, as hidef_set_gain() - with the wall clock, a
// steady clock and the IQ samples handed to the recorder read just before and just after the
// tuner's gain call returns, as a row of the gain log.
static void sweepSetGainLogged(int tenths, int call, double tFile) {
    if (g_src == nullptr || g_direct.load()) { hidef_set_gain(tenths); return; }
    auto wallMs = [] {
        return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    };
    auto steadyUs = [] {
        return (int64_t)std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    };
    sweep::GainCall c;
    c.index = call;
    c.tFile = tFile;
    c.fromTenths = g_gainTenths.load();
    c.toTenths = tenths;
    c.source = g_src->kind();
    g_src->setGainMode(true);                // (already manual after the first: no change)
    c.samplesBefore = g_sweepIqOn ? g_iqRec.taken() / 2 : 0;
    c.wallMsBefore = wallMs();
    c.steadyUsBefore = steadyUs();
    applyTunerGainLogged(tenths, HIDEF_GAIN_SWEEP);
    c.steadyUsAfter = steadyUs();
    c.wallMsAfter = wallMs();
    c.samplesAfter = g_sweepIqOn ? g_iqRec.taken() / 2 : 0;
    const int actual = g_src->gain();
    c.setTenths = actual;
    g_gainTenths = actual;                   // as hidef_set_gain()
    g_gainAuto = false;
    g_gainSwept = false;
    if (call == 0) sweepLog(sweep::gainlogHeader());
    sweepLog(sweep::gainlogRow(c));
}

// The end of a sweep, or of a step: every handle we still hold is closed.
static void sweepCloseFiles() {
    if (g_sweepIqFd >= 0) { ::close(g_sweepIqFd); g_sweepIqFd = -1; }
    if (g_sweepCsvFd >= 0) { ::close(g_sweepCsvFd); g_sweepCsvFd = -1; }
    sweepCloseLog();
}

// A step's files start: the IQ recorder takes the .cu8 (and owns it from here), the .csv gets
// its header. If the recorder refuses, the sweep ends at its next tick.
static void sweepStartFiles(int seconds) {
    const int fd = g_sweepIqFd;
    g_sweepIqFd = -1;
    const int r = hidef_start_iq_record(fd, seconds);
    if (r != 0) {
        g_sweep.failed("its IQ file could not start (" + std::to_string(r) + ")");
        return;
    }
    g_sweepIqOn = true;
    sweepCsv(sweep::csvHeader());
    sweepCsvRow(0.0);                        // the file's first second: the row at 0 s
}

// hidef_start_stream() has just started a stream: the sweep's step 0 (Auto) records from here -
// "from the moment of tuning" - if the sweep is waiting for exactly that.
static void sweepStreamStarted() {
    int seconds = 0;
    if (g_sweep.streamStarted(sweepNowMs(), &seconds)) {
        sweepTakeLevels();                   // (the stream has only just begun: blank at 0 s)
        sweepStartFiles(seconds);
    }
}

// Kotlin (RadioEngine): external fun startStreamNative(freqHz: Int, gainTenthsDb: Int, hintTenthsDb: Int, hintQualityTenths: Int): String
// gainTenthsDb: tuner gain in tenths of a dB (0 = 0.0 dB, 496 = 49.6 dB),
//               or negative = automatic (doAutoGainFm() on FM; build 42: doAutoGainAm() on AM).
// hintTenthsDb (M10c): automatic only - the gain remembered for this
//               frequency (try it first), or -1 = none.
// hintQualityTenths (build 39a, FM): what GainMemory knows about that gain - see doAutoGainFm().
char *hidef_start_stream(int freqHz, int gainTenthsDb, int hintTenthsDb, int hintQualityTenths) {
    if (g_src == nullptr) return dupText("Stream: dongle not open");
    if (g_streaming)      return dupText("Stream: already running");

    // 9d: the stopwatch for "time to sync" / "time to audio" starts here,
    // so it includes auto-gain (the listener waits for that too).
    g_tuneTicks = (long long)Clock::now().time_since_epoch().count();
    g_tuneGen++;                            // 2a-2: a new tune - the gain watchdog starts over

    int r = g_src->setSampleRate(SAMPLE_RATE);
    if (r < 0) {
        LOGE("set_sample_rate failed: %d", r);
        return dupText("Stream: set_sample_rate FAILED");
    }
    g_src->setFrequency((uint32_t)freqHz);
    g_src->flush();                         // throw away stale data

    // 14c: did the driver just switch to direct sampling (see g_direct)? Ask it AFTER
    // tuning - it decides per frequency. Then every gain call is skipped: they would only
    // write to a tuner that is switched off (and leave the dongle's I2C line to the tuner
    // open while streaming, which only adds noise).
    const bool direct = g_src->directSampling();
    if (direct != g_direct.load())
        LOGI("%s", direct ? "Direct sampling ON (tuner bypassed below 24 MHz) - no tuner gain"
                          : "Direct sampling off - the tuner is back in use");
    g_direct = direct;

    std::string gainText;
    char gbuf[96];
    gainLogTune(true);                                    // 1.5.2 S1 (C4): this tune's own log lines start
    g_gainNoEffect = false;                               // build 32: found out afresh on every tune
    g_gainSwept = false;                                  // build 39: likewise
    g_gainQuality = -1; g_gainSweptTenths = -1;           // build 39a
    if (direct) {
        gainText = "no tuner gain (direct sampling)";
        noteGain(-1, gainTenthsDb < 0, HIDEF_GAIN_TUNE);   // nothing to show, nothing to watch (auto: what the setting says; unused)
        g_gainRemembered = false;
        g_gainSearchMs = -1;
    } else if (gainTenthsDb >= 0) {
        g_src->setGainMode(true);                         // manual gain
        applyTunerGainLogged(gainTenthsDb, HIDEF_GAIN_TUNE);   // picks the nearest supported step
        int actual = g_src->gain();
        snprintf(gbuf, sizeof(gbuf), "gain %.1f dB (manual)", actual / 10.0f);
        gainText = gbuf;
        noteGain(actual, false, HIDEF_GAIN_TUNE);         // 9d
        g_gainRemembered = false;                         // M10c
        g_gainSearchMs = -1;
    } else {
        float peak = 0.0f;
        bool usedHint = false;
        Clock::time_point searchStart = Clock::now();     // M10c: time just the gain part
        // Build 32: on rtl_tcp + AM, also check that the gain does anything (see g_gainNoEffect).
        const bool checkEffect = std::strcmp(g_src->kind(), "rtl_tcp") == 0 && freqHz < AM_BELOW_HZ;
        // Build 39: FM gets the search that looks at the HD sidebands (doAutoGainFm). Build 42: AM
        // too, its own (doAutoGainAm) - with or without HD, the gain it chooses counts as "swept":
        // the watchdog doesn't climb above it on the peak alone (see g_gainSwept).
        const bool am = freqHz < AM_BELOW_HZ;
        bool swept = false;
        bool amByHd = false;
        int quality = 0;
        int chosen = am ? doAutoGainAm(&peak, hintTenthsDb, checkEffect, &amByHd, &quality)   // ~0.5 s (USB), ~1 s (rtl_tcp)
                        : doAutoGainFm(&peak, hintTenthsDb, hintQualityTenths, &usedHint, &swept, &quality);
        if (am && chosen >= 0) swept = true;
        if (chosen == AUTO_GAIN_NO_EFFECT) {
            gainText = "gain has no effect (the server's dongle is probably in direct sampling)";
            g_gainNoEffect = true;
            chosen = -1;                                  // like direct sampling: nothing to show, nothing to watch
        } else if (chosen < 0) {
            g_src->setGainMode(false);                    // fall back to tuner AGC
            gainText = "gain auto FAILED - using tuner AGC";
        } else {
            snprintf(gbuf, sizeof(gbuf), "gain %.1f dB (auto%s%s, peak %.1f dBFS)",
                     chosen / 10.0f, usedHint ? ", remembered" : "",
                     am ? (amByHd ? ", AM, by HD quality" : ", AM, no HD: the middle gain") : swept ? ", by HD quality" : "", peak);
            gainText = gbuf;
            g_gainSwept = swept;                          // build 39 (build 42: AM too)
            if (swept) { g_gainQuality = am && !amByHd ? -1 : quality; g_gainSweptTenths = chosen; }   // build 39a
        }
        noteGain(chosen, true, HIDEF_GAIN_TUNE);          // 9d (-1 = tuner AGC)
        g_gainRemembered = usedHint;                      // M10c
        g_gainSearchMs = (int)msSince(searchStart);
        g_src->flush();                                   // discard auto-gain leftovers
        LOGI("auto-gain took %d ms (%lld ms since tuning)", g_gainSearchMs.load(), msSinceTune());
    }
    gainLogTune(false);                                   // 1.5.2 S1: ... and end
    g_peakMax = -99.0f;                                   // M10c: the watchdog starts fresh

    forgetHdStatus();                        // the previous station's HD status and pictures
    g_program = 0;                           // 9b: a new station starts on HD1
    // 9c: AM below 30 MHz (the AM band is 0.53-1.7 MHz; the V4's driver switches its
    // HF upconverter in by itself below 28.8 MHz; a V3 goes to direct sampling instead,
    // see g_direct). Build 18: AM has its analog side too (amdemod.hpp) - the "HD Radio"
    // setting works there as on FM (until build 17 AM was forced to Digital only here).
    // The stream thread isn't running yet, so plain writes are fine here.
    g_mode = freqHz < AM_BELOW_HZ ? NRSC5_MODE_AM : NRSC5_MODE_FM;
    clearAudio();                            // and any old audio
    g_fm.reset();                            // M11: analog demodulator starts fresh (no old station in its filters)
    g_fm.setRdsFreqKhz((int)(freqHz / 1000)); // build 37: which PS frame names the station (psstitch.hpp)
    g_am.reset();                            // build 18: the AM one too
    g_fmCarrierDb = -99.0f;
    g_fmOffsetHz = 0.0f;
    g_fmQuietDb = -99.0f;                    // 9k
    g_fmPilot = 0; g_fmPilotLevel = 0.0f; g_fmStereo = 0.0f;   // 11b
    g_amLocked = 0; g_amCarrierDb = -99.0f; g_amSnrDb = -99.0f; g_amOffsetHz = 0.0f;   // build 18
    g_amPilot = 0; g_amPilotLevel = 0.0f; g_amStereo = 0.0f;
    {   // M12: no RDS of the old station; step 2: no "same station?" verdict either
        std::lock_guard<std::mutex> lock(g_rdsMutex);
        g_rds = rds::Status(); g_hdCall.clear(); g_sameCall.clear();
        g_ident.newTune();                   // build 10 (keeps the FCC list and the logo's owner, both set before the tune)
    }
    g_sameStation = blend::SAME_UNKNOWN;
    g_blend.setSameStation(blend::SAME_UNKNOWN);
    g_contest = ident::CONTEST_NONE;         // build 10
    g_foreign = false;
    g_blend.setAnalogForeign(false);
    g_rdsSerial = g_fm.rds().serial();
    g_fmLoadPct = 0;
    g_fmLoad.reset();                        // 9i
    g_align.reset();                         // 11c: alignment starts fresh too
    g_blend.reset();                         // 11d: and the blend (analog first, HD when it's good)
    // Build 18: on AM the HD audio is in step with the analog (not 2.5 s ahead as on FM), so
    // the aligner looks around 0 first, and the blend plays ~3 s behind live for its look-ahead;
    // the aligner compares envelopes there (its header says why) and is good to about a
    // millisecond, so the blend and the clock tracker expect that scatter.
    const bool amMode = g_mode == NRSC5_MODE_AM;
    g_align.setEnvelopeMode(amMode);
    if (amMode) g_align.setHint(0);
    g_blend.setRestartLatency(amMode ? AM_BLEND_LATENCY_FRAMES : blend::RESTART_LATENCY);
    g_blend.setOffsetTolerance(amMode ? blend::OFFSET_TOLERANCE_AM : blend::OFFSET_TOLERANCE);
    // Build 43: AM holds onto the HD - short HD gaps get a quick 50 ms dip to the analog instead of
    // a full fade and a wait, and real dropouts get AM's own shorter waits (blend.hpp, "the AM
    // hold"). FM: off, as ever. (Only the harness ever switches it off on AM: setAmHoldNative.)
    g_blend.setAmHold(amMode && g_amHoldAllowed.load());
    g_blend.setAm(amMode);                   // 2026-12-20: the silent re-base is FM only (blend.hpp)
    g_drift.setPointSigma(amMode ? AM_ALIGN_SIGMA_FRAMES : 1.0);
    // ... and the clock correction does not steer on AM (1.1): with measurements good to a
    // millisecond it would take minutes to know the crystal's error to a few ppm, and a wrong
    // slope moves the analog by frames per second (seen in the harness: -306 ppm after a sync
    // loss). Without it a 1 ppm dongle (every RTL-SDR Blog model) drifts 0.04 frames a second:
    // one re-alignment (a fade out and in) per ~40 minutes; a 60 ppm crystal one per ~40 s.
    // (The harness's DRIFT=off switches it off everywhere; the app's test hook too.)
    g_drift.setEnabled(!amMode && g_driftWanted);
    g_stretch.reset();                       // build 6: and the clock correction (the crystal's error is learnt anew)
    g_drift.reset();
    g_driftRate = 0; g_idleSlip = 0; g_slip = 0.0;
    g_tunedHz = (int)freqHz;
    g_hdLoadPct = 0;
    g_hdLoad.reset();                        // 9i
    g_coreMeter.reset();                     // build 12
    if (g_benchState.load() == bench::RECORDING) {      // build 12: a speed test was recording the old
        std::lock_guard<std::mutex> lock(g_benchMutex);   // station - it starts over with this one
        g_benchFill = 0;
    }
    g_iqPos = 0;
    // 12a step 3: the HD decoder only if it can be heard (not in Analog only); onSamples
    // opens / closes it later when the setting changes.
    g_hdOpenFailed = false;
    g_hdOn = false;
    g_hdSearch.reset();                      // build 9: a new station gets its full 30 s of HD search
    g_hdSyncsSeen = 0; g_hdRestWas = hdsearch::SEARCHING; g_hdFed = true;
    g_hdRest = hdsearch::SEARCHING; g_hdLookInS = 0;
    if (hdWanted() && !openHd()) return dupText("Stream: nrsc5_open_pipe FAILED");

    uint32_t actualRate = g_src->sampleRate();
    uint32_t actualFreq = g_src->frequency();
    LOGI("Streaming: rate=%u Hz, freq=%u Hz", actualRate, actualFreq);

    // 1.5.2: a gain sweep's pre-scan (Dense / Latency, in step 0's retune) - after Auto's search,
    // before the stream (and step 0's file) starts. No sweep: nothing.
    if (g_sweep.wantsPrescan()) sweepPrescan();

    g_bytes = 0;
    g_level = 0.0f;
    g_streaming = true;
    g_streamThread = std::thread(streamThreadMain);
    sweepStreamStarted();                    // T3-pre: a gain sweep's step 0 records from here (else nothing)

    std::string msg = "Tuned to " + std::to_string(actualFreq / 1000) + " kHz, "
                    + gainText + ", rate " + std::to_string(actualRate) + " samples/s";
    return dupText(msg);
}

// Stops streaming and WAITS for the thread to finish.
static void stopStreaming() {
    if (g_streamThread.joinable()) {
        if (g_streaming && g_src != nullptr) {
            g_src->cancel();     // (UsbSource logs "rtlsdr_cancel_async()")
        }
        g_streamThread.join();   // wait until the source's stream() has returned
        LOGI("streaming thread stopped");
    }
    g_streaming = false;

    // 1.3: no more samples -> an IQ recording ends here, with everything it got in the file.
    // (One recording = one station: a new tune starts a new file, if you want one.)
    if (g_iqRec.state() == iqrec::RECORDING) {
        g_iqRec.finish(iqrec::RADIO_STOPPED);
        LOGI("IQ recording ended (stream stopped): %lld bytes", g_iqRec.written());
    }

    // Streaming has stopped, so nobody is feeding nrsc5 any more -> safe to close.
    if (g_nrsc5 != nullptr) {
        hdClose(g_nrsc5);
        g_nrsc5 = nullptr;
        LOGI("nrsc5_close()");
    }
    g_hdOn = false;
    g_hdRest = hdsearch::SEARCHING; g_hdLookInS = 0;      // build 9: nothing rests while nothing plays
}

// ---- 1.3 (build 34): IQ recording (iqrecord.hpp) ----

// Kotlin (RadioEngine): external fun startIqRecordNative(fd: Int, maxSeconds: Int): Int
// [fd] = a file opened for writing (Kotlin: ParcelFileDescriptor.detachFd()) - from now on
// the native side owns it and closes it. [maxSeconds] <= 0 = no limit.
// 0 = recording; 1 = the radio is not streaming; 2 = a recording is already going on;
// 3 = no memory for the 16 MB buffer. (On 1-3 the fd is closed here.)
int hidef_start_iq_record(int fd, int maxSeconds) {
    if (!g_streaming.load()) { ::close(fd); return 1; }
    const long long maxBytes = maxSeconds > 0 ? (long long)maxSeconds * SAMPLE_RATE * 2 : 0;
    int r = g_iqRec.start(fd, maxBytes);
    if (r == 0) LOGI("IQ recording started (%d s limit, 0 = none)", (int)maxSeconds);
    else LOGE("IQ recording could not start (%d)", r);
    return r;
}

// Kotlin (RadioEngine): external fun stopIqRecordNative()
// Ends a recording that is going on and waits until its file is complete and closed (a
// fraction of a second; not on the main thread). The result is then waiting for
// takeIqRecordNative().
void hidef_stop_iq_record(void) {
    g_iqRec.finish(iqrec::BY_YOU);
}

// Kotlin (RadioEngine): external fun getIqRecordNative(): LongArray
// [state (0 idle, 1 recording, 2 ended - waiting to be taken), bytes written so far]. Any thread.
void hidef_get_iq_record(int64_t out[2]) {
    out[0] = (int64_t)g_iqRec.state();
    out[1] = (int64_t)g_iqRec.written();
}

// Kotlin (RadioEngine): external fun takeIqRecordNative(): LongArray?
// An ended recording's result - [bytes in the file, why it ended (iqrec::Reason)] - and the
// recorder is free again. null = nothing ended (none, or still recording).
bool hidef_take_iq_record(int64_t out[2]) {
    long long bytes = 0;
    int reason = 0;
    if (!g_iqRec.collect(&bytes, &reason)) return false;
    LOGI("IQ recording saved: %lld bytes (reason %d)", bytes, reason);
    out[0] = (int64_t)bytes;
    out[1] = (int64_t)reason;
    return true;
}

// Kotlin (RadioEngine): external fun stopStreamNative()
// Call before closeDongleNative() (closeDongleNative also does it, as a safety net).
void hidef_stop_stream(void) {
    stopStreaming();
}

// Kotlin polls these once per second (the "pull" model - C never calls Kotlin).
bool hidef_is_dongle_open(void) {
    return g_src != nullptr;
}

int64_t hidef_get_stream_bytes(void) {
    return (int64_t)g_bytes.load();
}

bool hidef_is_streaming(void) {
    return g_streaming;
}

float hidef_get_signal_level(void) {
    return g_level.load();
}

// Kotlin (RadioEngine): external fun getStatusNative(): String
// A readable summary of what nrsc5 has decoded so far (polled once per second).
char *hidef_get_status(void) {
    DecoderStatus st;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        st = g_status;   // copy, so we hold the lock only briefly
    }
    const int selected = g_program;
    char buf[512];
    std::string out;
    // 9d: gain on the same line as the peak (they belong together).
    if (g_direct) snprintf(buf, sizeof(buf), "Peak: %.1f dBFS   Gain: none (direct sampling)\n",
                           g_peakDbfs.load());                                  // 14c
    else if (g_gainNoEffect) snprintf(buf, sizeof(buf), "Peak: %.1f dBFS   Gain: no effect (server in direct sampling?)\n",
                                      g_peakDbfs.load());                       // build 32
    else if (g_gainTenths < 0) snprintf(buf, sizeof(buf), "Peak: %.1f dBFS   Gain: tuner AGC\n",
                                   g_peakDbfs.load());
    else snprintf(buf, sizeof(buf), "Peak: %.1f dBFS   Gain: %.1f dB (%s)\n",
                  g_peakDbfs.load(), g_gainTenths.load() / 10.0f, g_gainAuto.load() ? "auto" : "manual");
    out += buf;
    if (st.syncCount == 0) {
        // 9d: "+=" (it used to be "=", which hid the Peak line while searching)
        // build 13: say so when the search rests (decision 58) - it used to read "searching... (201 s)"
        // for as long as the station played, although nrsc5 was getting no samples most of that time.
        const int rest = g_hdRest.load();
        if (rest == hdsearch::RESTING)
            snprintf(buf, sizeof(buf), "HD: none found - resting, next look in %d s (%.1f s)",
                     g_hdLookInS.load(), msSinceTune() / 1000.0);
        else if (rest == hdsearch::LOOKING)
            snprintf(buf, sizeof(buf), "HD: none found - looking again... (%.1f s)", msSinceTune() / 1000.0);
        else
            snprintf(buf, sizeof(buf), "HD: searching... (%.1f s)", msSinceTune() / 1000.0);
        out += buf;
    } else {
        // 9d: sync state with the grace period, plus the service mode (e.g. MP3).
        std::string mode = modeName(st.psmi);
        std::string state;
        if (st.synced) {
            state = "SYNCED";
        } else if (syncShown(st)) {
            snprintf(buf, sizeof(buf), "SYNCED, holding - lost %.1f s ago",
                     msSince(st.lostSyncAt) / 1000.0);
            state = buf;
        } else {
            state = "lost sync";
        }
        snprintf(buf, sizeof(buf), "HD: %s (%s%soffset %.0f Hz, synced %d time%s)\n",
                 state.c_str(), mode.c_str(), mode.empty() ? "" : ", ",
                 st.freqOffsetHz, st.syncCount, st.syncCount == 1 ? "" : "s");
        out += buf;

        // 9d: how long this tune took (answers "are stations slower to start?")
        out += "Time to sync: ";
        snprintf(buf, sizeof(buf), "%.2f s", st.syncMs / 1000.0);
        out += buf;
        out += "   to audio: ";
        if (st.audioMs >= 0) { snprintf(buf, sizeof(buf), "%.2f s", st.audioMs / 1000.0); out += buf; }
        else out += "-";
        out += "\n";

        snprintf(buf, sizeof(buf), "MER: %.1f / %.1f dB (lower / upper)\n",
                 st.merLower, st.merUpper);
        out += buf;
        // 9d: BER now / average / best / worst since the tune (like nrsc5-dui)
        if (st.berCount > 0) {
            snprintf(buf, sizeof(buf), "BER: %.4f%%  avg %.4f%%  min %.4f%%  max %.4f%%",
                     st.ber * 100.0f, st.berSum / st.berCount * 100.0,
                     st.berMin * 100.0f, st.berMax * 100.0f);
            out += buf;
        } else {
            out += "BER: -";
        }
        // 9d: bit rate + damaged packets of the program we're playing
        const ProgramInfo &sp = st.programs[selected];
        if (sp.kbps > 0) {
            snprintf(buf, sizeof(buf), "\n%s audio: %.1f kbps, CRC errors %lld",
                     hdName(selected).c_str(), sp.kbps, sp.crcErrors);
            out += buf;
        }
    }
    if (!st.stationName.empty()) out += "\nStation: " + st.stationName;
    if (!st.slogan.empty())      out += "\nSlogan: " + st.slogan;

    // 9b: one line per program on the air, e.g.
    //   ▶ HD1  Adult Hits  "MPS"  12.3 s  (▶ = the one playing)
    bool any = false;
    for (int i = 0; i < MAX_PROGRAMS; i++) {
        const ProgramInfo &pi = st.programs[i];
        if (!pi.onAir) continue;
        if (!any) { out += "\nPrograms:"; any = true; }
        out += std::string("\n ") + (i == selected ? "▶ " : "   ") + hdName(i);
        if (pi.type >= 0)        out += "  " + typeName(pi.type);
        if (!pi.sigName.empty()) out += "  \"" + pi.sigName + "\"";
        // stereo 16-bit at 44,100 Hz = 88,200 values per second of audio
        snprintf(buf, sizeof(buf), "  %.1f s", pi.audioValues / 88200.0);
        out += buf;
        if (pi.kbps > 0) { snprintf(buf, sizeof(buf), "  %.0f kbps", pi.kbps); out += buf; }   // 9d
    }

    // Song on the program that's playing (debug screen only - since 9b step 2
    // the notification gets the song from getProgramsNative instead).
    const ProgramInfo &sel = st.programs[selected];
    if (!sel.title.empty() || !sel.artist.empty()) {
        // "artist - title", or just one of them if the other is empty
        std::string song = sel.artist.empty() ? sel.title
                         : sel.title.empty()  ? sel.artist
                         : sel.artist + " - " + sel.title;
        out += "\n" + hdName(selected) + " now playing: " + song;
    }

    // 9d step 3: pictures, e.g. "Pictures: HD1 logo 12.3 KB, art 35.0 KB (lot 1234)"
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        const Picture *logo = chosenLogo(selected);
        const Picture *art = chosenArt(selected);
        const ProgramPictures &pp = g_pictures[selected];
        out += "\nPictures: " + hdName(selected) + " logo ";
        if (logo) { snprintf(buf, sizeof(buf), "%.1f KB", logo->bytes.size() / 1024.0); out += buf; }
        else out += "none";
        out += ", art ";
        if (art) {
            snprintf(buf, sizeof(buf), "%.1f KB (lot %d)", art->bytes.size() / 1024.0, art->lot);
            out += buf;
        } else {
            out += "none";
        }
        out += pp.wantedArt == ART_WANT_NONE ? ", XHDR: no picture"
             : pp.wantedArt >= 0 ? ", XHDR: lot " + std::to_string(pp.wantedArt) : "";
        snprintf(buf, sizeof(buf), ", %zu album art kept, %d other files",
                 pp.recentArt.size(), g_otherLots);
        out += buf;
        if (!g_lastLot.empty()) out += "\nLast LOT: " + g_lastLot;
    }
    return dupText(out);   // 9b: safe for any station text
}

// ======================= Milestone 9b: programs (HD1..HD8) =======================

// Kotlin (RadioEngine): external fun setProgramNative(program: Int)
// Chooses which program is played (0 = HD1 ... 7 = HD8).
// 9b step 3: the AudioPlayer keeps running. The old program's audio that is
// still waiting in the ring plays to the end, fading out over its last 20 ms;
// the new program's audio is added right after it, fading in (see pushAudio).
// No gap, no click.
void hidef_set_program(int program) {
    if (program < 0 || program >= MAX_PROGRAMS) return;
    std::lock_guard<std::mutex> lock(g_audioMutex);   // same lock pushAudio checks under
    if (program == g_program) return;

    // Fade out the last (up to) 20 ms of the old program that haven't been
    // played yet. They sit just before the write position; "& ~1" keeps an even
    // number (whole left+right pairs).
    size_t n = std::min(FADE_VALUES, g_ringCount) & ~(size_t)1;
    size_t frames = n / 2;
    for (size_t i = 0; i < n; i++) {
        size_t idx = (g_ringWrite + AUDIO_RING_VALUES - n + i) % AUDIO_RING_VALUES;
        size_t frame = i / 2;                          // 0 = oldest of the tail
        float gain = 1.0f - (float)(frame + 1) / frames;   // ... down to 0 at the end
        g_ring[idx] = (int16_t)(g_ring[idx] * gain);
    }

    g_program = program;
    g_fadeInLeft = FADE_VALUES;                       // pushAudio fades the new one in
    // 11d: in Auto, HD1 comes from the blender. Back to HD1 -> it starts afresh
    // (its play position is stale) and fades in; off to HD2+ -> the HD ring is
    // empty (pushAudio skipped HD1) and fills with the new program at once.
    if (g_audioSource.load() == SOURCE_AUTO) {
        if (program == 0) { g_blend.restart(); g_sourceFadeLeft = FADE_VALUES; }
        else g_ringRead = g_ringWrite = g_ringCount = 0;
    }
    LOGI("Selected program %s (faded %zu values)", hdName(program).c_str(), n);
}

// Kotlin (RadioEngine): external fun getProgramNative(): Int - the program being played
int hidef_get_program(void) {
    return g_program.load();
}

// Kotlin (RadioEngine): external fun getProgramsNative(): String
// The programs on the air, for building the HD1/HD2/... buttons. One line per
// program, fields separated by TAB characters:
//   number  type name  SIG name  artist  title
// e.g. "1\tTop 40\tSPS1\tDua Lipa\tHoudini". Empty text = nothing found yet.
// (Tabs and new-lines can't appear inside the fields - we replace them with spaces.)
static std::string clean(const std::string &s) {
    std::string r = s;
    for (char &c : r) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return r;
}

char *hidef_get_programs(void) {
    std::string out;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        for (int i = 0; i < MAX_PROGRAMS; i++) {
            const ProgramInfo &pi = g_status.programs[i];
            if (!pi.onAir) continue;
            if (!out.empty()) out += "\n";
            out += std::to_string(i) + "\t" + clean(typeName(pi.type)) + "\t" + clean(pi.sigName)
                 + "\t" + clean(pi.artist) + "\t" + clean(pi.title);
        }
    }
    return dupText(out);
}

// ======================= Milestone 9d: signal details =======================

// Kotlin (RadioEngine): external fun getSignalNative(): String
// Everything the now-playing screen needs about the signal, as "key=value"
// lines (easy to read in Kotlin, and new keys can be added later without
// breaking anything). Numbers use a dot, e.g. "merLower=12.3".
//   synced      1/0  - what to SHOW (includes the 1.5 s grace period)
//   locked      1/0  - the real, raw sync state
//   everSynced  1/0  - synced at least once since the tune
//   mode        e.g. "MP3" (empty = not known yet)
//   offsetHz, merLower, merUpper (dB, true sides), ber/berAvg/berMin/berMax (0..1, -1 = none yet)
//   merCount         - MER readings since tuning (M10c step 2)
//   berCount         - BER readings since tuning (build 43: one every ~1 s while synced; the
//                      gain watchdog's "BER try" on AM counts on it to see a NEW reading)
//   kbps, crcErrors  - of the program being played (kbps 0 = not measured yet)
//   gainDb (-1 = tuner AGC), gainAuto 1/0, peakDbfs
//   gainRemembered 1/0, gainSearchMs (M10c: how auto-gain found its start)
//   syncMs, audioMs  - ms from tuning to first sync / first audio (-1 = not yet)
//   tunedMs          - ms since tuning
//   station, slogan  - text from the station (may be empty)
//   P3 line (dev builds, 2026-12-11), AM only - from NRSC5_EVENT_AM_FRAME (see AmFigures):
//   amFrames, p3Frames - AM frames since the tune, and those that carried P3; p3 1/0 = the latest did
//   over the last AM_WINDOW frames (~15 s; amWinFrames of them): amMerLower, amMerUpper (primary
//     carriers, true sides, dB), p3MerS, p3MerT (secondary, tertiary), p3HdrOk/p3Hdr,
//     p3PktOk/p3Pkt (P3 headers fixed / all, audio packets with a good CRC / all), p1Ber, p3Ber
//     (0..1, re-encoded Viterbi output: underestimates when the decode fails), p3Enh
//   the same since the tune: amTot*, p3Tot*, p1Tot* (also P1 headers and packets)
//   MER -99.0 = no symbols, BER -1 = no bits yet
char *hidef_get_signal(void) {
    DecoderStatus st;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        st = g_status;
    }
    const ProgramInfo &sp = st.programs[g_program.load()];
    char buf[768];
    snprintf(buf, sizeof(buf),
             "synced=%d\nlocked=%d\neverSynced=%d\nmode=%s\noffsetHz=%.0f\n"
             "merLower=%.1f\nmerUpper=%.1f\nmerCount=%d\n"
             "ber=%.6f\nberAvg=%.6f\nberMin=%.6f\nberMax=%.6f\nberCount=%d\n"
             "kbps=%.1f\ncrcErrors=%lld\n"
             "gainDb=%.1f\ngainAuto=%d\npeakDbfs=%.1f\n"
             "gainRemembered=%d\ngainSearchMs=%d\n"
             "syncMs=%lld\naudioMs=%lld\ntunedMs=%lld\n",
             syncShown(st) ? 1 : 0, st.synced ? 1 : 0, st.syncCount > 0 ? 1 : 0,
             modeName(st.psmi).c_str(), st.freqOffsetHz,
             st.merLower, st.merUpper, st.merCount,
             st.berCount > 0 ? st.ber : -1.0f,
             st.berCount > 0 ? st.berSum / st.berCount : -1.0,
             st.berCount > 0 ? st.berMin : -1.0f,
             st.berCount > 0 ? st.berMax : -1.0f,
             st.berCount,                              // build 43: BER readings since the tune (the gain watchdog's AM rule 3)
             sp.kbps, sp.crcErrors,
             g_gainTenths.load() < 0 ? -1.0f : g_gainTenths.load() / 10.0f, g_gainAuto.load() ? 1 : 0, g_peakDbfs.load(),
             g_gainRemembered.load() ? 1 : 0, g_gainSearchMs.load(),
             st.syncMs, st.audioMs, msSinceTune());
    std::string out = buf;
    // M11: analog FM. 11d: audioSource = hd / analog / auto; demodOn = the
    // demodulator runs (Analog only, Auto); hdLoadPct = nrsc5's own decode time.
    int src = g_audioSource.load();
    snprintf(buf, sizeof(buf), "am=%d\ndirect=%d\ngainNoEffect=%d\ngainSwept=%d\ngainQuality=%d\naudioSource=%s\ndemodOn=%d\nfmCarrierDb=%.1f\nfmQuietDb=%.1f\nfmOffsetHz=%.0f\nfmLoadPct=%d\nhdLoadPct=%d\n",
             g_mode == NRSC5_MODE_AM ? 1 : 0,          // 9c
             g_direct.load() ? 1 : 0,                  // 14c: direct sampling (no tuner gain)
             g_gainNoEffect.load() ? 1 : 0,            // build 32: rtl_tcp on AM, the gain does nothing
             g_gainSwept.load() ? 1 : 0,               // build 39: FM, the gain was chosen by HD quality (build 42: AM, by doAutoGainAm())
             g_gainTenths.load() == g_gainSweptTenths.load() ? g_gainQuality.load() : -1,   // build 39a: its HD figure, while that gain is set
             src == SOURCE_ANALOG ? "analog" : src == SOURCE_AUTO ? "auto" : "hd", demodWanted() ? 1 : 0,
             g_fmCarrierDb.load(), g_fmQuietDb.load(), g_fmOffsetHz.load(), g_fmLoadPct.load(), g_hdLoadPct.load());
    out += buf;
    // P3 line (dev builds, 2026-12-11): the AM frame figures (see the list above).
    {
        AmFigures w;
        for (int i = 0; i < st.amWindowN; i++) w.add(st.amWindow[i]);
        const AmFigures &t = st.amTotal;
        snprintf(buf, sizeof(buf),
                 "amFrames=%d\np3Frames=%d\np3=%d\namWinFrames=%d\n"
                 "amMerLower=%.1f\namMerUpper=%.1f\np3MerS=%.1f\np3MerT=%.1f\n"
                 "p3HdrOk=%lld\np3Hdr=%lld\np3PktOk=%lld\np3Pkt=%lld\np1Ber=%.6f\np3Ber=%.6f\np3Enh=%lld\n",
                 t.frames, t.p3Frames, st.amP3Now ? 1 : 0, w.frames,
                 w.merDb(0), w.merDb(1), w.merDb(2), w.merDb(3),
                 w.hdrOk[1], w.hdrOk[1] + w.hdrBad[1], w.pktOk[1], w.pkt[1],
                 AmFigures::ratio(w.p1Errors, w.p1Bits), AmFigures::ratio(w.p3Errors, w.p3Bits), w.p3Enhanced);
        out += buf;
        snprintf(buf, sizeof(buf),
                 "amTotMerLower=%.1f\namTotMerUpper=%.1f\np3TotMerS=%.1f\np3TotMerT=%.1f\n"
                 "p3TotHdrOk=%lld\np3TotHdr=%lld\np3TotPktOk=%lld\np3TotPkt=%lld\np1TotBer=%.6f\np3TotBer=%.6f\np3TotEnh=%lld\n"
                 "p1TotHdrOk=%lld\np1TotHdr=%lld\np1TotPktOk=%lld\np1TotPkt=%lld\n",
                 t.merDb(0), t.merDb(1), t.merDb(2), t.merDb(3),
                 t.hdrOk[1], t.hdrOk[1] + t.hdrBad[1], t.pktOk[1], t.pkt[1],
                 AmFigures::ratio(t.p1Errors, t.p1Bits), AmFigures::ratio(t.p3Errors, t.p3Bits), t.p3Enhanced,
                 t.hdrOk[0], t.hdrOk[0] + t.hdrBad[0], t.pktOk[0], t.pkt[0]);
        out += buf;
    }
    // Build 12: where the streaming thread ran in the last second - its core, that core's
    // clock speed and the fastest core's top speed (MHz; -1 = the phone doesn't say).
    snprintf(buf, sizeof(buf), "cpuCore=%d\ncpuMhz=%d\ncpuMaxMhz=%d\n", g_cpuCore.load(), g_cpuMhz.load(), g_cpuMaxMhz.load());
    out += buf;
    // 11b: stereo. fmStereoMode = the setting (auto / mono / stereo); fmPilot = a 19 kHz
    // pilot is there; fmPilotPct = its level in % of 75 kHz (stations send 8-10);
    // fmStereoPct = the stereo amount playing (100 = full stereo, 0 = mono).
    {
        int sm = g_stereoMode.load();
        snprintf(buf, sizeof(buf), "fmStereoMode=%s\nfmPilot=%d\nfmPilotPct=%.1f\nfmStereoPct=%d\n",
                 sm == fm::STEREO_MONO ? "mono" : sm == fm::STEREO_FULL ? "stereo" : "auto",
                 g_fmPilot.load(), g_fmPilotLevel.load() * 100.0f, (int)std::lround(g_fmStereo.load() * 100.0f));
        out += buf;
    }
    // 11d: the blend (Auto only; see blend.hpp). blendState: analog / toHd / hd /
    // toAnalog, or "sub" while a sub-channel (HD2+) plays live, "off" outside Auto.
    {
        blend::Status b = g_blend.status();
        // Build 10: "alone" = the analog on this frequency is another station's and the HD
        // stands alone - it plays, or (blendSilent=1) the silence waits for it to come back.
        const char *state = src != SOURCE_AUTO ? "off" : g_program.load() != 0 ? "sub"
                          : b.alone ? "alone"
                          : b.state == blend::HD ? "hd" : b.state == blend::TO_HD ? "toHd"
                          : b.state == blend::TO_ANALOG ? "toAnalog" : "analog";
        snprintf(buf, sizeof(buf),
                 "blendState=%s\nblendAligned=%d\nblendMismatch=%d\nblendToHd=%d\nblendToAnalog=%d\nblendDips=%d\nblendRebases=%d\n"
                 "blendHdSecs=%.0f\nblendSinceSecs=%.0f\nblendMatchDb=%.1f\nblendReason=%s\n",
                 state, b.aligned ? 1 : 0, b.mismatch ? 1 : 0, b.toHd, b.toAnalog,
                 b.dips,                                // build 43: quick dips over short HD gaps (AM)
                 b.rebases,                             // 2026-12-20: silent re-bases (FM)
                 b.hdFrames / 44100.0, b.hdSince / 44100.0, b.matchDb, b.reason.c_str());
        out += buf;
        snprintf(buf, sizeof(buf), "blendSilent=%d\nblendSilentSecs=%.0f\nblendSilences=%d\n",
                 b.silent ? 1 : 0, b.silentFrames / 44100.0, b.silences);
        out += buf;
    }
    // 11c: alignment (see aligner.hpp). alignMs = how far the analog lags HD1 in
    // real time; alignFrames = the same as a difference of frame indices (for 11d).
    {
        align::Status a = g_align.status();
        const char *state = a.state == 2 ? "ok" : a.state == 3 ? "nomatch" : a.state == 1 ? "measuring" : "waiting";
        snprintf(buf, sizeof(buf),
                 "alignState=%s\nalignMs=%.1f\nalignFrames=%lld\nalignCorr=%.3f\nalignGainDb=%.1f\n"
                 "alignCount=%d\nalignTries=%d\nalignJumps=%d\nalignScatter=%d\nalignTol=%d\n"   // build 32: scatter (MAD) + tolerance, frames
                 "alignInverted=%d\n"                 // 1.5.1: 1 = the HD is the analog upside down (the blend inverts it)
                 "alignClose=%d\n",                   // 2026-12-20: the close pair (FM's early first blend, aligner.hpp)
                 state, a.dMs, a.offsetFrames, a.corr, a.gainDb, a.accepted, a.attempts, a.jumps, a.scatterFrames, a.toleranceFrames,
                 a.inverted ? 1 : 0, a.closePair && a.closeEpoch == a.epoch ? 1 : 0);
        out += buf;
    }
    // Build 6: the clock correction (drift.hpp). clockState: off (nothing known, or the
    // demodulator is off) / guess (from the tuning error) / measured (from the audio);
    // clockPpm = the dongle's clock error as best known (> 0 = fast), clockUsePpm = the
    // correction applied right now (the same plus a little steering), clockGuessPpm = what
    // the tuning error alone says, clockErr = how far the analog is from its place (frames).
    // Build 8: clockUnused = which of the two witnesses was NOT believed, if any - "audio"
    // (its figure is too far from the tuning error's and it has no strong case) or "tuning"
    // (the audio proved the tuning error wrong) - and clockUnusedPpm = what that one says;
    // clockScatter = how much more this station's measurements scatter than usual (1 = as usual).
    {
        drift::Status d = g_drift.status();
        bool on = demodWanted() && g_mode == NRSC5_MODE_FM;   // (AM: the correction does not steer - "off")
        snprintf(buf, sizeof(buf), "clockState=%s\nclockPpm=%.1f\nclockUsePpm=%.1f\nclockGuessPpm=%.1f\nclockPoints=%d\nclockErr=%.1f\n"
                 "clockUnused=%s\nclockUnusedPpm=%.1f\nclockScatter=%.1f\n",
                 !on || d.state == 0 ? "off" : d.state == 2 ? "measured" : "guess",
                 on ? d.clockPpm : 0.0, on ? d.ppm : 0.0, on && d.haveGuess ? d.guessPpm : 0.0, on ? d.points : 0, on ? d.errorFrames : 0.0,
                 !on || d.state == 0 || d.unused == 0 ? "" : d.unused == 1 ? "audio" : "tuning",
                 on && d.state != 0 && d.unused != 0 ? d.unusedPpm : 0.0, on ? d.scatter : 1.0);
        out += buf;
    }
    // M12: RDS (analog FM only; all empty / 0 while the demodulator is off). rdsSync = the
    // blocks line up; rdsBler = % of blocks with errors (last ~1.5 s); rdsPi = the station's
    // code in hex ("" until confirmed); rdsCall = call letters worked out from it (North
    // America; "" if unknown); rdsPs = the 8-character name / scrolling text, rdsPsSecs =
    // how long it has stayed the same, rdsPsChanges = how often it changed (build 36); rdsRt = RadioText; rdsTitle / rdsArtist = RT+ tags;
    // rdsPty = program type number (-1 unknown); rdsGroups = groups received.
    {
        rds::Status r;
        if (g_mode == NRSC5_MODE_FM && demodWanted()) { std::lock_guard<std::mutex> lock(g_rdsMutex); r = g_rds; }
        char pi[8] = "";
        if (r.piOk) snprintf(pi, sizeof(pi), "%04X", r.pi);
        snprintf(buf, sizeof(buf), "rdsSync=%d\nrdsBler=%d\nrdsPi=%s\nrdsPsSecs=%d\nrdsPsChanges=%d\nrdsPty=%d\nrdsGroups=%ld\n",
                 r.synced ? 1 : 0, r.blerPct, pi, (int)r.psSecs, r.psChanges, r.pty, r.groups);
        out += buf;
        out += "rdsCall=" + clean(r.call) + "\n";
        out += "rdsPs=" + clean(r.ps) + "\n";
        out += "rdsRt=" + clean(r.rt) + "\n";
        out += "rdsPsText=" + clean(r.psText) + "\n";           // build 37: the scrolling PS put together
        out += "rdsRtOther=" + clean(r.rtOther) + "\n";         // build 37: RadioText that isn't a piece of it
        out += "rdsTitle=" + clean(r.title) + "\n";
        out += "rdsArtist=" + clean(r.artist) + "\n";
    }
    // M12 step 2: is the HD the same station as the analog? 0 = can't tell, 1 = yes (RDS PI
    // = the HD call sign), 2 = no (another station's HD). hdSameCall = the analog's call
    // letters (kept until the next tune, also while the demodulator is off).
    {
        // Build 10 (stationid.hpp): rdsCallMaybe = what the US formula makes of the RDS code
        // when nobody vouches for it ("WHTZ" for XHITZ's 692B) - never a name, only a note;
        // hdOwnPi = the HD station's own RDS code in hex ("" = not known), the code its saved
        // logo is filed under; hdContest = is another station's analog on this frequency right
        // now? 0 no, 1 suspected (checking the audio), 2 confirmed (the HD plays alone).
        std::string sameCall, hdName;     // hdName: the HD's own name, kept even while the HD is off
        ident::Status id;
        { std::lock_guard<std::mutex> lock(g_rdsMutex); sameCall = g_sameCall; hdName = g_hdCall; id = g_ident.status(); }
        const bool fm = g_mode == NRSC5_MODE_FM;
        out += "hdSame=" + std::to_string(fm ? g_sameStation.load() : 0) + "\n";
        out += "hdSameCall=" + clean(sameCall) + "\n";
        out += "hdOtherName=" + clean(hdName) + "\n";
        out += "rdsCallMaybe=" + (fm && demodWanted() ? clean(id.callMaybe) : std::string()) + "\n";
        char own[8] = "";
        if (fm && id.ownPi >= 0) snprintf(own, sizeof(own), "%04X", id.ownPi);
        out += std::string("hdOwnPi=") + own + "\n";
        out += "hdContest=" + std::to_string(fm ? g_contest.load() : 0) + "\n";
    }
    // Build 18: analog AM (amdemod.hpp; all -99 / 0 on FM or while the demodulator is off).
    // amLocked = a carrier is there and held; amCarrierDb = its level (dB re full scale);
    // amSnrDb = carrier-to-noise in 5 kHz (the AM S-meter; -99 = not yet); amOffsetHz = the
    // carrier's distance from the tuned frequency; amPilot / amPilotPct = a C-QUAM stereo
    // pilot and its level in % of 100 % modulation (nominal 4); amStereoPct = the C-QUAM
    // stereo playing (0 = mono); amBandwidth = the audio low-pass (Hz).
    {
        const bool amOn = g_mode == NRSC5_MODE_AM && demodWanted();
        snprintf(buf, sizeof(buf), "amLocked=%d\namCarrierDb=%.1f\namSnrDb=%.1f\namOffsetHz=%.1f\namPilot=%d\namPilotPct=%.1f\namStereoPct=%d\namBandwidth=%d\namDeemph=%d\n",
                 amOn ? g_amLocked.load() : 0, amOn ? g_amCarrierDb.load() : -99.0f, amOn ? g_amSnrDb.load() : -99.0f,
                 amOn ? g_amOffsetHz.load() : 0.0f, amOn ? g_amPilot.load() : 0, amOn ? g_amPilotLevel.load() * 100.0f : 0.0f,
                 amOn ? (int)std::lround(g_amStereo.load() * 100.0f) : 0, g_amBandwidthHz.load(), g_amDeemph.load() ? 1 : 0);
        out += buf;
    }
    out += std::string("hdOn=") + (g_hdOn.load() ? "1" : "0") + "\n";   // 12a step 3: off in Analog only
    // Build 21: the HD program being played is stereo (left and right differ; kept until the
    // next tune). For the VFD's stereo dot while the HD plays.
    // 1.2: where the samples come from ("USB" / "rtl_tcp"; "" = nothing open), and whether
    // the source has gone (rtl_tcp: the connection broke - Kotlin then stops and says so).
    {
        std::lock_guard<std::mutex> lock(g_srcMutex);
        out += std::string("sourceKind=") + (g_src ? g_src->kind() : "") + "\n";
        out += std::string("sourceLost=") + (g_src && g_src->lost() ? "1" : "0") + "\n";
    }
    out += std::string("hdStereo=") + (sp.stereoFrames >= STEREO_FRAMES ? "1" : "0") + "\n";
    {   // Build 9: the HD search on a station without HD (hdsearch.hpp): on / rest / look,
        // and while it rests the seconds until the next look.
        int rest = g_hdRest.load();
        out += std::string("hdSearch=") + (rest == hdsearch::RESTING ? "rest" : rest == hdsearch::LOOKING ? "look" : "on") + "\n";
        out += "hdLookIn=" + std::to_string(g_hdLookInS.load()) + "\n";
    }
    out += "station=" + clean(st.stationName) + "\n";   // clean(): no new-lines inside a value
    out += "slogan=" + clean(st.slogan);
    return dupText(out);                         // station text -> must use toJString
}

// ======================= Milestone 9e step 2: manual gain =======================

// Kotlin (RadioEngine): external fun setGainNative(gainTenthsDb: Int): Int
// Changes the tuner gain WHILE playing (no retune, no gap) - for the manual
// gain setting. librtlsdr picks the nearest step the tuner supports.
// Returns the gain now set (tenths of a dB), or -1 if the dongle isn't open.
// (Going back to "Auto" needs a restart of the stream instead, because
// the auto-gain has to measure before streaming starts.)
// Must run on the engine thread (never at the same time as a tune).
int hidef_set_gain(int gainTenthsDb) {
    if (g_src == nullptr || gainTenthsDb < 0) return -1;
    if (g_direct) return -1;                            // 14c: direct sampling - the tuner is off
    g_src->setGainMode(true);                           // manual gain
    applyTunerGainLogged(gainTenthsDb, HIDEF_GAIN_HAND);
    int actual = g_src->gain();
    noteGain(actual, false, HIDEF_GAIN_HAND);           // shown in the signal details
    g_gainSwept = false;                                // build 39: a gain set by hand
    LOGI("Manual gain: asked %.1f dB, now %.1f dB", gainTenthsDb / 10.0f, actual / 10.0f);
    return actual;
}

// ======================= Milestone 10c: gain watchdog =======================
// Its hands and eyes (the next three), and since step 2a-2 of the macOS port the
// watchdog itself: hidef_watch_gain(), after them, with the rules in gainkeeper.hpp.
// (Until then the watchdog was Kotlin: GainKeeper.kt, driven by RadioService once a second.)

// Kotlin (RadioEngine): external fun takePeakMaxNative(): Float
// The loudest block's peak (dBFS) since the last call, then starts over.
// -99 = no samples arrived meanwhile.
float hidef_take_peak_max(void) {
    return g_peakMax.exchange(-99.0f);
}

// Kotlin (RadioEngine): external fun getGainStepsNative(): IntArray
// The gain steps THIS dongle's tuner has (tenths of a dB, low to high).
// Empty if the dongle isn't open.
int *hidef_get_gain_steps(int *count) {
    std::vector<int> gains;
    if (g_src != nullptr) gains = g_src->gainSteps();
    *count = (int)gains.size();
    if (gains.empty()) return nullptr;
    int *out = static_cast<int *>(std::malloc(gains.size() * sizeof(int)));   // 0b: freed with hidef_free
    if (out == nullptr) { *count = 0; return nullptr; }
    std::memcpy(out, gains.data(), gains.size() * sizeof(int));
    return out;
}

// Kotlin (RadioEngine): external fun setAutoGainNative(gainTenthsDb: Int): Int
// Like setGainNative, but it's the watchdog moving the AUTO gain: the gain
// stays "auto" in the details. Live, no gap. Returns the gain now set, or -1.
// Must run on the engine thread (never at the same time as a tune).
static int setAutoGain(int gainTenthsDb, int cause);
int hidef_set_auto_gain(int gainTenthsDb) { return setAutoGain(gainTenthsDb, HIDEF_GAIN_WATCHDOG); }
// The same, with why (the gain log): hidef_watch_gain() gives the keeper's reason.
static int setAutoGain(int gainTenthsDb, int cause) {
    if (g_src == nullptr || !g_streaming || gainTenthsDb < 0) return -1;
    if (g_direct) return -1;                            // 14c: direct sampling - the tuner is off
    int before = g_gainTenths.load();
    applyTunerGainLogged(gainTenthsDb, cause);          // still in manual mode since doAutoGain
    int actual = g_src->gain();
    noteGain(actual, true, cause);
    g_peakMax = -99.0f;                                 // measure the new gain from scratch
    LOGI("Gain watchdog: %.1f -> %.1f dB", before / 10.0f, actual / 10.0f);
    return actual;
}

// ---- macOS port, step 2a-2: the watchdog runs in the engine ----
//
// Until build 46 this was RadioService.watchGain() in Kotlin, once a second on the app's main
// thread: take the peak; the checks (auto gain, streaming); read the signal details (this file's
// hidef_get_signal() text, parsed by Signal.parse); GainKeeper.tick(); a new gain set on the
// engine thread with hidef_set_auto_gain(); and "remember this gain" once it had held a while.
// hidef_watch_gain() does the same, in the same order, with the readings taken straight from the
// engine - each one EXACTLY the value Kotlin parsed from the text (key by key below) - so the
// port's proof (tools/harness/gainkeeperdiff.sh: the same readings in -> the same answers out)
// carries over to the running app. The remembering itself stays in each app (Android's
// GainMemory): the answer only says what may be remembered.
// Control thread only: it sets the gain, and nobody else touches the keeper.

// The watchdog: a new one for each tune, from the tuner's gain steps, restarted at the first call
// that sees the tune. (The app built one per session and called restart() on each tune - the
// same thing: restart() resets everything a fresh one has; see gainkeeper.hpp.) nullptr until
// the first tune is watched.
static std::unique_ptr<gainkeeper::GainKeeper> g_keeper;
static int g_keeperTune = -1;                // the tune (g_tuneGen) g_keeper was made for

// RadioService's REMEMBER_GAIN_AFTER_MS: the gain unchanged this long on a station that
// decodes -> the app may remember it for the next tune.
static constexpr int64_t REMEMBER_GAIN_AFTER_MS = 20000;

// A number as the app's Signal.parse() got it. hidef_get_signal() prints it with "%.1f" (MER,
// FM quieting, the AM S-meter) or "%.6f" (BER), and Kotlin reads that text with toFloatOrNull().
// The same snprintf of the same value writes the same text here, and strtof() reads it into the
// same float Kotlin does: both give the float nearest to the decimal (and these decimals are far
// too short to land on a halfway point, where reading via a double could differ). Not finite:
// printf writes "nan" / "inf", which Kotlin doesn't take for a number -> Signal.parse's default
// for that key (orElse).
static float shownAs1(double v, float orElse) {
    if (!std::isfinite(v)) return orElse;
    char b[64];
    snprintf(b, sizeof b, "%.1f", v);
    return std::strtof(b, nullptr);
}
static float shownAs6(double v, float orElse) {
    if (!std::isfinite(v)) return orElse;
    char b[64];
    snprintf(b, sizeof b, "%.6f", v);
    return std::strtof(b, nullptr);
}

// The watchdog's state for the details screen (MainActivity's "Watchdog" row read these from
// the Kotlin keeper). Nothing yet = the defaults hidef_watch_gain() set.
static void keeperState(hidef_gain_watch *w) {
    if (!g_keeper) return;
    w->downs = g_keeper->downs();
    w->ups = g_keeper->ups();
    w->lastFromTenths = g_keeper->lastFrom();
    w->lastToTenths = g_keeper->lastTo();
    w->lastAtMs = g_keeper->lastAtMs();
    w->tries = g_keeper->tries();
    w->kept = g_keeper->kept();
    w->tryingToTenths = g_keeper->tryingTo();
    w->walking = g_keeper->walking();
    w->berTrying = g_keeper->berTrying();
}

static bool watchGain(int64_t nowMs, hidef_gain_watch *out) {
    hidef_gain_watch w{};                    // all 0 / false, then the "none"s:
    w.action = HIDEF_WATCH_OFF;
    w.fromTenths = w.toTenths = -1;
    w.why = HIDEF_WHY_RULES;
    w.ber = -1.0f;
    w.freqHz = w.rememberTenths = w.rememberQuality = -1;
    w.lastFromTenths = w.lastToTenths = w.tryingToTenths = -1;

    // Always take the peak, so each reading = 1 second (RadioService did it first thing too).
    w.peakDbfs = hidef_take_peak_max();

    // The checks. Kotlin: retuning || !s.gainAuto || s.gainDb < 0 || !isStreaming -> restart.
    // "retuning" needs no check of its own here: a tune runs on this same control thread, so it
    // is never under way during this call - and the next check sees that one happened.
    // gain = Kotlin's Math.round(s.gainDb * 10): the text prints g_gainTenths / 10 as "%.1f", and
    // that comes back as the same tenths for every gain from 0.0 to 100.0 dB (checked, 2a-2).
    const int gain = g_gainTenths.load();
    if (g_src == nullptr || !g_streaming.load() || !g_gainAuto.load() || gain < 0) {
        if (g_keeper) g_keeper->restart(nowMs);   // a gain set by hand, stopping...: start over
        keeperState(&w);
        *out = w;
        return false;
    }
    // A new tune since the last call: a new watchdog, started now. It reads from the next call on
    // (as in the app, where the restart came from a call during the retune, the reading after it).
    if (!g_keeper || g_keeperTune != g_tuneGen.load()) {
        g_keeper.reset(new gainkeeper::GainKeeper(g_src->gainSteps()));
        g_keeperTune = g_tuneGen.load();
        g_keeper->restart(nowMs);
        w.action = HIDEF_WATCH_RESTARTED;
        keeperState(&w);
        *out = w;
        return false;
    }

    // ---- the readings: Signal.parse(hidef_get_signal()) as RadioService handed it to tick() ----
    // The same snapshot of the decoder status hidef_get_signal() takes.
    DecoderStatus st;
    {
        std::lock_guard<std::mutex> lock(g_statusMutex);
        st = g_status;
    }
    const bool am = g_mode == NRSC5_MODE_AM;                    // "am=%d"            -> s.am
    const bool noEffect = g_gainNoEffect.load();                // "gainNoEffect=%d"  -> s.gainNoEffect
    // "gainQuality=%d" -> s.gainQuality (the text's own rule: the tune's HD figure while its gain is set)
    const int quality = gain == g_gainSweptTenths.load() ? g_gainQuality.load() : -1;
    const bool demodOn = demodWanted();                         // "demodOn=%d"       -> s.demodOn
    const bool sourceAuto = g_audioSource.load() == SOURCE_AUTO;   // "audioSource=auto" -> s.auto
    const float merLower = shownAs1(st.merLower, 0.0f);         // "merLower=%.1f"    -> s.merLower (default 0)
    const float merUpper = shownAs1(st.merUpper, 0.0f);         // "merUpper=%.1f"    -> s.merUpper
    const float ber = shownAs6(st.berCount > 0 ? st.ber : -1.0f, -1.0f);   // "ber=%.6f" -> s.ber
    const float quietDb = shownAs1(g_fmQuietDb.load(), -99.0f); // "fmQuietDb=%.1f"   -> s.fmQuietDb (default -99)
    // "amSnrDb=%.1f" -> s.amSnrDb: the text prints -99.0 while the analog AM is off (its amOn)
    const float amSnrDb = am && demodOn ? shownAs1(g_amSnrDb.load(), -99.0f) : -99.0f;
    w.merLower = merLower;
    w.merUpper = merUpper;
    w.ber = ber;

    // RadioService's tick(), argument by argument (and its comments, in short):
    const int newGain = g_keeper->tick(nowMs, gain, w.peakDbfs,
        st.synced,                          // "locked=%d" -> s.locked (the raw sync state)
        st.merCount,                        // "merCount=%d" -> s.merCount
        merLower, merUpper,
        g_gainSwept.load(),                 // "gainSwept=%d" -> s.gainSwept
        !am,                                // fm: build 41, the FM-only rules ...
        !(demodOn && !sourceAuto),          // hdDecoding: ... and rule 4 ("no sync -> lower") only
                                            //   while the HD decoder runs (not "Analog only") ...
        quietDb,                            // ... checked against the analog's quieting
        am,                                 // build 42: the AM rules
        // build 43, AM: the BER try (counter + latest reading), and rule 4's walk for a tune whose
        // gain the search chose by its HD figure, checked against the AM carrier-to-noise. None of
        // it where the gain does nothing (rtl_tcp on AM, build 32: "gainNoEffect").
        am && !noEffect ? st.berCount : -1, // "berCount=%d" -> s.berCount
        ber,
        am && !noEffect && quality >= 0,    // amByHd
        am ? amSnrDb : -99.0f);

    if (newGain != gainkeeper::NO_CHANGE) {
        // Why, in the app's old order: the walk, the BER try, a MER try ("trying": the keeper
        // decides after ~5 s), else the rules.
        w.why = g_keeper->walking() ? HIDEF_WHY_WALKING
              : g_keeper->berTrying() ? HIDEF_WHY_BER
              : g_keeper->tryingTo() >= 0 ? HIDEF_WHY_TRYING : HIDEF_WHY_RULES;
        w.action = HIDEF_WATCH_CHANGED;
        w.fromTenths = gain;
        w.toTenths = newGain;
        setAutoGain(newGain, g_keeper->lastCause());   // live, no gap (it also starts the next peak afresh)
        keeperState(&w);
        *out = w;
        return true;
    }
    w.action = HIDEF_WATCH_STEADY;
    // Happy for a while on a station that decodes -> the app may remember this gain for next time.
    // Build 39, FM: only a gain that was TESTED - chosen by the tune's quality sweep or by a MER
    // try that was kept (gainTrusted) - not one the peak rules moved to. (A gain the watchdog
    // climbed to "because it was quiet" is how 103.5 KOST got a remembered gain that killed its
    // HD, tune after tune.) AM: as before (build 42: the AM search doesn't use it - it measures on
    // every tune - but it does no harm either).
    if (st.synced && (am || g_keeper->gainTrusted()) && g_keeper->stableForMs(nowMs) >= REMEMBER_GAIN_AFTER_MS) {
        w.remember = true;
        w.freqHz = g_tunedHz.load();
        w.rememberTenths = gain;
        // Build 39a, FM: with the sweep's HD figure for this gain, or 0 = "tested" if a MER try
        // moved it since - a tested gain needs no search next time (doAutoGainFm).
        w.rememberQuality = am ? -1 : std::max(quality, 0);
    }
    keeperState(&w);
    *out = w;
    return false;
}

// What one watchdog call did, in a word or two - the gain sweep's .csv column "watchdog".
static std::string watchText(const hidef_gain_watch &w) {
    char b[64];
    switch (w.action) {
    case HIDEF_WATCH_RESTARTED: return "restarted";
    case HIDEF_WATCH_STEADY:
        if (w.tryingToTenths < 0) return "steady";
        snprintf(b, sizeof b, "trying %.1f", w.tryingToTenths / 10.0);
        return b;
    case HIDEF_WATCH_CHANGED:
        snprintf(b, sizeof b, "%.1f->%.1f%s", w.fromTenths / 10.0, w.toTenths / 10.0,
                 w.why == HIDEF_WHY_TRYING ? " trying" : w.why == HIDEF_WHY_WALKING ? " walking"
                 : w.why == HIDEF_WHY_BER ? " ber" : "");
        return b;
    default: return "off";
    }
}

// The watchdog, once a second (engine.h). T3-pre: the body is watchGain() above, unchanged; this
// only notes what it did for the gain sweep's .csv.
bool hidef_watch_gain(int64_t nowMs, hidef_gain_watch *out) {
    const bool changed = watchGain(nowMs, out);
    g_watchText = watchText(*out);
    return changed;
}

// ---- the gain sweep (T3-pre, build 64; engine.h, sweep.hpp) ----

static sweep::Kind sweepKind(int plan) {
    return plan == HIDEF_SWEEP_PLAN_DENSE ? sweep::DENSE : plan == HIDEF_SWEEP_PLAN_LATENCY ? sweep::LATENCY
         : plan == HIDEF_SWEEP_PLAN_LIGHT ? sweep::LIGHT : sweep::STANDARD;
}

int64_t hidef_sweep_bytes_needed(void) { return hidef_sweep_plan_bytes(HIDEF_SWEEP_PLAN_STANDARD); }

int64_t hidef_sweep_plan_bytes(int plan) {
    return (int64_t)sweep::bytesNeeded(sweepKind(plan), g_mode == NRSC5_MODE_AM);
}

int hidef_sweep_plan_seconds(int plan) {
    return sweep::secondsNeeded(sweepKind(plan), g_mode == NRSC5_MODE_AM);
}

int hidef_sweep_start(void) { return hidef_sweep_start_plan(HIDEF_SWEEP_PLAN_STANDARD); }

int hidef_sweep_start_plan(int plan) {
    if (!g_streaming.load()) return 1;
    if (g_sweep.running()) return 2;
    if (g_iqRec.state() != iqrec::IDLE) return 3;
    sweepCloseFiles();
    g_sweepIqOn = false;
    const sweep::Kind kind = sweepKind(plan);
    const uint32_t seed = (uint32_t)std::chrono::system_clock::now().time_since_epoch().count();
    g_sweep.start(kind, g_mode == NRSC5_MODE_AM, sweepNowMs(), seed);
    LOGI("Gain sweep started (%s, plan %d)", g_mode == NRSC5_MODE_AM ? "AM" : "FM", (int)kind);
    return 0;
}

int hidef_sweep_files(int iqFd, int csvFd) { return hidef_sweep_files_log(iqFd, csvFd, -1); }

int hidef_sweep_files_log(int iqFd, int csvFd, int logFd) {
    if (!g_sweep.wantsFiles() || g_sweepIqFd >= 0) {
        if (iqFd >= 0) ::close(iqFd);
        if (csvFd >= 0) ::close(csvFd);
        if (logFd >= 0) ::close(logFd);
        return 1;
    }
    g_sweepIqFd = iqFd;
    g_sweepCsvFd = csvFd;
    if (g_sweepLogFd >= 0) ::close(g_sweepLogFd);
    g_sweepLogFd = logFd;
    if (logFd >= 0 && !g_sweepLogPending.empty()) {     // the gain log's call 0, made before the file came
        const std::string pending = g_sweepLogPending;
        g_sweepLogPending.clear();
        sweepLog(pending);
    }
    g_sweep.filesReady();
    return 0;
}

void hidef_sweep_tick(hidef_sweep_status *out) {
    std::memset(out, 0, sizeof *out);
    sweep::In in;
    in.nowMs = sweepNowMs();
    sweepTakeLevels();                       // 1.5.2: this second's clip rate and RMS (the row's)
    // The step's IQ file ended (its length - or something else): collected, its .csv closed.
    if (g_sweepIqOn) {
        int64_t state[2];
        hidef_get_iq_record(state);
        if (state[0] == iqrec::ENDED) {
            int64_t r[2] = {0, 0};
            hidef_take_iq_record(r);
            in.iqEnded = true;
            in.iqReason = (int)r[1];
            g_sweepIqOn = false;
            if (g_sweepCsvFd >= 0) { ::close(g_sweepCsvFd); g_sweepCsvFd = -1; }
            sweepCloseLog();                 // 1.5.2: its gain log too
        }
    }
    sweep::Out o;
    if (!g_sweep.takeFailure(o)) o = g_sweep.tick(in);
    if (o.stopIq && g_sweepIqOn) {                       // stopped while recording: end the file now
        hidef_stop_iq_record();
        int64_t r[2];
        hidef_take_iq_record(r);
        g_sweepIqOn = false;
    }
    if (o.action == sweep::RESTORE) {
        sweepCloseFiles();
        LOGI("%s", o.message.c_str());
    }
    if (o.setGainTenths >= 0) {              // live - the recording isn't cut
        if (o.logGain) sweepSetGainLogged(o.setGainTenths, o.gainCall, o.gainCall == 0 ? 0.0 : o.rowT);
        else hidef_set_gain(o.setGainTenths);
    }
    if (o.startIq) sweepStartFiles(o.iqSeconds);
    if (o.writeRow) sweepCsvRow(o.rowT);
    out->action = (int)o.action;
    out->running = g_sweep.running();
    out->step = g_sweep.step();
    out->steps = g_sweep.steps();
    out->gainTenths = g_sweep.gainTenths();
    out->phase = (int)g_sweep.phase();
    out->secondsLeft = g_sweep.secondsLeft(in.nowMs);
    snprintf(out->name, sizeof out->name, "%s", o.name.c_str());
    snprintf(out->message, sizeof out->message, "%s", o.message.c_str());
    out->plan = (int)g_sweep.kind();
    out->otherTenths = g_sweep.running() ? g_sweep.current().otherTenths : -1;
    snprintf(out->logName, sizeof out->logName, "%s", o.logName.c_str());
}

bool hidef_sweep_cancel(void) {
    const bool was = g_sweep.running() || g_sweepIqOn;
    g_sweep.cancel();
    if (g_sweepIqOn) {
        hidef_stop_iq_record();
        int64_t r[2];
        hidef_take_iq_record(r);
        g_sweepIqOn = false;
    }
    sweepCloseFiles();
    if (was) LOGI("Gain sweep cancelled");
    return was;
}

// ======================= Milestone 9d step 3: pictures =======================

// Kotlin (RadioEngine): external fun getPictureGenNative(): Int
// Goes up whenever any picture changes (or on a retune). Cheap to call every second.
int hidef_get_picture_gen(void) {
    return g_pictureGen.load();
}

// A picture's bytes -> a malloc'd copy for engine.h (*size = how many), or NULL if there's no
// picture. (0b: until then a Java byte[] made right here; jni.cpp makes it now.)
static uint8_t *copyPicture(const Picture *p, int *size) {
    *size = 0;
    if (p == nullptr || p->bytes.empty()) return nullptr;
    uint8_t *copy = static_cast<uint8_t *>(std::malloc(p->bytes.size()));
    if (copy == nullptr) return nullptr;
    std::memcpy(copy, p->bytes.data(), p->bytes.size());
    *size = (int)p->bytes.size();
    return copy;
}

// Kotlin (RadioEngine): external fun getLogoNative(program: Int): ByteArray?
// The program's logo file (PNG/JPEG), else the station-wide logo, else null.
uint8_t *hidef_get_logo(int program, int *size) {
    *size = 0;
    if (program < 0 || program >= MAX_PROGRAMS) return nullptr;
    std::lock_guard<std::mutex> lock(g_statusMutex);
    return copyPicture(chosenLogo(program), size);
}

// Kotlin (RadioEngine): external fun getArtNative(program: Int): ByteArray?
// The album art that goes with the current song (following XHDR), or null.
uint8_t *hidef_get_art(int program, int *size) {
    *size = 0;
    if (program < 0 || program >= MAX_PROGRAMS) return nullptr;
    std::lock_guard<std::mutex> lock(g_statusMutex);
    return copyPicture(chosenArt(program), size);
}

// ======================= Milestone 7: audio for Kotlin =======================

// M11: after a source switch, fade the new source in over 20 ms (same idea as
// the program switch), so it doesn't start with a click. Needs g_audioMutex.
static void sourceFadeIn(int16_t *values, size_t n) {
    for (size_t i = 0; i < n && g_sourceFadeLeft > 0; i++, g_sourceFadeLeft--) {
        size_t frame = (FADE_VALUES - g_sourceFadeLeft) / 2;
        values[i] = (int16_t)(values[i] * (float)(frame + 1) / (FADE_VALUES / 2));
    }
}

// Kotlin (RadioEngine): external fun readAudioNative(out: ShortArray, timeoutMs: Int): Int
// Copies up to out.size audio values into `out`. If none are ready, waits up
// to timeoutMs for some to arrive. Returns how many values were copied (0 = none).
int hidef_read_audio(int16_t *out, int capacity, int timeoutMs) {
    // 0b: the values go straight into the caller's buffer. (Until then into a buffer here,
    // copied into the Kotlin array at the end - jni.cpp makes that copy now, still outside
    // the lock.)

    size_t n = 0;
    // 11d: in Auto, HD1 comes out of the blender (its own lock and wake-up); HD2+
    // play live from the HD ring, exactly as in Digital only.
    if (g_audioSource.load() == SOURCE_AUTO && g_program.load() == 0) {
        align::Status al = g_align.status();              // fetched first: the blender's lock is a leaf
        n = g_blend.read(out, (size_t)capacity / 2, timeoutMs, al) * 2;
        std::lock_guard<std::mutex> lock(g_audioMutex);   // (only for g_sourceFadeLeft)
        sourceFadeIn(out, n);
    } else {
        std::unique_lock<std::mutex> lock(g_audioMutex);
        if (g_audioSource.load() == SOURCE_ANALOG) {
            // M11: the analog ring -> stereo values (11b: it holds L R pairs already).
            g_audioCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                               [] { return g_fmRingCount > 0; });
            size_t frames = std::min((size_t)capacity / 2, g_fmRingCount);
            for (size_t i = 0; i < frames; i++) {
                out[2 * i] = g_fmRing[g_fmRingRead * 2];
                out[2 * i + 1] = g_fmRing[g_fmRingRead * 2 + 1];
                g_fmRingRead = (g_fmRingRead + 1) % FM_RING_FRAMES;
            }
            g_fmRingCount -= frames;
            n = frames * 2;
        } else {
            g_audioCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                               [] { return g_ringCount > 0; });
            n = std::min((size_t)capacity, g_ringCount);
            for (size_t i = 0; i < n; i++) {
                out[i] = g_ring[g_ringRead];
                g_ringRead = (g_ringRead + 1) % AUDIO_RING_VALUES;
            }
            g_ringCount -= n;
        }
        sourceFadeIn(out, n);
    }
    return (int)n;
}

// Kotlin (RadioEngine): external fun getAudioBufferedNative(): Int  - audio values waiting in the ring
int hidef_get_audio_buffered(void) {
    // 11d: Auto on HD1 = the blender (its output is stereo: values = frames * 2)
    if (g_audioSource.load() == SOURCE_AUTO && g_program.load() == 0) return (int)(g_blend.available() * 2);
    std::lock_guard<std::mutex> lock(g_audioMutex);
    // M11: the ring being played (analog: frames -> stereo values)
    if (g_audioSource.load() == SOURCE_ANALOG) return (int)(g_fmRingCount * 2);
    return (int)g_ringCount;
}

// Kotlin (RadioEngine): external fun setAudioSourceNative(source: Int)
// M11: 0 = digital only (HD ring), 1 = analog only (our FM demodulator),
// 11d: 2 = auto (the blend). Works live: the next readAudioNative() serves the
// other source, faded in. The rings are emptied so old audio isn't played first.
// Must run on the engine thread (like every source/program change).
void hidef_set_audio_source(int source) {
    int wanted = source == SOURCE_ANALOG ? SOURCE_ANALOG : source == SOURCE_AUTO ? SOURCE_AUTO : SOURCE_HD;
    // (9c forced SOURCE_HD on AM here; since build 18 AM has an analog side, so the setting rules.)
    int before = g_audioSource.load();
    if (before == wanted) return;
    if (before == SOURCE_HD && g_streaming) {
        // 11d: the demodulator was off (Digital only) and starts now, in the middle of
        // the stream. Its frame counter must stay in step with the IQ time line (the
        // aligner and the blender rely on frame n = IQ time n * 33.75, less what the
        // clock correction has taken out), so jump the
        // analog counters forward to "now" BEFORE the streaming thread starts pushing.
        long long frame = timelineFrame(g_iqPos.load());
        g_align.skipAnalogTo(frame);
        g_blend.skipAnalogTo(frame);
    }
    if (wanted == SOURCE_AUTO) g_blend.restart();        // play from the newest analog, blend afresh
    std::lock_guard<std::mutex> lock(g_audioMutex);
    g_audioSource = wanted;
    g_fmRingRead = g_fmRingWrite = g_fmRingCount = 0;    // both rings start fresh: no stale audio
    g_ringRead = g_ringWrite = g_ringCount = 0;
    g_fadeInLeft = 0;
    g_sourceFadeLeft = FADE_VALUES;
    if (wanted != SOURCE_HD && before == SOURCE_HD) {
        g_fmCarrierDb = -99.0f;                          // "measuring" until the first block
        g_fmQuietDb = -99.0f;                            // 9k
        g_fmPilot = 0; g_fmPilotLevel = 0.0f; g_fmStereo = 0.0f;   // 11b
        g_amLocked = 0; g_amCarrierDb = -99.0f; g_amSnrDb = -99.0f; g_amPilot = 0; g_amStereo = 0.0f;   // build 18
    }
    LOGI("Audio source: %s", wanted == SOURCE_ANALOG ? "analog" : wanted == SOURCE_AUTO ? "auto (blend)" : "HD");
}

// Kotlin (RadioEngine): external fun setBlendUnmatchedNative(playHd: Boolean)
// 11d: the "If the HD signal doesn't match the analog" setting - true = play the
// HD anyway (unaligned, like a car radio), false = stay on the analog.
void hidef_set_blend_unmatched(bool playHd) {
    g_blend.setUnmatchedPlaysHd(playHd);
    LOGI("Unmatched HD: %s", playHd ? "play it anyway" : "stay on analog");
}

// Kotlin (RadioEngine): external fun setStereoModeNative(mode: Int)
// 11b: the "FM stereo" setting - 0 = auto (stereo when the station sends it, blended
// to mono as the signal gets noisy, like a car radio), 1 = always mono (the L-R work
// is skipped), 2 = stereo whenever there is a pilot, never blended. Works live: the
// demodulator picks it up at its next block. Any thread.
void hidef_set_stereo_mode(int mode) {
    g_stereoMode = mode == 1 ? fm::STEREO_MONO : mode == 2 ? fm::STEREO_FULL : fm::STEREO_AUTO;
    LOGI("FM stereo: %s", mode == 1 ? "always mono" : mode == 2 ? "always stereo" : "auto (blend to mono when noisy)");
}

// Kotlin (RadioEngine): external fun setDeemphasisNative(us: Int)
// 11b step 2: FM de-emphasis, 75 us (the Americas) or 50 us (the rest of the world),
// from Settings -> Band (region). Works live, like the stereo setting. Any thread.
void hidef_set_deemphasis(int us) {
    int v = us == 50 ? 50 : 75;
    if (g_deemphUs.exchange(v) != v) LOGI("FM de-emphasis: %d us", v);
}

// Kotlin (RadioEngine): external fun setEnhancedAudioNative(on: Boolean)
// P3 audio: also decode the AM HD enhanced layer (P3, stream 1) of a station in full
// digital bandwidth - finer audio, and stereo if the station sends it. Both apps turn it on
// in every build from 1.5.1. Takes effect when the HD decoder is opened (each tune). Any thread.
void hidef_set_enhanced_audio(int on) {
    int v = on ? 1 : 0;
    if (g_enhancedAudio.exchange(v) != v) LOGI("AM HD enhanced layer (P3): %s", v ? "decoded" : "off");
}

// Kotlin (RadioEngine): external fun setAmBandwidthNative(hz: Int)
// Build 18: the analog AM audio bandwidth, 2,000 .. 10,000 Hz (default 5,000 = what a hybrid HD
// station's analog carries, and what most AM radios pass; wider for a non-HD station with wide
// audio, at the price of hearing more of the neighbours). Works live: the demodulator picks it
// up at its next block. Any thread. (Kotlin need not declare it until there is a setting.)
void hidef_set_am_bandwidth(int hz) {
    int v = std::max(am::MIN_BANDWIDTH_HZ, std::min(am::MAX_BANDWIDTH_HZ, (int)hz));
    if (g_amBandwidthHz.exchange(v) != v) LOGI("AM audio bandwidth: %d Hz", v);
}

// Kotlin (RadioEngine): external fun setAmDeemphasisNative(on: Boolean)
// Build 21: NRSC-1 de-emphasis on analog AM (amdemod.hpp, DEEMPH_P): on (the default) takes out
// the treble boost US AM stations add before transmission, as the standard asks of receivers;
// off = flat, the station's audio as sent (some DXers like the extra treble for weak voices).
// Works live: the demodulator picks it up at its next block. Any thread. The HD audio is
// untouched either way (HD Radio's audio is not pre-emphasized).
void hidef_set_am_deemphasis(bool on) {
    const bool v = on;
    if (g_amDeemph.exchange(v) != v) LOGI("AM de-emphasis (NRSC-1): %s", v ? "on" : "off");
}

// Kotlin (RadioEngine): external fun setChannelCallsNative(calls: String, known: Boolean)
// 13b: the call letters licensed on the frequency about to be tuned (from the FCC list in
// the app, Stations.kt), separated by spaces; known = false: no list for this frequency.
// Called before startStreamNative (which doesn't clear it). Any thread.
void hidef_set_channel_calls(const char *calls, bool known) {
    std::vector<std::string> list;
    if (calls != nullptr) {
        const char *text = calls;    // plain letters: no special characters to worry about (0b: UTF-8, from jni.cpp)
        if (text != nullptr) {
            std::string word;
            for (const char *p = text; ; p++) {
                if (*p == ' ' || *p == 0) { if (!word.empty()) list.push_back(word); word.clear(); if (*p == 0) break; }
                else word += *p;
            }
        }
    }
    LOGI("FCC list: %s", known ? (std::to_string(list.size()) + " call sign(s) licensed on this frequency").c_str()
                                           : "none for this frequency");
    std::lock_guard<std::mutex> lock(g_rdsMutex);
    g_ident.setChannel(std::move(list), known);
}

// Kotlin (RadioEngine): external fun setHdOwnerNative(name: String, pi: Int)
// Build 10: what the app remembers about the HD station on the frequency about to be tuned -
// the owner written into its saved logo's file name (LogoCache.kt): the HD station's name as
// stored ("KDSC") and its own RDS code (0x19C2; -1 = not known). "" / -1 = nothing remembered.
// With it the app knows from the first second that a different code on this frequency
// (F000 = XETRA-FM) is another station's. Called before startStreamNative (which doesn't
// clear it), like setChannelCallsNative. Any thread.
void hidef_set_hd_owner(const char *name, int pi) {
    std::string owner;
    if (name != nullptr) {
        owner = name;     // letters and digits only (LogoCache.ownerKey); 0b: UTF-8, from jni.cpp
    }
    if (owner.empty()) LOGI("Saved logo's owner: none");
    else if (pi >= 0) LOGI("Saved logo's owner: %s, RDS code %04X", owner.c_str(), (unsigned)pi & 0xFFFF);
    else LOGI("Saved logo's owner: %s (RDS code not known yet)", owner.c_str());
    std::lock_guard<std::mutex> lock(g_rdsMutex);
    g_ident.setOwner(owner, owner.empty() ? -1 : (int)pi);
}

// Kotlin (RadioEngine): external fun measureAlignmentNative(): Int
// 11c: one alignment measurement if it's time and there is enough audio (the
// aligner itself decides: first ~8 s after tuning, then every 5 s). Takes
// ~10-40 ms -> call it on the engine thread, never on the UI thread.
// Returns 0 = nothing measured this time, 1 = a result was accepted, 2 = no match.
int hidef_measure_alignment(void) {
    if (!g_streaming || !demodWanted()) return 0;   // 11d: off in Digital only (build 18: AM too)
    align::Result r;
    if (!g_align.measure(r)) return 0;
    if (g_mode == NRSC5_MODE_FM) {   // Build 10: every attempt, accepted or not, is evidence for "is this the HD's own analog?"
        {
            std::lock_guard<std::mutex> lock(g_rdsMutex);
            g_ident.onAlign(r.accepted, r.corr, r.hdCover, (double)g_iqPos.load() / SAMPLE_RATE);
        }
        applyIdentity();
    }
    if (r.accepted) {
        // Build 6: every accepted measurement also tells the clock correction how the analog
        // moves against the HD (drift.hpp).
        align::Status al = g_align.status();
        // (build 32) A result accepted only as part of a cluster of weak ones (aligner.hpp, KKLQ-like
        // stations) does not steer the clock: it is good enough to say WHERE the HD sits, give or take a
        // couple of ms, not to measure a slope of a few ppm (drifttest "processed differently": fed in,
        // the clock figure wandered up to 7 ppm; left out, it stays within ~1 ppm as before).
        if (!r.weak) g_drift.addMeasurement(r.at, r.offsetFine, r.corr, r.epoch, al.state == 2, al.offsetFrames);
        drift::Status d = g_drift.status();
        char note[80] = "";                         // build 8: a witness that was not believed (drift.hpp)
        if (d.state != 0 && d.unused != 0)
            snprintf(note, sizeof(note), "; the %s says %+.1f ppm - not used", d.unused == 1 ? "audio" : "tuning offset", d.unusedPpm);
        char weak[48] = "";                         // build 32: accepted as one of a cluster of weak results (aligner.hpp)
        if (r.weak) snprintf(weak, sizeof(weak), " (weak, cluster of %d)", r.cluster);
        LOGI("Alignment: analog lags HD1 by %.1f ms (offset %lld frames, r %.3f%s), analog %+.1f dB%s; dongle clock %+.1f ppm%s%s",
             r.dMs, r.offsetFrames, r.sign < 0 ? -r.corr : r.corr, weak, r.gainDb, r.usedHint ? "" : " (full search)",
             d.clockPpm, d.state == 2 ? " (measured)" : d.state == 1 ? " (from the tuning offset)" : " (not corrected)", note);
        return 1;
    }
    LOGI("Alignment: no match (r %.3f%s; HD audio there: %.0f %%%s)", r.corr, r.usedHint ? ", near the expected value" : ", full search", r.hdCover * 100.0f,
         r.weak ? "; a candidate" : "");
    return 2;
}

// Kotlin (RadioEngine): external fun startSpeedTestNative(): Int - build 12.
// Starts the speed test (see "the speed test" above): 10 s of recording, then some seconds
// of work on its own thread; the radio plays on. Returns at once:
// 0 = started, 1 = one is already under way, 2 = the radio is not playing.
int hidef_start_speed_test(void) {
    std::lock_guard<std::mutex> lock(g_benchMutex);
    const int state = g_benchState.load();
    if (state == bench::RECORDING || state == bench::RUNNING) return 1;
    if (!g_streaming.load()) return 2;
    // (IDLE or DONE: the last test's thread has done its last step, nobody uses the buffer.)
    g_benchIq.assign((size_t)(bench::SECONDS * SAMPLE_RATE) * 2, 0);
    g_benchFill = 0;
    g_benchText.clear();
    g_benchState = bench::RECORDING;
    std::thread(benchMain).detach();          // it ends by itself, with state DONE
    return 0;
}

// Kotlin (RadioEngine): external fun getSpeedTestNative(): String - build 12.
// "" = no test yet; else the progress ("recording 4 of 10 s", "working, step 2 of 6") or
// the result (several lines).
char *hidef_get_speed_test(void) {
    char line[160];
    std::lock_guard<std::mutex> lock(g_benchMutex);
    switch (g_benchState.load()) {
        case bench::RECORDING:
            snprintf(line, sizeof(line), "Speed test: recording this station, %.0f of %.0f s...",
                     (double)g_benchFill / 2.0 / SAMPLE_RATE, bench::SECONDS);
            return dupText(line);
        case bench::RUNNING:
            snprintf(line, sizeof(line), "Speed test: working, step %d of %d... (the radio plays on)",
                     std::max(1, g_benchStep.load()), 2 * bench::RUNS);
            return dupText(line);
        case bench::DONE:
            return dupText(g_benchText);
        default:
            return dupText("");
    }
}

// Kotlin (RadioEngine): external fun isSpeedTestBusyNative(): Boolean - build 12 (greys the button).
bool hidef_is_speed_test_busy(void) {
    const int state = g_benchState.load();
    return state == bench::RECORDING || state == bench::RUNNING;
}

// Tests only (the desktop harness; the app never calls it): clock correction on / off.
// Off = the analog audio goes to the aligner and the blender exactly as it comes from the
// demodulator, as in every build before 6.
void hidef_set_clock_correction(bool on) {
    g_driftWanted = on;
    g_drift.setEnabled(g_driftWanted && g_mode != NRSC5_MODE_AM);
    LOGI("Clock correction: %s", on ? "on" : "OFF (test)");
}

// Tests only (the desktop harness; the app never calls it): the rest of the HD search on / off.
// Off = nrsc5 gets every block in Auto whether it finds HD or not, as in every build before 9.
void hidef_set_hd_rest(bool on) {
    g_hdRestAllowed = on;
    LOGI("HD search rest: %s", on ? "on" : "OFF (test)");
}

// Build 43 - tests only (the desktop harness; the app never calls it): the AM hold on / off
// (blend.hpp: quick dips over short HD gaps, AM's own waits). Off = the AM blend exactly as in
// build 42, for before / after comparisons. Takes effect at the next tune.
void hidef_set_am_hold(bool on) {
    g_amHoldAllowed = on;
    LOGI("AM hold: %s", on ? "on" : "OFF (test)");
}

// Kotlin (RadioEngine): external fun getAudioDroppedNative(): Long - values dropped because the ring was full
int64_t hidef_get_audio_dropped(void) {
    std::lock_guard<std::mutex> lock(g_audioMutex);
    return (int64_t)g_audioDropped;
}
