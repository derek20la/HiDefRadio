// gainscan.hpp - stage-1 sync-free RF scan at tune (auto-gain 1.5.2, C1-C27).
//
// Pure scan logic: no engine state, no direct I/O (all tuner reads and log notes go
// through Io callbacks). Works with any tuner gain table (gaintable.hpp) and raw
// per-burst RF measurements (gainburst.hpp).
//
// Budget: at most MAX_BURSTS (7) gain-step measurements across coarse scan, edge
// probes, and bisect refinement; caller applies the picked gain once (<= 8 tuner
// changes total). Dip and network lag retries reread at the same gain without
// consuming a burst slot.
#pragma once

#include "gainburst.hpp"
#include "gainrecord.hpp"
#include "gaintable.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace gainscan {

static constexpr int    MAX_BURSTS      = 7;
static constexpr float  CLIP_LIMIT      = 1e-4f;
static constexpr double BASE_SETTLE_S   = 0.20;
static constexpr double BUMPED_SETTLE_S = 0.40;
static constexpr double MAX_SETTLE_S    = 1.60;     // adaptive rtl_tcp settle cap
static constexpr int    NO_KNEE         = -10000;   // tenths of a dB sentinel

struct Reading {                       // one burst, as the engine read it
    bool ok = false;                   // false = the source failed -> the scan stops, kind FAILED
    int gain = 0;                      // the step the tuner really took, tenths of a dB
    gainburst::FmBurst fm;             // filled on FM
    gainburst::AmBurst am;             // filled on AM
};

struct Io {
    // Set the gain, then read one burst. settleS = samples to drop after the gain write (0.20 normally,
    // adapted up to MAX_SETTLE_S after a "moved" lag retry). The engine logs it as "tune search".
    std::function<Reading(int gainTenths, double settleS)> measure;
    // One more burst at the same gain, no tuner command: dropS = samples to drop first (0 for a dip
    // retry, >= 0.15 for a lag retry / settle check).
    std::function<Reading(double dropS)> reread;
    // A short line for the gain log: "dip retry", "rtl_tcp lag retry (moved)", "rtl_tcp lag retry
    // (steady)", "rtl_tcp stuck fallback", "early stop", ...
    std::function<void(const char *text)> note;
    // Fast-verify burst at gainTenths (as measure, logged by engine as "remembered check").
    std::function<Reading(int gainTenths, double settleS)> check;
    // Fast-verify rejection reason (short, with numbers; logged by engine as "remembered rejected").
    std::function<void(const char *why)> rejected;
    bool network = false;              // rtl_tcp: lag retry and stuck fallback; USB: never
};

enum Kind { HD, ANALOG, STUCK_FALLBACK, FIXED, FAILED };

struct Result {
    int gain = -1;                     // tenths; -1 only for FAILED
    Kind kind = FAILED;
    float peakDbfs = -99.0f;           // of the burst at the picked gain
    int quality = 0;                   // tenths of a dB: FM sideband score / AM HD figure (0 without HD)
    int bursts = 0, reads = 0;         // slots used / all reads incl. retries
    char metrics[64] = {0};            // short, for the "tune search pick" log line

    // Stage-1 handoff metadata for stage 2 and watchdog (all in tenths of a dB / dB).
    int clipHi = 0;                    // highest unclipped gain seen (gMax if none clipped)
    int knee = NO_KNEE;                // FM coarse knee or AM pre-knee gain (NO_KNEE if none)
    int winLo = 0;                     // stage-2 lower bound
    int winHi = 0;                     // stage-2 upper bound
    float carDb = -99.0f;              // carrier at picked gain (dBFS)
    float rmsDbfs = -99.0f;            // RMS at picked gain (dBFS)
    float carFloorDb = -99.0f;         // FM car-floor or AM C/N at picked gain (dB)
    char sbMode = 'B';                 // FM sideband mode ('B', 'L', 'U'); 'B' on AM
    double settleS = BASE_SETTLE_S;    // effective settle after scan (adapted if lag retry moved)

    enum Remembered { NOT_ASKED, VERIFIED, REJECTED } remembered = NOT_ASKED;

    bool hasKnee() const { return knee != NO_KNEE; }
};

// Best non-spilled FM HD sideband over floor (dB), or -99 if both sides are spilled / invalid.
// Used identically by gainrecord::Keeper (save) and fast verify so both compare the exact same figure.
inline float cleanSbDb(const gainburst::FmBurst &b) {
    if (!b.valid) return -99.0f;
    const bool cleanL = !gainburst::isFmSpill(b.sbL, b.adjL, b.rip3L);
    const bool cleanU = !gainburst::isFmSpill(b.sbU, b.adjU, b.rip3U);
    if (cleanL && cleanU) return std::max(b.sbL, b.sbU);
    if (cleanL) return b.sbL;
    if (cleanU) return b.sbU;
    return -99.0f;
}

// <= 63 chars, for each "tune search" log line.
inline std::string burstMetrics(const Reading &r, bool am) {
    if (!r.ok || !(am ? r.am.valid : r.fm.valid)) return "invalid";
    const float cl = am ? r.am.clipRate : r.fm.clipRate;
    char clBuf[16];
    if (cl <= 0.0f) std::snprintf(clBuf, sizeof(clBuf), "0.0");
    else if (cl < 0.01f) std::snprintf(clBuf, sizeof(clBuf), "%.1e", cl);
    else std::snprintf(clBuf, sizeof(clBuf), "%.3f", cl);

    char buf[64];
    if (!am) {
        std::snprintf(buf, sizeof(buf), "car=%.1f rms=%.1f sb=%.1f/%.1f cf=%.1f clip=%s",
                      r.fm.carDb, r.fm.rmsDbfs, r.fm.sbL, r.fm.sbU, r.fm.carFloorDb, clBuf);
    } else {
        std::snprintf(buf, sizeof(buf), "car=%.1f rms=%.1f p1=%.1f cn=%.1f clip=%s",
                      r.am.carDb, r.am.rmsDbfs, r.am.p1Db, r.am.cnDb, clBuf);
    }
    return std::string(buf);
}

