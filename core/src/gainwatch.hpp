// gainwatch.hpp - runtime auto-gain watchdog W1-W5 (auto-gain 1.5.2, section 2.4, C6/C17/C20e/C22/C26).
//
// Pure 1 Hz stream-time state machine: no engine state, no I/O, no wall clock.
// Caller feeds Tick once per second of stream time starting after Stage 2 finishes, applies any
// Action::SET through its logged gain choke point, and logs Action::line.
//
// Rule priority (one action per tick, hold 1 tick after any SET):
//   W1: Hard clip-rate ceiling (>= 1e-3 -> -6 dB; >= 1e-4 in 2 of 3 s -> -3 dB), locks g_ceil_dyn.
//   W2: Relative overload jump-down (relative quality drop + RF hot, or AM A2 above-knee decoded
//       drop); verified over 3 s (FM) / 5 s (AM); escalating cooldown 60 -> 180 -> 600 s on revert.
//   W5: One-shot no-sync probe (from 8 s, never synced, hdDecoding, gain >= 7.7 dB); FM uses
//       car-floor (C26), AM uses C/N (C6); reverts in <= 4 s if quality falls or no overload sign;
//       up to 2 more -6 dB steps until t >= 24 s or >= 2.4 dB floor; sync at any moment ends W5.
//   W3: Fade-only up-move (car_10s <= base - 4 dB, or analog FM car-floor/RMS drop); unlocks
//       ceiling when rms_10s <= rms_at_ceil - 4 dB; escalating lockout 120 -> 300 -> 600 s on fail.
//   W4: Speculative MER/BER try (stationary std_15s(car) < 1.5 dB + marginal HD, FM MER in [1.0, 9.5));
//       alternates +-3 dB; starts at 180 s back-off if Stage 2 probed; 180 -> 600 -> off (reset on >= 6 dB RMS shift).
#pragma once

#include "gainscan.hpp"
#include "gainstage2.hpp"
#include "gaintable.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <vector>

namespace gainwatch {

struct Tick : gainstage2::Tick {       // reuse Stage2's Tick (t, gain, synced, clipRate, rmsDbfs, carDb, mer*, ber*,
                                       //   crcErrors, am) and add:
    float carFloorDb = -99.0f;         // FM: this second's car-floor (C23, 512-pt FFT slice); -99 = none
    float amCnDb = -99.0f;             // AM: this second's C/N (C6, W5's analog quality on AM); -99 = none
    float quietDb = -99.0f;            // FM quieting (S-meter; NOT a W2/W3/W5 trigger on analog FM, C26)
    bool hdDecoding = true;            // false = "Analog only": W5 off
    float cleanSbDb = -99.0f;          // optional FM clean-sideband SB (dB) for W5 sign (c); -99 = none
};

enum Reason { CLIP, OVERLOAD, QUIET_UP, NOSYNC_WALK, TRY, BACK };

struct Action {
    enum Kind { NONE, SET } kind = NONE;
    int gain = -1;                     // tenths, a real table step
    Reason reason = BACK;
    char metrics[64] = {0};            // short, for the gain log line
    char line[160] = {0};              // one engine-log line per decision
};

struct Counts {
    int w1 = 0, w2 = 0, w2Kept = 0, w3 = 0, w3Kept = 0, w4 = 0, w4Kept = 0, w5 = 0, back = 0;
};

namespace detail {

static constexpr float  CLIP_HARD           = 1e-3f;
static constexpr float  CLIP_LIMIT          = 1e-4f;
static constexpr float  CLIP_W3_MAX         = 1e-5f;
static constexpr float  INVALID_DB          = -90.0f;
static constexpr float  INVALID_RMS         = -98.0f;
static constexpr float  MER_CAP_DB          = 40.0f;
static constexpr int    MAX_HIST_S          = 15;
static constexpr int    MAX_WIN_RESETS      = 2;
static constexpr int    MIN_STEP_TENTHS     = 15;    // 1.5 dB minimum probe move
static constexpr int    STEP_3DB            = 30;
static constexpr int    STEP_6DB            = 60;
static constexpr int    W5_MIN_START_GAIN   = 77;    // 7.7 dB
static constexpr int    W5_FLOOR_GAIN       = 24;    // 2.4 dB floor (never below)
static constexpr int    AM_KNEE_MAX_DROP    = 150;   // 15.0 dB sanity cap on knee jump
static constexpr int    AM_HIGH_GAIN_TENTHS = 400;   // 40.0 dB: saturated top AM region for down-only P3 try
static constexpr int    W4_PERMANENT_OFF    = 999999;
static constexpr int    W4_STAGE2_BACKOFF_S = 180;   // initial W4 back-off when Stage 2 already probed
static constexpr float  FM_W4_MIN_MER_DB    = 1.0f;  // lower FM MER floor for W4 (block dropout noise)

inline bool validDb(float v)  { return std::isfinite(v) && v > INVALID_DB; }
inline bool validRms(float v) { return std::isfinite(v) && v > INVALID_RMS; }

inline float capacityCombinedMer(float merLDb, float merUDb) {
    const double gL = std::pow(10.0, (double)std::clamp(merLDb, -30.0f, MER_CAP_DB) * 0.1);
    const double gU = std::pow(10.0, (double)std::clamp(merUDb, -30.0f, MER_CAP_DB) * 0.1);
    const double gEff = std::sqrt((1.0 + gL) * (1.0 + gU)) - 1.0;
    return (float)(10.0 * std::log10(std::max(gEff, 1e-6)));
}

inline float evalFmEff(float merL, float merU, char mode) {
    if (mode == 'L') return merL;
    if (mode == 'U') return merU;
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
    const gainstage2::AmCounts &a = cur.am, &b = prev.am;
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

struct SecSample {
    double t = 0.0;
    bool   synced = false;
    float  clipRate = -1.0f;
    float  rmsDb = -99.0f;
    float  carDb = -99.0f;
    float  cfDb = -99.0f;
    float  cnDb = -99.0f;
    float  quietDb = -99.0f;
    float  cleanSbDb = -99.0f;

    // Per-second FM decoded deltas
    bool      hasFmMer = false;
    float     merL = -99.0f, merU = -99.0f, fmEff = -99.0f;
    bool      hasFmBer = false;
    float     fmBer = 1.0f;
    long long fmCrcErr = 0;

    // Per-second AM decoded deltas
    double    amP1Bits = 0.0, amP1Err = 0.0;
    long long amPkt0 = 0, amPktOk0 = 0, amPkt1 = 0;
    double    amMerCntP = 0.0, amMerErrP = 0.0;
    double    amMerCntS = 0.0, amMerErrS = 0.0;
    double    amMerCntT = 0.0, amMerErrT = 0.0;
};

struct WindowStats {
    bool  synced    = false;    // all ticks in window were synced
    bool  everSync  = false;    // any tick in window was synced
    bool  lostSync  = false;    // any tick in window was unsynced
    bool  hasData   = false;
    float clipMax   = 0.0f;
    float clipMean  = 0.0f;
    bool  hasRms    = false; float rmsMean   = -99.0f;
    bool  hasCar    = false; float carMean   = -99.0f;
    bool  hasCf     = false; float cfMean    = -99.0f;
    bool  hasCn     = false; float cnMean    = -99.0f;
    bool  hasQuiet  = false; float quietMean = -99.0f;
    bool  hasSb     = false; float sbMean    = -99.0f;

    // FM
    bool      hasMer  = false;
    float     merL    = -99.0f, merU = -99.0f, eEff = -99.0f;
    bool      hasBer  = false;
    float     ber     = 1.0f;
    long long crcErr  = 0;
    float     crcRate = 0.0f;

    // AM
    bool  hasP1Bits = false; float p1Ber  = 1.0f;
    bool  hasP1Pkt  = false; float p1Crc  = 0.0f;
    bool  hasP1Mer  = false; float p1Mer  = -99.0f;
    bool  hasSecMer = false; float secMer = -99.0f;
    bool  hasTerMer = false; float terMer = -99.0f;
    bool  p3Decoded = false;
};

inline bool amP1Better(const WindowStats &c, const WindowStats &r) {
    if (!c.hasData || c.lostSync || c.clipMax >= CLIP_LIMIT) return false;
    if (!r.hasData || r.lostSync) return true;
    // Decide short AM probes on zero-lag P1 MER (P1 BER lags ~4.5-6 s).
    if (c.hasP1Mer && r.hasP1Mer) return c.p1Mer >= r.p1Mer + 0.8f;
    if (c.p1Ber <= r.p1Ber - 0.010f) return true;
    if (c.hasP1Pkt && r.hasP1Pkt && c.p1Crc >= r.p1Crc + 0.020f && c.p1Ber <= r.p1Ber + 0.005f) return true;
    return false;
}

inline bool amP1Clean(const WindowStats &st) {
    if (!st.hasData || st.clipMax >= CLIP_LIMIT) return false;
    if (st.hasP1Pkt && st.p1Crc < 0.99f) return false;
    if (st.hasP1Mer) return st.p1Mer >= 15.5f && st.p1Ber < 0.075f;
    return st.hasP1Pkt && st.p1Ber < 0.075f;
}

inline float clampPrintDb(float v) {
    return std::isfinite(v) ? std::clamp(v, -99.0f, 99.0f) : -99.0f;
}

inline float clampPrintMer(float v) {
    return std::isfinite(v) ? std::clamp(v, -30.0f, MER_CAP_DB) : -30.0f;
}

inline void formatClipShort(float v, char *buf, size_t sz) {
    if (!std::isfinite(v) || v < 1e-6f) {
        std::snprintf(buf, sz, "0");
    } else {
        std::snprintf(buf, sz, "%.0e", v);
    }
}

}  // namespace detail

class Watch {
public:
    Watch(const gaintable::Table &t, const gainscan::Result &r,
          const gainstage2::Baseline *b, bool am, int stage2Probes = 0)
        : t_(t), r_(r), am_(am) {
        if (gaintable::isFixed(t_) || r_.kind == gainscan::FIXED ||
            r_.kind == gainscan::FAILED || r_.kind == gainscan::STUCK_FALLBACK ||
            r_.gain < 0) {
            disabled_ = true;
            curGain_ = (r_.gain >= 0) ? r_.gain : (t_.steps.empty() ? -1 : t_.steps[0]);
            gCeilDyn_ = curGain_;
            return;
        }

        const int initG = (b && b->valid && b->gain >= 0) ? b->gain : r_.gain;
        curGain_ = gaintable::nearest(t_, initG);

        // Dynamic ceiling seeded from Stage 1's clipHi (2.4).
        const int seededCeil = gaintable::nearest(t_, std::clamp(r_.clipHi, t_.gMin, t_.gMax));
        gCeilDyn_ = std::max(curGain_, seededCeil);
        gCeilLocked_ = (gCeilDyn_ < t_.gMax);

        // AM carrier knee from Stage 1.
        gAmKnee_ = am_ ? r_.knee : gainscan::NO_KNEE;

        // FM sideband mode.
        fmMode_ = (!am_ && b && b->valid) ? b->fmMerMode : r_.sbMode;
        if (fmMode_ != 'L' && fmMode_ != 'U') fmMode_ = 'B';

        // Seed RF & decoded baseline from Stage 2 Baseline if present, else provisionally from scan Result.
        if (b && b->valid) {
            hasHdBase_  = true;
            everSynced_ = true;
            clipBase_   = b->clipMax;
            if (detail::validRms(b->rmsMean)) { hasRmsBase_ = true; rmsBase_ = b->rmsMean; }
            else if (detail::validRms(r_.rmsDbfs)) { hasRmsBase_ = true; rmsBase_ = r_.rmsDbfs; }
            if (detail::validDb(b->carMean)) { hasCarBase_ = true; carBase_ = b->carMean; }
            else if (curGain_ == r_.gain && detail::validDb(r_.carDb)) { hasCarBase_ = true; carBase_ = r_.carDb; }
            if (!am_ && curGain_ == r_.gain && detail::validDb(r_.carFloorDb)) { hasCfBase_ = true; cfBase_ = r_.carFloorDb; }
            if (am_  && curGain_ == r_.gain && detail::validDb(r_.carFloorDb)) { hasCnBase_ = true; cnBase_ = r_.carFloorDb; }

            if (!am_) {
                eBase_       = b->fmEffMer;
                berBase_     = b->fmBer;
                crcRateBase_ = b->fmCrcRate;
                hasFmBerBase_ = true;
            } else {
                p1BerBase_  = b->amP1Ber;
                p1CrcBase_  = b->amP1Crc;
                p1MerBase_  = b->amP1Mer;
                hasP1MerBase_ = detail::validDb(b->amP1Mer);
                secMerBase_ = b->amSecMer;
                p3Present_  = b->amP3Present;
            }
            liveRfNeedsFill_ = (!hasCarBase_ || !hasRmsBase_ || (!am_ && !hasCfBase_) || (am_ && !hasCnBase_));
        } else {
            // No HD lock yet: provisional RF baseline from Stage 1, refined on first 3 live ticks.
            clipBase_ = 0.0f;
            if (detail::validRms(r_.rmsDbfs)) { hasRmsBase_ = true; rmsBase_ = r_.rmsDbfs; }
            if (detail::validDb(r_.carDb))    { hasCarBase_ = true; carBase_ = r_.carDb; }
            if (!am_ && detail::validDb(r_.carFloorDb)) { hasCfBase_ = true; cfBase_ = r_.carFloorDb; }
            if (am_  && detail::validDb(r_.carFloorDb)) { hasCnBase_ = true; cnBase_ = r_.carFloorDb; }
            liveRfNeedsRefresh_ = true;
        }

        rmsAtCeil_ = hasRmsBase_ ? rmsBase_ : -20.0f;
        w4Dir_ = (curGain_ < gCeilDyn_ - detail::MIN_STEP_TENTHS) ? detail::STEP_3DB : -detail::STEP_3DB;
        if (stage2Probes > 0) {
            w4Backoff_ = detail::W4_STAGE2_BACKOFF_S;
            if (am_) {
                amBerHold_ = 11;
                pendingAmBerBase_ = true;
            }
        }
    }

