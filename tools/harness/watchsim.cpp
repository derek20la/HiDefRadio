// Harness only (step S4): deterministic 1 Hz simulator for gainwatch.hpp (W1-W5).
// Models a station second-by-second with linear RF gain up to a compression knee, clipping
// above a clip gain, MER/BER/sync derived from car-floor (FM) or P1/intermod (AM), and
// verifies all 12 watchdog scenarios. Exit 0 if all pass, 1 on any failure.
//   c++ -std=c++17 -O2 -Wall -Wextra -Icore/src tools/harness/watchsim.cpp -o build/watchsim
#include <cmath>
#include <cstdio>
#include <functional>
#include <cstring>
#include <string>
#include <vector>
#include "gainwatch.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;

gaintable::Table table29() {
    return gaintable::build({ 0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254,
                              280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496 });
}

struct StationModel {
    bool  am = false;
    bool  hasHd = true;
    float baseInputDb = -40.0f;     // RF signal level at 0 dB gain
    float rmsOffsetDb = 2.0f;       // broadband RMS relative to carrier
    float noiseFloorDb = -62.0f;    // tuner noise floor (dBFS)
    float compGainDb = 28.0f;       // gain where front-end compression begins
    float clipGainDb = 34.0f;       // gain where ADC clipping begins
    float merOffsetDb = -16.0f;     // FM MER = carFloor + merOffsetDb
    float syncMinCf = 18.0f;        // FM carFloor needed for HD sync
    // AM-specific parameters
    float amKneeDb = 28.0f;
    float amP1BerBase = 0.035f;
    float amP1MerBase = 16.5f;
};

struct SecState {
    bool  synced = false;
    float clipRate = 0.0f;
    float rmsDbfs = -30.0f;
    float carDb = -30.0f;
    float carFloorDb = 25.0f;
    float amCnDb = 25.0f;
    float quietDb = -45.0f;
    float merL = 13.0f, merU = 13.0f;
    float ber = 0.0f;
    int   crcPerSec = 0;
    // AM decoded
    float p1Ber = 0.035f;
    float p1Crc = 1.0f;
    float p1Mer = 16.5f;
    float secMer = 13.0f;
    bool  p3 = false;
    bool  hdDecoding = true;
};

SecState evalStation(const StationModel &m, int gainTenths, float rfDeltaDb,
                     float extraClip = 0.0f, float amIntermodBer = 0.0f,
                     bool forceUnsync = false) {
    SecState s;
    const float gDb = gainTenths * 0.1f;
    const float effG = gDb + rfDeltaDb;

    // Linear carrier up to compGainDb, compressed (slope 0.2) above it.
    const float linCar = m.baseInputDb + effG;
    const float excessComp = std::max(0.0f, effG - m.compGainDb);
    s.carDb   = linCar - 0.8f * excessComp;
    s.rmsDbfs = std::min(-2.0f, s.carDb + m.rmsOffsetDb + 0.5f * excessComp);

    // Clip rate rises smoothly above clipGainDb.
    const float excessClip = effG - m.clipGainDb;
    if (excessClip > 0.0f) {
        s.clipRate = std::min(0.4f, 1e-4f * std::pow(10.0f, excessClip * 0.35f));
    }
    if (extraClip > s.clipRate) s.clipRate = extraClip;

    // Noise floor lifts with compression and clipping.
    const float floorDb = m.noiseFloorDb + 1.5f * excessComp + (s.clipRate > 1e-4f ? 12.0f : 0.0f);
    s.carFloorDb = std::max(0.0f, s.carDb - floorDb);
    s.amCnDb     = s.carFloorDb;
    s.quietDb    = -12.0f - 1.1f * std::min(s.carFloorDb, 38.0f);

    if (!m.am) {
        if (m.hasHd && !forceUnsync) {
            const float mer = s.carFloorDb + m.merOffsetDb - (s.clipRate >= 1e-3f ? 10.0f : 0.0f);
            s.synced = (s.carFloorDb >= m.syncMinCf) && (mer >= 2.0f) && (s.clipRate < 2e-3f);
            s.merL = mer;
            s.merU = mer;
            s.ber  = (mer >= 12.0f) ? 0.0f : std::clamp(0.18f * std::exp(-0.35f * std::max(0.0f, mer)), 0.0f, 0.25f);
            s.crcPerSec = (s.synced && mer < 7.5f) ? 2 : 0;
        } else {
            s.synced = false;
            s.merL = -8.0f; s.merU = -8.0f; s.ber = 0.20f;
        }
    } else {
        if (m.hasHd && !forceUnsync) {
            const float aboveKnee = std::max(0.0f, gDb - m.amKneeDb);
            const float intermod = (aboveKnee > 1.5f) ? amIntermodBer : 0.0f;
            s.p1Ber = std::clamp(m.amP1BerBase + intermod + (s.clipRate >= 1e-3f ? 0.10f : 0.0f), 0.005f, 0.25f);
            s.p1Mer = m.amP1MerBase - 40.0f * intermod - (s.clipRate >= 1e-3f ? 6.0f : 0.0f);
            s.p1Crc = std::clamp(1.0f - 1.5f * std::max(0.0f, s.p1Ber - 0.04f), 0.5f, 1.0f);
            s.synced = (s.p1Ber < 0.18f) && (s.clipRate < 5e-3f);
        } else {
            s.synced = false;
        }
    }
    return s;
}