namespace detail {

static constexpr int    COARSE_MIN_SEP_TENTHS = 15;     // 1.5 dB dedup on coarse / edge probes (C18)
static constexpr int    BISECT_MIN_SEP_TENTHS = 0;      // exact-duplicate skip on bisect (C18)
static constexpr int    MIN_BISECT_GAP_TENTHS = 25;     // 2.5 dB minimum gap to bisect (C18)
static constexpr int    NO_STEP               = -100000;
static constexpr double LAG_STEP_DROP_S       = 0.15;   // pre-move step: < burst period so grid[0] is not skipped
static constexpr double LAG_CONFIRM_DROP_FM   = 0.25;   // post-move step: > FM burst period to confirm final gain
static constexpr double LAG_CONFIRM_DROP_AM   = 0.30;   // post-move step: > AM burst period to confirm final gain
static constexpr double LAG_VERIFY_DROP_FM    = 0.30;   // one-shot settle verify on FM (catches pipelined lag)
static constexpr double LAG_VERIFY_DROP_AM    = 0.40;   // one-shot settle verify on AM (catches pipelined lag)
static constexpr float  LAG_MOVE_DB           = 1.5f;   // rms or car move indicating in-flight lag

enum SbMode { SB_BOTH, SB_LOWER, SB_UPPER };
enum ProbeStatus { PROBE_OK, PROBE_SKIP, PROBE_FAIL };

inline char sbModeChar(SbMode m) {
    return m == SB_LOWER ? 'L' : m == SB_UPPER ? 'U' : 'B';
}

inline void emitNote(const Io &io, const char *text) {
    if (io.note && text) io.note(text);
}

inline float clipOf(const Reading &r, bool am) { return am ? r.am.clipRate : r.fm.clipRate; }
inline float rmsOf(const Reading &r, bool am)  { return am ? r.am.rmsDbfs  : r.fm.rmsDbfs; }
inline float carOf(const Reading &r, bool am)  { return am ? r.am.carDb    : r.fm.carDb; }
inline float peakOf(const Reading &r, bool am) { return am ? r.am.peakDbfs : r.fm.peakDbfs; }
inline float snrForLag(const Reading &r, bool am) {
    return am ? r.am.p1Db : std::max(r.fm.sbL, r.fm.sbU);
}
inline bool isValidReading(const Reading &r, bool am) {
    return r.ok && (am ? r.am.valid : r.fm.valid);
}

inline float fmSb(const Reading &r, SbMode m) {
    if (m == SB_LOWER) return r.fm.sbL;
    if (m == SB_UPPER) return r.fm.sbU;
    return 0.5f * (r.fm.sbL + r.fm.sbU);
}

// FM sideband mode pooled over the top 2 unclipped bursts by max(sbL, sbU) (C10, C11, C15).
inline SbMode pickFmSbMode(const std::vector<Reading> &pts) {
    int i0 = -1, i1 = -1;
    float best0 = -1e9f, best1 = -1e9f;
    for (int i = 0; i < (int)pts.size(); i++) {
        if (pts[(size_t)i].fm.clipRate >= CLIP_LIMIT) continue;
        const float ms = std::max(pts[(size_t)i].fm.sbL, pts[(size_t)i].fm.sbU);
        if (ms > best0) {
            best1 = best0; i1 = i0;
            best0 = ms;    i0 = i;
        } else if (ms > best1) {
            best1 = ms;    i1 = i;
        }
    }
    if (i0 < 0) return SB_BOTH;

    int poolIdx[2] = { i0, -1 };
    int poolN = 1;
    if (i1 >= 0 && best1 >= 3.0f && best1 >= best0 - 6.0f) {
        poolIdx[1] = i1;
        poolN = 2;
    }

    auto poolSide = [&](bool upper, float &sbOut, float &adjOut, float &rip3Out) {
        float sbSum = 0.0f, adjSum = 0.0f;
        float thAvg[3] = { 0.0f, 0.0f, 0.0f };
        for (int k = 0; k < poolN; k++) {
            const auto &f = pts[(size_t)poolIdx[k]].fm;
            sbSum  += upper ? f.sbU  : f.sbL;
            adjSum += upper ? f.adjU : f.adjL;
            const float *th = upper ? f.thNormU : f.thNormL;
            for (int j = 0; j < 3; j++) thAvg[j] += th[j];
        }
        const float invN = 1.0f / (float)poolN;
        sbOut  = sbSum  * invN;
        adjOut = adjSum * invN;
        for (int j = 0; j < 3; j++) thAvg[j] *= invN;
        const float thMax = std::max({ thAvg[0], thAvg[1], thAvg[2] });
        const float thMin = std::min({ thAvg[0], thAvg[1], thAvg[2] });
        rip3Out = 10.0f * std::log10(std::max(thMax, 1e-9f) / std::max(thMin, 1e-9f));
    };

    float sbL, adjL, ripL, sbU, adjU, ripU;
    poolSide(false, sbL, adjL, ripL);
    poolSide(true,  sbU, adjU, ripU);

    const bool spL = gainburst::isFmSpill(sbL, adjL, ripL);
    const bool spU = gainburst::isFmSpill(sbU, adjU, ripU);
    if (!spL && !spU) return SB_BOTH;
    if (!spL) return SB_LOWER;
    if (!spU) return SB_UPPER;

    // Both spilled: C11 tie-break order.
    if (sbL >= 3.0f && sbU < 2.0f) return SB_LOWER;
    if (sbU >= 3.0f && sbL < 2.0f) return SB_UPPER;
    const float dL = sbL - adjL;
    const float dU = sbU - adjU;
    if (std::fabs(dL - dU) >= 1.5f) return dL > dU ? SB_LOWER : SB_UPPER;
    return ripL < ripU ? SB_LOWER : SB_UPPER;
}

// Nearest point in pts strictly below gainTenths by at least minDgTenths (-1 if none).
inline int nearestBelowMinDg(const std::vector<Reading> &pts, int gainTenths, int minDgTenths) {
    int best = -1;
    for (int i = 0; i < (int)pts.size(); i++) {
        if (gainTenths - pts[(size_t)i].gain >= minDgTenths) {
            if (best < 0 || pts[(size_t)i].gain > pts[(size_t)best].gain) best = i;
        }
    }
    return best;
}

// Table step strictly inside (gLo, gHi) closest to midpoint (NO_STEP if none).
inline int midpointStep(const gaintable::Table &t, int gLo, int gHi) {
    if (gHi - gLo < MIN_BISECT_GAP_TENTHS) return NO_STEP;
    const double mid = 0.5 * (double)(gLo + gHi);
    int best = NO_STEP;
    double bestDist = 1e18;
    for (int s : t.steps) {
        if (s <= gLo || s >= gHi) continue;
        const double d = std::fabs((double)s - mid);
        if (d < bestDist - 1e-9) {
            bestDist = d;
            best = s;
        }
    }
    return best;
}

inline void sortByGain(std::vector<Reading> &pts) {
    std::sort(pts.begin(), pts.end(), [](const Reading &a, const Reading &b) {
        return a.gain < b.gain;
    });
}

inline bool allUnclipped(const std::vector<Reading> &pts, bool am) {
    for (const auto &p : pts)
        if (clipOf(p, am) >= CLIP_LIMIT) return false;
    return true;
}

inline int computeClipHi(const gaintable::Table &t, const std::vector<Reading> &pts, bool am) {
    if (allUnclipped(pts, am)) return t.gMax;
    int hi = t.gMin;
    bool found = false;
    for (const auto &p : pts) {
        if (clipOf(p, am) < CLIP_LIMIT) {
            if (!found || p.gain > hi) { hi = p.gain; found = true; }
        }
    }
    return found ? hi : t.gMin;
}

// Per-point AM eligibility on sorted pts: clip < 1e-4 && car >= max_unclipped_car_upto(g) - dropDb.
inline std::vector<bool> amEligibility(const std::vector<Reading> &pts, float carDropDb, int kneeCap) {
    std::vector<bool> elig(pts.size(), false);
    float maxCar = -1e9f;
    for (size_t i = 0; i < pts.size(); i++) {
        if (pts[i].am.clipRate >= CLIP_LIMIT) continue;
        if (pts[i].am.carDb > maxCar) maxCar = pts[i].am.carDb;
        if (pts[i].am.carDb >= maxCar - carDropDb &&
            (kneeCap == NO_KNEE || pts[i].gain <= kneeCap)) {
            elig[i] = true;
        }
    }
    return elig;
}

// Per-point FM analog eligibility: clip < 1e-4 && (fmKnee == NO_KNEE || gain <= fmKnee).
inline std::vector<bool> fmAnalogEligibility(const std::vector<Reading> &pts, int fmKnee) {
    std::vector<bool> elig(pts.size(), false);
    bool any = false;
    for (size_t i = 0; i < pts.size(); i++) {
        if (pts[i].fm.clipRate < CLIP_LIMIT && (fmKnee == NO_KNEE || pts[i].gain <= fmKnee)) {
            elig[i] = true;
            any = true;
        }
    }
    if (!any) {
        for (size_t i = 0; i < pts.size(); i++)
            if (pts[i].fm.clipRate < CLIP_LIMIT) elig[i] = true;
    }
    return elig;
}

struct Scanner {
    const gaintable::Table &t;
    const Io &io;
    bool am = false;