    Action tick(const Tick &k) {
        if (disabled_) {
            stableSecs_++;
            return Action{};
        }

        // Track cumulative P3 presence on AM.
        if (am_ && (k.am.p3Frames > 0 || k.am.pkt[1] > 0 || k.am.p3Bits > 0.0))
            p3Present_ = true;

        // Track global timers & sync history.
        if (k.synced) everSynced_ = true;
        if (secsSinceW3_ < 1000000) secsSinceW3_++;

        // Handle active probes first (W2 / W3 / W4 / W5).
        if (state_ != IDLE) {
            stableSecs_ = 0;
            Action a = handleActiveProbe(k);
            prevTick_ = k;
            hasPrevTick_ = true;
            return a;
        }

        // Post-change 1-tick settle hold (drops the first tick after any SET, C20e).
        if (postChangeHold_ > 0) {
            postChangeHold_--;
            stableSecs_ = 0;
            prevTick_ = k;
            hasPrevTick_ = true;
            return Action{};
        }

        decrementCooldowns();

        // Ingest this second's sample into the 15 s rolling history.
        const detail::SecSample s = makeSample(k);
        pushSample(s);
        prevTick_ = k;
        hasPrevTick_ = true;

        // Track sync / unsync streaks.
        if (k.synced) {
            syncStreak_++;
            syncLostStreak_ = 0;
        } else {
            syncStreak_ = 0;
            syncLostStreak_++;
        }

        // Update pending ceiling RMS after a W1 drop once 3 settled ticks arrive at the new gain.
        if (pendingCeilRms_ && (int)hist_.size() >= 3) {
            const detail::WindowStats w3 = summarizeHistory(3);
            if (w3.hasRms) { rmsAtCeil_ = w3.rmsMean; pendingCeilRms_ = false; }
        }

        // Refresh missing/provisional RF baseline from the first 3 live ticks.
        if ((liveRfNeedsRefresh_ || liveRfNeedsFill_) && (int)hist_.size() >= 3) {
            const detail::WindowStats w3 = summarizeHistory(3);
            if (liveRfNeedsRefresh_) {
                if (w3.hasRms) { hasRmsBase_ = true; rmsBase_ = w3.rmsMean; }
                if (w3.hasCar) { hasCarBase_ = true; carBase_ = w3.carMean; }
                if (!am_ && w3.hasCf) { hasCfBase_ = true; cfBase_ = w3.cfMean; }
                if (am_  && w3.hasCn) { hasCnBase_ = true; cnBase_ = w3.cnMean; }
                clipBase_ = w3.clipMean;
                if (gCeilLocked_ && hasRmsBase_) rmsAtCeil_ = rmsBase_;
                liveRfNeedsRefresh_ = false;
                liveRfNeedsFill_ = false;
            } else {
                if (!hasRmsBase_ && w3.hasRms) { hasRmsBase_ = true; rmsBase_ = w3.rmsMean; }
                if (!hasCarBase_ && w3.hasCar) { hasCarBase_ = true; carBase_ = w3.carMean; }
                if (!am_ && !hasCfBase_ && w3.hasCf) { hasCfBase_ = true; cfBase_ = w3.cfMean; }
                if (am_  && !hasCnBase_ && w3.hasCn) { hasCnBase_ = true; cnBase_ = w3.cnMean; }
                liveRfNeedsFill_ = false;
            }
        }

        // Build HD baseline 5 s after lock when none was handed over from Stage 2 (2.4).
        if (!hasHdBase_ && k.synced && syncStreak_ >= 5 && (int)hist_.size() >= 5) {
            const detail::WindowStats w5 = summarizeHistory(5);
            if (w5.hasData) captureBaselineFromStats(w5, /*wantHd=*/true);
        }

        // Refresh AM BER/CRC baseline once lagged BER from a prior gain change has drained.
        if (am_ && pendingAmBerBase_ && amBerHold_ == 0 && hasHdBase_ &&
            k.synced && syncStreak_ >= 5 && (int)hist_.size() >= 5) {
            const detail::WindowStats w5 = summarizeHistory(5);
            if (w5.hasP1Bits) {
                p1BerBase_ = w5.p1Ber;
                if (w5.hasP1Pkt) p1CrcBase_ = w5.p1Crc;
                pendingAmBerBase_ = false;
            }
        }

        // Reset W2 / W4 failure counters if |rms_3s - rms_base| >= 6 dB for 15 s (2.4).
        if ((int)hist_.size() >= 3 && hasRmsBase_) {
            const detail::WindowStats w3 = summarizeHistory(3);
            if (w3.hasRms && std::fabs(w3.rmsMean - rmsBase_) >= 6.0f) {
                rmsShiftStreak_++;
                if (rmsShiftStreak_ >= 15) {
                    w2Fails_ = 0; w2Cooldown_ = 0;
                    w4Fails_ = 0; w4Backoff_  = 0;
                    amDeepP3Tried_ = false;
                    rmsShiftStreak_ = 0;
                }
            } else {
                rmsShiftStreak_ = 0;
            }
        }

        // Rule priority: W1 > W2 > W5 > W3 > W4 (one action per tick).
        Action a = checkW1(k);
        if (a.kind == Action::SET) return a;

        a = checkW2(k);
        if (a.kind == Action::SET) return a;

        a = checkW5(k);
        if (a.kind == Action::SET) return a;

        a = checkW3(k);
        if (a.kind == Action::SET) return a;

        a = checkW4(k);
        if (a.kind == Action::SET) return a;

        // No action: count stable seconds (reset on clipping so S5 never saves a clipping gain).
        if (k.clipRate >= detail::CLIP_LIMIT) stableSecs_ = 0;
        else stableSecs_++;
        return Action{};
    }

    const Counts &counts() const { return counts_; }
    int  stableSeconds() const   { return stableSecs_; }
    bool busy() const            { return state_ != IDLE; }
    bool lastWasTry() const      { return lastWasTry_; }