struct Event {
    int sec = 0;
    int fromG = 0, toG = 0;
    gainwatch::Reason reason = gainwatch::BACK;
};

struct RunOut {
    int finalGain = -1;
    gainwatch::Counts counts{};
    std::vector<Event> events;
    std::vector<int> gains;
    std::vector<bool> synced;
    std::vector<float> clips;
    int finalStableSecs = 0;
    bool finalBusy = false;
    bool finalTrusted = false;
};

RunOut runSim(const gaintable::Table &t, const gainscan::Result &r,
              const gainstage2::Baseline *base, bool am, int totalSecs, int startSec,
              std::function<SecState(int gainTenths, int sec)> envFn, int stage2Probes = 0) {
    gainwatch::Watch w(t, r, base, am, stage2Probes);
    gainwatch::Tick k;
    int cur = (base && base->valid && base->gain >= 0) ? base->gain : r.gain;
    RunOut out;

    for (int i = 0; i < totalSecs; i++) {
        const int sec = startSec + i;
        const SecState s = envFn(cur, sec);
        k.t          = (double)sec;
        k.gain       = cur;
        k.synced     = s.synced;
        k.clipRate   = s.clipRate;
        k.rmsDbfs    = s.rmsDbfs;
        k.carDb      = s.carDb;
        k.carFloorDb = s.carFloorDb;
        k.amCnDb     = s.amCnDb;
        k.quietDb    = s.quietDb;
        k.hdDecoding = s.hdDecoding;

        if (!am && s.synced) {
            k.merLower = s.merL;
            k.merUpper = s.merU;
            k.merCount++;
            k.berSum += s.ber;
            k.berCount++;
            k.crcErrors += s.crcPerSec;
        }
        if (am && s.synced) {
            k.am.frames++;
            k.am.p1Bits   += 10000.0;
            k.am.p1Errors += 10000.0 * s.p1Ber;
            k.am.pkt[0]   += 10;
            k.am.pktOk[0] += (long long)std::llround(10.0 * s.p1Crc);
            const double errP = 100.0 / std::pow(10.0, (double)s.p1Mer * 0.1);
            k.am.merCount[0] += 100.0; k.am.merErr[0] += errP;
            k.am.merCount[1] += 100.0; k.am.merErr[1] += errP;
            if (s.p3) {
                k.am.p3Frames++;
                k.am.pkt[1] += 10; k.am.pktOk[1] += 10;
                k.am.merCount[2] += 100.0;
                k.am.merErr[2] += 100.0 / std::pow(10.0, (double)s.secMer * 0.1);
            }
        }

        const gainwatch::Action a = w.tick(k);
        if (a.kind == gainwatch::Action::SET) {
            out.events.push_back({ sec, cur, a.gain, a.reason });
            cur = a.gain;
        }
        out.gains.push_back(cur);
        out.synced.push_back(s.synced);
        out.clips.push_back(s.clipRate);
    }

    out.finalGain       = cur;
    out.counts          = w.counts();
    out.finalStableSecs = w.stableSeconds();
    out.finalBusy       = w.busy();
    out.finalTrusted    = w.lastWasTry();
    return out;
}

gainscan::Result makeScan(int gain, int clipHi, const SecState &s,
                          int knee = gainscan::NO_KNEE, bool hd = true) {
    gainscan::Result r;
    r.gain       = gain;
    r.kind       = hd ? gainscan::HD : gainscan::ANALOG;
    r.clipHi     = clipHi;
    r.knee       = knee;
    r.winLo      = std::max(0, gain - 70);
    r.winHi      = clipHi;
    r.carDb      = s.carDb;
    r.rmsDbfs    = s.rmsDbfs;
    r.carFloorDb = s.carFloorDb;
    r.sbMode     = 'B';
    return r;
}

