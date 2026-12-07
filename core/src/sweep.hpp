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

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

namespace sweep {

// ---- the plan ----

struct Step {
    int gainTenths;     // -1 = Auto (a fresh search at the tune), else tenths of a dB
    int seconds;        // the IQ file's length
};

inline const std::vector<Step> &plan(bool am) {
    static const std::vector<Step> FM = {{-1, 45}, {280, 20}, {402, 20}, {144, 20},
                                         {338, 20}, {87, 20}, {207, 20}, {280, 15}};
    static const std::vector<Step> AM = {{-1, 60}, {364, 30}, {445, 30}, {280, 30},
                                         {402, 30}, {229, 30}, {328, 30}, {364, 20}};
    return am ? AM : FM;
}

static const int SETTLE_S = 5;              // a new gain's settling time before its file starts
static const int FILES_TIMEOUT_S = 30;      // the app has this long to hand over a step's files
static const int RETUNE_TIMEOUT_S = 60;     // ... and to bring the station back in Auto (a search)
static const long long IQ_BYTES_PER_S = 1488375LL * 2;   // 8-bit I and Q at 1,488,375 a second
static const long long CSV_BYTES_PER_S = 200;            // a row, generously

// Free space a whole sweep needs: FM 180 s of IQ, ~536 MB; AM 260 s, ~774 MB (+ the .csv files).
inline long long bytesNeeded(bool am) {
    long long s = 0;
    for (const Step &p : plan(am)) s += p.seconds;
    return s * (IQ_BYTES_PER_S + CSV_BYTES_PER_S);
}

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

// ---- the .csv ----

// One header, then one row a second while a step's IQ file records.
inline std::string csvHeader() {
    return "time,t_s,step,gain_db,gain_from,synced,mode,mer_lower_db,mer_upper_db,ber,crc_errors,"
           "peak_dbfs,fm_quieting_db,am_cn_db,watchdog,blend,align_ms,align_r,align_measurements,"
           "align_tries\n";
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
inline std::string csvRow(const std::string &signal, const std::string &watchdog,
                          const std::string &clock, double tSeconds, int step) {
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
        + value(signal, "alignCount") + "," + value(signal, "alignTries") + "\n";
    return row;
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
    bool startIq = false;       // start the step's files (handed over): IQ for iqSeconds
    int iqSeconds = 0;
    bool stopIq = false;        // end the step's IQ file now (the sweep failed while it recorded)
    bool writeRow = false;      // a .csv row this second ...
    double rowT = 0;            // ... this many seconds into the file (the 0 s row is written by
                                //     the engine when the file starts - engine.cpp sweepStartFiles)
    Action action = NONE;
    std::string name;           // OPEN_FILES: the step's name ("sweep3_14.4dB")
    std::string message;        // RESTORE: what happened
};

static const int REASON_LIMIT = 2;          // iqrecord.hpp: the recording reached its length

class Sequencer {
public:
    bool running() const { return phase_ != IDLE; }
    Phase phase() const { return phase_; }
    int step() const { return step_; }
    int steps() const { return (int)plan_->size(); }
    int gainTenths() const { return running() ? (*plan_)[step_].gainTenths : -1; }
    bool wantsFiles() const { return running() && !filesReady_ && (phase_ == FILES || phase_ == SETTLING); }
    bool am() const { return am_; }

    // Seconds left in this step's recording, or of its settling (0 otherwise).
    int secondsLeft(int64_t nowMs) const {
        if (phase_ == RECORDING) return std::max(0, (*plan_)[step_].seconds - (int)((nowMs - phaseMs_) / 1000));
        if (phase_ == SETTLING) return std::max(0, SETTLE_S - (int)((nowMs - phaseMs_) / 1000));
        return 0;
    }

    // A new sweep for a station on FM (am = false) or AM. False = one is running already.
    bool start(bool am, int64_t nowMs) {
        if (running()) return false;
        am_ = am;
        plan_ = &plan(am);
        step_ = 0;
        enter(FILES, nowMs);
        return true;
    }

    // The app handed over this step's files.
    void filesReady() { filesReady_ = true; }

    // Ends it now (Cancel, or the app stopped / retuned the radio): nothing more is asked of the app.
    void cancel() { phase_ = IDLE; }

    // The engine started a stream (hidef_start_stream). True = step 0's IQ file starts now -
    // "from the moment of tuning" - for iqSeconds.
    bool streamStarted(int64_t nowMs, int *iqSeconds) {
        if (phase_ != RETUNING || !filesReady_) return false;
        *iqSeconds = (*plan_)[step_].seconds;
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
                o.name = suffix(step_, (*plan_)[step_].gainTenths);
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
            }
            break;
        case SETTLING:
            if (inPhase >= SETTLE_S * 1000LL && filesReady_) {
                o.startIq = true;
                o.iqSeconds = (*plan_)[step_].seconds;
                enter(RECORDING, in.nowMs);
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
            o.message = "Gain sweep done: " + std::to_string(steps()) + " IQ files with their .csv";
            phase_ = IDLE;
            return;
        }
        o.setGainTenths = (*plan_)[step_].gainTenths;
        enter(SETTLING, nowMs);
        asked_ = true;
        o.action = OPEN_FILES;
        o.name = suffix(step_, (*plan_)[step_].gainTenths);
    }

    // fileOpen = false: the step's IQ file has ended already (nothing to stop).
    void stop(Out &o, const std::string &why, bool fileOpen = true) {
        if (fileOpen && phase_ == RECORDING) o.stopIq = true;
        o.action = RESTORE;
        o.message = "Gain sweep stopped at step " + std::to_string(step_) + ": " + why;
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

    const std::vector<Step> *plan_ = &plan(false);
    bool am_ = false;
    Phase phase_ = IDLE;
    int step_ = 0;
    int64_t phaseMs_ = 0;
    bool filesReady_ = false;
    bool asked_ = false;
    std::string failure_;
};

}  // namespace sweep
