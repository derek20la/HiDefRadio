// sweep.hpp - the gain sweep (T3-pre, build 64): one press per station, then it runs by itself -
// IQ recordings of the same station at Auto and at six fixed gains, each with a .csv of what the
// radio measured every second. It replaces the screenshots taken in the field: the recordings can
// be replayed in the harness (apptest), the .csv files read in a spreadsheet.
//
// Shared by both apps: this file has the plan (steps, gains, timings), the file names, the
// sequencer and the .csv rows; engine.cpp (hidef_sweep_...) runs it - sets the gains, starts and
// collects each step's IQ file, writes the rows - and each app only adds its own buttons, makes
// the files (Android: in the folder you chose, through its folder picker) and retunes when asked.
// Nothing here runs unless a sweep was started: with no sweep, the engine behaves exactly as
// before (regress.sh stays IDENTICAL).
//
// THE PLAN (Derek / the other computer, 2026-12-06). Before step 0 the app forgets this station's
// remembered gain (GainMemory), so Auto does a fresh search.
//   step 0      Auto: retuned, IQ from the moment the stream starts   FM 45 s, AM 60 s
//   steps 1-6   fixed gains in a shuffled order (so a slow drift of the band can't pose as a
//               gain effect), each set live and given 5 s to settle, THEN its own IQ file:
//               FM 28.0, 40.2, 14.4, 33.8, 8.7, 20.7 dB - 20 s each
//               AM 36.4, 44.5, 28.0, 40.2, 22.9, 32.8 dB - 30 s each
//   step 7      the drift check: the first gain again                 FM 28.0 15 s, AM 36.4 20 s
//   then        back to the app's own setting (Auto) - the app retunes.
// A manual gain is set live (no restart, so no recording is cut); only the Auto steps need a new
// stream, and step 0's file starts the moment that stream does (engine.cpp, streamStarted()).
//
// FILE NAMES: the app's recording name of the moment the sweep started + the step and gain, so
// files made in the same minute never clash:
//   105.3FM_KIOZ_12-07_1422_sweep0_auto.cu8   ..._sweep3_14.4dB.cu8   ..._sweep7_28.0dB.cu8
// and a .csv next to each .cu8 with the same name.
//
// THE SEQUENCER talks to the app through hidef_sweep_tick()'s answer, once a second:
//   OPEN_FILES   make the next step's .cu8 and .csv and hand their handles over (hidef_sweep_files);
//   RETUNE_AUTO  forget this station's gain and restart the stream in Auto (step 0);
//   RESTORE      it's over (done, or stopped - the message says): restart the stream with your own
//                gain setting, close what you kept open, delete empty files.
// It never waits: every step has a time limit, and anything unexpected (the IQ recording ended
// for another reason than its length, the files never came, the station never came back) ends
// the sweep with a message - and the app restores the radio.
//
// 1.5.2 (gain test v2.2): THREE PLANS - the app asks which (hidef_sweep_start(plan)):
//   STANDARD  the plan above, unchanged.
//   DENSE     step 0 Auto (FM 45 s, AM 60 s), then 14 grid gains in a shuffled order (a new order
//             every run; the names show it), FM 15 s / AM 20 s each, with the REFERENCE gain
//             recorded again after grid steps 4, 8 and 12 and once more at the end: 19 files.
//               FM 0.0 2.7 3.7 7.7 8.7 12.5 14.4 16.6 19.7 22.9 28.0 33.8 40.2 49.6
//               AM 0.0 3.7 8.7 12.5 14.4 16.6 19.7 22.9 25.4 28.0 32.8 36.4 40.2 49.6
//   LIGHT     (Derek: when there's no time for Dense) as Dense, with 7 of its gains: step 0 Auto
//             (FM 30 s, AM 40 s), the pre-scan over the whole grid, then
//               FM 0.0 3.7 8.7 14.4 19.7 28.0 40.2    AM 3.7 12.5 19.7 22.9 28.0 36.4 49.6
//             shuffled, FM 15 s / AM 20 s each, the reference after grid step 4 and at the end:
//             10 files, ~3.7 min FM / ~4.6 min AM.
//   LATENCY   step 0 Auto 10 s (it carries the retune the pre-scan needs), then ONE 30 s file in
//             which the gain toggles every 2 s between two clean gains (FM 3.7 <-> 14.4, AM 8.7 <->
//             22.9; both lower if the pre-scan says the high one isn't clean). Every gain call is
//             logged (wall clock, steady clock and the IQ samples handed to the recorder, just
//             before and just after the call) in a third file, "<name>_gainlog.csv".
// THE PRE-SCAN (Dense and Latency): in step 0's retune, after Auto's own search and before the
// stream starts, the engine reads one short burst at every grid gain, high to low, and measures
// the CLIP RATE (the share of I and Q values at 0 or 255), the RMS and the peak. chooseReference()
// picks the reference gain from it, latencyPair() the two latency gains; the scan goes into a
// third file of step 0, "<name>_prescan.csv". Every sweep .csv row also has the clip rate and the
// RMS of its own second (the last two columns).

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <random>
#include <string>
#include <vector>

