// gainstage2.hpp - stage-2 post-lock decoded gain trim (auto-gain 1.5.2, section 2.3, C2/C5/C16/C20d-e).
//
// Pure 1 Hz stream-time state machine: no engine state, no I/O, no wall clock.
// Caller feeds Tick once per second of stream time from the end of stage 1 until done() is true,
// applies any Action::SET through its logged gain choke point, and logs Action::line.
//
// Behaviour:
//   - Wait up to 8 s of stream time for initial HD lock; no lock -> DONE (no probe).
//   - After first sync, settle 4 s (FM) / 5 s (AM), then measure a 4-tick / 5-tick base window.
//   - AM: A1 decoded down-check to stage-1 carrier knee when picked > 1.5 dB above knee and P1 is
//     not already clean (plus optional 2nd step down >= 4.5 dB if knee wins and P1 BER > 5.0%);
//     then clean skip (P1 CRC >= 99%, P1 BER < 4.5%, unclipped, and no P3 or secondary MER >= 12.5 dB),
//     else up to 2 total probes (+-3 dB) inside [winLo, winHi].
//   - FM: clean skip (E_eff >= 11 dB, 0 CRC errors, unclipped, and BER < 0.5% when two-sided),
//     else up to 2 probes (+-3 dB) inside [winLo, winHi] with carrier linearity guard when dg >= 5 dB.
//   - After any SET, the first tick is dropped as settle (>= 0.5 s; covers 0.40 s network lag).
//   - Cumulative decoder counters are diffed per window; backwards counters restart the window.
#pragma once

#include "gainscan.hpp"
#include "gaintable.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace gainstage2 {

struct AmCounts {                      // the decoder's AM frame figures, cumulative since the tune
    int frames = 0, p3Frames = 0;      // AM frames, and those with a P3 frame decoded
    double p1Bits = 0, p1Errors = 0, p3Bits = 0, p3Errors = 0;
    double merErr[4] = {0,0,0,0}, merCount[4] = {0,0,0,0};   // MER sums: P lower, P upper, secondary, tertiary
                                                             // (MER dB of a group = 10*log10(merCount/merErr))
    long long pkt[2] = {0,0}, pktOk[2] = {0,0};              // [0] P1, [1] P3: audio packets / with good CRC
};

struct Tick {
    double t = 0;                      // stream seconds since the tune
    int gain = 0;                      // tenths: the gain the tuner has now
    bool synced = false;               // HD sync right now
    float clipRate = -1;               // this second's clip rate (-1 = no samples)
    float rmsDbfs = -99;               // this second's RMS (app convention, C14)
    float carDb = -99;                 // FM: this second's carrier (gainburst, +-100 kHz); -99 = not measured
    // FM decoder: the latest MER pair, and counters cumulative since the tune
    float merLower = 0, merUpper = 0; int merCount = 0;
    double berSum = 0; int berCount = 0;    // BER readings: sum and count
    long long crcErrors = 0;           // damaged audio packets of the program played
    AmCounts am;                       // AM only
};

enum Reason { KNEE, TRIM, BACK };      // engine maps to HIDEF_GAIN_KNEE / _TRIM / _BACK ("walk back")

struct Action {
    enum Kind { NONE, SET, DONE } kind = NONE;
    int gain = -1;                     // tenths, for SET (a real table step)
    Reason reason = TRIM;
    char metrics[64] = {0};            // short, for the gain log line
    char line[160] = {0};              // one line per decision for the engine log
};

// Final-gain decoded figures handed to the watchdog baseline (S4).
struct Baseline {
    bool  valid       = false;         // true when a decoded window completed at finalGain()
    int   gain        = -1;            // tenths of a dB
    float clipMax     = 0.0f;          // max 1 s clip rate in the winning window
    float rmsMean     = -99.0f;        // mean 1 s RMS in the winning window (-99 if none)
    float carMean     = -99.0f;        // mean 1 s FM carrier in the winning window (-99 if none)
    // FM
    float fmEffMer    = -99.0f;        // capacity-combined (or good-side) MER (dB)
    float fmMerLower  = -99.0f;
    float fmMerUpper  = -99.0f;
    float fmBer       = 1.0f;          // mean BER (0..1)
    float fmCrcRate   = 0.0f;          // CRC errors / s
    long long fmCrcErrors = 0;
    char  fmMerMode   = 'B';           // 'B' combined, 'L' lower only, 'U' upper only
    // AM
    float amP1Ber     = 1.0f;          // P1 BER (0..1)
    float amP1Crc     = 0.0f;          // P1 CRC ok ratio (0..1)
    float amP1Mer     = -99.0f;        // P1 combined MER (dB)
    float amSecMer    = -99.0f;        // secondary MER (dB)
    bool  amP3Present = false;
};