    // Read-only state inspection (for S5 / diagnostics).
    int   currentGain() const    { return curGain_; }
    int   ceilGain() const       { return gCeilDyn_; }
    bool  hasHdBaseline() const  { return hasHdBase_; }
    float baseCarDb() const      { return carBase_; }
    float baseRmsDbfs() const    { return rmsBase_; }
    float baseCarFloorDb() const { return am_ ? cnBase_ : cfBase_; }

private:
    enum State { IDLE, PROBE_SKIP, PROBE_MEASURE };
    enum ProbeKind { PK_NONE, PK_W2_FM, PK_W2_AM, PK_W3, PK_W4_FM, PK_W4_AM, PK_W5 };

    gaintable::Table t_;
    gainscan::Result r_;
    bool am_ = false;
    bool disabled_ = false;

    State state_ = IDLE;
    Counts counts_{};
    int curGain_ = -1;
    int stableSecs_ = 0;
    bool lastWasTry_ = true;           // true initially (none since Stage 2) and after kept W2/W3/W4

    // Ceiling & knee state
    int   gCeilDyn_ = 0;
    bool  gCeilLocked_ = false;
    bool  pendingCeilRms_ = false;
    float rmsAtCeil_ = -20.0f;
    int   gAmKnee_ = gainscan::NO_KNEE;
    char  fmMode_ = 'B';
    bool  p3Present_ = false;

    // Anti-hunting timers & counters
    int postChangeHold_ = 0;
    int amBerHold_ = 0;
    bool pendingAmBerBase_ = false;
    int secsSinceW3_ = 9999;
    int w2Fails_ = 0, w2Cooldown_ = 0;
    int w3Fails_ = 0, w3Lockout_  = 0;
    int w4Fails_ = 0, w4Backoff_  = 0;
    int w4Dir_ = detail::STEP_3DB;
    bool amDeepP3Tried_ = false;
    bool probeW4DeepP3_ = false;
    int rmsShiftStreak_ = 0;
    bool everSynced_ = false;
    bool w5LatchedOff_ = false;
    int syncStreak_ = 0;
    int syncLostStreak_ = 0;

    // Baseline
    bool  hasHdBase_ = false;
    bool  hasCarBase_ = false, hasRmsBase_ = false, hasCfBase_ = false, hasCnBase_ = false;
    bool  hasFmBerBase_ = false, hasP1MerBase_ = false;
    bool  liveRfNeedsRefresh_ = false, liveRfNeedsFill_ = false;
    float carBase_ = -99.0f, rmsBase_ = -99.0f, cfBase_ = -99.0f, cnBase_ = -99.0f, clipBase_ = 0.0f;
    float eBase_ = -99.0f, berBase_ = 1.0f, crcRateBase_ = 0.0f;
    float p1BerBase_ = 1.0f, p1CrcBase_ = 0.0f, p1MerBase_ = -99.0f, secMerBase_ = -99.0f;

    // Rolling 1 Hz history (up to 15 s)
    Tick prevTick_{};
    bool hasPrevTick_ = false;
    std::deque<detail::SecSample> hist_;

    // Active probe state
    ProbeKind probeKind_ = PK_NONE;
    int probeDur_ = 3;
    int probeOldG_ = -1;
    int probeTryG_ = -1;
    detail::WindowStats probeOld_{};
    Tick probeWinStart_{};
    Tick probePrevTick_{};
    bool hasProbeWinStart_ = false;
    int  probeTicks_ = 0;
    int  probeSkipLeft_ = 0;
    int  probeResets_ = 0;
    std::vector<detail::SecSample> probeSamples_;

    // W5 multi-step walk state
    int w5Step_ = 0;                   // 1..3
    int w5OriginG_ = -1;               // gain before W5 started
    int w5BestG_ = -1;                 // best gain reached during W5 walk

    void decrementCooldowns() {
        if (w2Cooldown_ > 0) w2Cooldown_--;
        if (w3Lockout_  > 0) w3Lockout_--;
        if (w4Backoff_  > 0 && w4Backoff_ < detail::W4_PERMANENT_OFF) w4Backoff_--;
        if (amBerHold_  > 0) amBerHold_--;
    }

    void clearHistory() {
        hist_.clear();
        syncStreak_ = 0;
        syncLostStreak_ = 0;
        rmsShiftStreak_ = 0;
    }

    detail::SecSample makeSample(const Tick &k) {
        detail::SecSample s;
        s.t        = k.t;
        s.synced   = k.synced;
        s.clipRate = k.clipRate;
        s.rmsDb    = k.rmsDbfs;
        s.carDb    = k.carDb;
        s.cfDb     = k.carFloorDb;
        s.cnDb     = k.amCnDb;
        s.quietDb  = k.quietDb;
        s.cleanSbDb = k.cleanSbDb;

        if (!hasPrevTick_ || detail::countersRegressed(k, prevTick_, am_)) return s;

        if (!am_) {
            if (k.merCount > prevTick_.merCount &&
                std::isfinite(k.merLower) && std::isfinite(k.merUpper)) {
                if (fmMode_ == 'B' &&
                    std::fabs(k.merLower - k.merUpper) > 6.0f &&
                    std::min(k.merLower, k.merUpper) < 2.0f) {
                    fmMode_ = (k.merLower >= k.merUpper) ? 'L' : 'U';
                }
                s.hasFmMer = true;
                s.merL     = k.merLower;
                s.merU     = k.merUpper;
                s.fmEff    = detail::evalFmEff(k.merLower, k.merUpper, fmMode_);
            }
            const int dBerCnt = k.berCount - prevTick_.berCount;
            const double dBerSum = k.berSum - prevTick_.berSum;
            if (dBerCnt > 0 && dBerSum >= 0.0 && std::isfinite(dBerSum)) {
                s.hasFmBer = true;
                s.fmBer    = std::clamp((float)(dBerSum / dBerCnt), 0.0f, 1.0f);
            }
            s.fmCrcErr = std::max(0LL, k.crcErrors - prevTick_.crcErrors);
        } else {
            const auto &a = k.am, &b = prevTick_.am;
            s.amP1Bits  = std::max(0.0, a.p1Bits - b.p1Bits);
            s.amP1Err   = std::max(0.0, a.p1Errors - b.p1Errors);
            s.amPkt0     = std::max(0LL, a.pkt[0] - b.pkt[0]);
            s.amPktOk0   = std::max(0LL, a.pktOk[0] - b.pktOk[0]);
            s.amPkt1     = std::max(0LL, a.pkt[1] - b.pkt[1]);
            s.amMerCntP  = std::max(0.0, (a.merCount[0] - b.merCount[0]) + (a.merCount[1] - b.merCount[1]));
            s.amMerErrP  = std::max(0.0, (a.merErr[0] - b.merErr[0]) + (a.merErr[1] - b.merErr[1]));
            s.amMerCntS  = std::max(0.0, a.merCount[2] - b.merCount[2]);
            s.amMerErrS  = std::max(0.0, a.merErr[2] - b.merErr[2]);
            s.amMerCntT  = std::max(0.0, a.merCount[3] - b.merCount[3]);
            s.amMerErrT  = std::max(0.0, a.merErr[3] - b.merErr[3]);
        }
        return s;
    }

    void pushSample(const detail::SecSample &s) {
        hist_.push_back(s);
        while ((int)hist_.size() > detail::MAX_HIST_S) hist_.pop_front();
    }

    template <typename Container>
    detail::WindowStats summarizeRange(const Container &seq, int startIdx, int count) const {
        detail::WindowStats st;
        if (count <= 0) return st;
        st.synced = true;

        double clipSum = 0.0; int clipCnt = 0;
        double rmsSum = 0.0;  int rmsCnt = 0;
        double carSum = 0.0;  int carCnt = 0;
        double cfSum  = 0.0;  int cfCnt  = 0;
        double cnSum  = 0.0;  int cnCnt  = 0;
        double qSum   = 0.0;  int qCnt   = 0;
        double sbSum  = 0.0;  int sbCnt  = 0;

        double merLSum = 0.0, merUSum = 0.0, effSum = 0.0; int merCnt = 0;
        double berSum = 0.0; int berCnt = 0;
        long long crcSum = 0;

        double p1Bits = 0.0, p1Err = 0.0;
        long long pkt0 = 0, pktOk0 = 0;
        double merCntP = 0.0, merErrP = 0.0;
        double merCntS = 0.0, merErrS = 0.0;
        long long pkt1 = 0; double merCntT = 0.0, merErrT = 0.0;

        for (int i = startIdx; i < startIdx + count; i++) {
            const auto &s = seq[(size_t)i];
            if (s.synced) st.everSync = true;
            else { st.synced = false; st.lostSync = true; }

            if (s.clipRate >= 0.0f) {
                if (s.clipRate > st.clipMax) st.clipMax = s.clipRate;
                clipSum += s.clipRate;
                clipCnt++;
            }
            if (detail::validRms(s.rmsDb))   { rmsSum += s.rmsDb;   rmsCnt++; }
            if (detail::validDb(s.carDb))    { carSum += s.carDb;   carCnt++; }
            if (detail::validDb(s.cfDb))     { cfSum  += s.cfDb;    cfCnt++; }
            if (detail::validDb(s.cnDb))     { cnSum  += s.cnDb;    cnCnt++; }
            if (detail::validRms(s.quietDb)) { qSum   += s.quietDb; qCnt++; }
            if (detail::validDb(s.cleanSbDb)){ sbSum  += s.cleanSbDb; sbCnt++; }

            if (!am_) {
                if (s.hasFmMer) { merLSum += s.merL; merUSum += s.merU; effSum += s.fmEff; merCnt++; }
                if (s.hasFmBer) { berSum += s.fmBer; berCnt++; }
                crcSum += s.fmCrcErr;
            } else {
                p1Bits  += s.amP1Bits;
                p1Err   += s.amP1Err;
                pkt0    += s.amPkt0;
                pktOk0  += s.amPktOk0;
                merCntP += s.amMerCntP;
                merErrP += s.amMerErrP;
                merCntS += s.amMerCntS;
                merErrS += s.amMerErrS;
                pkt1     += s.amPkt1;
                merCntT  += s.amMerCntT;
                merErrT  += s.amMerErrT;
            }
        }

        if (clipCnt > 0) st.clipMean = (float)(clipSum / clipCnt);
        if (rmsCnt  > 0) { st.hasRms   = true; st.rmsMean   = (float)(rmsSum / rmsCnt); }
        if (carCnt  > 0) { st.hasCar   = true; st.carMean   = (float)(carSum / carCnt); }
        if (cfCnt   > 0) { st.hasCf    = true; st.cfMean    = (float)(cfSum  / cfCnt); }
        if (cnCnt   > 0) { st.hasCn    = true; st.cnMean    = (float)(cnSum  / cnCnt); }
        if (qCnt    > 0) { st.hasQuiet = true; st.quietMean = (float)(qSum   / qCnt); }
        if (sbCnt   > 0) { st.hasSb    = true; st.sbMean    = (float)(sbSum  / sbCnt); }

        if (!am_) {
            if (merCnt > 0) {
                st.hasMer = true;
                st.merL = (float)(merLSum / merCnt);
                st.merU = (float)(merUSum / merCnt);
                st.eEff = (float)(effSum  / merCnt);
            }
            if (berCnt > 0) {
                st.hasBer = true;
                st.ber = std::clamp((float)(berSum / berCnt), 0.0f, 1.0f);
            }
            st.crcErr  = crcSum;
            st.crcRate = (float)((double)crcSum / (double)count);
            st.hasData = st.hasMer && !st.lostSync;
        } else {
            if (p1Bits > 0.0) {
                st.hasP1Bits = true;
                st.p1Ber = std::clamp((float)(p1Err / p1Bits), 0.0f, 1.0f);
            }
            if (pkt0 > 0) {
                st.hasP1Pkt = true;
                st.p1Crc = std::clamp((float)((double)pktOk0 / (double)pkt0), 0.0f, 1.0f);
            }
            st.hasP1Mer  = detail::merFromSums(merCntP, merErrP, st.p1Mer);
            st.hasSecMer = detail::merFromSums(merCntS, merErrS, st.secMer);
            st.hasTerMer = detail::merFromSums(merCntT, merErrT, st.terMer);
            st.p3Decoded = (pkt1 > 0);
            st.hasData   = st.hasP1Bits && !st.lostSync;
        }
        return st;
    }