gainstage2::Baseline makeBase(int gain, const SecState &s, bool am) {
    gainstage2::Baseline b;
    b.valid   = true;
    b.gain    = gain;
    b.clipMax = s.clipRate;
    b.rmsMean = s.rmsDbfs;
    b.carMean = s.carDb;
    if (!am) {
        b.fmEffMer   = s.merL;
        b.fmMerLower = s.merL;
        b.fmMerUpper = s.merU;
        b.fmBer      = s.ber;
        b.fmCrcRate  = (float)s.crcPerSec;
        b.fmMerMode  = 'B';
    } else {
        b.amP1Ber     = s.p1Ber;
        b.amP1Crc     = s.p1Crc;
        b.amP1Mer     = s.p1Mer;
        b.amSecMer    = s.secMer;
        b.amP3Present = s.p3;
    }
    return b;
}

int g_pass = 0, g_fail = 0;

void report(int num, const char *name, bool ok, const gainwatch::Counts &c, const char *note = "") {
    std::printf("%s  (%d) %-30s w1=%d w2=%d/%d w3=%d/%d w4=%d/%d w5=%d back=%d%s%s\n",
                ok ? "PASS" : "FAIL", num, name,
                c.w1, c.w2, c.w2Kept, c.w3, c.w3Kept, c.w4, c.w4Kept, c.w5, c.back,
                note[0] ? "  " : "", note);
    if (ok) g_pass++; else g_fail++;
}

struct LoggedEvent {
    int sec = 0;
    int fromG = 0, toG = 0;
    gainwatch::Reason reason = gainwatch::BACK;
    std::string metrics;
    std::string line;
};

struct LoggedRunOut {
    int finalGain = -1;
    gainwatch::Counts counts{};
    std::vector<LoggedEvent> events;
};

LoggedRunOut runSimLogged(const gaintable::Table &t, const gainscan::Result &r,
                          const gainstage2::Baseline *base, bool am, int totalSecs, int startSec,
                          std::function<SecState(int gainTenths, int sec)> envFn,
                          int stage2Probes = 0) {
    gainwatch::Watch w(t, r, base, am, stage2Probes);
    gainwatch::Tick k;
    int cur = (base && base->valid && base->gain >= 0) ? base->gain : r.gain;
    LoggedRunOut out;

    for (int i = 0; i < totalSecs; i++) {
        const int sec = startSec + i;
        const SecState s = envFn(cur, sec);
        k.t          = (double)sec;
        k.gain       = cur;
        k.synced     = s.synced;
        k.clipRate   = s.clipRate;
        k.rmsDbfs    = s.rmsDbfs;
        k.carDb      = s.carDb;
        k.carFloorDb = s.carFloorDb;
        k.amCnDb     = s.amCnDb;
        k.quietDb    = s.quietDb;
        k.hdDecoding = s.hdDecoding;

        if (!am && s.synced) {
            k.merLower = s.merL;
            k.merUpper = s.merU;
            k.merCount++;
            k.berSum += s.ber;
            k.berCount++;
            k.crcErrors += s.crcPerSec;
        }
        if (am && s.synced) {
            k.am.frames++;
            k.am.p1Bits   += 10000.0;
            k.am.p1Errors += 10000.0 * s.p1Ber;
            k.am.pkt[0]   += 10;
            k.am.pktOk[0] += (long long)std::llround(10.0 * s.p1Crc);
            const double errP = 100.0 / std::pow(10.0, (double)s.p1Mer * 0.1);
            k.am.merCount[0] += 100.0; k.am.merErr[0] += errP;
            k.am.merCount[1] += 100.0; k.am.merErr[1] += errP;
            if (s.p3) {
                k.am.p3Frames++;
                k.am.pkt[1] += 10; k.am.pktOk[1] += 10;
                k.am.merCount[2] += 100.0;
                k.am.merErr[2] += 100.0 / std::pow(10.0, (double)s.secMer * 0.1);
            }
        }

        const gainwatch::Action a = w.tick(k);
        if (a.kind == gainwatch::Action::SET) {
            out.events.push_back({ sec, cur, a.gain, a.reason, a.metrics, a.line });
            cur = a.gain;
        }
    }

    out.finalGain = cur;
    out.counts    = w.counts();
    return out;
}