namespace sweep {

// ---- the plan ----

struct Step {
    int gainTenths;     // -1 = Auto (a fresh search at the tune), else tenths of a dB
    int seconds;        // the IQ file's length
    bool ref = false;   // Dense: the reference gain, recorded again (the drift check)
    int otherTenths = -1;   // Latency: >= 0 = the gain toggles between gainTenths and this
};

// Which plan (engine.h HIDEF_SWEEP_PLAN_...).
enum Kind { STANDARD = 0, DENSE = 1, LATENCY = 2, LIGHT = 3 };

inline const std::vector<Step> &plan(bool am) {
    static const std::vector<Step> FM = {{-1, 45}, {280, 20}, {402, 20}, {144, 20},
                                         {338, 20}, {87, 20}, {207, 20}, {280, 15}};
    static const std::vector<Step> AM = {{-1, 60}, {364, 30}, {445, 30}, {280, 30},
                                         {402, 30}, {229, 30}, {328, 30}, {364, 20}};
    return am ? AM : FM;
}

// 1.5.2: the Dense plan's grids, tenths of a dB (low to high), and its lengths.
inline const std::vector<int> &grid(bool am) {
    static const std::vector<int> FM = {0, 27, 37, 77, 87, 125, 144, 166, 197, 229, 280, 338, 402, 496};
    static const std::vector<int> AM = {0, 37, 87, 125, 144, 166, 197, 229, 254, 280, 328, 364, 402, 496};
    return am ? AM : FM;
}
// The Light plan's gains (a part of the grid, so Light and Dense sets can be read together).
inline const std::vector<int> &lightGrid(bool am) {
    static const std::vector<int> FM = {0, 37, 87, 144, 197, 280, 402};
    static const std::vector<int> AM = {37, 125, 197, 229, 280, 364, 496};
    return am ? AM : FM;
}
static const int LIGHT_AUTO_FM_S = 30, LIGHT_AUTO_AM_S = 40;   // Light's step 0 (its gains as Dense's lengths)
static const int DENSE_AUTO_FM_S = 45, DENSE_AUTO_AM_S = 60;   // step 0, as the Standard plan's
static const int DENSE_FM_S = 15, DENSE_AM_S = 20;             // each grid gain and each reference
static const int DENSE_REF_EVERY = 4;                          // the reference after grid steps 4, 8, 12 (+ the end)
static const int LATENCY_AUTO_S = 10;                          // the Latency plan's step 0
static const int LATENCY_S = 30;                               // its one file ...
static const int TOGGLE_S = 2;                                 // ... the gain toggling this often
static const int TOGGLE_EARLY_MS = 500;                        // ... a tick this early is on time

static const int SETTLE_S = 5;              // a new gain's settling time before its file starts
static const int FILES_TIMEOUT_S = 30;      // the app has this long to hand over a step's files
static const int RETUNE_TIMEOUT_S = 60;     // ... and to bring the station back in Auto (a search)
static const long long IQ_BYTES_PER_S = 1488375LL * 2;   // 8-bit I and Q at 1,488,375 a second
static const long long CSV_BYTES_PER_S = 200;            // a row, generously

// Free space a list of steps needs (the IQ files + the .csv files).
inline long long bytesNeeded(const std::vector<Step> &steps) {
    long long s = 0;
    for (const Step &p : steps) s += p.seconds;
    return s * (IQ_BYTES_PER_S + CSV_BYTES_PER_S);
}

// Free space a whole Standard sweep needs: FM 180 s of IQ, ~536 MB; AM 260 s, ~774 MB.
inline long long bytesNeeded(bool am) { return bytesNeeded(plan(am)); }

// "14.4 dB" / "Auto" (the apps' progress line).
inline std::string gainText(int tenths) {
    if (tenths < 0) return "Auto";
    char b[16];
    snprintf(b, sizeof b, "%d.%d dB", tenths / 10, tenths % 10);
    return b;
}

// The step's part of the file name: "sweep0_auto", "sweep3_14.4dB".
inline std::string suffix(int step, int gainTenths) {
    char b[32];
    if (gainTenths < 0) snprintf(b, sizeof b, "sweep%d_auto", step);
    else snprintf(b, sizeof b, "sweep%d_%d.%ddB", step, gainTenths / 10, gainTenths % 10);
    return b;
}

// 1.5.2: the step's name in any plan. Standard: suffix() above. Dense: "sweepD0_auto",
// "sweepD3_14.4dB", a reference "sweepD5_8.7dB_ref" (Light: "sweepL..."). Latency: "latency0_auto", then
// "latency_3.7-14.4dB".
inline std::string stepName(Kind kind, int step, const Step &p) {
    char b[48];
    if (kind == STANDARD) return suffix(step, p.gainTenths);
    if (kind == LATENCY) {
        if (p.gainTenths < 0) return "latency0_auto";
        snprintf(b, sizeof b, "latency_%d.%d-%d.%ddB", p.gainTenths / 10, p.gainTenths % 10,
                 p.otherTenths / 10, p.otherTenths % 10);
        return b;
    }
    const char l = kind == LIGHT ? 'L' : 'D';
    if (p.gainTenths < 0) snprintf(b, sizeof b, "sweep%c%d_auto", l, step);
    else snprintf(b, sizeof b, "sweep%c%d_%d.%ddB%s", l, step, p.gainTenths / 10, p.gainTenths % 10, p.ref ? "_ref" : "");
    return b;
}

// ---- the pre-scan (1.5.2: Dense and Latency) ----

static const double CLIP_RATE = 1e-4;      // a gain "clips" from this share of 0 / 255 values up (0.01 %)
static const double CLEAN_RATE = 1e-5;     // ... and is "clean" below this (0.001 %: ~1 value in a burst)
static const int REF_BELOW_CLIP_TENTHS = 60;   // the reference sits at least this far below the first clip
static const int AM_REF_MAX_TENTHS = 229;      // and on AM never above 22.9 dB (compression)

// One gain of the pre-scan, as the engine measured it.
struct ScanPoint {
    int gainTenths = 0;     // the grid gain asked for
    bool ok = false;        // a burst was read
    double clipRate = 0;    // share of I and Q values at 0 or 255
    double rmsDbfs = -99;   // 20 log10(rms / 127.5), rms of (value - 127.5)
    double peakDbfs = -99;  // as the engine's peak (the range used)
    int readMs = 0;         // how long the gain + the burst took
};

// How the reference was chosen.
enum RefRule {
    REF_NORMAL = 0,         // the highest clean gain >= 6 dB below the first clip (AM <= 22.9)
    REF_NONE_CLIPS = 1,     // nothing clips at any gain: FM 16.6 / AM 22.9
    REF_CLIPS_LOW = 2,      // clipping starts too low for the rule: the highest clean gain below it, or 0.0
    REF_NO_READ = 3         // the pre-scan read nothing: FM 8.7 / AM 22.9
};
struct Reference {
    int gainTenths = -1;
    RefRule rule = REF_NO_READ;
    int firstClipTenths = -1;   // the lowest gain that clips (-1 = none)
};

inline const char *refRuleText(RefRule r) {
    switch (r) {
    case REF_NORMAL: return "normal";
    case REF_NONE_CLIPS: return "nothing clips";
    case REF_CLIPS_LOW: return "clips too low";
    default: return "no reading";
    }
}

inline Reference chooseReference(const std::vector<ScanPoint> &scan, bool am) {
    Reference r;
    const int cap = am ? AM_REF_MAX_TENTHS : 1 << 20;
    bool any = false;
    for (const ScanPoint &p : scan) {
        if (!p.ok) continue;
        any = true;
        if (p.clipRate >= CLIP_RATE && (r.firstClipTenths < 0 || p.gainTenths < r.firstClipTenths))
            r.firstClipTenths = p.gainTenths;
    }
    if (!any) { r.gainTenths = am ? 229 : 87; r.rule = REF_NO_READ; return r; }
    if (r.firstClipTenths < 0) { r.gainTenths = am ? 229 : 166; r.rule = REF_NONE_CLIPS; return r; }
    int best = -1, clean = -1;
    for (const ScanPoint &p : scan) {
        if (!p.ok || p.clipRate >= CLEAN_RATE || p.gainTenths > cap || p.gainTenths >= r.firstClipTenths) continue;
        if (p.gainTenths > clean) clean = p.gainTenths;
        if (p.gainTenths <= r.firstClipTenths - REF_BELOW_CLIP_TENTHS && p.gainTenths > best) best = p.gainTenths;
    }
    if (best >= 0) { r.gainTenths = best; r.rule = REF_NORMAL; return r; }
    r.gainTenths = clean >= 0 ? clean : 0;
    r.rule = REF_CLIPS_LOW;
    return r;
}

// The Latency plan's two gains: FM 3.7 / 14.4, AM 8.7 / 22.9 - or, if the pre-scan says the high
// one isn't clean, the highest clean grid gain below it and the grid gain nearest the same spacing
// under that. (Nothing read, or nothing clean: the usual two.)
struct Pair { int lo, hi; };
inline Pair latencyPair(const std::vector<ScanPoint> &scan, bool am) {
    const Pair usual = am ? Pair{87, 229} : Pair{37, 144};
    const int spacing = usual.hi - usual.lo;
    int hi = -1;
    bool usualClean = true;
    for (const ScanPoint &p : scan) {
        if (!p.ok) continue;
        if (p.gainTenths == usual.hi && p.clipRate >= CLEAN_RATE) usualClean = false;
        if (p.gainTenths < usual.hi && p.clipRate < CLEAN_RATE && p.gainTenths > hi) hi = p.gainTenths;
    }
    if (usualClean || hi <= 0) return usual;
    int lo = 0;
    for (const int g : grid(am))
        if (g < hi && std::abs(g - (hi - spacing)) < std::abs(lo - (hi - spacing))) lo = g;
    return Pair{lo, hi};
}

// The pre-scan's file ("<name>_prescan.csv"): a row per gain in the order read, its role(s).
inline std::string prescanCsv(const std::vector<ScanPoint> &scan, bool am, Kind kind) {
    const Reference r = chooseReference(scan, am);
    const Pair pr = latencyPair(scan, am);
    std::string out = "gain_db,read,clip_rate,rms_dbfs,peak_dbfs,read_ms,role\n";
    char b[160];
    for (const ScanPoint &p : scan) {
        std::string role;
        auto add = [&](const std::string &w) { role += (role.empty() ? "" : " ") + w; };
        if ((kind == DENSE || kind == LIGHT) && p.gainTenths == r.gainTenths) add(std::string("reference (") + refRuleText(r.rule) + ")");
        if (p.gainTenths == r.firstClipTenths) add("first_clip");
        if (kind == LATENCY && p.gainTenths == pr.lo) add("latency_low");
        if (kind == LATENCY && p.gainTenths == pr.hi) add("latency_high");
        if (p.ok) snprintf(b, sizeof b, "%d.%d,1,%.7f,%.1f,%.1f,%d,", p.gainTenths / 10, p.gainTenths % 10,
                           p.clipRate, p.rmsDbfs, p.peakDbfs, p.readMs);
        else snprintf(b, sizeof b, "%d.%d,0,,,,%d,", p.gainTenths / 10, p.gainTenths % 10, p.readMs);
        out += b + role + "\n";
    }
    return out;
}

// The Dense plan: step 0 Auto, the grid in `order`, the reference after every DENSE_REF_EVERY grid
// steps (not after the last) and at the end.
// (Light: the same, with its own step 0 length - its order has 7 gains.)
inline std::vector<Step> denseSteps(bool am, const std::vector<int> &order, int refTenths, bool light = false) {
    const int len = am ? DENSE_AM_S : DENSE_FM_S;
    std::vector<Step> v = {{-1, light ? (am ? LIGHT_AUTO_AM_S : LIGHT_AUTO_FM_S) : (am ? DENSE_AUTO_AM_S : DENSE_AUTO_FM_S)}};
    for (size_t i = 0; i < order.size(); i++) {
        v.push_back({order[i], len});
        if ((i + 1) % DENSE_REF_EVERY == 0 && i + 1 < order.size()) v.push_back({refTenths, len, true});
    }
    v.push_back({refTenths, len, true});
    return v;
}

// The Latency plan: step 0 Auto, then the toggling file.
inline std::vector<Step> latencySteps(Pair p) {
    return {{-1, LATENCY_AUTO_S}, {p.lo, LATENCY_S, false, p.hi}};
}

// The grid in a shuffled order: Fisher-Yates driven by mt19937 (the same order on every platform
// for the same seed - std::shuffle's isn't).
inline std::vector<int> shuffled(const std::vector<int> &g, uint32_t seed) {
    std::vector<int> v = g;
    std::mt19937 rng(seed);
    for (size_t i = v.size(); i > 1; i--) std::swap(v[i - 1], v[(size_t)(rng() % i)]);
    return v;
}

// What a plan needs, before it ran (the pre-scan doesn't change the lengths): bytes, and about how
// long it takes (the files, the settling, ~10 s for the retune and the file handling).
inline std::vector<Step> stepsOf(Kind kind, bool am) {
    if (kind == DENSE) return denseSteps(am, grid(am), am ? 229 : 87);
    if (kind == LIGHT) return denseSteps(am, lightGrid(am), am ? 229 : 87, true);
    if (kind == LATENCY) return latencySteps(latencyPair({}, am));
    return plan(am);
}
inline long long bytesNeeded(Kind kind, bool am) { return bytesNeeded(stepsOf(kind, am)); }
inline int secondsNeeded(Kind kind, bool am) {
    const std::vector<Step> v = stepsOf(kind, am);
    int s = 10;
    for (const Step &p : v) s += p.seconds;
    return s + SETTLE_S * (int)(v.size() - 1);
}

// ---- the gain log (1.5.2: the Latency plan) ----

// One gain call: the clocks and the IQ samples handed to the recorder so far in this file, just
// before and just after the tuner's gain call returned.
struct GainCall {
    int index = 0;              // 0 = the gain set before the file, 1 ... = the toggles
    double tFile = 0;           // seconds into the file (by the sequencer's clock; 0 = before it)
    int fromTenths = -1, toTenths = -1, setTenths = -1;   // was, asked, what the tuner says now
    int64_t wallMsBefore = 0, wallMsAfter = 0;            // ms since 1970 (UTC)
    int64_t steadyUsBefore = 0, steadyUsAfter = 0;        // a steady clock, microseconds
    int64_t samplesBefore = 0, samplesAfter = 0;          // I/Q samples (pairs) handed to the recorder
    std::string source;         // "usb" / "rtl_tcp"
};

inline std::string gainlogHeader() {
    return "call,t_s,from_db,to_db,set_db,wall_ms_before,wall_ms_after,steady_us_before,steady_us_after,"
           "call_us,samples_before,samples_after,source\n";
}

inline std::string gainlogRow(const GainCall &c) {
    auto db = [](int t) -> std::string {
        if (t < 0) return "";
        char b[16];
        snprintf(b, sizeof b, "%d.%d", t / 10, t % 10);
        return b;
    };
    char b[256];
    snprintf(b, sizeof b, "%d,%.0f,%s,%s,%s,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%s\n", c.index, c.tFile,
             db(c.fromTenths).c_str(), db(c.toTenths).c_str(), db(c.setTenths).c_str(),
             (long long)c.wallMsBefore, (long long)c.wallMsAfter, (long long)c.steadyUsBefore,
             (long long)c.steadyUsAfter, (long long)(c.steadyUsAfter - c.steadyUsBefore),
             (long long)c.samplesBefore, (long long)c.samplesAfter, c.source.c_str());
    return b;
}

// ---- the .csv ----

// One header, then one row a second while a step's IQ file records.
inline std::string csvHeader() {
    return "time,t_s,step,gain_db,gain_from,synced,mode,mer_lower_db,mer_upper_db,ber,crc_errors,"
           "peak_dbfs,fm_quieting_db,am_cn_db,watchdog,blend,align_ms,align_r,align_measurements,"
           "align_tries,clip_rate,rms_dbfs\n";
}

// key=value lines (hidef_get_signal()'s text): the value of `key`, "" if it isn't there.
inline std::string value(const std::string &text, const char *key) {
    const std::string k = std::string(key) + "=";
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        if (text.compare(at, k.size(), k) == 0) return text.substr(at + k.size(), end - at - k.size());
        at = end + 1;
    }
    return "";
}