    detail::WindowStats summarizeHistory(int n) const {
        const int avail = (int)hist_.size();
        const int take = std::min(n, avail);
        return summarizeRange(hist_, avail - take, take);
    }

    bool isStationary() const {
        if ((int)hist_.size() < detail::MAX_HIST_S) return false;
        auto checkStd = [&](bool useCar) -> int {
            double sum = 0.0, sq = 0.0;
            int cnt = 0;
            for (const auto &s : hist_) {
                const float v = useCar ? s.carDb : s.rmsDb;
                if (useCar ? detail::validDb(v) : detail::validRms(v)) {
                    sum += v; sq += (double)v * v; cnt++;
                }
            }
            if (cnt < 10) return -1;
            const double mean = sum / cnt;
            const double var = std::max(0.0, sq / cnt - mean * mean);
            return (std::sqrt(var) < 1.5) ? 1 : 0;
        };
        const int c = checkStd(true);
        if (c >= 0) return c == 1;
        const int r = checkStd(false);
        return r == 1;
    }

    void captureBaselineFromStats(const detail::WindowStats &st, bool wantHd) {
        if (st.hasRms) { hasRmsBase_ = true; rmsBase_ = st.rmsMean; }
        if (st.hasCar) { hasCarBase_ = true; carBase_ = st.carMean; }
        if (!am_ && st.hasCf) { hasCfBase_ = true; cfBase_ = st.cfMean; }
        if (am_  && st.hasCn) { hasCnBase_ = true; cnBase_ = st.cnMean; }
        clipBase_ = st.clipMean;
        liveRfNeedsRefresh_ = false;
        liveRfNeedsFill_ = false;
        rmsShiftStreak_ = 0;

        if (wantHd && st.hasData && st.synced) {
            hasHdBase_ = true;
            if (!am_) {
                eBase_        = st.eEff;
                if (st.hasBer) { berBase_ = st.ber; hasFmBerBase_ = true; }
                crcRateBase_  = st.crcRate;
            } else {
                p1BerBase_ = st.p1Ber;
                if (st.hasP1Pkt) p1CrcBase_ = st.p1Crc;
                if (st.hasP1Mer) { p1MerBase_ = st.p1Mer; hasP1MerBase_ = true; }
                if (st.hasSecMer) secMerBase_ = st.secMer;
            }
        }
    }

    void lockCeiling(int gNew, float rmsRef, bool fromW3, bool pendingRms) {
        gCeilDyn_    = std::clamp(gNew, t_.gMin, t_.gMax);
        gCeilLocked_ = (gCeilDyn_ < t_.gMax);
        rmsAtCeil_   = rmsRef;
        pendingCeilRms_ = pendingRms;
        if (fromW3) {
            w3Fails_++;
            w3Lockout_ = (w3Fails_ == 1) ? 120 : (w3Fails_ == 2) ? 300 : 600;
        }
    }

    Action emitSet(int gNew, Reason rsn, const char *metrics, const char *line, bool holdAfter) {
        curGain_ = gNew;
        stableSecs_ = 0;
        if (holdAfter) {
            postChangeHold_ = 1;
            if (am_) {
                amBerHold_ = 11;
                if (rsn == CLIP) {
                    pendingAmBerBase_ = true;
                    amDeepP3Tried_ = false;
                }
            }
            clearHistory();
        }
        Action a;
        a.kind   = Action::SET;
        a.gain   = gNew;
        a.reason = rsn;
        if (metrics) std::snprintf(a.metrics, sizeof(a.metrics), "%s", metrics);
        if (line)    std::snprintf(a.line, sizeof(a.line), "%s", line);
        return a;
    }

    Action startProbe(ProbeKind pk, int dur, int gTry, Reason rsn,
                      const detail::WindowStats &oldSt, const char *metrics, const char *line) {
        probeKind_  = pk;
        probeDur_   = dur;
        probeSkipLeft_ = (am_ && (pk == PK_W2_AM || pk == PK_W3 || pk == PK_W4_AM)) ? 2 : 1;
        probeOldG_  = curGain_;
        probeTryG_  = gTry;
        probeOld_   = oldSt;
        state_      = PROBE_SKIP;
        hasProbeWinStart_ = false;
        probeTicks_  = 0;
        probeResets_ = 0;
        probeSamples_.clear();
        clearHistory();
        return emitSet(gTry, rsn, metrics, line, /*holdAfter=*/false);
    }

    // ---- Rule W1: Hard clip-rate ceiling ----
    Action checkW1(const Tick &k) {
        if (curGain_ <= t_.gMin) return Action{};
        const detail::WindowStats w3 = summarizeHistory(3);
        const float preRms = w3.hasRms ? w3.rmsMean : (detail::validRms(k.rmsDbfs) ? k.rmsDbfs : rmsBase_);
        const bool fromW3 = (secsSinceW3_ <= 15);

        if (k.clipRate >= detail::CLIP_HARD) {
            const int gNew = gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_6DB);
            if (gNew >= curGain_) return Action{};
            const float dg = (float)(curGain_ - gNew) * 0.1f;
            counts_.w1++;
            lastWasTry_ = false;
            lockCeiling(gNew, preRms - dg, fromW3, /*pendingRms=*/true);
            char met[64], ln[160];
            std::snprintf(met, sizeof(met), "clip=%.1e", k.clipRate);
            std::snprintf(ln, sizeof(ln), "watch: W1 clip %.1e -> %.1f (ceil)", k.clipRate, gNew * 0.1f);
            return emitSet(gNew, CLIP, met, ln, /*holdAfter=*/true);
        }

        int hiClips = 0;
        const int avail = (int)hist_.size();
        for (int i = std::max(0, avail - 3); i < avail; i++) {
            if (hist_[(size_t)i].clipRate >= detail::CLIP_LIMIT) hiClips++;
        }
        if (hiClips >= 2) {
            const int gNew = gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_3DB);
            if (gNew >= curGain_) return Action{};
            const float dg = (float)(curGain_ - gNew) * 0.1f;
            counts_.w1++;
            lastWasTry_ = false;
            lockCeiling(gNew, preRms - dg, fromW3, /*pendingRms=*/true);
            char met[64], ln[160];
            std::snprintf(met, sizeof(met), "clip=%.1e (2/3s)", w3.clipMax);
            std::snprintf(ln, sizeof(ln), "watch: W1 clip %.1e (2/3s) -> %.1f (ceil)", w3.clipMax, gNew * 0.1f);
            return emitSet(gNew, CLIP, met, ln, /*holdAfter=*/true);
        }
        return Action{};
    }