    Scanner(const gaintable::Table &t_, const Io &io_, bool am_) : t(t_), io(io_), am(am_) {}

    std::vector<Reading> pts;
    Reading lastMeasured;
    bool hasLast = false;
    int bursts = 0;
    int reads = 0;
    double settleS = BASE_SETTLE_S;
    bool lagVerified = false;          // true once rtl_tcp settle has been checked on this tune

    bool hasGainNear(int g, int minSepTenths) const {
        for (const auto &p : pts)
            if (std::abs(p.gain - g) <= minSepTenths) return true;
        return false;
    }

    // Wait for an in-flight rtl_tcp gain change to finish arriving, measuring the required settleS.
    // Pre-move rereads use short steps (LAG_STEP_DROP_S) so an intermediate gain is not skipped;
    // once movement is observed, post-move rereads use a longer step (LAG_CONFIRM_DROP_*) until
    // one consecutive burst is stable, ensuring the final gain has settled.
    bool waitLagSettle(Reading &r, int actualGain, bool isFirstCheck, bool verifyOnly, bool &movedOut) {
        movedOut = false;
        if (!io.reread) return true;

        const double burstS      = am ? 0.20 : 0.05;
        const double confirmDrop = am ? LAG_CONFIRM_DROP_AM : LAG_CONFIRM_DROP_FM;
        const double verifyDrop  = am ? LAG_VERIFY_DROP_AM  : LAG_VERIFY_DROP_FM;
        const double maxElapsedS = am ? 2.40 : 2.00;
        const int    maxNoMove   = verifyOnly ? 1 : (isFirstCheck ? (am ? 3 : 5) : 1);
        const int    maxRereads  = 8;

        double elapsedS     = settleS + burstS;
        double lastMoveEndS = 0.0;
        bool   everMoved    = false;
        int    noMoveCount  = 0;

        for (int iter = 0; iter < maxRereads && elapsedS < maxElapsedS; iter++) {
            const double dropS = everMoved
                                     ? confirmDrop
                                     : (verifyOnly ? verifyDrop : (isFirstCheck ? LAG_STEP_DROP_S : 0.25));
            Reading r2 = io.reread(dropS);
            reads++;
            if (!isValidReading(r2, am)) return false;
            r2.gain = actualGain;
            elapsedS += dropS + burstS;

            const bool clipChanged = (clipOf(r, am) >= CLIP_LIMIT) != (clipOf(r2, am) >= CLIP_LIMIT);
            const bool levelMoved  = (std::fabs(rmsOf(r2, am) - rmsOf(r, am)) >= LAG_MOVE_DB) ||
                                     (std::fabs(carOf(r2, am) - carOf(r, am)) >= LAG_MOVE_DB);
            const bool moved = levelMoved || clipChanged;

            r = r2;
            if (moved) {
                everMoved = true;
                lastMoveEndS = elapsedS;
            } else {
                if (everMoved) break;           // one stable burst after movement -> settled
                noMoveCount++;
                if (noMoveCount >= maxNoMove) break;
            }
        }

        if (everMoved) {
            const double needed = std::min(MAX_SETTLE_S, std::max(BUMPED_SETTLE_S, lastMoveEndS + 0.05));
            if (needed > settleS) settleS = needed;
            emitNote(io, "rtl_tcp lag retry (moved)");
            movedOut = true;
        } else if (!verifyOnly) {
            emitNote(io, "rtl_tcp lag retry (steady)");
        }
        return true;
    }

    ProbeStatus probe(int targetTenths, int minSepTenths, bool isFirstStride, bool *lagMovedOut = nullptr) {
        if (lagMovedOut) *lagMovedOut = false;
        if (bursts >= MAX_BURSTS) return PROBE_SKIP;
        const int g = gaintable::nearest(t, targetTenths);
        if (hasGainNear(g, minSepTenths)) return PROBE_SKIP;

        Reading r = io.measure(g, settleS);
        bursts++;
        reads++;
        if (!isValidReading(r, am)) return PROBE_FAIL;
        const int actualGain = r.gain;

        // C9 / C17: dip guard FIRST (at most 1 dip retry, no extra settle).
        const bool dipped = am ? r.am.dip : r.fm.dip;
        if (dipped && io.reread) {
            emitNote(io, "dip retry");
            Reading r2 = io.reread(0.0);
            reads++;
            if (!isValidReading(r2, am)) return PROBE_FAIL;
            r = r2;
            r.gain = actualGain;
        }

        // Network lag detection and adaptive settle (rtl_tcp only; never on USB).
        if (io.network && hasLast && io.reread) {
            const float dgSigned = (float)(r.gain - lastMeasured.gain) * 0.1f;
            const float dgAbs    = std::fabs(dgSigned);
            bool lagMoved = false;

            if (dgAbs >= 5.0f && clipOf(lastMeasured, am) < CLIP_LIMIT && clipOf(r, am) < CLIP_LIMIT) {
                // Signed response: catches both flat response (~0) and wrong-direction jump (<0).
                const float sRms = (rmsOf(r, am) - rmsOf(lastMeasured, am)) / dgSigned;
                const float sCar = (carOf(r, am) - carOf(lastMeasured, am)) / dgSigned;
                const float dSnr = std::fabs(snrForLag(r, am) - snrForLag(lastMeasured, am));
                const bool wrongSign = (sRms < -0.15f || sCar < -0.15f);
                const bool anomaly   = (sRms < 0.25f && sCar < 0.25f && (dSnr < 2.0f || wrongSign));

                if (anomaly) {
                    if (!waitLagSettle(r, actualGain, isFirstStride, /*verifyOnly=*/false, lagMoved))
                        return PROBE_FAIL;
                } else if (isFirstStride && !lagVerified) {
                    // One-shot settle verify on the first upward stride: breaks pipelined-lag symmetry.
                    if (!waitLagSettle(r, actualGain, /*isFirstCheck=*/true, /*verifyOnly=*/true, lagMoved))
                        return PROBE_FAIL;
                }
            } else if (isFirstStride && !lagVerified && clipOf(r, am) < CLIP_LIMIT) {
                if (!waitLagSettle(r, actualGain, /*isFirstCheck=*/true, /*verifyOnly=*/true, lagMoved))
                    return PROBE_FAIL;
            }

            if (isFirstStride) lagVerified = true;
            if (lagMovedOut) *lagMovedOut = lagMoved;
        }

        lastMeasured = r;
        hasLast = true;

        // Store (replace if hardware quantized to an existing step).
        for (auto &p : pts) {
            if (p.gain == r.gain) { p = r; return PROBE_OK; }
        }
        pts.push_back(r);
        return PROBE_OK;
    }

    Result makeFailed() const {
        Result res;
        res.gain = -1;
        res.kind = FAILED;
        res.bursts = bursts;
        res.reads = reads;
        res.settleS = settleS;
        std::snprintf(res.metrics, sizeof(res.metrics), "failed");
        return res;
    }