namespace detail {

static constexpr float  CLIP_LIMIT          = 1e-4f;
static constexpr double LOCK_TIMEOUT_S      = 8.0;
static constexpr int    MAX_PROBES          = 2;
static constexpr int    MAX_WIN_RESETS      = 2;
static constexpr int    MIN_STEP_TENTHS     = 15;   // 1.5 dB minimum probe separation
static constexpr int    TRIM_STEP_TENTHS    = 30;   // +-3.0 dB trim stride
static constexpr int    AM_KNEE_MAX_DROP    = 150;  // 15.0 dB sanity cap on single A1 knee jump
static constexpr int    AM_KNEE2_DROP       = 45;   // -4.5 dB follow-up AM knee drop
static constexpr int    AM_KNEE2_MIN_DROP   = 20;   // >= 2.0 dB drop required for knee2
static constexpr int    AM_HIGH_GAIN_TENTHS = 400;  // 40.0 dB: saturated top AM region for down-only checks
static constexpr float  FM_CAR_INVALID      = -90.0f;
static constexpr float  MER_CAP_DB          = 40.0f;

enum FmMerMode { FM_BOTH, FM_LOWER, FM_UPPER };

inline char fmModeChar(FmMerMode m) {
    return m == FM_LOWER ? 'L' : m == FM_UPPER ? 'U' : 'B';
}

inline float capacityCombinedMer(float merLDb, float merUDb) {
    const double gL = std::pow(10.0, (double)std::clamp(merLDb, -30.0f, MER_CAP_DB) * 0.1);
    const double gU = std::pow(10.0, (double)std::clamp(merUDb, -30.0f, MER_CAP_DB) * 0.1);
    const double gEff = std::sqrt((1.0 + gL) * (1.0 + gU)) - 1.0;
    return (float)(10.0 * std::log10(std::max(gEff, 1e-6)));
}

inline float evalFmEff(float merL, float merU, FmMerMode m) {
    if (m == FM_LOWER) return merL;
    if (m == FM_UPPER) return merU;
    return capacityCombinedMer(merL, merU);
}

inline bool merFromSums(double dCount, double dErr, float &merDb) {
    if (dCount <= 0.0 || !std::isfinite(dCount) || !std::isfinite(dErr)) return false;
    if (dErr <= 0.0) { merDb = MER_CAP_DB; return true; }
    merDb = std::clamp((float)(10.0 * std::log10(dCount / dErr)), -30.0f, MER_CAP_DB);
    return true;
}

inline bool countersRegressed(const Tick &cur, const Tick &prev, bool am) {
    if (!am) {
        return cur.merCount < prev.merCount ||
               cur.berCount < prev.berCount ||
               cur.crcErrors < prev.crcErrors;
    }
    const AmCounts &a = cur.am, &b = prev.am;
    if (a.frames < b.frames || a.p3Frames < b.p3Frames ||
        a.p1Bits < b.p1Bits || a.p1Errors < b.p1Errors ||
        a.p3Bits < b.p3Bits || a.p3Errors < b.p3Errors ||
        a.pkt[0] < b.pkt[0] || a.pktOk[0] < b.pktOk[0] ||
        a.pkt[1] < b.pkt[1] || a.pktOk[1] < b.pktOk[1])
        return true;
    for (int i = 0; i < 4; i++) {
        if (a.merCount[i] < b.merCount[i] || a.merErr[i] < b.merErr[i]) return true;
    }
    return false;
}

struct WindowStats {
    bool  hasData    = false;
    bool  lostSync   = false;
    bool  clippedOut = false;
    float clipMax    = 0.0f;
    float rmsMean    = -99.0f;
    bool  hasRms     = false;
    float carMean    = -99.0f;
    bool  hasCar     = false;

    // FM
    bool  hasMer     = false;
    float merL       = -99.0f;
    float merU       = -99.0f;
    float eEff       = -99.0f;
    bool  hasBer     = false;
    float ber        = 1.0f;
    long long crcErr = 0;
    float crcRate    = 0.0f;

    // AM
    float p1Ber      = 1.0f;
    bool  hasP1Pkt   = false;
    float p1Crc      = 0.0f;
    bool  hasP1Mer   = false;
    float p1Mer      = -99.0f;
    bool  hasSecMer  = false;
    float secMer     = -99.0f;
    bool  hasTerMer  = false;
    float terMer     = -99.0f;
    bool  p3Present  = false;
    bool  p3Decoded  = false;
};

inline bool amP1Better(const WindowStats &c, const WindowStats &r) {
    if (!c.hasData || c.lostSync || c.clipMax >= CLIP_LIMIT) return false;
    if (!r.hasData || r.lostSync) return true;
    // P1 BER lags by ~4.5-6 s (diversity + frame pipeline); decide short AM probes on zero-lag MER.
    if (c.hasP1Mer && r.hasP1Mer) return c.p1Mer >= r.p1Mer + 0.8f;
    if (c.p1Ber <= r.p1Ber - 0.010f) return true;
    if (c.hasP1Pkt && r.hasP1Pkt && c.p1Crc >= r.p1Crc + 0.020f && c.p1Ber <= r.p1Ber + 0.005f) return true;
    return false;
}

}  // namespace detail

class Stage2 {
public:
    Stage2(const gaintable::Table &t, const gainscan::Result &r, bool am)
        : t_(t), r_(r), am_(am),
          winDur_(am ? 5 : 4),
          baseG_(r.gain),
          winLo_(r.winLo),
          winHi_(r.winHi) {
        if (gaintable::isFixed(t_) || r_.kind == gainscan::FIXED ||
            r_.kind == gainscan::FAILED || r_.kind == gainscan::STUCK_FALLBACK ||
            r_.gain < 0) {
            skipImmediate_ = true;
            baseG_ = (r_.gain >= 0) ? r_.gain : (t_.steps.empty() ? -1 : t_.steps[0]);
            return;
        }
        baseG_ = gaintable::nearest(t_, r_.gain);
        winLo_ = std::max(t_.gMin, std::min(r_.winLo, baseG_));
        winHi_ = std::min(t_.gMax, std::max(r_.winHi, baseG_));
        triedGains_.push_back(baseG_);
    }

    bool done() const { return done_; }
    int probes() const { return probes_; }
    int finalGain() const { return baseG_; }
    const Baseline &baseline() const { return baseline_; }
    bool hasBaseline() const { return baseline_.valid; }

    Action tick(const Tick &k) {
        if (done_) return Action{};

        if (skipImmediate_) {
            done_ = true;
            Action a;
            a.kind = Action::DONE;
            a.gain = baseG_;
            std::snprintf(a.line, sizeof(a.line), "stage 2: skip (%s)",
                          gaintable::isFixed(t_) || r_.kind == gainscan::FIXED ? "fixed gain" : "scan unavailable");
            return a;
        }

        // Track whether P3 has ever been seen on this AM tune.
        if (am_ && (k.am.p3Frames > 0 || k.am.pkt[1] > 0 || k.am.p3Bits > 0.0))
            seenP3_ = true;

        switch (state_) {
        case WAIT_LOCK:
            return handleWaitLock(k);
        case SETTLE_BASE:
            return handleSettleBase(k);
        case MEASURE_BASE:
            return handleMeasureBase(k);
        case PROBE_SKIP:
            return handleProbeSkip(k);
        case PROBE_MEASURE:
            return handleProbeMeasure(k);
        case AFTER_BACK_NEXT_PROBE:
            return handleAfterBackNextProbe();
        case FINISHING:
            return finishNow(finishLine_);
        }
        return Action{};
    }

private:
    enum State {
        WAIT_LOCK,
        SETTLE_BASE,
        MEASURE_BASE,
        PROBE_SKIP,
        PROBE_MEASURE,
        AFTER_BACK_NEXT_PROBE,
        FINISHING
    };