    // ---- Rule W2: Relative overload + AM A2 above-knee decoded check ----
    Action checkW2(const Tick &k) {
        if (w2Cooldown_ > 0 || curGain_ <= t_.gMin || (int)hist_.size() < 3) return Action{};
        if (!hasHdBase_ && !hasRmsBase_ && !hasCarBase_ && !hasCfBase_) return Action{};

        const detail::WindowStats w3 = summarizeHistory(3);
        const detail::WindowStats w5 = am_ ? summarizeHistory(5) : w3;
        const bool hdLocked = k.synced && hasHdBase_;
        const bool syncLost3s = hasHdBase_ && (syncLostStreak_ >= 3);

        // Distinguish genuine weak fades from overload (case 5).
        const bool wasWeakFade =
            (w3.hasCar && hasCarBase_ && w3.carMean <= carBase_ - 3.0f) ||
            (!w3.hasCar && w3.hasRms && hasRmsBase_ && w3.rmsMean <= rmsBase_ - 3.0f);

        bool merDrop = false;
        bool berRise = false;
        bool syncLostDeg = false;
        bool cfDrop = false;
        bool cnDrop = false;
        bool relDegraded = false;

        if (hdLocked) {
            if (!am_) {
                merDrop = w3.hasMer && (w3.eEff <= eBase_ - 2.0f);
                berRise = w3.hasBer && hasFmBerBase_ && (fmMode_ == 'B') &&
                          (w3.ber >= berBase_ + 0.03f && w3.ber >= 1.5f * berBase_);
                relDegraded = merDrop || berRise;
            } else if ((int)hist_.size() >= 5) {
                merDrop = w5.hasP1Mer && hasP1MerBase_ && (w5.p1Mer <= p1MerBase_ - 1.5f);
                berRise = (amBerHold_ == 0 && !pendingAmBerBase_) && w5.hasP1Bits &&
                          (w5.p1Ber >= p1BerBase_ + 0.025f && w5.p1Ber >= 1.5f * p1BerBase_);
                relDegraded = merDrop || berRise;
            }
        }
        if (syncLost3s && !wasWeakFade) {
            syncLostDeg = true;
            relDegraded = true;
        }
        if (!k.synced && !hasHdBase_) {
            if (!am_ && w3.hasCf && hasCfBase_ && w3.cfMean <= cfBase_ - 2.0f) {
                cfDrop = true;
                relDegraded = true;
            }
            if (am_ && w3.hasCn && hasCnBase_ && w3.cnMean <= cnBase_ - 2.0f) {
                cnDrop = true;
                relDegraded = true;
            }
        }

        const bool rmsHot  = w3.hasRms && hasRmsBase_ && (w3.rmsMean >= rmsBase_ + 4.0f);
        const bool carHot  = w3.hasCar && hasCarBase_ && (w3.carMean >= carBase_ + 4.0f);
        const bool clipHot = (w3.clipMean >= 5e-5f && w3.clipMean > clipBase_ + 3e-5f);
        const bool rfHot   = am_ ? (rmsHot || carHot || clipHot) : (rmsHot || clipHot);

        // A2: AM above-knee decoded check (night skywave intermod can degrade P1 without big RF jump).
        bool amAboveKneeDrop = false;
        const bool aboveAmKnee = am_ && gAmKnee_ != gainscan::NO_KNEE &&
                                 curGain_ > gAmKnee_ + detail::MIN_STEP_TENTHS &&
                                 curGain_ - gAmKnee_ <= detail::AM_KNEE_MAX_DROP;
        if (aboveAmKnee && !wasWeakFade) {
            if (hdLocked && (int)hist_.size() >= 5) {
                const bool kMerDrop = w5.hasP1Mer && hasP1MerBase_ && (w5.p1Mer <= p1MerBase_ - 1.5f);
                const bool kBerRise = (amBerHold_ == 0 && !pendingAmBerBase_) && w5.hasP1Bits &&
                                      (w5.p1Ber >= p1BerBase_ + 0.025f && w5.p1Ber >= 1.5f * p1BerBase_);
                if (kMerDrop) merDrop = true;
                if (kBerRise) berRise = true;
                amAboveKneeDrop = kMerDrop || kBerRise;
            } else if (syncLost3s) {
                syncLostDeg = true;
                amAboveKneeDrop = true;
            }
        }

        if (!((relDegraded && rfHot) || amAboveKneeDrop)) return Action{};

        // FM non-clipping falling hold-back: wait for 4 valid rms ticks and hold when
        // mean(last 2 s) <= mean(prev 2 s) - 3.0 dB (no cooldown, no fail count).
        if (!am_ && !clipHot) {
            const int n = (int)hist_.size();
            if (n < 4) return Action{};
            const float r0 = hist_[(size_t)(n - 4)].rmsDb;
            const float r1 = hist_[(size_t)(n - 3)].rmsDb;
            const float r2 = hist_[(size_t)(n - 2)].rmsDb;
            const float r3 = hist_[(size_t)(n - 1)].rmsDb;
            if (!detail::validRms(r0) || !detail::validRms(r1) ||
                !detail::validRms(r2) || !detail::validRms(r3)) {
                return Action{};
            }
            const float prev2 = 0.5f * (r0 + r1);
            const float last2 = 0.5f * (r2 + r3);
            if (last2 <= prev2 - 3.0f) return Action{};
        }

        int target = gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_6DB);
        if (aboveAmKnee) target = gaintable::nearest(t_, gAmKnee_);
        if (target >= curGain_) return Action{};

        // Build compact arming tag "<deg>+<hot>".
        char deg[8] = {0};
        size_t di = 0;
        if (merDrop && di + 1 < sizeof(deg)) deg[di++] = 'm';
        if (berRise && di + 1 < sizeof(deg)) deg[di++] = 'b';
        if (syncLostDeg && di + 1 < sizeof(deg)) deg[di++] = 's';
        if (cfDrop && di + 1 < sizeof(deg)) deg[di++] = 'f';
        if (cnDrop && di + 1 < sizeof(deg)) deg[di++] = 'n';
        if (di == 0) deg[di++] = 'd';

        char hot[8] = {0};
        size_t hi = 0;
        if (rmsHot && hi + 1 < sizeof(hot)) hot[hi++] = 'r';
        if (am_ && carHot && hi + 1 < sizeof(hot)) hot[hi++] = 'c';
        if (clipHot && hi + 1 < sizeof(hot)) hot[hi++] = 'x';
        if (amAboveKneeDrop && hi + 1 < sizeof(hot)) hot[hi++] = 'k';
        if (hi == 0) hot[hi++] = 'h';

        const float rCur  = detail::clampPrintDb(w3.rmsMean);
        const float rBase = detail::clampPrintDb(rmsBase_);
        const float cCur  = detail::clampPrintDb(w3.carMean);
        const float cBase = detail::clampPrintDb(carBase_);
        char xCur[16], xBase[16];
        detail::formatClipShort(w3.clipMean, xCur, sizeof(xCur));
        detail::formatClipShort(clipBase_, xBase, sizeof(xBase));

        counts_.w2++;
        char met[64], ln[160];
        if (am_) {
            if (hdLocked || w5.hasP1Bits) {
                const float mCur  = detail::clampPrintMer(w5.p1Mer);
                const float mBase = detail::clampPrintMer(p1MerBase_);
                const int bCur  = std::clamp((int)std::lround(w5.p1Ber * 100.0f), 0, 100);
                const int bBase = std::clamp((int)std::lround(p1BerBase_ * 100.0f), 0, 100);
                std::snprintf(met, sizeof(met), "%s+%s r%.0f/%.0f c%.0f/%.0f m%.1f/%.1f b%d/%d x%s/%s",
                              deg, hot, rCur, rBase, cCur, cBase, mCur, mBase, bCur, bBase, xCur, xBase);
                std::snprintf(ln, sizeof(ln),
                              "watch: W2 %s %.1f -> %.1f [%s+%s] rms=%.1f/%.1f car=%.1f/%.1f mer=%.1f/%.1f ber=%.1f%%/%.1f%% clip=%s/%s",
                              amAboveKneeDrop ? "AM knee" : "overload",
                              curGain_ * 0.1f, target * 0.1f, deg, hot,
                              rCur, rBase, cCur, cBase, mCur, mBase,
                              w5.p1Ber * 100.0f, p1BerBase_ * 100.0f, xCur, xBase);
            } else {
                const float nCur  = detail::clampPrintDb(w3.cnMean);
                const float nBase = detail::clampPrintDb(cnBase_);
                std::snprintf(met, sizeof(met), "%s+%s r%.0f/%.0f c%.0f/%.0f n%.1f/%.1f x%s/%s",
                              deg, hot, rCur, rBase, cCur, cBase, nCur, nBase, xCur, xBase);
                std::snprintf(ln, sizeof(ln),
                              "watch: W2 %s %.1f -> %.1f [%s+%s] rms=%.1f/%.1f car=%.1f/%.1f cn=%.1f/%.1f clip=%s/%s",
                              amAboveKneeDrop ? "AM knee" : "overload",
                              curGain_ * 0.1f, target * 0.1f, deg, hot,
                              rCur, rBase, cCur, cBase, nCur, nBase, xCur, xBase);
            }
            return startProbe(PK_W2_AM, 3, target, OVERLOAD, w5, met, ln);
        }