    Result run() {
        Result res;
        if (gaintable::isFixed(t)) {
            res.kind = FIXED;
            res.gain = t.steps.empty() ? 0 : t.steps[0];
            res.clipHi = res.gain;
            res.winLo = res.gain;
            res.winHi = res.gain;
            emitNote(io, "fixed gain");
            std::snprintf(res.metrics, sizeof(res.metrics), "fixed");
            return res;
        }
        if (!io.measure) return makeFailed();

        lagVerified = !io.network;

        const std::vector<int> grid = am ? gaintable::coarseGridAm(t) : gaintable::coarseGridFm(t);
        int fmKnee = NO_KNEE;
        int amKnee = NO_KNEE;
        int amAnalogKnee = NO_KNEE;
        float amMaxCar = -1e9f;

        // Track bottom upward coarse readings for C8/C20a stuck-server detection.
        std::vector<Reading> bottomCoarse;
        bottomCoarse.reserve(3);

        // 1. Coarse scan low -> high.
        for (size_t i = 0; i < grid.size() && bursts < MAX_BURSTS; i++) {
            bool lagMoved = false;
            const bool isFirstStride = (i == 1 && !lagVerified);
            const ProbeStatus st = probe(grid[i], COARSE_MIN_SEP_TENTHS, isFirstStride, &lagMoved);
            if (st == PROBE_FAIL) return makeFailed();
            if (st == PROBE_SKIP) continue;

            // If network lag caused grid[0] to read a stale clipping pre-tune gain, wait for it to settle.
            if (i == 0 && io.network && clipOf(pts.back(), am) >= CLIP_LIMIT) {
                bool clipLagMoved = false;
                if (!waitLagSettle(pts.back(), pts.back().gain, /*isFirstCheck=*/true,
                                   /*verifyOnly=*/false, clipLagMoved))
                    return makeFailed();
                if (clipLagMoved) {
                    lastMeasured = pts.back();
                    lagVerified = true;
                }
            }

            // If lag was discovered on the first upward stride, discard stale pre-settle pts[0].
            if (isFirstStride && lagMoved && pts.size() >= 2) {
                const Reading clean = pts.back();
                pts.clear();
                pts.push_back(clean);
                fmKnee = NO_KNEE;
                amKnee = NO_KNEE;
                amAnalogKnee = NO_KNEE;
                amMaxCar = -1e9f;
                bottomCoarse.clear();

                // If grid[1] itself clips, re-probe grid[0] (and gMin if needed) at the adapted settleS.
                if (clipOf(clean, am) >= CLIP_LIMIT) {
                    if (probe(grid[0], BISECT_MIN_SEP_TENTHS, false) == PROBE_FAIL) return makeFailed();
                    if (clipOf(pts.back(), am) >= CLIP_LIMIT && t.gMin < pts.back().gain) {
                        if (probe(t.gMin, BISECT_MIN_SEP_TENTHS, false) == PROBE_FAIL) return makeFailed();
                    }
                    emitNote(io, "early stop");
                    break;
                }
            }

            const Reading &b = pts.back();
            if (i == 0 && clipOf(b, am) >= CLIP_LIMIT) {
                if (t.gMin < b.gain && probe(t.gMin, BISECT_MIN_SEP_TENTHS, false) == PROBE_FAIL)
                    return makeFailed();
                emitNote(io, "early stop");
                break;
            }
            if (clipOf(b, am) >= CLIP_LIMIT) {
                emitNote(io, "early stop");
                break;
            }

            if (bottomCoarse.size() < 3) bottomCoarse.push_back(b);

            // C8 / C20a / C22: stuck-server fallback after first two upward coarse strides.
            if (io.network && bottomCoarse.size() == 3 && i == 2) {
                const int span = bottomCoarse[2].gain - bottomCoarse[0].gain;
                const bool flat01 = std::fabs(rmsOf(bottomCoarse[1], am) - rmsOf(bottomCoarse[0], am)) < 1.0f &&
                                    std::fabs(carOf(bottomCoarse[1], am) - carOf(bottomCoarse[0], am)) < 1.0f;
                const bool flat12 = std::fabs(rmsOf(bottomCoarse[2], am) - rmsOf(bottomCoarse[1], am)) < 1.0f &&
                                    std::fabs(carOf(bottomCoarse[2], am) - carOf(bottomCoarse[1], am)) < 1.0f;
                if (span >= gaintable::stuckBottomSpanTenths(t) && flat01 && flat12) {
                    emitNote(io, "rtl_tcp stuck fallback");
                    res.kind = STUCK_FALLBACK;
                    res.gain = gaintable::fallbackGain(t, am);
                    res.peakDbfs = peakOf(b, am);
                    res.quality = 0;
                    res.bursts = bursts;
                    res.reads = reads;
                    res.clipHi = t.gMax;
                    res.winLo = std::max(t.gMin, res.gain - (am ? 70 : 90));
                    res.winHi = std::min(t.gMax, res.gain + 30);
                    res.carDb = carOf(b, am);
                    res.rmsDbfs = rmsOf(b, am);
                    res.carFloorDb = am ? b.am.cnDb : b.fm.carFloorDb;
                    res.settleS = settleS;
                    std::snprintf(res.metrics, sizeof(res.metrics), "stuck fallback");
                    return res;
                }
            }

            // Carrier slope strictly over >= 5.0 dB stride, both cars > -48 dBFS (C22).
            // A subsequent clearly linear climb clears any earlier false knee from uneven low steps or noise.
            const int prev = nearestBelowMinDg(pts, b.gain, 50);
            if (prev >= 0 && carOf(pts[(size_t)prev], am) > -48.0f && carOf(b, am) > -48.0f) {
                const float dCar = carOf(b, am) - carOf(pts[(size_t)prev], am);
                const float dg = (float)(b.gain - pts[(size_t)prev].gain) * 0.1f;
                const float sCar = dCar / dg;
                if (sCar >= 0.70f && dCar >= 3.0f) {
                    fmKnee = NO_KNEE;
                    amKnee = NO_KNEE;
                    amAnalogKnee = NO_KNEE;
                } else {
                    if (!am && sCar < 0.55f && fmKnee == NO_KNEE)
                        fmKnee = b.gain;
                    if (am && sCar < 0.50f && amKnee == NO_KNEE)
                        amKnee = pts[(size_t)prev].gain;
                    if (am && sCar < 0.60f && amAnalogKnee == NO_KNEE)
                        amAnalogKnee = b.gain;
                }
            }

            if (am) {
                if (b.am.carDb > amMaxCar) amMaxCar = b.am.carDb;
                // C13 / C20b: AM carrier-drop break (4.0 dB).
                if (b.am.carDb < amMaxCar - 4.0f) {
                    emitNote(io, "early stop");
                    break;
                }
                // AM HD early stop.
                float p1MaxPrev = -1e9f;
                for (size_t k = 0; k + 1 < pts.size(); k++)
                    if (pts[k].am.p1Db > p1MaxPrev) p1MaxPrev = pts[k].am.p1Db;
                if (p1MaxPrev >= 4.0f && b.am.p1Db <= p1MaxPrev - 3.0f) {
                    emitNote(io, "early stop");
                    break;
                }
            } else {
                // C19: recompute curMax over pts[0..n-2] under current sbMode before early stop.
                const SbMode m = pickFmSbMode(pts);
                float sbMaxPrev = -1e9f, cfMaxPrev = -1e9f;
                for (size_t k = 0; k + 1 < pts.size(); k++) {
                    const float s = fmSb(pts[k], m);
                    if (s > sbMaxPrev) sbMaxPrev = s;
                    if (pts[k].fm.carFloorDb > cfMaxPrev) cfMaxPrev = pts[k].fm.carFloorDb;
                }
                const float curSb = fmSb(b, m);
                if (sbMaxPrev >= 6.0f && curSb <= sbMaxPrev - 3.0f) {
                    emitNote(io, "early stop");
                    break;
                }
                if (fmKnee != NO_KNEE && sbMaxPrev >= 4.0f && curSb <= sbMaxPrev - 2.0f) {
                    emitNote(io, "early stop");
                    break;
                }
                // C25: analog-FM early stop when no HD and car-floor drops >= 4 dB from >= 15 dB.
                const bool hasHdNow = std::max(sbMaxPrev, curSb) >= 3.0f;
                if (!hasHdNow && cfMaxPrev >= 15.0f && b.fm.carFloorDb <= cfMaxPrev - 4.0f) {
                    emitNote(io, "early stop");
                    break;
                }
            }
        }

        // 2. Optional gMax probe if budget remains, all unclipped, and top stride still rose >= 1 dB.
        if (bursts < MAX_BURSTS && pts.size() >= 2 && allUnclipped(pts, am)) {
            sortByGain(pts);
            const Reading &top = pts.back();
            const Reading &prv = pts[pts.size() - 2];
            bool rising = false;
            if (!am) {
                const SbMode m = pickFmSbMode(pts);
                float sbMax = -1e9f;
                for (const auto &p : pts) sbMax = std::max(sbMax, fmSb(p, m));
                const bool hd = sbMax >= 3.0f;
                if (fmKnee == NO_KNEE) {
                    rising = hd ? (fmSb(top, m) - fmSb(prv, m) >= 1.0f)
                                : (top.fm.carFloorDb - prv.fm.carFloorDb >= 1.0f);
                }
            } else {
                const auto elig = amEligibility(pts, 4.0f, NO_KNEE);
                if (elig.back()) {
                    float p1Max = -1e9f;
                    for (size_t i = 0; i < pts.size(); i++)
                        if (elig[i]) p1Max = std::max(p1Max, pts[i].am.p1Db);
                    const bool hd = p1Max >= 2.0f;
                    rising = hd ? (top.am.p1Db - prv.am.p1Db >= 1.0f)
                                : (top.am.cnDb - prv.am.cnDb >= 1.0f);
                }
            }
            if (rising && top.gain < t.gMax) {
                if (probe(t.gMax, COARSE_MIN_SEP_TENTHS, false) == PROBE_FAIL) return makeFailed();
            }
        }

        // 3. Bisect refinement (C12, C18, C22, C25; refinement never creates a knee).
        sortByGain(pts);
        while (bursts < MAX_BURSTS && !pts.empty()) {
            const SbMode sbMode = am ? SB_BOTH : pickFmSbMode(pts);
            bool hasHd = false;
            int bi = bestEligibleIndex(sbMode, fmKnee, amAnalogKnee, hasHd);
            if (bi < 0 || clipOf(pts[(size_t)bi], am) >= CLIP_LIMIT) break;

            const int gTry = pickBisectTarget(bi, sbMode, hasHd);
            if (gTry == NO_STEP) break;
            const ProbeStatus st = probe(gTry, BISECT_MIN_SEP_TENTHS, false);
            if (st == PROBE_FAIL) return makeFailed();
            if (st == PROBE_SKIP) break;
            sortByGain(pts);
        }

        // 4. Final selection.
        sortByGain(pts);
        const SbMode sbMode = am ? SB_BOTH : pickFmSbMode(pts);
        const int clipHi = computeClipHi(t, pts, am);
        int pickIdx = 0;
        bool hasHd = false;

        if (!am) {
            float sbMax = -1e9f;
            for (const auto &p : pts)
                if (p.fm.clipRate < CLIP_LIMIT) sbMax = std::max(sbMax, fmSb(p, sbMode));
            hasHd = sbMax >= 3.0f;
            pickIdx = hasHd ? pickFmHd(sbMode, sbMax, fmKnee)
                            : pickFmAnalog(fmKnee);
        } else {
            const auto elig = amEligibility(pts, 4.0f, NO_KNEE);
            float p1Max = -1e9f;
            for (size_t i = 0; i < pts.size(); i++)
                if (elig[i]) p1Max = std::max(p1Max, pts[i].am.p1Db);
            hasHd = p1Max >= 2.0f;
            pickIdx = hasHd ? pickAmHd(elig, p1Max)
                            : pickAmAnalog(amAnalogKnee);
        }

        const Reading &chosen = pts[(size_t)pickIdx];
        res.gain       = chosen.gain;
        res.kind       = hasHd ? HD : ANALOG;
        res.peakDbfs   = peakOf(chosen, am);
        res.bursts     = bursts;
        res.reads      = reads;
        res.clipHi     = clipHi;
        res.knee       = am ? amKnee : fmKnee;
        res.winLo      = std::max(t.gMin, res.gain - (am ? 70 : 90));
        res.winHi      = std::max(res.gain, am ? clipHi
                                               : std::min(clipHi, fmKnee != NO_KNEE ? fmKnee : t.gMax));
        res.carDb      = carOf(chosen, am);
        res.rmsDbfs    = rmsOf(chosen, am);
        res.carFloorDb = am ? chosen.am.cnDb : chosen.fm.carFloorDb;
        res.sbMode     = am ? 'B' : sbModeChar(sbMode);
        res.settleS    = settleS;

        if (hasHd) {
            const float qDb = am ? chosen.am.p1Db : fmSb(chosen, sbMode);
            res.quality = (int)std::lround(std::max(0.0f, qDb) * 10.0f);
        } else {
            res.quality = 0;
        }

        // Format short pick summary (<= 63 chars).
        char knBuf[16] = {0};
        if (res.hasKnee()) std::snprintf(knBuf, sizeof(knBuf), " kn=%.1f", res.knee * 0.1f);
        if (!am) {
            if (hasHd) {
                std::snprintf(res.metrics, sizeof(res.metrics),
                              "hd %c sb=%.1f cf=%.1f ceil=%.1f%s",
                              res.sbMode, fmSb(chosen, sbMode), chosen.fm.carFloorDb,
                              clipHi * 0.1f, knBuf);
            } else {
                std::snprintf(res.metrics, sizeof(res.metrics),
                              "an cf=%.1f ceil=%.1f%s",
                              chosen.fm.carFloorDb, clipHi * 0.1f, knBuf);
            }
        } else {
            if (hasHd) {
                std::snprintf(res.metrics, sizeof(res.metrics),
                              "hd p1=%.1f ceil=%.1f%s",
                              chosen.am.p1Db, clipHi * 0.1f, knBuf);
            } else {
                std::snprintf(res.metrics, sizeof(res.metrics),
                              "an cn=%.1f ceil=%.1f%s",
                              chosen.am.cnDb, clipHi * 0.1f, knBuf);
            }
        }
        return res;
    }