// (13) FM W2 falling rms hold-back (FAILS on old code).
void testFmW2HoldbackFalling(const gaintable::Table &t29) {
    const int g0 = 229;
    SecState s0;
    s0.synced = true; s0.clipRate = 0.0f; s0.rmsDbfs = -21.0f; s0.carDb = -28.0f;
    s0.carFloorDb = 25.0f; s0.merL = 9.0f; s0.merU = 9.0f; s0.ber = 0.01f;
    const auto r = makeScan(g0, 297, s0);
    const auto b = makeBase(g0, s0, false);

    const auto out = runSim(t29, r, &b, false, 20, 1, [&](int, int sec) {
        SecState s = s0;
        if (sec == 11 || sec == 12) { s.rmsDbfs = -11.0f; s.merL = 8.5f; s.merU = 8.5f; }
        else if (sec == 13 || sec == 14) { s.rmsDbfs = -16.0f; s.merL = 6.0f; s.merU = 6.0f; }
        else if (sec == 15) { s.rmsDbfs = -19.5f; s.merL = 6.0f; s.merU = 6.0f; }
        else if (sec >= 16) { s.rmsDbfs = -24.0f; s.merL = 8.5f; s.merU = 8.5f; }
        return s;
    });
    const bool ok = (out.counts.w2 == 0) && (out.finalGain == g0);
    report(13, "fm_w2_holdback_falling", ok, out.counts);
}

// (14) Walking car snapshot scatter (sd ~ 6 dB) does not arm FM W2 (FAILS on old code).
void testFmW2WalkingCarScatterNoFalseTrigger(const gaintable::Table &t29) {
    const int g0 = 280;
    SecState s0;
    s0.synced = true; s0.clipRate = 0.0f; s0.rmsDbfs = -20.0f; s0.carDb = -28.0f;
    s0.carFloorDb = 24.0f; s0.merL = 9.0f; s0.merU = 9.0f; s0.ber = 0.01f;
    const auto r = makeScan(g0, 364, s0);
    const auto b = makeBase(g0, s0, false);

    static const float kCarSeq[20] = {
        -34.0f, -22.5f, -31.0f, -24.0f, -35.5f, -21.0f, -33.0f, -23.5f, -32.0f, -25.0f,
        -34.5f, -22.0f, -30.5f, -26.0f, -22.0f, -21.5f, -23.0f, -34.0f, -23.0f, -31.5f
    };
    const auto out = runSim(t29, r, &b, false, 20, 1, [&](int, int sec) {
        SecState s = s0;
        s.rmsDbfs = -20.0f + ((sec % 2 == 0) ? 0.8f : -0.8f);
        s.carDb   = kCarSeq[(sec - 1) % 20];
        if (sec >= 15 && sec <= 17) { s.merL = 6.5f; s.merU = 6.5f; }
        return s;
    });
    const bool ok = (out.counts.w2 == 0) && (out.finalGain == g0);
    report(14, "fm_w2_walking_car_scatter", ok, out.counts);
}

// (15) HD-locked decideW2Fm does not falsely keep on car compression when MER worsens (FAILS on old code).
void testFmW2NoFalseKeepOnCompressed(const gaintable::Table &t29) {
    const int g0 = 280;
    SecState s0;
    s0.synced = true; s0.clipRate = 0.0f; s0.rmsDbfs = -22.0f; s0.carDb = -30.0f;
    s0.carFloorDb = 25.0f; s0.merL = 9.0f; s0.merU = 9.0f; s0.ber = 0.01f;
    const auto r = makeScan(g0, 364, s0);
    const auto b = makeBase(g0, s0, false);

    const auto out = runSim(t29, r, &b, false, 25, 1, [&](int g, int sec) {
        SecState s = s0;
        if (sec >= 12) {
            if (g == g0) {
                s.rmsDbfs = -16.0f;
                s.carDb   = -28.0f;
                s.merL    = 6.5f; s.merU = 6.5f;
            } else {
                // Lower gain: MER is worse (6.0 < 6.5), rms drops linearly, but car rebounds
                // so old_car - new_car = 2.5 < 0.65 * 7.3.
                s.rmsDbfs = -23.3f;
                s.carDb   = -30.5f;
                s.merL    = 6.0f; s.merU = 6.0f;
            }
        }
        return s;
    });
    const bool ok = (out.counts.w2 == 1) && (out.counts.w2Kept == 0) &&
                    (out.counts.back == 1) && (out.finalGain == g0);
    report(15, "fm_w2_no_false_keep_comp", ok, out.counts);
}