        if (hdLocked || w3.hasMer) {
            const float eCur  = detail::clampPrintMer(w3.eEff);
            const float eBase = detail::clampPrintMer(eBase_);
            std::snprintf(met, sizeof(met), "%s+%s r%.1f/%.1f c%.1f/%.1f e%.1f/%.1f x%s/%s",
                          deg, hot, rCur, rBase, cCur, cBase, eCur, eBase, xCur, xBase);
            std::snprintf(ln, sizeof(ln),
                          "watch: W2 overload %.1f -> %.1f [%s+%s] rms=%.1f/%.1f car=%.1f/%.1f eff=%.1f/%.1f clip=%s/%s",
                          curGain_ * 0.1f, target * 0.1f, deg, hot,
                          rCur, rBase, cCur, cBase, eCur, eBase, xCur, xBase);
        } else {
            const float fCur  = detail::clampPrintDb(w3.cfMean);
            const float fBase = detail::clampPrintDb(cfBase_);
            std::snprintf(met, sizeof(met), "%s+%s r%.1f/%.1f c%.1f/%.1f f%.1f/%.1f x%s/%s",
                          deg, hot, rCur, rBase, cCur, cBase, fCur, fBase, xCur, xBase);
            std::snprintf(ln, sizeof(ln),
                          "watch: W2 overload %.1f -> %.1f [%s+%s] rms=%.1f/%.1f car=%.1f/%.1f cf=%.1f/%.1f clip=%s/%s",
                          curGain_ * 0.1f, target * 0.1f, deg, hot,
                          rCur, rBase, cCur, cBase, fCur, fBase, xCur, xBase);
        }
        return startProbe(PK_W2_FM, 3, target, OVERLOAD, w3, met, ln);
    }

    // ---- Rule W5: One-shot no-sync probe (C6 AM C/N, C26 FM car-floor) ----
    Action checkW5(const Tick &k) {
        if (everSynced_ || w5LatchedOff_ || !k.hdDecoding) return Action{};
        if (k.t < 8.0 - 1e-6 || (int)hist_.size() < 3) return Action{};
        if (curGain_ < detail::W5_MIN_START_GAIN) return Action{};
        if (!gaintable::hasStepBelow(t_, curGain_, 40)) return Action{};

        const int minW5G = gaintable::nextStepAtLeast(t_, std::max(t_.gMin, detail::W5_FLOOR_GAIN));
        const int g1 = std::max(minW5G, gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_6DB));
        if (g1 >= curGain_) return Action{};

        const detail::WindowStats pre = summarizeHistory(3);
        w5Step_    = 1;
        w5OriginG_ = curGain_;
        w5BestG_   = curGain_;
        counts_.w5++;

        char met[64], ln[160];
        if (!am_) {
            std::snprintf(met, sizeof(met), "cf=%.1f car=%.1f", pre.cfMean, pre.carMean);
            std::snprintf(ln, sizeof(ln), "watch: W5 no-sync probe %.1f -> %.1f (cf %.1f)",
                          curGain_ * 0.1f, g1 * 0.1f, pre.cfMean);
        } else {
            std::snprintf(met, sizeof(met), "cn=%.1f car=%.1f", pre.cnMean, pre.carMean);
            std::snprintf(ln, sizeof(ln), "watch: W5 no-sync probe %.1f -> %.1f (cn %.1f)",
                          curGain_ * 0.1f, g1 * 0.1f, pre.cnMean);
        }
        return startProbe(PK_W5, 3, g1, NOSYNC_WALK, pre, met, ln);
    }

    // ---- Rule W3: Fade-only up-move ----
    Action checkW3(const Tick &k) {
        if ((int)hist_.size() < 10) return Action{};
        const detail::WindowStats w10 = summarizeHistory(10);

        // Unlock dynamic ceiling once 10 s RMS drops >= 4 dB below rmsAtCeil_.
        if (gCeilLocked_ && !pendingCeilRms_ && w10.hasRms && w10.rmsMean <= rmsAtCeil_ - 4.0f) {
            gCeilDyn_ = std::min(t_.gMax, gaintable::nextStepAtLeast(t_, gCeilDyn_ + detail::STEP_3DB));
            gCeilLocked_ = false;
            w3Fails_ = 0;
        }

        if (w3Lockout_ > 0 || w10.clipMax >= detail::CLIP_W3_MAX) return Action{};
        if (curGain_ >= gCeilDyn_ - detail::MIN_STEP_TENTHS) return Action{};

        bool needUp = false;
        if (w10.hasCar && hasCarBase_ && w10.carMean <= carBase_ - 4.0f) needUp = true;
        if (!hasHdBase_ && !k.synced && !am_ && w10.hasCf && hasCfBase_ && w10.hasRms && hasRmsBase_ &&
            w10.cfMean <= cfBase_ - 2.0f && w10.rmsMean <= rmsBase_ - 3.0f) {
            needUp = true;
        }
        if (!w10.hasCar && am_ && w10.hasRms && hasRmsBase_ && w10.rmsMean <= rmsBase_ - 4.0f) {
            needUp = true;
        }
        if (!needUp) return Action{};

        int gUp = gaintable::nextStepAtLeast(t_, curGain_ + detail::STEP_3DB);
        if (gUp > gCeilDyn_) gUp = gaintable::prevStepAtMost(t_, gCeilDyn_);
        if (gUp <= curGain_ || gUp - curGain_ < detail::MIN_STEP_TENTHS) return Action{};

        const detail::WindowStats w3 = summarizeHistory(3);
        counts_.w3++;
        char met[64], ln[160];
        std::snprintf(met, sizeof(met), "car=%.1f base=%.1f", w10.carMean, carBase_);
        std::snprintf(ln, sizeof(ln), "watch: W3 fade up %.1f -> %.1f (car %.1f->%.1f)",
                      curGain_ * 0.1f, gUp * 0.1f, carBase_, w10.carMean);
        return startProbe(PK_W3, 3, gUp, QUIET_UP, w3, met, ln);
    }

    // ---- Rule W4: Speculative MER/BER try (stationary + marginal HD only) ----
    Action checkW4(const Tick &k) {
        if (!k.synced || !hasHdBase_) return Action{};
        if (w4Backoff_ > 0 || w4Fails_ >= 3) return Action{};
        if ((int)hist_.size() < 10 || !isStationary()) return Action{};

        const detail::WindowStats w10 = summarizeHistory(10);
        bool marginal = false;
        int forcedDir = 0;             // 0 = normal alternating, +1 = up only, -1 = down only
        if (!am_) {
            if (!w10.hasMer || w10.eEff < detail::FM_W4_MIN_MER_DB) return Action{};
            const bool lowMer  = w10.eEff < 9.5f;
            const bool highBer = w10.hasBer && (fmMode_ == 'B') && w10.ber > 0.01f;
            const bool hasCrc  = w10.crcErr > 0;
            marginal = lowMer || highBer || hasCrc;
        } else {
            const bool lowMer = w10.hasP1Mer  && w10.p1Mer < 14.5f;
            const bool badBer = w10.hasP1Bits && w10.p1Ber > 0.080f;
            const bool badCrc = w10.hasP1Pkt  && w10.p1Crc < 0.98f;
            const bool deepBadT = !w10.p3Decoded && w10.hasTerMer && w10.terMer < -1.0f;
            const bool aboveKnee = (gAmKnee_ != gainscan::NO_KNEE && curGain_ >= gAmKnee_) ||
                                   curGain_ >= detail::AM_HIGH_GAIN_TENTHS;
            const bool p3Reachable = !deepBadT ||
                                     (!amDeepP3Tried_ && (!aboveKnee || curGain_ >= detail::AM_HIGH_GAIN_TENTHS));
            const bool lowP3  = p3Present_ && p3Reachable && w10.hasSecMer && w10.secMer < 11.5f;
            marginal = lowMer || badBer || badCrc || lowP3;
            if (!lowMer && !badBer && !badCrc && lowP3 && deepBadT)
                forcedDir = aboveKnee ? -1 : +1;
        }
        if (!marginal) return Action{};

        const int gTry = pickW4Target(forcedDir);
        if (gTry < 0) return Action{};

        if (!am_) {
            const detail::WindowStats w4 = summarizeHistory(4);
            if (!w4.hasMer || w4.eEff < detail::FM_W4_MIN_MER_DB) return Action{};
            counts_.w4++;
            char met[64], ln[160];
            std::snprintf(met, sizeof(met), "eff=%.1f ber=%.1f%%", w4.eEff, w4.ber * 100.0f);
            std::snprintf(ln, sizeof(ln), "watch: W4 try %.1f -> %.1f (eff %.1f)",
                          curGain_ * 0.1f, gTry * 0.1f, w4.eEff);
            return startProbe(PK_W4_FM, 4, gTry, TRY, w4, met, ln);
        } else {
            counts_.w4++;
            char met[64], ln[160];
            const detail::WindowStats w5 = summarizeHistory(5);
            std::snprintf(met, sizeof(met), "ber=%.1f%% ms=%.1f", w5.p1Ber * 100.0f, w5.secMer);
            std::snprintf(ln, sizeof(ln), "watch: W4 try %.1f -> %.1f (ber %.3f)",
                          curGain_ * 0.1f, gTry * 0.1f, w5.p1Ber);
            probeW4DeepP3_ = (forcedDir != 0);
            return startProbe(PK_W4_AM, 5, gTry, TRY, w5, met, ln);
        }
    }

    int pickW4Target(int forcedDir = 0) const {
        auto stepIn = [&](int dir) -> int {
            int g = (dir > 0)
                        ? gaintable::nextStepAtLeast(t_, curGain_ + detail::STEP_3DB)
                        : gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_3DB);
            if (dir > 0 && g > gCeilDyn_) g = gaintable::prevStepAtMost(t_, gCeilDyn_);
            if (dir < 0 && g < t_.gMin)   g = t_.gMin;
            if (g < t_.gMin || g > gCeilDyn_) return -1;
            if (std::abs(g - curGain_) < detail::MIN_STEP_TENTHS) return -1;
            return g;
        };
        if (forcedDir != 0) return stepIn(forcedDir > 0 ? detail::STEP_3DB : -detail::STEP_3DB);
        int g = stepIn(w4Dir_);
        if (g >= 0) return g;
        return stepIn(-w4Dir_);
    }

    // ---- Active probe state machine (PROBE_SKIP -> PROBE_MEASURE -> decide) ----
    Action handleActiveProbe(const Tick &k) {
        // W5 rule: sync at ANY moment ends W5 and keeps the gain reached.
        if (probeKind_ == PK_W5 && k.synced) {
            w5LatchedOff_ = true;
            lastWasTry_ = true;
            state_ = IDLE;
            probeKind_ = PK_NONE;
            clearHistory();
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W5 synced at %.1f, keep", curGain_ * 0.1f);
            return a;
        }

        if (state_ == PROBE_SKIP) {
            // Drop 1 tick FM/W5 or 2 ticks AM decoded probe (clears 1.49 s AM frame boundary).
            if (probeSkipLeft_ > 1) {
                probeSkipLeft_--;
                return Action{};
            }
            probeWinStart_ = k;
            probePrevTick_ = k;
            hasProbeWinStart_ = true;
            probeTicks_ = 0;
            probeSamples_.clear();
            state_ = PROBE_MEASURE;
            return Action{};
        }

        // PROBE_MEASURE
        if (hasProbeWinStart_ && detail::countersRegressed(k, probePrevTick_, am_)) {
            probeResets_++;
            if (probeResets_ > detail::MAX_WIN_RESETS) {
                detail::WindowStats failSt;
                return finishProbe(k, failSt, "reset");
            }
            probeWinStart_ = k;
            probePrevTick_ = k;
            probeTicks_ = 0;
            probeSamples_.clear();
            return Action{};
        }

        // Compute sample relative to probePrevTick_.
        const Tick savedPrev = prevTick_;
        const bool savedHas  = hasPrevTick_;
        prevTick_    = probePrevTick_;
        hasPrevTick_ = hasProbeWinStart_;
        const detail::SecSample s = makeSample(k);
        prevTick_    = savedPrev;
        hasPrevTick_ = savedHas;

        probeSamples_.push_back(s);
        probePrevTick_ = k;
        probeTicks_++;

        // Hard clip preemption during downward probes (W2/W5): drop immediately via W1.
        const bool isDownProbe = (probeKind_ == PK_W2_FM || probeKind_ == PK_W2_AM || probeKind_ == PK_W5);
        if (isDownProbe && k.clipRate >= detail::CLIP_HARD && curGain_ > t_.gMin) {
            const int gNew = gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_6DB);
            if (gNew < curGain_) {
                if (probeKind_ == PK_W5) w5LatchedOff_ = true;
                state_ = IDLE;
                probeKind_ = PK_NONE;
                counts_.w1++;
                lastWasTry_ = false;
                const float dg = (float)(curGain_ - gNew) * 0.1f;
                const float preRms = detail::validRms(k.rmsDbfs) ? k.rmsDbfs : rmsBase_;
                lockCeiling(gNew, preRms - dg, /*fromW3=*/false, /*pendingRms=*/true);
                char met[64], ln[160];
                std::snprintf(met, sizeof(met), "clip=%.1e", k.clipRate);
                std::snprintf(ln, sizeof(ln), "watch: W1 clip %.1e -> %.1f (ceil)", k.clipRate, gNew * 0.1f);
                return emitSet(gNew, CLIP, met, ln, /*holdAfter=*/true);
            }
        }

        // Early clip abort on upward / try probes (W3 / W4).
        if (!isDownProbe && k.clipRate >= detail::CLIP_LIMIT) {
            const detail::WindowStats st = summarizeRange(probeSamples_, 0, (int)probeSamples_.size());
            return finishProbe(k, st, "clip");
        }

        if (probeTicks_ < probeDur_) return Action{};
        if (am_ && (probeKind_ == PK_W2_AM || probeKind_ == PK_W3) && probeOld_.synced &&
            probeTicks_ < probeDur_ + 1 &&
            (k.am.frames - probeWinStart_.am.frames) < 2 &&
            (k.am.frames > 0 || k.am.p1Bits <= probeWinStart_.am.p1Bits)) {
            return Action{};
        }

        const detail::WindowStats st = summarizeRange(probeSamples_, 0, (int)probeSamples_.size());
        return finishProbe(k, st, nullptr);
    }

    void seedHistoryFromProbe() {
        clearHistory();
        for (const auto &s : probeSamples_) pushSample(s);
        if (!probeSamples_.empty() && probeSamples_.back().synced) {
            syncStreak_ = (int)probeSamples_.size();
            syncLostStreak_ = 0;
        }
    }

    Action finishProbe(const Tick &k, const detail::WindowStats &st, const char *early) {
        const ProbeKind pk = probeKind_;
        state_ = IDLE;
        probeKind_ = PK_NONE;

        switch (pk) {
        case PK_W2_FM: return decideW2Fm(st);
        case PK_W2_AM: return decideW2Am(st);
        case PK_W3:    return decideW3(st, early);
        case PK_W4_FM: return decideW4Fm(st, early);
        case PK_W4_AM: return decideW4Am(st, early);
        case PK_W5:    return decideW5(k, st);
        default:       return Action{};
        }
    }

    Action decideW2Fm(const detail::WindowStats &m) {
        const float dg = (float)(probeOldG_ - probeTryG_) * 0.1f;
        const bool lostOldSync = probeOld_.synced && (m.lostSync || !m.hasData);
        const bool regainedSync = !probeOld_.synced && m.synced && m.hasData;
        bool qImprove = false;
        if (probeOld_.synced && m.hasData) {
            qImprove = (m.eEff >= probeOld_.eEff + 1.5f);
        } else if (!probeOld_.synced && !m.everSync && m.hasCf && probeOld_.hasCf) {
            qImprove = (m.cfMean >= probeOld_.cfMean + 1.5f);
        }
        const bool cfOk = m.hasCf && probeOld_.hasCf && (m.cfMean >= probeOld_.cfMean - 0.5f);
        const bool compressed = !probeOld_.synced && !m.everSync && cfOk &&
                                (dg >= 5.0f && m.hasRms && probeOld_.hasRms &&
                                 (probeOld_.rmsMean - m.rmsMean) < 0.65f * dg);
        const bool keep = !lostOldSync && (regainedSync || qImprove || compressed);

        if (keep) {
            counts_.w2Kept++;
            w2Fails_ = 0;
            lastWasTry_ = true;
            captureBaselineFromStats(m, /*wantHd=*/m.synced);
            seedHistoryFromProbe();
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W2 keep %.1f (eff %.1f cf %.1f)",
                          probeTryG_ * 0.1f, m.eEff, m.cfMean);
            return a;
        }
        counts_.back++;
        w2Fails_++;
        w2Cooldown_ = (w2Fails_ == 1) ? 60 : (w2Fails_ == 2) ? 180 : 600;
        char met[64], ln[160];
        std::snprintf(met, sizeof(met), "eff=%.1f->%.1f cf=%.1f->%.1f",
                      probeOld_.eEff, m.eEff, probeOld_.cfMean, m.cfMean);
        std::snprintf(ln, sizeof(ln), "watch: W2 back %.1f -> %.1f (cool %ds)",
                      probeTryG_ * 0.1f, probeOldG_ * 0.1f, w2Cooldown_);
        return emitSet(probeOldG_, BACK, met, ln, /*holdAfter=*/true);
    }

    Action decideW2Am(const detail::WindowStats &m) {
        const bool lostOldSync  = probeOld_.synced && (m.lostSync || !m.hasData);
        const bool regainedSync = !probeOld_.synced && m.synced && m.hasData;
        const bool p1Win        = detail::amP1Better(m, probeOld_);
        const bool p1Held       = (m.hasP1Mer && probeOld_.hasP1Mer)
                                      ? (m.p1Mer >= probeOld_.p1Mer - 0.5f)
                                      : (!m.hasData || !probeOld_.hasData || m.p1Ber <= probeOld_.p1Ber + 0.005f);
        const bool carRose      = m.hasCar && probeOld_.hasCar && (m.carMean >= probeOld_.carMean + 1.0f) && p1Held;
        const bool analogCnWin  = !probeOld_.synced && !m.everSync && m.hasCn && probeOld_.hasCn &&
                                  (m.cnMean >= probeOld_.cnMean + 1.5f);
        const bool keep = !lostOldSync && (p1Win || regainedSync || carRose || analogCnWin);

        if (keep) {
            counts_.w2Kept++;
            w2Fails_ = 0;
            lastWasTry_ = true;
            captureBaselineFromStats(m, /*wantHd=*/m.synced);
            seedHistoryFromProbe();
            amBerHold_ = 7;
            pendingAmBerBase_ = m.synced;
            amDeepP3Tried_ = false;
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W2 keep %.1f (ber %.3f->%.3f)",
                          probeTryG_ * 0.1f, probeOld_.p1Ber, m.p1Ber);
            return a;
        }
        counts_.back++;
        w2Fails_++;
        w2Cooldown_ = (w2Fails_ == 1) ? 60 : (w2Fails_ == 2) ? 180 : 600;
        char met[64], ln[160];
        std::snprintf(met, sizeof(met), "ber=%.1f%%->%.1f%%",
                      probeOld_.p1Ber * 100.0f, m.p1Ber * 100.0f);
        std::snprintf(ln, sizeof(ln), "watch: W2 back %.1f -> %.1f (cool %ds)",
                      probeTryG_ * 0.1f, probeOldG_ * 0.1f, w2Cooldown_);
        return emitSet(probeOldG_, BACK, met, ln, /*holdAfter=*/true);
    }

    Action decideW3(const detail::WindowStats &st, const char *early) {
        const float dg = (float)(probeTryG_ - probeOldG_) * 0.1f;
        const bool lostOldSync = probeOld_.synced && (st.lostSync || !st.hasData);
        const bool clipOk = (st.clipMax < detail::CLIP_LIMIT) && (!early || std::strcmp(early, "clip") != 0);

        bool qUp = false, qHeld = false;
        if (!am_) {
            if (probeOld_.synced && st.hasData) {
                qUp   = (st.eEff >= probeOld_.eEff + 0.5f);
                qHeld = (st.eEff >= probeOld_.eEff - 0.3f);
            } else if (!probeOld_.synced && st.hasCf && probeOld_.hasCf) {
                qUp   = (st.cfMean >= probeOld_.cfMean + 0.5f);
                qHeld = (st.cfMean >= probeOld_.cfMean - 0.3f);
            }
        } else {
            if (probeOld_.synced && st.hasData) {
                const bool useMer = st.hasP1Mer && probeOld_.hasP1Mer;
                qUp   = detail::amP1Better(st, probeOld_) ||
                        (useMer && st.p1Mer >= probeOld_.p1Mer + 0.5f);
                qHeld = useMer ? (st.p1Mer >= probeOld_.p1Mer - 0.3f)
                               : (st.p1Ber <= probeOld_.p1Ber + 0.005f);
            } else if (!probeOld_.synced && st.hasCn && probeOld_.hasCn) {
                qUp   = (st.cnMean >= probeOld_.cnMean + 0.5f);
                qHeld = (st.cnMean >= probeOld_.cnMean - 0.3f);
            }
        }

        const bool linRec = (st.hasCar && probeOld_.hasCar && (st.carMean - probeOld_.carMean) >= 0.5f * dg) ||
                            (!st.hasCar && am_ && st.hasRms && probeOld_.hasRms &&
                             (st.rmsMean - probeOld_.rmsMean) >= 0.5f * dg);
        const bool keep = !lostOldSync && clipOk && (qUp || (qHeld && linRec));

        if (keep) {
            counts_.w3Kept++;
            secsSinceW3_ = 0;
            lastWasTry_ = true;
            captureBaselineFromStats(st, /*wantHd=*/st.synced);
            seedHistoryFromProbe();
            if (am_) {
                amBerHold_ = 7;
                pendingAmBerBase_ = st.synced;
                amDeepP3Tried_ = false;
            }
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W3 keep %.1f (car %.1f)",
                          probeTryG_ * 0.1f, st.carMean);
            return a;
        }
        counts_.back++;
        const float rmsRef = probeOld_.hasRms ? probeOld_.rmsMean : rmsBase_;
        lockCeiling(probeOldG_, rmsRef, /*fromW3=*/true, /*pendingRms=*/false);
        char met[64], ln[160];
        if (early && std::strcmp(early, "clip") == 0)
            std::snprintf(met, sizeof(met), "clip=%.1e", st.clipMax);
        else
            std::snprintf(met, sizeof(met), "car=%.1f->%.1f", probeOld_.carMean, st.carMean);
        std::snprintf(ln, sizeof(ln), "watch: W3 back %.1f -> %.1f (ceil, lock %ds)",
                      probeTryG_ * 0.1f, probeOldG_ * 0.1f, w3Lockout_);
        return emitSet(probeOldG_, BACK, met, ln, /*holdAfter=*/true);
    }

    Action decideW4Fm(const detail::WindowStats &st, const char *early) {
        const float dg = (float)(probeTryG_ - probeOldG_) * 0.1f;
        bool linOk = true;
        if (dg >= 5.0f && st.hasCar && probeOld_.hasCar)
            linOk = ((st.carMean - probeOld_.carMean) / dg >= 0.55f);

        const bool clipOk = (st.clipMax < detail::CLIP_LIMIT) && (!early || std::strcmp(early, "clip") != 0);
        const bool keep = st.hasData && !st.lostSync && clipOk && linOk &&
                          ((st.eEff >= probeOld_.eEff + 1.2f) ||
                           (probeOld_.crcErr > 0 && st.crcRate <= 0.7f * probeOld_.crcRate &&
                            st.eEff >= probeOld_.eEff + 0.3f));

        if (keep) {
            counts_.w4Kept++;
            w4Fails_ = 0;
            lastWasTry_ = true;
            captureBaselineFromStats(st, /*wantHd=*/true);
            seedHistoryFromProbe();
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W4 keep %.1f (eff %.1f->%.1f)",
                          probeTryG_ * 0.1f, probeOld_.eEff, st.eEff);
            return a;
        }
        counts_.back++;
        w4Fails_++;
        w4Dir_ = -w4Dir_;
        w4Backoff_ = (w4Fails_ == 1) ? 180 : (w4Fails_ == 2) ? 600 : detail::W4_PERMANENT_OFF;
        char met[64], ln[160];
        if (early && std::strcmp(early, "clip") == 0)
            std::snprintf(met, sizeof(met), "clip=%.1e", st.clipMax);
        else if (st.lostSync)
            std::snprintf(met, sizeof(met), "lost sync");
        else
            std::snprintf(met, sizeof(met), "eff=%.1f->%.1f", probeOld_.eEff, st.eEff);
        std::snprintf(ln, sizeof(ln), "watch: W4 back %.1f -> %.1f (%s, off %ds)",
                      probeTryG_ * 0.1f, probeOldG_ * 0.1f, met,
                      w4Backoff_ >= detail::W4_PERMANENT_OFF ? -1 : w4Backoff_);
        return emitSet(probeOldG_, BACK, met, ln, /*holdAfter=*/true);
    }

    Action decideW4Am(const detail::WindowStats &st, const char *early) {
        const bool clipOk = (st.clipMax < detail::CLIP_LIMIT) && (!early || std::strcmp(early, "clip") != 0);
        const bool p1Win  = detail::amP1Better(st, probeOld_);
        const bool p1Held = (st.hasP1Mer && probeOld_.hasP1Mer)
                                ? (st.p1Mer >= probeOld_.p1Mer - 0.8f)
                                : (st.p1Ber <= probeOld_.p1Ber + 0.010f);
        const bool p3Win  = detail::amP1Clean(probeOld_) && p3Present_ &&
                            st.hasSecMer && probeOld_.hasSecMer &&
                            (st.secMer >= probeOld_.secMer + 1.2f) && p1Held;
        const bool keep = st.hasData && !st.lostSync && clipOk && (p1Win || p3Win);

        if (keep) {
            counts_.w4Kept++;
            w4Fails_ = 0;
            lastWasTry_ = true;
            captureBaselineFromStats(st, /*wantHd=*/true);
            seedHistoryFromProbe();
            amBerHold_ = 5;
            pendingAmBerBase_ = true;
            amDeepP3Tried_ = false;
            probeW4DeepP3_ = false;
            Action a;
            std::snprintf(a.line, sizeof(a.line), "watch: W4 keep %.1f (ber %.3f->%.3f ms %.1f)",
                          probeTryG_ * 0.1f, probeOld_.p1Ber, st.p1Ber, st.secMer);
            return a;
        }
        counts_.back++;
        if (probeW4DeepP3_) {
            amDeepP3Tried_ = true;
            probeW4DeepP3_ = false;
        }
        w4Fails_++;
        w4Dir_ = -w4Dir_;
        w4Backoff_ = (w4Fails_ == 1) ? 180 : (w4Fails_ == 2) ? 600 : detail::W4_PERMANENT_OFF;
        char met[64], ln[160];
        if (early && std::strcmp(early, "clip") == 0)
            std::snprintf(met, sizeof(met), "clip=%.1e", st.clipMax);
        else if (st.lostSync)
            std::snprintf(met, sizeof(met), "lost sync");
        else
            std::snprintf(met, sizeof(met), "ber=%.1f%%->%.1f%% ms=%.1f",
                          probeOld_.p1Ber * 100.0f, st.p1Ber * 100.0f, st.secMer);
        std::snprintf(ln, sizeof(ln), "watch: W4 back %.1f -> %.1f (%s, off %ds)",
                      probeTryG_ * 0.1f, probeOldG_ * 0.1f, met,
                      w4Backoff_ >= detail::W4_PERMANENT_OFF ? -1 : w4Backoff_);
        return emitSet(probeOldG_, BACK, met, ln, /*holdAfter=*/true);
    }

    Action decideW5(const Tick &k, const detail::WindowStats &s1) {
        const float dg = (float)(probeOldG_ - probeTryG_) * 0.1f;
        const bool hasQ = (!am_) ? (s1.hasCf && probeOld_.hasCf) : (s1.hasCn && probeOld_.hasCn);
        const float preQ = (!am_) ? probeOld_.cfMean : probeOld_.cnMean;
        const float newQ = (!am_) ? s1.cfMean : s1.cnMean;

        // Quality got >= 1.0 dB worse -> revert immediately & latch off.
        if (hasQ && newQ <= preQ - 1.0f) {
            w5LatchedOff_ = true;
            counts_.back++;
            const int revertG = (w5Step_ == 1) ? w5OriginG_ : w5BestG_;
            char met[64], ln[160];
            std::snprintf(met, sizeof(met), "%s=%.1f->%.1f", am_ ? "cn" : "cf", preQ, newQ);
            std::snprintf(ln, sizeof(ln), "watch: W5 back %.1f -> %.1f (%s, latch)",
                          probeTryG_ * 0.1f, revertG * 0.1f, met);
            return emitSet(revertG, BACK, met, ln, /*holdAfter=*/true);
        }

        // Check positive overload signs (C26 FM, C6 AM).
        const bool carComp = (dg >= 5.0f && s1.hasCar && probeOld_.hasCar &&
                              (probeOld_.carMean - s1.carMean) < 0.65f * dg);
        bool pos = false;
        if (!am_) {
            const bool cfUp    = hasQ && (newQ >= preQ + 1.5f);
            const bool sbUp    = s1.hasSb && probeOld_.hasSb && (s1.sbMean >= probeOld_.sbMean + 1.5f);
            const bool quietUp = s1.hasQuiet && probeOld_.hasQuiet &&
                                 (probeOld_.quietMean > -35.0f) && (s1.quietMean <= probeOld_.quietMean - 5.0f);
            pos = cfUp || carComp || sbUp || quietUp;
        } else {
            const bool cnUp = hasQ && (newQ >= preQ + 2.0f);
            pos = cnUp || carComp;
        }

        if (w5Step_ == 1 && !pos) {
            w5LatchedOff_ = true;
            counts_.back++;
            char met[64], ln[160];
            std::snprintf(met, sizeof(met), "%s=%.1f->%.1f", am_ ? "cn" : "cf", preQ, newQ);
            std::snprintf(ln, sizeof(ln), "watch: W5 no overload, back %.1f -> %.1f (latch)",
                          probeTryG_ * 0.1f, w5OriginG_ * 0.1f);
            return emitSet(w5OriginG_, BACK, met, ln, /*holdAfter=*/true);
        }

        // Positive overload sign: record best gain so far and allow up to 2 more steps until t >= 24 s.
        w5BestG_ = probeTryG_;
        const int minW5G = gaintable::nextStepAtLeast(t_, std::max(t_.gMin, detail::W5_FLOOR_GAIN));
        if (pos && w5Step_ < 3 && k.t < 24.0 - 1e-6) {
            const int gNext = std::max(minW5G, gaintable::prevStepAtMost(t_, curGain_ - detail::STEP_6DB));
            if (gNext < curGain_) {
                w5Step_++;
                char met[64], ln[160];
                std::snprintf(met, sizeof(met), "%s=%.1f->%.1f", am_ ? "cn" : "cf", preQ, newQ);
                std::snprintf(ln, sizeof(ln), "watch: W5 step %d %.1f -> %.1f",
                              w5Step_, curGain_ * 0.1f, gNext * 0.1f);
                return startProbe(PK_W5, 3, gNext, NOSYNC_WALK, s1, met, ln);
            }
        }

        // W5 walk finished without sync: keep best overload-relieved gain, latch off, capture baseline.
        w5LatchedOff_ = true;
        lastWasTry_ = false;
        captureBaselineFromStats(s1, /*wantHd=*/false);
        seedHistoryFromProbe();
        Action a;
        std::snprintf(a.line, sizeof(a.line), "watch: W5 done at %.1f (latch)", curGain_ * 0.1f);
        return a;
    }
};

}  // namespace gainwatch