// A figure the text prints as -99 / -1 for "none yet" -> an empty cell.
inline std::string orBlank(const std::string &v, double none) {
    if (v.empty()) return "";
    return std::atof(v.c_str()) <= none + 0.05 ? "" : v;
}

// One row, from the engine's own signal text (the same figures the apps' details show) and the
// watchdog's answer of this second. clock = "14:22:07"; tSeconds = since the step's file began.
// 1.5.2: clipRate / rmsDbfs = the samples of this second (clipRate < 0 = none came / not
// measured: both blank).
inline std::string csvRow(const std::string &signal, const std::string &watchdog,
                          const std::string &clock, double tSeconds, int step,
                          double clipRate = -1, double rmsDbfs = 0) {
    const bool am = value(signal, "am") == "1";
    // How the gain came about: set by hand (the sweep's fixed gains), or Auto - from this
    // station's remembered gain or a search at the tune.
    const std::string from = value(signal, "gainAuto") != "1" ? "manual"
                           : value(signal, "gainRemembered") == "1" ? "remembered" : "searched";
    char t[16];
    snprintf(t, sizeof t, "%.0f", tSeconds);
    std::string row = clock + "," + t + "," + std::to_string(step) + ","
        + orBlank(value(signal, "gainDb"), -1) + "," + from + ","
        + value(signal, "synced") + "," + value(signal, "mode") + ","
        + (am ? "" : value(signal, "merLower")) + "," + (am ? "" : value(signal, "merUpper")) + ","
        + orBlank(value(signal, "ber"), -1) + "," + value(signal, "crcErrors") + ","
        + orBlank(value(signal, "peakDbfs"), -99) + ","
        + (am ? "" : orBlank(value(signal, "fmQuietDb"), -99)) + ","
        + (am ? orBlank(value(signal, "amSnrDb"), -99) : "") + ","
        + watchdog + "," + value(signal, "blendState") + ","
        + value(signal, "alignMs") + "," + value(signal, "alignCorr") + ","
        + value(signal, "alignCount") + "," + value(signal, "alignTries") + ",";
    if (clipRate >= 0) {
        char lv[48];
        snprintf(lv, sizeof lv, "%.7f,%.1f", clipRate, rmsDbfs);
        row += lv;
    } else {
        row += ",";
    }
    return row + "\n";
}