    int bestEligibleIndex(SbMode sbMode, int fmKnee, int amAnalogKnee, bool &hasHd) const {
        if (!am) {
            float sbMax = -1e9f;
            int bestHd = -1;
            for (int i = 0; i < (int)pts.size(); i++) {
                if (pts[(size_t)i].fm.clipRate >= CLIP_LIMIT) continue;
                const float s = fmSb(pts[(size_t)i], sbMode);
                if (s > sbMax) { sbMax = s; bestHd = i; }
            }
            if (bestHd >= 0 && sbMax >= 3.0f) { hasHd = true; return bestHd; }

            // C25: analog FM maximizes car-floor.
            hasHd = false;
            const auto elig = fmAnalogEligibility(pts, fmKnee);
            int bestAn = -1;
            float cfMax = -1e9f;
            for (int i = 0; i < (int)pts.size(); i++) {
                if (!elig[(size_t)i]) continue;
                if (pts[(size_t)i].fm.carFloorDb > cfMax) {
                    cfMax = pts[(size_t)i].fm.carFloorDb;
                    bestAn = i;
                }
            }
            return bestAn >= 0 ? bestAn : 0;
        }

        // AM: check HD eligibility (4.0 dB car drop, C13/C20b).
        const auto eligHd = amEligibility(pts, 4.0f, NO_KNEE);
        int bestHd = -1;
        float p1Max = -1e9f;
        for (int i = 0; i < (int)pts.size(); i++) {
            if (!eligHd[(size_t)i]) continue;
            if (pts[(size_t)i].am.p1Db > p1Max) { p1Max = pts[(size_t)i].am.p1Db; bestHd = i; }
        }
        if (bestHd >= 0 && p1Max >= 2.0f) { hasHd = true; return bestHd; }

        // AM analog (C24): maximize C/N.
        hasHd = false;
        const auto eligAn = amEligibility(pts, 2.0f, amAnalogKnee);
        int bestAn = -1;
        float cnMax = -1e9f;
        for (int i = 0; i < (int)pts.size(); i++) {
            if (!eligAn[(size_t)i]) continue;
            if (pts[(size_t)i].am.cnDb > cnMax) { cnMax = pts[(size_t)i].am.cnDb; bestAn = i; }
        }
        if (bestAn >= 0) return bestAn;
        for (int i = 0; i < (int)pts.size(); i++)
            if (pts[(size_t)i].am.clipRate < CLIP_LIMIT) return i;
        return 0;
    }