// (16) Walking FM HD with car scatter (sd ~ 6 dB) and real non-clipping overload -> caught <= 10 s + FM log check.
void testFmW2WalkingRealOverload10s(const gaintable::Table &t29) {
    const int g0 = 280;
    SecState s0;
    s0.synced = true; s0.clipRate = 0.0f; s0.rmsDbfs = -22.0f; s0.carDb = -30.0f;
    s0.carFloorDb = 25.0f; s0.merL = 9.0f; s0.merU = 9.0f; s0.ber = 0.01f;
    const auto r = makeScan(g0, 364, s0);
    const auto b = makeBase(g0, s0, false);

    static const float kScatter[12] = {
        -6.0f, 5.5f, -4.5f, 7.0f, -7.5f, 4.0f, -5.0f, 6.5f, -3.5f, 5.0f, -6.5f, 4.5f
    };
    const auto out = runSimLogged(t29, r, &b, false, 40, 1, [&](int g, int sec) {
        SecState s = s0;
        const float jitter = (sec % 2 == 0) ? 0.7f : -0.7f;
        const float carSc  = kScatter[(sec - 1) % 12];
        if (sec < 20) {
            s.rmsDbfs = -22.0f + jitter;
            s.carDb   = -30.0f + carSc;
            s.merL    = 9.0f; s.merU = 9.0f;
        } else if (g >= 250) {
            s.rmsDbfs = -15.0f + jitter;
            s.carDb   = -25.0f + carSc;
            s.merL    = 4.0f; s.merU = 4.0f;
        } else {
            s.rmsDbfs = -22.0f + jitter;
            s.carDb   = -31.0f + carSc;
            s.merL    = 9.5f; s.merU = 9.5f;
        }
        return s;
    });

    int w2Sec = -1;
    std::string met, ln;
    for (const auto &e : out.events) {
        if (e.reason == gainwatch::OVERLOAD) {
            w2Sec = e.sec;
            met   = e.metrics;
            ln    = e.line;
            break;
        }
    }
    const bool logOk = !met.empty() && met.size() <= 63 && ln.size() < 160 &&
                       met.find("+r") != std::string::npos &&
                       met.find(" r") != std::string::npos &&
                       met.find(" c") != std::string::npos &&
                       met.find(" e") != std::string::npos &&
                       met.find(" x") != std::string::npos;
    // W2 fires by t<=23; probe is 1 skip + 3 measure ticks -> kept by t<=27 (<=10 s from t=20).
    const bool ok = (out.counts.w2 == 1) && (out.counts.w2Kept == 1) &&
                    (out.finalGain < g0) && (w2Sec >= 20) && (w2Sec <= 23) && logOk;
    char note[64];
    std::snprintf(note, sizeof(note), "t=%d len=%zu", w2Sec, met.size());
    report(16, "fm_w2_walking_overload_10s", ok, out.counts, note);
}

// (17) Clipping bypasses falling rms hold-back (both W1 hard clip and W2 clipHot).
void testFmClipActsImmediatelyWhileFalling(const gaintable::Table &t29) {
    const int g0 = 229;
    SecState s0;
    s0.synced = true; s0.clipRate = 0.0f; s0.rmsDbfs = -21.0f; s0.carDb = -28.0f;
    s0.carFloorDb = 25.0f; s0.merL = 9.0f; s0.merU = 9.0f; s0.ber = 0.01f;
    const auto r = makeScan(g0, 297, s0);
    const auto b = makeBase(g0, s0, false);

    // (a) W1 hard clip on falling rms -> drops on that exact tick (t=14).
    const auto outW1 = runSim(t29, r, &b, false, 18, 1, [&](int, int sec) {
        SecState s = s0;
        if (sec == 11 || sec == 12) { s.rmsDbfs = -11.0f; }
        else if (sec == 13 || sec == 14) { s.rmsDbfs = -16.0f; }
        if (sec == 14) { s.clipRate = 1.5e-3f; }
        return s;
    });
    const bool okW1 = (outW1.counts.w1 == 1) && !outW1.events.empty() &&
                      (outW1.events[0].sec == 14) && (outW1.events[0].reason == gainwatch::CLIP);

    // (b) W2 clipHot on falling rms -> fires immediately at t=14 despite falling rms.
    const auto outW2 = runSim(t29, r, &b, false, 20, 1, [&](int g, int sec) {
        SecState s = s0;
        if (g == g0) {
            if (sec == 11 || sec == 12) { s.rmsDbfs = -11.0f; s.merL = 8.5f; s.merU = 8.5f; }
            else if (sec == 13 || sec == 14) { s.rmsDbfs = -16.0f; s.merL = 6.0f; s.merU = 6.0f; }
            if (sec >= 12 && sec <= 14) { s.clipRate = 7e-5f; }
        } else {
            s.rmsDbfs = -22.0f; s.merL = 9.5f; s.merU = 9.5f; s.clipRate = 0.0f;
        }
        return s;
    });
    const bool okW2 = (outW2.counts.w2 == 1) && !outW2.events.empty() &&
                      (outW2.events[0].sec == 14) && (outW2.events[0].reason == gainwatch::OVERLOAD);

    report(17, "fm_clip_immediate_while_falling", okW1 && okW2, outW2.counts);
}