// The wall clock, "14:22:07" (local time).
inline std::string clockNow() {
    time_t now = time(nullptr);
    struct tm local;
    localtime_r(&now, &local);
    char b[16];
    strftime(b, sizeof b, "%H:%M:%S", &local);
    return b;
}

// ---- the sequencer ----

// What the app must do (hidef_sweep_tick's answer; engine.h HIDEF_SWEEP_...).
enum Action { NONE = 0, OPEN_FILES = 1, RETUNE_AUTO = 2, RESTORE = 3 };
// Where the sweep is (for the progress line).
enum Phase { IDLE = 0, FILES = 1, RETUNING = 2, RECORDING = 3, SETTLING = 4 };

// What the engine saw this second.
struct In {
    int64_t nowMs = 0;          // a steady clock
    bool iqEnded = false;       // the step's IQ file ended (the engine collected it) ...
    int iqReason = 0;           // ... and why (iqrecord.hpp: 2 = its length - the normal end)
};

// What to do now: first the engine's part (in this order), then the app's.
struct Out {
    int setGainTenths = -1;     // >= 0: set this gain by hand, live
    bool logGain = false;       // ... and log that call (Latency: the gain log, GainCall)
    int gainCall = 0;           // ... as call number this (0 = before the file)
    bool startIq = false;       // start the step's files (handed over): IQ for iqSeconds
    int iqSeconds = 0;
    bool stopIq = false;        // end the step's IQ file now (the sweep failed while it recorded)
    bool writeRow = false;      // a .csv row this second ...
    double rowT = 0;            // ... this many seconds into the file (the 0 s row is written by
                                //     the engine when the file starts - engine.cpp sweepStartFiles)
    Action action = NONE;
    std::string name;           // OPEN_FILES: the step's name ("sweep3_14.4dB")
    std::string logName;        // ... and a third file's, "" = none ("sweepD0_auto_prescan")
    std::string message;        // RESTORE: what happened
};