    enum ProbeKind {
        PK_NONE,
        PK_AM_KNEE1,
        PK_AM_KNEE2,
        PK_AM_TRIM,
        PK_FM_TRIM
    };

    gaintable::Table t_;
    gainscan::Result r_;
    bool am_ = false;
    int winDur_ = 4;

    State state_ = WAIT_LOCK;
    bool skipImmediate_ = false;
    bool done_ = false;
    int probes_ = 0;

    int baseG_ = -1;
    int winLo_ = 0;
    int winHi_ = 0;
    std::vector<int> triedGains_;

    // Wait / settle tracking
    bool hasWaitStart_ = false;
    double waitStartT_ = 0.0;
    int waitTicks_ = 0;
    int settleLeft_ = 0;

    // Active window accumulator
    Tick winStart_{};
    Tick prevTick_{};
    bool hasWinStart_ = false;
    int winTicks_ = 0;
    int winResets_ = 0;
    bool winLostSync_ = false;
    float winClipMax_ = 0.0f;
    double winRmsSum_ = 0.0; int winRmsCnt_ = 0;
    double winCarSum_ = 0.0; int winCarCnt_ = 0;
    double winMerLSum_ = 0.0, winMerUSum_ = 0.0; int winMerCnt_ = 0;

    // Base & FM/AM probe state
    detail::WindowStats base_{};
    detail::FmMerMode fmMode_ = detail::FM_BOTH;
    bool seenP3_ = false;
    bool amTrimP1Clean_ = false;
    int amTrimDir_ = 30;
    int amTrimAllowedDir_ = 0;         // 0 = both, +1 = up only (below-knee P3), -1 = down only (>=40 dB P3)
    int fmDirs_[2] = { 30, -30 };
    int fmDirIdx_ = 0;

    // Active / queued probe
    ProbeKind probeKind_ = PK_NONE;
    int probeGain_ = -1;
    int probeSkipLeft_ = 0;
    ProbeKind nextProbeKind_ = PK_NONE;
    int nextProbeGain_ = -1;
    Reason nextProbeReason_ = TRIM;
    char nextProbeMetrics_[64] = {0};
    char nextProbeLine_[160] = {0};
    char finishLine_[160] = {0};

    Baseline baseline_{};

    bool wasTried(int g) const {
        for (int x : triedGains_) if (x == g) return true;
        return false;
    }

    void beginWindow(const Tick &k) {
        winStart_ = k;
        prevTick_ = k;
        hasWinStart_ = true;
        winTicks_ = 0;
        winResets_ = 0;
        winLostSync_ = false;
        winClipMax_ = 0.0f;
        winRmsSum_ = 0.0; winRmsCnt_ = 0;
        winCarSum_ = 0.0; winCarCnt_ = 0;
        winMerLSum_ = 0.0; winMerUSum_ = 0.0; winMerCnt_ = 0;
    }

    // Returns false if the window restarted too many times.
    bool accumulateTick(const Tick &k) {
        if (!hasWinStart_) { beginWindow(k); return true; }
        if (detail::countersRegressed(k, prevTick_, am_)) {
            winResets_++;
            const int resets = winResets_;
            beginWindow(k);
            winResets_ = resets;
            return winResets_ <= detail::MAX_WIN_RESETS;
        }

        if (!k.synced) winLostSync_ = true;
        if (k.clipRate >= 0.0f && k.clipRate > winClipMax_) winClipMax_ = k.clipRate;
        if (k.rmsDbfs > -98.0f) { winRmsSum_ += k.rmsDbfs; winRmsCnt_++; }
        if (!am_ && k.carDb > detail::FM_CAR_INVALID) { winCarSum_ += k.carDb; winCarCnt_++; }
        if (!am_ && k.merCount > prevTick_.merCount &&
            std::isfinite(k.merLower) && std::isfinite(k.merUpper)) {
            winMerLSum_ += k.merLower;
            winMerUSum_ += k.merUpper;
            winMerCnt_++;
        }

        prevTick_ = k;
        winTicks_++;
        return true;
    }

    detail::WindowStats finalizeWindow(const Tick &end, bool decideFmMode) {
        detail::WindowStats st;
        st.lostSync = winLostSync_;
        st.clipMax  = winClipMax_;
        st.clippedOut = (winClipMax_ >= detail::CLIP_LIMIT);
        if (winRmsCnt_ > 0) { st.hasRms = true; st.rmsMean = (float)(winRmsSum_ / winRmsCnt_); }
        if (winCarCnt_ > 0) { st.hasCar = true; st.carMean = (float)(winCarSum_ / winCarCnt_); }

        const double dt = (end.t > winStart_.t + 0.1) ? (end.t - winStart_.t) : (double)std::max(1, winTicks_);

        if (!am_) {
            if (winMerCnt_ > 0) {
                st.hasMer = true;
                st.merL = (float)(winMerLSum_ / winMerCnt_);
                st.merU = (float)(winMerUSum_ / winMerCnt_);
                if (decideFmMode) fmMode_ = chooseFmMerMode(st.merL, st.merU);
                st.eEff = detail::evalFmEff(st.merL, st.merU, fmMode_);
            }
            const int dBerCnt = end.berCount - winStart_.berCount;
            const double dBerSum = end.berSum - winStart_.berSum;
            if (dBerCnt > 0 && dBerSum >= 0.0 && std::isfinite(dBerSum)) {
                st.hasBer = true;
                st.ber = std::clamp((float)(dBerSum / dBerCnt), 0.0f, 1.0f);
            }
            st.crcErr  = std::max(0LL, end.crcErrors - winStart_.crcErrors);
            st.crcRate = (float)((double)st.crcErr / dt);
            st.hasData = st.hasMer && !st.lostSync;
        } else {
            const AmCounts &a = end.am, &b = winStart_.am;
            const double dP1Bits = a.p1Bits - b.p1Bits;
            const double dP1Err  = a.p1Errors - b.p1Errors;
            const long long dPkt0   = a.pkt[0] - b.pkt[0];
            const long long dPktOk0 = a.pktOk[0] - b.pktOk[0];
            const long long dPkt1   = a.pkt[1] - b.pkt[1];
            const int dP3Frames = a.p3Frames - b.p3Frames;
            const double dP3Bits = a.p3Bits - b.p3Bits;

            const bool hasP1Bits = (dP1Bits > 0.0);
            if (hasP1Bits) st.p1Ber = std::clamp((float)(dP1Err / dP1Bits), 0.0f, 1.0f);
            if (dPkt0 > 0) {
                st.hasP1Pkt = true;
                st.p1Crc = std::clamp((float)((double)dPktOk0 / (double)dPkt0), 0.0f, 1.0f);
            }
            const double dPlCnt = a.merCount[0] - b.merCount[0];
            const double dPuCnt = a.merCount[1] - b.merCount[1];
            const double dPlErr = a.merErr[0] - b.merErr[0];
            const double dPuErr = a.merErr[1] - b.merErr[1];
            st.hasP1Mer  = detail::merFromSums(dPlCnt + dPuCnt, dPlErr + dPuErr, st.p1Mer);
            st.hasSecMer = detail::merFromSums(a.merCount[2] - b.merCount[2],
                                               a.merErr[2] - b.merErr[2], st.secMer);
            st.hasTerMer = detail::merFromSums(a.merCount[3] - b.merCount[3],
                                               a.merErr[3] - b.merErr[3], st.terMer);
            st.p3Decoded = (dPkt1 > 0);
            st.p3Present = seenP3_ || dP3Frames > 0 || st.p3Decoded || dP3Bits > 0.0;
            st.hasData   = hasP1Bits && !st.lostSync;
        }
        return st;
    }