// (18) AM W2 worst-case log line stays <= 63 chars with clamped levels.
void testAmW2LogLineLength(const gaintable::Table &t29) {
    const int g0 = 364;
    SecState s0;
    s0.synced = true; s0.clipRate = 1e-5f; s0.rmsDbfs = -97.0f; s0.carDb = -89.0f;
    s0.amCnDb = 20.0f; s0.p1Ber = 0.14f; s0.p1Crc = 0.90f; s0.p1Mer = -25.0f;
    const auto r = makeScan(g0, 496, s0, /*knee=*/280, /*hd=*/true);
    auto b = makeBase(g0, s0, true);
    b.rmsMean = -97.0f;
    b.carMean = -89.0f;
    b.clipMax = 1e-5f;

    const auto out = runSimLogged(t29, r, &b, true, 25, 1, [&](int g, int sec) {
        SecState s = s0;
        if (sec >= 6 && g == g0) {
            s.rmsDbfs  = -91.0f;     // +6 dB over -97 base -> rmsHot
            s.carDb    = -83.0f;     // +6 dB over -89 base -> carHot
            s.clipRate = 5e-5f;      // clipHot
            if (sec >= 9) {          // 3 hot seconds first: the first bad decoded second fires above the knee
                s.p1Ber = 0.60f;     // berRise (5 s mean 0.23)
                s.p1Mer = -30.0f;    // merDrop
            }
        } else if (g < g0) {
            s.clipRate = 0.0f;
            s.p1Ber    = 0.03f;
            s.p1Mer    = 16.0f;
        }
        return s;
    });

    std::string met, ln;
    for (const auto &e : out.events) {
        if (e.reason == gainwatch::OVERLOAD) { met = e.metrics; ln = e.line; break; }
    }
    const bool ok = (out.counts.w2 == 1) && !met.empty() && met.size() <= 63 && ln.size() < 160 &&
                    met.find("mb+rcxk") != std::string::npos &&
                    met.find(" x") != std::string::npos &&
                    met.find("-100") == std::string::npos;
    char note[64];
    std::snprintf(note, sizeof(note), "len=%zu", met.size());
    report(18, "am_w2_log_line_length", ok, out.counts, note);
}

}  // namespace