static const int REASON_LIMIT = 2;          // iqrecord.hpp: the recording reached its length

class Sequencer {
public:
    bool running() const { return phase_ != IDLE; }
    Phase phase() const { return phase_; }
    int step() const { return step_; }
    int steps() const { return (int)steps_.size(); }
    int gainTenths() const { return running() ? steps_[(size_t)step_].gainTenths : -1; }
    Kind kind() const { return kind_; }
    const Step &current() const { return steps_[(size_t)step_]; }
    const std::vector<Step> &stepList() const { return steps_; }
    // 1.5.2: the engine runs the pre-scan now (step 0's retune, Dense / Latency) - at these gains.
    bool wantsPrescan() const { return running() && phase_ == RETUNING && filesReady_ && kind_ != STANDARD && !prescanned_; }
    std::vector<int> prescanGains() const {
        std::vector<int> v = grid(am_);
        std::reverse(v.begin(), v.end());                // high to low: a late sample can only
        return v;                                        // make a gain look worse, never better
    }
    const Reference &reference() const { return ref_; }
    Pair pair() const { return pair_; }
    bool wantsFiles() const { return running() && !filesReady_ && (phase_ == FILES || phase_ == SETTLING); }
    bool am() const { return am_; }

    // Seconds left in this step's recording, or of its settling (0 otherwise).
    int secondsLeft(int64_t nowMs) const {
        if (phase_ == RECORDING) return std::max(0, steps_[(size_t)step_].seconds - (int)((nowMs - phaseMs_) / 1000));
        if (phase_ == SETTLING) return std::max(0, SETTLE_S - (int)((nowMs - phaseMs_) / 1000));
        return 0;
    }