    detail::FmMerMode chooseFmMerMode(float merL, float merU) const {
        // Decoded one-sided rule takes precedence (section 2.3).
        if (std::fabs(merL - merU) > 6.0f && std::min(merL, merU) < 2.0f)
            return (merL >= merU) ? detail::FM_LOWER : detail::FM_UPPER;
        // Otherwise honour stage-1 sideband mode when it agrees with the stronger decoded side.
        if (r_.sbMode == 'L' && (merL >= merU || merU < 2.0f)) return detail::FM_LOWER;
        if (r_.sbMode == 'U' && (merU >= merL || merL < 2.0f)) return detail::FM_UPPER;
        return detail::FM_BOTH;
    }

    void saveBaseline() {
        baseline_ = Baseline{};
        baseline_.valid   = base_.hasData;
        baseline_.gain    = baseG_;
        baseline_.clipMax = base_.clipMax;
        baseline_.rmsMean = base_.hasRms ? base_.rmsMean : r_.rmsDbfs;
        baseline_.carMean = base_.hasCar ? base_.carMean : (baseG_ == r_.gain ? r_.carDb : -99.0f);
        if (!am_) {
            baseline_.fmEffMer    = base_.eEff;
            baseline_.fmMerLower  = base_.merL;
            baseline_.fmMerUpper  = base_.merU;
            baseline_.fmBer       = base_.ber;
            baseline_.fmCrcRate   = base_.crcRate;
            baseline_.fmCrcErrors = base_.crcErr;
            baseline_.fmMerMode   = detail::fmModeChar(fmMode_);
        } else {
            baseline_.amP1Ber     = base_.p1Ber;
            baseline_.amP1Crc     = base_.p1Crc;
            baseline_.amP1Mer     = base_.p1Mer;
            baseline_.amSecMer    = base_.secMer;
            baseline_.amP3Present = base_.p3Present;
        }
    }

    Action finishNow(const char *msg) {
        saveBaseline();
        done_ = true;
        Action a;
        a.kind = Action::DONE;
        a.gain = baseG_;
        if (msg && msg[0]) std::snprintf(a.line, sizeof(a.line), "%s", msg);
        else std::snprintf(a.line, sizeof(a.line), "stage 2: done %.1f, %d probe%s",
                           baseG_ * 0.1f, probes_, probes_ == 1 ? "" : "s");
        return a;
    }

    // Find a valid untried real table step inside [winLo_, winHi_] in `dir` (+-30 tenths).
    int findWindowStep(int fromG, int dirTenths) const {
        int g = (dirTenths > 0)
                    ? gaintable::nextStepAtLeast(t_, fromG + dirTenths)
                    : gaintable::prevStepAtMost(t_, fromG + dirTenths);
        if (dirTenths > 0 && g > winHi_) g = gaintable::prevStepAtMost(t_, winHi_);
        if (dirTenths < 0 && g < winLo_) g = gaintable::nextStepAtLeast(t_, winLo_);
        if (g < winLo_ || g > winHi_) return -1;
        if (std::abs(g - fromG) < detail::MIN_STEP_TENTHS) return -1;
        if (wasTried(g)) return -1;
        return g;
    }

    Action startProbe(ProbeKind pk, int gTry, Reason rsn, const char *metrics, const char *line) {
        probeKind_ = pk;
        probeGain_ = gTry;
        probeSkipLeft_ = am_ ? 2 : 1;  // AM frames are 1.49 s: 2 ticks clears any mixed-gain frame
        probes_++;
        triedGains_.push_back(gTry);
        state_ = PROBE_SKIP;
        hasWinStart_ = false;
        Action a;
        a.kind   = Action::SET;
        a.gain   = gTry;
        a.reason = rsn;
        if (metrics) std::snprintf(a.metrics, sizeof(a.metrics), "%s", metrics);
        if (line)    std::snprintf(a.line, sizeof(a.line), "%s", line);
        return a;
    }