    float metricOf(const Reading &r, SbMode sbMode, bool hasHd) const {
        if (!am) return hasHd ? fmSb(r, sbMode) : r.fm.carFloorDb;
        return hasHd ? r.am.p1Db : r.am.cnDb;
    }

    int pickBisectTarget(int bi, SbMode sbMode, bool hasHd) const {
        const int n = (int)pts.size();
        // C12: if lowest measured gain wins and gMin hasn't been probed yet, probe gMin.
        if (bi == 0 && pts[0].gain > t.gMin) return t.gMin;

        // C12: if gMin is already competitive with pts[1], bisect gMin..pts[1] before going up.
        if (bi == 1 && pts[0].gain == t.gMin && clipOf(pts[0], am) < CLIP_LIMIT) {
            const float tieTol = (!am && hasHd) ? 1.5f : (am && !hasHd) ? 2.0f : 1.0f;
            if (metricOf(pts[0], sbMode, hasHd) >= metricOf(pts[1], sbMode, hasHd) - tieTol) {
                const int lowMid = midpointStep(t, pts[0].gain, pts[1].gain);
                if (lowMid != NO_STEP) return lowMid;
            }
        }

        // Standard bisect: (1) above bi, (2) below bi (C18).
        if (bi + 1 < n) {
            const int hiMid = midpointStep(t, pts[(size_t)bi].gain, pts[(size_t)(bi + 1)].gain);
            if (hiMid != NO_STEP) return hiMid;
        }
        if (bi > 0) {
            const int loMid = midpointStep(t, pts[(size_t)(bi - 1)].gain, pts[(size_t)bi].gain);
            if (loMid != NO_STEP) return loMid;
        }
        return NO_STEP;
    }

    // FM HD plateau pick (C27): unclipped within 1.5 dB of sbMax; fmKnee caps only inside
    // the plateau; gain-space 40th percentile.
    int pickFmHd(SbMode sbMode, float sbMax, int fmKnee) const {
        std::vector<int> plat;
        for (int i = 0; i < (int)pts.size(); i++) {
            if (pts[(size_t)i].fm.clipRate < CLIP_LIMIT &&
                fmSb(pts[(size_t)i], sbMode) >= sbMax - 1.5f) {
                plat.push_back(i);
            }
        }
        if (plat.empty()) return 0;

        // Demoted knee cap: apply <= fmKnee only if at least one plateau point satisfies it.
        if (fmKnee != NO_KNEE) {
            std::vector<int> capped;
            for (int idx : plat)
                if (pts[(size_t)idx].gain <= fmKnee) capped.push_back(idx);
            if (!capped.empty()) plat = std::move(capped);
        }

        const float gLo = (float)pts[(size_t)plat.front()].gain;
        const float gHi = (float)pts[(size_t)plat.back()].gain;
        const float target = gLo + 0.40f * (gHi - gLo);
        int bestIdx = plat.front();
        float bestDist = 1e9f;
        for (int idx : plat) {
            const float d = std::fabs((float)pts[(size_t)idx].gain - target);
            if (d < bestDist - 1e-4f ||
                (std::fabs(d - bestDist) <= 1e-4f &&
                 fmSb(pts[(size_t)idx], sbMode) > fmSb(pts[(size_t)bestIdx], sbMode))) {
                bestDist = d;
                bestIdx = idx;
            }
        }
        return bestIdx;
    }

    // FM analog pick (C23): eligible (unclipped, <= fmKnee), lowest gain within 1.0 dB of max car-floor.
    int pickFmAnalog(int fmKnee) const {
        const auto elig = fmAnalogEligibility(pts, fmKnee);
        float cfMax = -1e9f;
        for (size_t i = 0; i < pts.size(); i++)
            if (elig[i]) cfMax = std::max(cfMax, pts[i].fm.carFloorDb);
        for (int i = 0; i < (int)pts.size(); i++)
            if (elig[(size_t)i] && pts[(size_t)i].fm.carFloorDb >= cfMax - 1.0f) return i;
        return 0;
    }

    // AM HD pick (C2, C13, C20b): argmax P1 among eligible; if next measured gain up fails
    // (clips, fails car-4, or P1 drops >= 3 dB), back off to highest eligible within 1.0 dB below.
    int pickAmHd(const std::vector<bool> &elig, float p1Max) const {
        int peakIdx = -1;
        float bestP1 = -1e9f;
        for (int i = 0; i < (int)pts.size(); i++) {
            if (!elig[(size_t)i]) continue;
            if (pts[(size_t)i].am.p1Db > bestP1) {
                bestP1 = pts[(size_t)i].am.p1Db;
                peakIdx = i;
            }
        }
        if (peakIdx < 0) return 0;

        bool cliffAbove = false;
        if (peakIdx + 1 < (int)pts.size()) {
            const int nxt = peakIdx + 1;
            if (pts[(size_t)nxt].gain - pts[(size_t)peakIdx].gain <= 80) {
                cliffAbove = (pts[(size_t)nxt].am.clipRate >= CLIP_LIMIT) ||
                             !elig[(size_t)nxt] ||
                             (pts[(size_t)nxt].am.p1Db <= p1Max - 3.0f);
            }
        }
        if (cliffAbove) {
            for (int i = peakIdx - 1; i >= 0; i--) {
                if (elig[(size_t)i] && pts[(size_t)i].am.p1Db >= p1Max - 1.0f)
                    return i;
            }
        }
        return peakIdx;
    }