    // A new sweep for a station on FM (am = false) or AM. False = one is running already.
    bool start(bool am, int64_t nowMs) { return start(STANDARD, am, nowMs, 0); }

    // 1.5.2: any plan. seed = the Dense plan's shuffle (the engine: the clock).
    bool start(Kind kind, bool am, int64_t nowMs, uint32_t seed) {
        if (running()) return false;
        am_ = am;
        kind_ = kind;
        order_ = shuffled(kind == LIGHT ? lightGrid(am) : grid(am), seed);
        prescanned_ = false;
        ref_ = chooseReference({}, am);                  // until the pre-scan says otherwise
        pair_ = latencyPair({}, am);
        build();
        step_ = 0;
        enter(FILES, nowMs);
        return true;
    }

    // 1.5.2: the pre-scan's result (the engine, in step 0's retune): the reference / the latency
    // gains, and the steps after step 0 with them. Returns the "_prescan.csv" text.
    std::string setPrescan(const std::vector<ScanPoint> &scan) {
        prescanned_ = true;
        ref_ = chooseReference(scan, am_);
        pair_ = latencyPair(scan, am_);
        build();
        return prescanCsv(scan, am_, kind_);
    }

    // The app handed over this step's files.
    void filesReady() { filesReady_ = true; }

    // Ends it now (Cancel, or the app stopped / retuned the radio): nothing more is asked of the app.
    void cancel() { phase_ = IDLE; }