    Action walkBack(const char *metrics, const char *line, bool queueNext,
                    ProbeKind nextPk = PK_NONE, int nextG = -1, Reason nextRsn = TRIM,
                    const char *nextMet = nullptr, const char *nextLn = nullptr) {
        Action a;
        a.kind   = Action::SET;
        a.gain   = baseG_;
        a.reason = BACK;
        if (metrics) std::snprintf(a.metrics, sizeof(a.metrics), "%s", metrics);
        if (line)    std::snprintf(a.line, sizeof(a.line), "%s", line);
        if (queueNext && nextG >= 0) {
            state_ = AFTER_BACK_NEXT_PROBE;
            nextProbeKind_   = nextPk;
            nextProbeGain_   = nextG;
            nextProbeReason_ = nextRsn;
            std::snprintf(nextProbeMetrics_, sizeof(nextProbeMetrics_), "%s", nextMet ? nextMet : "");
            std::snprintf(nextProbeLine_, sizeof(nextProbeLine_), "%s", nextLn ? nextLn : "");
        } else {
            state_ = FINISHING;
            std::snprintf(finishLine_, sizeof(finishLine_), "stage 2: done %.1f, %d probe%s",
                          baseG_ * 0.1f, probes_, probes_ == 1 ? "" : "s");
        }
        return a;
    }

    Action handleWaitLock(const Tick &k) {
        if (!hasWaitStart_) {
            hasWaitStart_ = true;
            waitStartT_ = (k.t <= 1.5) ? 0.0 : (k.t - 1.0);
            waitTicks_ = 0;
        }
        waitTicks_++;
        if (k.synced) {
            state_ = SETTLE_BASE;
            settleLeft_ = winDur_;     // settle 4 s FM / 5 s AM after first sync
            return Action{};
        }
        if (k.t - waitStartT_ >= detail::LOCK_TIMEOUT_S - 1e-6 || waitTicks_ >= 8) {
            return finishNow("stage 2: no lock in 8 s");
        }
        return Action{};
    }

    Action handleSettleBase(const Tick &k) {
        if (!k.synced) {
            state_ = WAIT_LOCK;
            if (k.t - waitStartT_ >= detail::LOCK_TIMEOUT_S - 1e-6 || waitTicks_ >= 8)
                return finishNow("stage 2: no lock in 8 s");
            return Action{};
        }
        settleLeft_--;
        if (settleLeft_ <= 0) {
            // AM: snapshot before the first post-diversity frame arrives so Frame 1 is included in base.
            beginWindow(k);
            state_ = MEASURE_BASE;
        }
        return Action{};
    }

    Action handleMeasureBase(const Tick &k) {
        if (!accumulateTick(k)) {
            return finishNow("stage 2: counter reset in base");
        }
        if (am_) {
            const int dFrames = k.am.frames - winStart_.am.frames;
            if (winTicks_ < 4) return Action{};
            if (dFrames < 3 && winTicks_ < 8 && (k.am.frames > 0 || k.am.p1Bits <= winStart_.am.p1Bits))
                return Action{};
        } else {
            if (winTicks_ < winDur_) return Action{};
        }

        base_ = finalizeWindow(k, /*decideFmMode=*/!am_);
        const bool amAboveKnee = am_ && (r_.hasKnee() ? baseG_ > r_.knee + detail::MIN_STEP_TENTHS
                                                      : baseG_ >= detail::AM_HIGH_GAIN_TENTHS);

        if (!base_.hasData && !amAboveKnee) {
            return finishNow("stage 2: no decoded data in base");
        }

        if (am_) return decideAfterAmBase();
        return decideAfterFmBase();
    }

    Action decideAfterAmBase() {
        // A1: AM knee down-check when picked > 1.5 dB above AM carrier knee and P1 is not already clean.
        const bool topShelf = baseG_ >= detail::AM_HIGH_GAIN_TENTHS;
        if (!amIsP1Clean(base_) &&
            (r_.hasKnee() ? baseG_ > r_.knee + detail::MIN_STEP_TENTHS : topShelf)) {
            int gKnee = r_.hasKnee() ? gaintable::nearest(t_, r_.knee) : t_.gMin;
            if (baseG_ - gKnee > detail::AM_KNEE_MAX_DROP && baseG_ >= detail::AM_HIGH_GAIN_TENTHS)
                gKnee = gaintable::nextStepAtLeast(t_, baseG_ - detail::AM_KNEE_MAX_DROP);
            if (baseG_ - gKnee >= detail::MIN_STEP_TENTHS &&
                baseG_ - gKnee <= detail::AM_KNEE_MAX_DROP && !wasTried(gKnee)) {
                char met[64], ln[160];
                std::snprintf(met, sizeof(met), "base ber=%.1f%% mer=%.1f",
                              base_.p1Ber * 100.0f, base_.p1Mer);
                std::snprintf(ln, sizeof(ln), "stage 2: try knee %.1f (from %.1f, ber %.3f)",
                              gKnee * 0.1f, baseG_ * 0.1f, base_.p1Ber);
                return startProbe(PK_AM_KNEE1, gKnee, KNEE, met, ln);
            }
        }
        return decideAmTrim(/*initDir=*/false);
    }

    bool amIsP1Clean(const detail::WindowStats &st, bool settled = true) const {
        if (!st.hasData || st.clipMax >= detail::CLIP_LIMIT) return false;
        if (!settled && st.hasP1Mer) return st.p1Mer >= 15.5f;
        if (st.hasP1Pkt && st.p1Crc < 0.99f) return false;
        if (st.hasP1Mer) return st.p1Mer >= 15.5f && st.p1Ber < 0.075f;
        return st.hasP1Pkt && st.p1Ber < 0.075f;
    }

    bool amIsAllClean(const detail::WindowStats &st, bool settled = true) const {
        if (!amIsP1Clean(st, settled)) return false;
        if (!st.p3Present) return true;
        if (st.hasSecMer && st.secMer >= 12.5f) return true;
        // Skip P3-only trims when tertiary is deep below threshold and no P3 decodes,
        // unless below the knee (allow up-only) or in the saturated >=40 dB region (allow 1 down-only).
        if (!st.p3Decoded && st.hasTerMer && st.terMer < -1.0f &&
            r_.hasKnee() && baseG_ >= r_.knee && baseG_ < detail::AM_HIGH_GAIN_TENTHS)
            return true;
        return false;
    }

    int computeAmTrimAllowedDir(const detail::WindowStats &st, bool settled = true) const {
        if (!amIsP1Clean(st, settled) || !st.p3Present || st.p3Decoded ||
            !st.hasTerMer || st.terMer >= -1.0f)
            return 0;
        if (baseG_ >= detail::AM_HIGH_GAIN_TENTHS) return -1;   // top shelf: down, knee known or not
        return (r_.hasKnee() && baseG_ >= r_.knee) ? -1 : +1;
    }