    // AM analog pick (C24): argmax C/N among unclipped, car >= max-2, <= coarse s_car >= 0.60 knee.
    int pickAmAnalog(int amAnalogKnee) const {
        const auto elig = amEligibility(pts, 2.0f, amAnalogKnee);
        int best = -1;
        float cnMax = -1e9f;
        for (int i = 0; i < (int)pts.size(); i++) {
            if (!elig[(size_t)i]) continue;
            if (pts[(size_t)i].am.cnDb > cnMax) {
                cnMax = pts[(size_t)i].am.cnDb;
                best = i;
            }
        }
        if (best >= 0) return best;
        for (int i = 0; i < (int)pts.size(); i++)
            if (pts[(size_t)i].am.clipRate < CLIP_LIMIT) return i;
        return 0;
    }
};

enum VerifyOutcome { VERIFY_SKIP, VERIFY_OK, VERIFY_REJECTED, VERIFY_FAIL };

inline VerifyOutcome verifyRemembered(const gaintable::Table &t, const Io &io, bool am,
                                      const gainrecord::Record *rem, Result &out, int &verifyReads) {
    verifyReads = 0;
    if (!rem || !rem->valid() || gaintable::isFixed(t) || !io.check) return VERIFY_SKIP;

    const int g0 = gaintable::nearest(t, rem->gain);
    if (std::abs(g0 - rem->gain) > 10) return VERIFY_SKIP;   // > 1.0 dB from any real table step

    auto doCheck = [&](int targetG, double settleS, Reading &r) -> bool {
        r = io.check(targetG, settleS);
        verifyReads++;
        if (!isValidReading(r, am)) return false;
        const int actualG = r.gain;
        const bool dipped = am ? r.am.dip : r.fm.dip;
        if (dipped && io.reread) {
            emitNote(io, "dip retry");
            Reading r2 = io.reread(0.0);
            verifyReads++;
            if (!isValidReading(r2, am)) return false;
            r = r2;
            r.gain = actualG;
        }
        return true;
    };

    auto doReread = [&](int actualG, double dropS, Reading &r) -> bool {
        r = io.reread(dropS);
        verifyReads++;
        if (!isValidReading(r, am)) return false;
        r.gain = actualG;
        return true;
    };

    auto snrOf = [&](const Reading &r) -> float {
        return am ? r.am.p1Db : cleanSbDb(r.fm);
    };

    const float remCar = rem->car * 0.1f;
    const float remRms = rem->rms * 0.1f;
    const float remSnr = rem->snr * 0.1f;

    auto checkB0 = [&](const Reading &r, char *why, size_t whySz) -> bool {
        const float cl = clipOf(r, am);
        if (cl >= CLIP_LIMIT) {
            std::snprintf(why, whySz, "clip %.1e", cl);
            return false;
        }
        const float rms = rmsOf(r, am);
        if (std::fabs(rms - remRms) > 4.0f) {
            std::snprintf(why, whySz, "rms %.1f, was %.1f", rms, remRms);
            return false;
        }
        const float car = carOf(r, am);
        if (std::fabs(car - remCar) > 4.0f) {
            std::snprintf(why, whySz, "car %.1f, was %.1f", car, remCar);
            return false;
        }
        if (rem->hasHd == 1) {
            const float snr = snrOf(r);
            if (snr < remSnr - 2.0f) {
                std::snprintf(why, whySz, "%s %.1f, was %.1f", am ? "p1" : "sb", snr, remSnr);
                return false;
            }
        }
        return true;
    };

    auto rejectWith = [&](const char *why) -> VerifyOutcome {
        if (io.rejected && why) io.rejected(why);
        return VERIFY_REJECTED;
    };

    auto movedAny = [&](const Reading &a, const Reading &b) -> bool {
        return std::fabs(rmsOf(b, am) - rmsOf(a, am)) >= LAG_MOVE_DB ||
               std::fabs(carOf(b, am) - carOf(a, am)) >= LAG_MOVE_DB ||
               ((clipOf(a, am) >= CLIP_LIMIT) != (clipOf(b, am) >= CLIP_LIMIT));
    };

    // Signed movement from a -> b for expected gain direction dir (+1 up, -1 down).
    // Requires >= 1.5 dB change in the expected direction and forbids RMS moving backwards
    // (on FM neither rms nor car may move backwards; on AM car may dip slightly in compression).
    auto movedSigned = [&](const Reading &a, const Reading &b, float dir) -> bool {
        const float dRms = dir * (rmsOf(b, am) - rmsOf(a, am));
        const float dCar = dir * (carOf(b, am) - carOf(a, am));
        if (am) {
            return (dRms >= LAG_MOVE_DB) || (dCar >= LAG_MOVE_DB && dRms >= 0.0f);
        }
        return (dRms >= LAG_MOVE_DB || dCar >= LAG_MOVE_DB) && dRms >= -0.5f && dCar >= -0.5f;
    };

    const double rereadDrop   = am ? 0.40 : 0.30;
    const double bumpedSettle = am ? 0.60 : 0.55;
    double vSettle = BASE_SETTLE_S;

    // Burst 0 at rem's gain.
    Reading r0;
    if (!doCheck(g0, vSettle, r0)) return VERIFY_FAIL;

    char why[64] = {0};
    if (!checkB0(r0, why, sizeof(why))) {
        if (io.network && io.reread) {
            Reading r0b;
            if (!doReread(r0.gain, rereadDrop, r0b)) return VERIFY_FAIL;
            if (movedAny(r0, r0b)) vSettle = bumpedSettle;
            r0 = r0b;
        }
        if (!checkB0(r0, why, sizeof(why))) return rejectWith(why);
    }

    // Choose Burst 1 gain: >= 6 dB lower (or >= 6 dB higher if burst 0 < 7.7 dB), fallback to other side.
    int g1 = NO_STEP;
    const int gLo = gaintable::prevStepAtMost(t, r0.gain - 60);
    const int gHi = gaintable::nextStepAtLeast(t, r0.gain + 60);
    const bool hasLo = (r0.gain - gLo >= 60);
    const bool hasHi = (gHi - r0.gain >= 60);
    if (r0.gain < 77) {
        if (hasHi) g1 = gHi;
        else if (hasLo) g1 = gLo;
    } else {
        if (hasLo) g1 = gLo;
        else if (hasHi) g1 = gHi;
    }
    if (g1 == NO_STEP) return rejectWith("no 6 dB check step");

    // Burst 1 at the 6 dB check step.
    Reading r1;
    if (!doCheck(g1, vSettle, r1)) return VERIFY_FAIL;

    Reading g0Read = r0;
    Reading g1Read = r1;
    int verifyBursts = 2;

    if (io.network) {
        // Round-trip proof (g0 -> g1 -> g0): a signed move from g0 to g1 followed by a signed
        // return from g1 to g0 proves that g1Read belongs to g1 and g0Read belongs to g0 for
        // any pre-tune gain g_old and any server lag (only (g_old,g1,g0) and (g0,g1,g0) can
        // move in +dir then -dir; both guarantee g1Read == g1 and g0Read == g0).
        const float dir = (r1.gain > r0.gain) ? 1.0f : -1.0f;

        if (!movedSigned(r0, r1, dir)) {
            if (io.reread) {
                Reading r1b;
                if (!doReread(r1.gain, rereadDrop, r1b)) return VERIFY_FAIL;
                if (movedAny(r1, r1b)) vSettle = bumpedSettle;
                r1 = r1b;
            }
            if (!movedSigned(r0, r1, dir)) {
                std::snprintf(why, sizeof(why), "no %s move (rms %+.1f car %+.1f)",
                              dir < 0.0f ? "down" : "up",
                              rmsOf(r1, am) - rmsOf(r0, am),
                              carOf(r1, am) - carOf(r0, am));
                return rejectWith(why);
            }
        }

        // Burst 2: return to g0 and confirm signed return + record match.
        Reading r2;
        if (!doCheck(r0.gain, vSettle, r2)) return VERIFY_FAIL;
        verifyBursts = 3;

        g1Read = r1;
        g0Read = r2;
        bool retMoved = movedSigned(g1Read, g0Read, -dir);
        bool b0Ok     = retMoved && checkB0(g0Read, why, sizeof(why));

        if (!b0Ok && io.reread) {
            // If r2 moved further in +dir from r1, r1 was g0 arriving late and r2 is g1.
            if (movedSigned(r1, r2, dir)) {
                g1Read = r2;
                g1Read.gain = r1.gain;
            }
            Reading r2b;
            if (!doReread(r0.gain, rereadDrop, r2b)) return VERIFY_FAIL;
            g0Read = r2b;
            retMoved = movedSigned(g1Read, g0Read, -dir);
            b0Ok     = retMoved && checkB0(g0Read, why, sizeof(why));
        }
        if (!retMoved) {
            std::snprintf(why, sizeof(why), "no return (rms %+.1f car %+.1f)",
                          rmsOf(g0Read, am) - rmsOf(g1Read, am),
                          carOf(g0Read, am) - carOf(g1Read, am));
            return rejectWith(why);
        }
        if (!b0Ok) return rejectWith(why);
    }

    const float dg = std::fabs((float)(g0Read.gain - g1Read.gain)) * 0.1f;
    if (dg < 0.5f) return rejectWith("no gain step");

    const float sCar = (g0Read.gain > g1Read.gain)
                           ? (carOf(g0Read, am) - carOf(g1Read, am)) / dg
                           : (carOf(g1Read, am) - carOf(g0Read, am)) / dg;
    if (!am) {
        const int gMinStep = std::min(g0Read.gain, g1Read.gain);
        const int gMaxStep = std::max(g0Read.gain, g1Read.gain);
        const float sLimit = (gMinStep < 90 && gMaxStep < 160) ? 0.45f : 0.65f;
        const Reading &loRead = (g0Read.gain < g1Read.gain) ? g0Read : g1Read;
        const bool loNoiseFloor = (loRead.fm.carDb <= -48.0f || loRead.fm.carFloorDb < 12.0f);
        const float sRms = (g0Read.gain > g1Read.gain)
                               ? (rmsOf(g0Read, am) - rmsOf(g1Read, am)) / dg
                               : (rmsOf(g1Read, am) - rmsOf(g0Read, am)) / dg;
        const float sTest = loNoiseFloor ? std::max(sCar, sRms) : sCar;
        if (sTest < sLimit) {
            std::snprintf(why, sizeof(why), "slope %.2f", sTest);
            return rejectWith(why);
        }
    }

    const float snr0 = snrOf(g0Read);
    const float snr1 = snrOf(g1Read);
    if (rem->hasHd == 1 && g0Read.gain > g1Read.gain) {
        const float tol = am ? 1.0f : 0.5f;
        if (snr0 < snr1 - tol) {
            std::snprintf(why, sizeof(why), "%s %.1f < %.1f", am ? "p1" : "sb", snr0, snr1);
            return rejectWith(why);
        }
    }

    // Verified: populate Result from rem + proven g0 burst.
    out = Result{};
    out.gain       = g0Read.gain;
    out.kind       = (rem->hasHd == 1) ? HD : ANALOG;
    out.remembered = Result::VERIFIED;
    out.peakDbfs   = peakOf(g0Read, am);
    out.bursts     = verifyBursts;
    out.reads      = verifyReads;
    out.clipHi     = std::clamp(rem->clipHi, t.gMin, t.gMax);
    out.knee       = (rem->knee == gainrecord::NONE) ? NO_KNEE : rem->knee;
    out.winLo      = std::clamp(out.gain - 60, t.gMin, t.gMax);
    out.winHi      = std::clamp(std::max(out.gain, std::min(out.clipHi, out.gain + 30)), t.gMin, t.gMax);
    out.carDb      = carOf(g0Read, am);
    out.rmsDbfs    = rmsOf(g0Read, am);
    out.carFloorDb = am ? g0Read.am.cnDb : g0Read.fm.carFloorDb;
    out.settleS    = vSettle;
    out.quality    = (rem->hasHd == 1) ? (int)std::lround(std::max(0.0f, snr0) * 10.0f) : 0;

    if (!am) {
        const bool cleanL = !gainburst::isFmSpill(g0Read.fm.sbL, g0Read.fm.adjL, g0Read.fm.rip3L);
        const bool cleanU = !gainburst::isFmSpill(g0Read.fm.sbU, g0Read.fm.adjU, g0Read.fm.rip3U);
        out.sbMode = (cleanL && !cleanU) ? 'L' : (!cleanL && cleanU) ? 'U' : 'B';
        if (rem->hasHd == 1) {
            std::snprintf(out.metrics, sizeof(out.metrics),
                          "rem hd %c sb=%.1f rms=%.1f", out.sbMode, snr0, out.rmsDbfs);
        } else {
            std::snprintf(out.metrics, sizeof(out.metrics),
                          "rem an cf=%.1f rms=%.1f", out.carFloorDb, out.rmsDbfs);
        }
    } else {
        out.sbMode = 'B';
        if (rem->hasHd == 1) {
            std::snprintf(out.metrics, sizeof(out.metrics),
                          "rem hd p1=%.1f rms=%.1f", snr0, out.rmsDbfs);
        } else {
            std::snprintf(out.metrics, sizeof(out.metrics),
                          "rem an cn=%.1f rms=%.1f", out.carFloorDb, out.rmsDbfs);
        }
    }
    return VERIFY_OK;
}

inline Result runWithRemembered(const gaintable::Table &t, const Io &io, bool am,
                                const gainrecord::Record *rem) {
    Result verified;
    int verifyReads = 0;
    const VerifyOutcome v = verifyRemembered(t, io, am, rem, verified, verifyReads);
    if (v == VERIFY_OK) return verified;
    if (v == VERIFY_FAIL) {
        Result fail;
        fail.gain       = -1;
        fail.kind       = FAILED;
        fail.bursts     = 0;
        fail.reads      = verifyReads;
        fail.remembered = Result::NOT_ASKED;
        std::snprintf(fail.metrics, sizeof(fail.metrics), "failed");
        return fail;
    }

    // Run today's scan completely fresh (discarding any rejected verify bursts).
    Scanner s(t, io, am);
    Result res = s.run();
    res.reads += verifyReads;
    if (v == VERIFY_REJECTED) res.remembered = Result::REJECTED;
    return res;
}

}  // namespace detail

inline Result scanFm(const gaintable::Table &t, const Io &io, const gainrecord::Record *rem = nullptr) {
    return detail::runWithRemembered(t, io, false, rem);
}

inline Result scanAm(const gaintable::Table &t, const Io &io, const gainrecord::Record *rem = nullptr) {
    return detail::runWithRemembered(t, io, true, rem);
}

}  // namespace gainscan