    // The engine started a stream (hidef_start_stream). True = step 0's IQ file starts now -
    // "from the moment of tuning" - for iqSeconds.
    bool streamStarted(int64_t nowMs, int *iqSeconds) {
        if (phase_ != RETUNING || !filesReady_) return false;
        *iqSeconds = steps_[(size_t)step_].seconds;
        enter(RECORDING, nowMs);
        return true;
    }

    // Once a second.
    Out tick(const In &in) {
        Out o;
        const int64_t inPhase = in.nowMs - phaseMs_;
        switch (phase_) {
        case IDLE:
            break;
        case FILES:                                   // step 0's files first, then the retune
            if (filesReady_) {
                enter(RETUNING, in.nowMs);
                o.action = RETUNE_AUTO;
            } else if (!asked_) {
                asked_ = true;
                o.action = OPEN_FILES;
                o.name = stepName(kind_, step_, steps_[(size_t)step_]);
                if (kind_ != STANDARD) o.logName = o.name + "_prescan";
            } else if (inPhase > FILES_TIMEOUT_S * 1000LL) {
                stop(o, "the files for step 0 could not be made");
            }
            break;
        case RETUNING:                                // streamStarted() moves on
            if (inPhase > RETUNE_TIMEOUT_S * 1000LL) stop(o, "the station did not come back in Auto");
            break;
        case RECORDING:
            if (in.iqEnded) {
                if (in.iqReason != REASON_LIMIT) { stop(o, reasonText(in.iqReason), false); break; }
                next(o, in.nowMs);
            } else {
                o.writeRow = true;
                o.rowT = inPhase / 1000.0;
                // Latency: the next toggle is due (every TOGGLE_S into the file, not at its end).
                // Half a tick early counts: the ticks come about a second apart, and one a hair
                // before the 2 s mark must not wait a whole second (the first field try's first
                // toggle came at 3 s, the next 1 s later).
                const Step &p = steps_[(size_t)step_];
                const int64_t due = (int64_t)(toggles_ + 1) * TOGGLE_S * 1000;
                if (p.otherTenths >= 0 && inPhase + TOGGLE_EARLY_MS >= due && due < (int64_t)p.seconds * 1000) {
                    toggles_++;
                    o.setGainTenths = toggles_ % 2 == 1 ? p.otherTenths : p.gainTenths;
                    o.logGain = true;
                    o.gainCall = toggles_;
                }
            }
            break;
        case SETTLING:
            if (inPhase >= SETTLE_S * 1000LL && filesReady_) {
                o.startIq = true;
                o.iqSeconds = steps_[(size_t)step_].seconds;
                enter(RECORDING, in.nowMs);
                toggles_ = 0;
            } else if (inPhase > (SETTLE_S + FILES_TIMEOUT_S) * 1000LL) {
                stop(o, "the files for step " + std::to_string(step_) + " could not be made");
            }
            break;
        }
        return o;
    }