    bool pickNextAmTrimTarget(int &gOut) {
        if (probes_ >= detail::MAX_PROBES) return false;
        if (amTrimAllowedDir_ < 0) {
            const int gFloor = gaintable::nextStepAtLeast(t_, std::max(t_.gMin, baseG_ - detail::AM_KNEE_MAX_DROP));
            const int gCeil  = gaintable::prevStepAtMost(t_, baseG_ - detail::TRIM_STEP_TENTHS);
            if (gCeil < t_.gMin || gFloor > gCeil) return false;
            const int target = r_.hasKnee() ? std::clamp(r_.knee, gFloor, gCeil) : gFloor;
            const int g = gaintable::nearest(t_, target);
            if (g < t_.gMin || baseG_ - g < detail::MIN_STEP_TENTHS || wasTried(g)) return false;
            gOut = g;
            return true;
        }
        if (amTrimAllowedDir_ > 0) {
            amTrimDir_ = detail::TRIM_STEP_TENTHS;
            int g = findWindowStep(baseG_, amTrimDir_);
            if (g >= 0) { gOut = g; return true; }
            return false;
        }
        int g = findWindowStep(baseG_, amTrimDir_);
        if (g >= 0) { gOut = g; return true; }
        amTrimDir_ = -amTrimDir_;
        g = findWindowStep(baseG_, amTrimDir_);
        if (g >= 0) { gOut = g; return true; }
        return false;
    }

    Action decideAmTrim(bool initDir) {
        if (amIsAllClean(base_)) {
            char ln[160];
            std::snprintf(ln, sizeof(ln), "stage 2: clean, keep %.1f (ber %.3f)",
                          baseG_ * 0.1f, base_.p1Ber);
            return finishNow(ln);
        }
        amTrimP1Clean_ = amIsP1Clean(base_);
        amTrimAllowedDir_ = computeAmTrimAllowedDir(base_);
        if (!initDir) {
            amTrimDir_ = (baseG_ < winHi_ - detail::MIN_STEP_TENTHS)
                             ? detail::TRIM_STEP_TENTHS : -detail::TRIM_STEP_TENTHS;
        }
        int gTry = -1;
        if (!pickNextAmTrimTarget(gTry)) return finishNow(nullptr);

        char met[64], ln[160];
        if (!amTrimP1Clean_) {
            std::snprintf(met, sizeof(met), "base ber=%.1f%% mer=%.1f",
                          base_.p1Ber * 100.0f, base_.p1Mer);
            std::snprintf(ln, sizeof(ln), "stage 2: try trim %.1f (from %.1f, ber %.3f)",
                          gTry * 0.1f, baseG_ * 0.1f, base_.p1Ber);
        } else {
            std::snprintf(met, sizeof(met), "base ms=%.1f mer=%.1f",
                          base_.secMer, base_.p1Mer);
            std::snprintf(ln, sizeof(ln), "stage 2: try trim %.1f (from %.1f, ms %.1f)",
                          gTry * 0.1f, baseG_ * 0.1f, base_.secMer);
        }
        return startProbe(PK_AM_TRIM, gTry, TRIM, met, ln);
    }

    Action decideAfterFmBase() {
        // FM clean skip (section 2.3): one-sided stations ignore combined BER (dead sideband inflates it).
        const bool berClean = (fmMode_ != detail::FM_BOTH)
                                  ? true
                                  : (base_.hasBer && base_.ber < 0.005f);
        if (base_.hasData && berClean &&
            base_.eEff >= 11.0f && base_.crcErr == 0 && base_.clipMax < detail::CLIP_LIMIT) {
            char ln[160];
            std::snprintf(ln, sizeof(ln), "stage 2: clean, keep %.1f (eff %.1f ber %.3f)",
                          baseG_ * 0.1f, base_.eEff, base_.ber);
            return finishNow(ln);
        }

        if (baseG_ >= winHi_ - detail::MIN_STEP_TENTHS) {
            fmDirs_[0] = -detail::TRIM_STEP_TENTHS;
            fmDirs_[1] =  detail::TRIM_STEP_TENTHS;
        } else {
            fmDirs_[0] =  detail::TRIM_STEP_TENTHS;
            fmDirs_[1] = -detail::TRIM_STEP_TENTHS;
        }
        fmDirIdx_ = 0;

        int gTry = -1;
        if (!pickNextFmTarget(gTry)) return finishNow(nullptr);

        char met[64], ln[160];
        std::snprintf(met, sizeof(met), "base eff=%.1f ber=%.1f%%",
                      base_.eEff, base_.ber * 100.0f);
        std::snprintf(ln, sizeof(ln), "stage 2: try trim %.1f (from %.1f, eff %.1f)",
                      gTry * 0.1f, baseG_ * 0.1f, base_.eEff);
        return startProbe(PK_FM_TRIM, gTry, TRIM, met, ln);
    }

    bool pickNextFmTarget(int &gOut) {
        while (fmDirIdx_ < 2 && probes_ < detail::MAX_PROBES) {
            const int dir = fmDirs_[fmDirIdx_++];
            const int g = findWindowStep(baseG_, dir);
            if (g >= 0) { gOut = g; return true; }
        }
        return false;
    }

    Action handleProbeSkip(const Tick &k) {
        // Drop 1 tick FM / 2 ticks AM after SET (covers lag + AM 1.49 s frame boundary).
        if (probeSkipLeft_ > 1) {
            probeSkipLeft_--;
            return Action{};
        }
        beginWindow(k);
        state_ = PROBE_MEASURE;
        return Action{};
    }