int main() {
    const gaintable::Table t29 = table29();

    // (1) Clean steady FM HD 120 s -> 0 moves.
    {
        StationModel m;
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 120, 10, [&](int g, int) {
            return evalStation(m, g, 0.0f);
        });
        const bool ok = out.events.empty() && out.finalGain == g0 && out.finalStableSecs == 120;
        report(1, "clean_steady_fm_120s", ok, out.counts);
    }

    // (2) Fades +-4 dB / 15 s period, 180 s -> 0 hunting (no back-and-forth; <= 1 kept move).
    {
        StationModel m;
        m.compGainDb = 30.0f; m.clipGainDb = 36.0f;
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 180, 10, [&](int g, int sec) {
            const float fade = 4.0f * (float)std::sin(2.0 * kPi * (double)(sec - 10) / 15.0);
            return evalStation(m, g, fade);
        });
        int kept = out.counts.w2Kept + out.counts.w3Kept + out.counts.w4Kept;
        bool backAndForth = false;
        int lastDir = 0;
        for (const auto &e : out.events) {
            int dir = (e.toG > e.fromG) ? 1 : -1;
            if (lastDir != 0 && dir != lastDir) backAndForth = true;
            lastDir = dir;
        }
        const bool ok = !backAndForth && kept <= 1 && out.counts.back == 0 && out.counts.w4 == 0;
        report(2, "fades_pm4db_15s_180s", ok, out.counts);
    }

    // (3) +10 dB step at t=30 -> W1/W2 down, recovered (clip 0, synced) within 6 s.
    {
        StationModel m;
        m.compGainDb = 24.0f; m.clipGainDb = 28.0f;
        const int g0 = 229;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 254, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 70, 1, [&](int g, int sec) {
            const float step = (sec >= 30) ? 10.0f : 0.0f;
            return evalStation(m, g, step);
        });
        int recSec = -1;
        for (int s = 30; s <= 40; s++) {
            const size_t idx = (size_t)(s - 1);
            if (out.clips[idx] == 0.0f && out.synced[idx]) { recSec = s; break; }
        }
        const bool ok = (out.counts.w1 + out.counts.w2 >= 1) && (recSec >= 30) && (recSec <= 36) &&
                        out.finalGain < g0 && out.synced.back() && out.clips.back() == 0.0f;
        char note[48];
        std::snprintf(note, sizeof(note), "rec=%ds gain=%.1f", recSec >= 0 ? recSec - 30 : -1, out.finalGain * 0.1f);
        report(3, "step_plus10db_recover_6s", ok, out.counts, note);
    }

    // (4) Clip burst 1e-3 -> W1 -6 dB, ceiling locked, W3 does not climb above it while RMS stays.
    {
        StationModel m;
        const int g0 = 280;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 496, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 80, 1, [&](int g, int sec) {
            const float extraClip = (sec == 15) ? 1.5e-3f : 0.0f;
            return evalStation(m, g, 0.0f, extraClip);
        });
        const int expectedAfterW1 = gaintable::prevStepAtMost(t29, g0 - 60); // 207
        bool climbedAbove = false;
        for (size_t i = 15; i < out.gains.size(); i++) {
            if (out.gains[i] > expectedAfterW1) climbedAbove = true;
        }
        const bool ok = (out.counts.w1 == 1) && (out.counts.w3 == 0) &&
                        (out.finalGain == expectedAfterW1) && !climbedAbove;
        report(4, "clip_1e3_w1_ceil_lock", ok, out.counts);
    }

    // (5) Sync loss 4 s on a weak fade -> no W2 move (was_weak_fade).
    {
        StationModel m;
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 50, 1, [&](int g, int sec) {
            const bool fade = (sec >= 15 && sec <= 18);
            return evalStation(m, g, fade ? -8.0f : 0.0f, 0.0f, 0.0f, fade);
        });
        const bool ok = (out.counts.w2 == 0) && (out.finalGain == g0);
        report(5, "sync_loss_4s_weak_fade", ok, out.counts);
    }

    // (6) Walking wobble (car std > 1.5 dB) on marginal FM HD -> 0 W4 tries.
    {
        StationModel m;
        m.baseInputDb = -46.0f;         // marginal MER ~ 8 dB (< 9.5)
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 120, 1, [&](int g, int sec) {
            // +-2.5 dB walking oscillation -> std ~ 2.0 dB (> 1.5 dB), zero mean (no W3 fade)
            const float wob = 2.5f * (float)std::sin(2.0 * kPi * (double)sec / 6.0);
            return evalStation(m, g, wob);
        });
        const bool ok = (out.counts.w4 == 0);
        report(6, "walking_wobble_no_w4", ok, out.counts);
    }

    // (7) Marginal stationary FM HD -> W4 tries <= 3 with 180 / 600 s back-off.
    {
        StationModel m;
        m.baseInputDb = -46.0f;         // marginal MER ~ 8 dB (< 9.5)
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 1400, 1, [&](int g, int) {
            // Flat MER across nearby gains so every W4 try fails and backs off.
            SecState s = evalStation(m, g, 0.0f);
            s.merL = 8.0f; s.merU = 8.0f; s.ber = 0.02f; s.synced = true;
            return s;
        });
        std::vector<int> trySecs, backSecs;
        for (const auto &e : out.events) {
            if (e.reason == gainwatch::TRY)  trySecs.push_back(e.sec);
            if (e.reason == gainwatch::BACK) backSecs.push_back(e.sec);
        }
        bool gapsOk = (trySecs.size() == 3 && backSecs.size() == 3) &&
                      (trySecs[1] - backSecs[0] >= 180) &&
                      (trySecs[2] - backSecs[1] >= 600);
        const bool ok = (out.counts.w4 <= 3) && (out.counts.w4 == 3) && gapsOk && (out.finalGain == g0);
        char note[64];
        std::snprintf(note, sizeof(note), "gaps=%d,%d",
                      (trySecs.size() >= 2 && !backSecs.empty()) ? trySecs[1] - backSecs[0] : -1,
                      (trySecs.size() >= 3 && backSecs.size() >= 2) ? trySecs[2] - backSecs[1] : -1);
        report(7, "marginal_stationary_w4_backoff", ok, out.counts, note);
    }

    // (8) No-HD analog FM never synced, gain 30.0 dB -> W5 1 probe; quality falls -> back <= 4 s, latched.
    {
        StationModel m;
        m.hasHd = false;
        m.compGainDb = 35.0f; m.clipGainDb = 42.0f;
        const int g0 = 297;             // ~30 dB real table step
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 364, s0, gainscan::NO_KNEE, /*hd=*/false);
        const auto out = runSim(t29, r, nullptr, false, 60, 1, [&](int g, int) {
            return evalStation(m, g, 0.0f);
        });
        int w5Sec = -1, backSec = -1;
        for (const auto &e : out.events) {
            if (e.reason == gainwatch::NOSYNC_WALK && w5Sec < 0) w5Sec = e.sec;
            if (e.reason == gainwatch::BACK && backSec < 0) backSec = e.sec;
        }
        const int dt = (w5Sec >= 0 && backSec >= 0) ? (backSec - w5Sec) : 999;
        const bool ok = (out.counts.w5 == 1) && (out.counts.back == 1) &&
                        (dt <= 4) && (out.finalGain == g0);
        char note[48];
        std::snprintf(note, sizeof(note), "dt=%ds", dt);
        report(8, "no_hd_w5_back_4s_latched", ok, out.counts, note);
    }

    // (9) AM above knee (36.4, knee 28.0), P1 BER climbs -> A2 drop to knee, kept.
    {
        StationModel m;
        m.am = true; m.hasHd = true;
        m.baseInputDb = -52.0f; m.compGainDb = 28.0f; m.clipGainDb = 46.0f; m.amKneeDb = 28.0f;
        const int g0 = 364;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 496, s0, /*knee=*/280, /*hd=*/true);
        const auto b = makeBase(g0, s0, true);
        const auto out = runSim(t29, r, &b, true, 60, 1, [&](int g, int sec) {
            // Skywave intermod arrives at t=15 when above the 28.0 dB knee.
            const float intermod = (sec >= 15) ? 0.085f : 0.0f;
            return evalStation(m, g, 0.0f, 0.0f, intermod);
        });
        const bool ok = (out.counts.w2 == 1) && (out.counts.w2Kept == 1) &&
                        (out.counts.back == 0) && (out.finalGain == 280);
        report(9, "am_above_knee_a2_drop", ok, out.counts);
    }

    // (10) Fixed-gain table -> 0 actions.
    {
        const gaintable::Table tf = gaintable::build({ 144 });
        StationModel m;
        const SecState s0 = evalStation(m, 144, 0.0f);
        const auto r = makeScan(144, 144, s0);
        const auto b = makeBase(144, s0, false);
        const auto out = runSim(tf, r, &b, false, 60, 1, [&](int g, int) {
            return evalStation(m, g, 15.0f, 5e-3f);   // heavy clip & overload: still 0 actions
        });
        const bool ok = out.events.empty();
        report(10, "fixed_gain_table_0_actions", ok, out.counts);
    }

    // (11) Stage 2 already probed -> W4 starts at 180 s back-off (no early repeat; fires after 180 s).
    {
        StationModel m;
        m.baseInputDb = -46.0f;         // marginal FM MER ~ 8 dB
        const int g0 = 197;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 297, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 240, 25, [&](int g, int) {
            SecState s = evalStation(m, g, 0.0f);
            s.merL = 8.0f; s.merU = 8.0f; s.ber = 0.02f; s.synced = true;
            return s;
        }, /*stage2Probes=*/2);
        int firstTrySec = -1;
        for (const auto &e : out.events) {
            if (e.reason == gainwatch::TRY) { firstTrySec = e.sec; break; }
        }
        const int delay = (firstTrySec >= 0) ? (firstTrySec - 24) : -1; // Stage 2 finished at t=24
        const bool ok = (out.counts.w4 == 1) && (delay >= 180) && (out.finalGain == g0);
        char note[48];
        std::snprintf(note, sizeof(note), "first_try=+%ds", delay);
        report(11, "stage2_probed_w4_180s_backoff", ok, out.counts, note);
    }

    // (12) FM W4 lower MER floor (< 1.0 dB dropout) -> 0 W4 tries while MER is negative/collapsing.
    {
        StationModel m;
        const int g0 = 280;
        const SecState s0 = evalStation(m, g0, 0.0f);
        const auto r = makeScan(g0, 364, s0);
        const auto b = makeBase(g0, s0, false);
        const auto out = runSim(t29, r, &b, false, 60, 20, [&](int g, int) {
            SecState s = evalStation(m, g, 0.0f);
            s.synced = true;
            s.merL = -11.5f; s.merU = -11.5f; s.ber = 0.22f;
            return s;
        });
        const bool ok = (out.counts.w4 == 0) && (out.finalGain == g0);
        report(12, "fm_w4_mer_floor_blocks_dropout", ok, out.counts);
    }

    testFmW2HoldbackFalling(t29);
    testFmW2WalkingCarScatterNoFalseTrigger(t29);
    testFmW2NoFalseKeepOnCompressed(t29);
    testFmW2WalkingRealOverload10s(t29);
    testFmClipActsImmediatelyWhileFalling(t29);
    testAmW2LogLineLength(t29);

    std::printf("watchsim: %d/%d pass\n", g_pass, g_pass + g_fail);
    return g_fail == 0 ? 0 : 1;
}