    // The step's IQ file could not start (engine.cpp): the sweep ends at the next tick.
    void failed(const std::string &why) { failure_ = why; }

    // Takes a failure noted by failed() into this tick's answer (engine.cpp calls it first).
    bool takeFailure(Out &o) {
        if (failure_.empty() || !running()) return false;
        stop(o, failure_);
        return true;
    }

private:
    void enter(Phase p, int64_t nowMs) {
        phase_ = p;
        phaseMs_ = nowMs;
        if (p == FILES || p == SETTLING) { filesReady_ = false; asked_ = false; }
    }

    // A step's recording ended as planned: the next step (its gain, live, then settle - and its
    // files are asked for now, so they are there when it's settled), or the end.
    void next(Out &o, int64_t nowMs) {
        step_++;
        if (step_ >= steps()) {
            o.action = RESTORE;
            o.message = std::string(kind_ == LATENCY ? "Latency test" : "Gain sweep") + " done: "
                      + std::to_string(steps()) + " IQ files with their .csv";
            phase_ = IDLE;
            return;
        }
        const Step &p = steps_[(size_t)step_];
        o.setGainTenths = p.gainTenths;
        o.logGain = p.otherTenths >= 0;                  // Latency: call 0, before the file
        o.gainCall = 0;
        enter(SETTLING, nowMs);
        asked_ = true;
        o.action = OPEN_FILES;
        o.name = stepName(kind_, step_, p);
        if (p.otherTenths >= 0) o.logName = o.name + "_gainlog";
    }

    void build() {
        steps_ = kind_ == DENSE ? denseSteps(am_, order_, ref_.gainTenths)
               : kind_ == LIGHT ? denseSteps(am_, order_, ref_.gainTenths, true)
               : kind_ == LATENCY ? latencySteps(pair_) : plan(am_);
    }

    // fileOpen = false: the step's IQ file has ended already (nothing to stop).
    void stop(Out &o, const std::string &why, bool fileOpen = true) {
        if (fileOpen && phase_ == RECORDING) o.stopIq = true;
        o.action = RESTORE;
        o.message = std::string(kind_ == LATENCY ? "Latency test" : "Gain sweep") + " stopped at step "
                  + std::to_string(step_) + ": " + why;
        phase_ = IDLE;
        failure_.clear();
    }

    static std::string reasonText(int reason) {
        switch (reason) {
        case 3: return "the IQ file couldn't be written (is the storage full?)";
        case 4: return "the storage couldn't keep up";
        case 5: return "the radio stopped or changed station";
        default: return "the IQ recording ended early (" + std::to_string(reason) + ")";
        }
    }

    std::vector<Step> steps_ = plan(false);
    Kind kind_ = STANDARD;
    std::vector<int> order_;            // Dense: the grid's shuffled order
    bool prescanned_ = false;
    Reference ref_;
    Pair pair_ = {37, 144};
    int toggles_ = 0;                   // Latency: gain toggles so far in the file
    bool am_ = false;
    Phase phase_ = IDLE;
    int step_ = 0;
    int64_t phaseMs_ = 0;
    bool filesReady_ = false;
    bool asked_ = false;
    std::string failure_;
};

}  // namespace sweep