    Action handleProbeMeasure(const Tick &k) {
        if (!accumulateTick(k)) {
            detail::WindowStats failSt;
            failSt.hasData = false;
            return evaluateProbe(failSt, "reset");
        }
        // Early clip exit: clipRate >= 1e-4 already guarantees the probe loses.
        if (k.clipRate >= detail::CLIP_LIMIT) {
            detail::WindowStats st = finalizeWindow(k, /*decideFmMode=*/false);
            return evaluateProbe(st, "clip");
        }
        if (am_) {
            const int dFrames = k.am.frames - winStart_.am.frames;
            const bool needP3 = (probeKind_ == PK_AM_TRIM && amTrimP1Clean_);
            const int minTicks  = needP3 ? 4 : 3;
            const int maxTicks  = needP3 ? 5 : 4;
            const int minFrames = needP3 ? 3 : 2;
            if (winTicks_ < minTicks) return Action{};
            if (dFrames < minFrames && winTicks_ < maxTicks &&
                (k.am.frames > 0 || k.am.p1Bits <= winStart_.am.p1Bits))
                return Action{};
        } else {
            if (winTicks_ < winDur_) return Action{};
        }

        detail::WindowStats st = finalizeWindow(k, /*decideFmMode=*/false);
        return evaluateProbe(st, nullptr);
    }

    Action evaluateProbe(const detail::WindowStats &st, const char *earlyReason) {
        if (am_) return evaluateAmProbe(st, earlyReason);
        return evaluateFmProbe(st, earlyReason);
    }

    void formatAmFailMetrics(char *met, size_t n, const detail::WindowStats &st, const char *early) const {
        if (early && std::strcmp(early, "clip") == 0)
            std::snprintf(met, n, "clip=%.1e", st.clipMax);
        else if (st.lostSync)
            std::snprintf(met, n, "lost sync");
        else if (!st.hasData)
            std::snprintf(met, n, "no data");
        else
            std::snprintf(met, n, "ber=%.1f%%->%.1f%% mer=%.1f->%.1f",
                          base_.p1Ber * 100.0f, st.p1Ber * 100.0f, base_.p1Mer, st.p1Mer);
    }

    Action evaluateAmProbe(const detail::WindowStats &st, const char *early) {
        if (probeKind_ == PK_AM_KNEE1) {
            if (detail::amP1Better(st, base_)) {
                const float oldBer = base_.p1Ber;
                const float oldMer = base_.p1Mer;
                base_ = st;
                baseG_ = probeGain_;

                // A1 follow-up step down if knee won and P1 MER is still below clean (avoid lagged BER).
                const bool stillWeak = base_.hasP1Mer ? (base_.p1Mer < 15.5f) : (base_.p1Ber >= 0.075f);
                const int gDn = gaintable::prevStepAtMost(t_, baseG_ - detail::AM_KNEE2_DROP);
                if (probes_ < detail::MAX_PROBES && gDn >= t_.gMin &&
                    baseG_ - gDn >= detail::AM_KNEE2_MIN_DROP &&
                    stillWeak && !wasTried(gDn)) {
                    char met[64], ln[160];
                    std::snprintf(met, sizeof(met), "ber=%.1f%%->%.1f%% mer=%.1f->%.1f",
                                  oldBer * 100.0f, base_.p1Ber * 100.0f, oldMer, base_.p1Mer);
                    std::snprintf(ln, sizeof(ln),
                                  "stage 2: knee %.1f wins (ber %.3f->%.3f), try %.1f",
                                  baseG_ * 0.1f, oldBer, base_.p1Ber, gDn * 0.1f);
                    return startProbe(PK_AM_KNEE2, gDn, KNEE, met, ln);
                }
                char ln[160];
                std::snprintf(ln, sizeof(ln), "stage 2: knee %.1f wins (ber %.3f->%.3f)",
                              baseG_ * 0.1f, oldBer, base_.p1Ber);
                return finishNow(ln);
            }

            // Knee1 lost -> walk back; check if remaining trim should run.
            char met[64], ln[160];
            formatAmFailMetrics(met, sizeof(met), st, early);
            std::snprintf(ln, sizeof(ln), "stage 2: knee %.1f lost (%s), back to %.1f",
                          probeGain_ * 0.1f, met, baseG_ * 0.1f);

            if (!amIsAllClean(base_) && probes_ < detail::MAX_PROBES) {
                amTrimP1Clean_ = amIsP1Clean(base_);
                amTrimAllowedDir_ = computeAmTrimAllowedDir(base_);
                amTrimDir_ = (baseG_ < winHi_ - detail::MIN_STEP_TENTHS)
                                 ? detail::TRIM_STEP_TENTHS : -detail::TRIM_STEP_TENTHS;
                int gNext = -1;
                if (pickNextAmTrimTarget(gNext)) {
                    char nMet[64], nLn[160];
                    if (!amTrimP1Clean_) {
                        std::snprintf(nMet, sizeof(nMet), "base ber=%.1f%% mer=%.1f",
                                      base_.p1Ber * 100.0f, base_.p1Mer);
                        std::snprintf(nLn, sizeof(nLn), "stage 2: try trim %.1f (from %.1f, ber %.3f)",
                                      gNext * 0.1f, baseG_ * 0.1f, base_.p1Ber);
                    } else {
                        std::snprintf(nMet, sizeof(nMet), "base ms=%.1f mer=%.1f",
                                      base_.secMer, base_.p1Mer);
                        std::snprintf(nLn, sizeof(nLn), "stage 2: try trim %.1f (from %.1f, ms %.1f)",
                                      gNext * 0.1f, baseG_ * 0.1f, base_.secMer);
                    }
                    return walkBack(met, ln, true, PK_AM_TRIM, gNext, TRIM, nMet, nLn);
                }
            }
            return walkBack(met, ln, false);
        }

        if (probeKind_ == PK_AM_KNEE2) {
            if (detail::amP1Better(st, base_)) {
                const float oldBer = base_.p1Ber;
                base_ = st;
                baseG_ = probeGain_;
                char ln[160];
                std::snprintf(ln, sizeof(ln), "stage 2: knee %.1f wins (ber %.3f->%.3f)",
                              baseG_ * 0.1f, oldBer, base_.p1Ber);
                return finishNow(ln);
            }
            char met[64], ln[160];
            formatAmFailMetrics(met, sizeof(met), st, early);
            std::snprintf(ln, sizeof(ln), "stage 2: knee %.1f lost (%s), back to %.1f",
                          probeGain_ * 0.1f, met, baseG_ * 0.1f);
            return walkBack(met, ln, false);
        }

        // PK_AM_TRIM
        bool win = false;
        if (st.hasData && !st.lostSync && st.clipMax < detail::CLIP_LIMIT) {
            if (!amTrimP1Clean_) {
                win = detail::amP1Better(st, base_);
            } else {
                const bool p1Held = (st.hasP1Mer && base_.hasP1Mer)
                                        ? (st.p1Mer >= base_.p1Mer - 1.0f)
                                        : (st.p1Ber <= base_.p1Ber + 0.010f);
                win = st.hasSecMer && base_.hasSecMer &&
                      st.secMer >= base_.secMer + 1.0f && p1Held;
            }
        }
        if (win) {
            const float oldBer = base_.p1Ber;
            const float oldMs  = base_.secMer;
            base_ = st;
            baseG_ = probeGain_;
            if (probes_ < detail::MAX_PROBES && !amIsAllClean(base_, /*settled=*/false)) {
                amTrimP1Clean_ = amIsP1Clean(base_, /*settled=*/false);
                amTrimAllowedDir_ = computeAmTrimAllowedDir(base_, /*settled=*/false);
                int gNext = -1;
                if (pickNextAmTrimTarget(gNext)) {
                    char met[64], ln[160];
                    std::snprintf(met, sizeof(met), "ber=%.1f%% ms=%.1f",
                                  base_.p1Ber * 100.0f, base_.secMer);
                    std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f wins, try %.1f",
                                  baseG_ * 0.1f, gNext * 0.1f);
                    return startProbe(PK_AM_TRIM, gNext, TRIM, met, ln);
                }
            }
            char ln[160];
            if (!amTrimP1Clean_)
                std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f wins (ber %.3f->%.3f)",
                              baseG_ * 0.1f, oldBer, base_.p1Ber);
            else
                std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f wins (ms %.1f->%.1f)",
                              baseG_ * 0.1f, oldMs, base_.secMer);
            return finishNow(ln);
        }

        char met[64], ln[160];
        if (amTrimP1Clean_ && st.hasData && !st.lostSync && st.clipMax < detail::CLIP_LIMIT)
            std::snprintf(met, sizeof(met), "ms=%.1f->%.1f ber=%.1f%%",
                          base_.secMer, st.secMer, st.p1Ber * 100.0f);
        else
            formatAmFailMetrics(met, sizeof(met), st, early);
        std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f lost (%s), back to %.1f",
                      probeGain_ * 0.1f, met, baseG_ * 0.1f);

        if (amTrimAllowedDir_ == 0) {
            amTrimDir_ = -amTrimDir_;
            int gNext = -1;
            if (probes_ < detail::MAX_PROBES && pickNextAmTrimTarget(gNext)) {
                char nMet[64], nLn[160];
                std::snprintf(nMet, sizeof(nMet), "base ber=%.1f%% mer=%.1f",
                              base_.p1Ber * 100.0f, base_.p1Mer);
                std::snprintf(nLn, sizeof(nLn), "stage 2: try trim %.1f (from %.1f)",
                              gNext * 0.1f, baseG_ * 0.1f);
                return walkBack(met, ln, true, PK_AM_TRIM, gNext, TRIM, nMet, nLn);
            }
        }
        return walkBack(met, ln, false);
    }

    Action evaluateFmProbe(const detail::WindowStats &st, const char *early) {
        const float dg = (float)(probeGain_ - baseG_) * 0.1f;
        const float baseCar = base_.hasCar ? base_.carMean : (baseG_ == r_.gain ? r_.carDb : -99.0f);
        bool linOk = true;
        if (dg >= 5.0f && st.hasCar && baseCar > detail::FM_CAR_INVALID)
            linOk = ((st.carMean - baseCar) / dg >= 0.55f);

        bool win = false;
        if (st.hasData && !st.lostSync && st.clipMax < detail::CLIP_LIMIT && linOk) {
            win = (st.eEff >= base_.eEff + 1.0f) ||
                  (base_.crcErr > 0 && st.crcRate <= 0.6f * base_.crcRate &&
                   st.eEff >= base_.eEff + 0.3f);
        }

        if (win) {
            const float oldEff = base_.eEff;
            base_ = st;
            baseG_ = probeGain_;
            char ln[160];
            std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f wins (eff %.1f->%.1f)",
                          baseG_ * 0.1f, oldEff, base_.eEff);
            return finishNow(ln);
        }

        char met[64], ln[160];
        if (early && std::strcmp(early, "clip") == 0)
            std::snprintf(met, n_arr(met), "clip=%.1e", st.clipMax);
        else if (st.lostSync)
            std::snprintf(met, sizeof(met), "lost sync");
        else if (!st.hasData)
            std::snprintf(met, sizeof(met), "no data");
        else if (!linOk)
            std::snprintf(met, sizeof(met), "non-lin eff=%.1f->%.1f", base_.eEff, st.eEff);
        else
            std::snprintf(met, sizeof(met), "eff=%.1f->%.1f crc=%lld->%lld",
                          base_.eEff, st.eEff, base_.crcErr, st.crcErr);
        std::snprintf(ln, sizeof(ln), "stage 2: trim %.1f lost (%s), back to %.1f",
                      probeGain_ * 0.1f, met, baseG_ * 0.1f);

        int gNext = -1;
        if (pickNextFmTarget(gNext)) {
            char nMet[64], nLn[160];
            std::snprintf(nMet, sizeof(nMet), "base eff=%.1f ber=%.1f%%",
                          base_.eEff, base_.ber * 100.0f);
            std::snprintf(nLn, sizeof(nLn), "stage 2: try trim %.1f (from %.1f, eff %.1f)",
                          gNext * 0.1f, baseG_ * 0.1f, base_.eEff);
            return walkBack(met, ln, true, PK_FM_TRIM, gNext, TRIM, nMet, nLn);
        }
        return walkBack(met, ln, false);
    }

    static constexpr size_t n_arr(const char (&)[64]) { return 64; }

    Action handleAfterBackNextProbe() {
        return startProbe(nextProbeKind_, nextProbeGain_, nextProbeReason_,
                          nextProbeMetrics_, nextProbeLine_);
    }
};

}  // namespace gainstage2