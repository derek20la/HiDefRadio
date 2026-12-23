// Harness only (step S5): deterministic unit test of gainrecord.hpp and gainscan.hpp fast verify.
// Exercises all 24 remembered-gain cases (FM/AM verify, rejections, exact fallback parity with
// rem==nullptr, rtl_tcp lag & stuck server, low-gain upward check, and Keeper save rules).
// Exit 0 if all pass, 1 on any failure.
//   c++ -std=c++17 -O2 -Wall -Wextra -Icore/src tools/harness/remembersim.cpp -o build/remembersim
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "gainrecord.hpp"
#include "gainscan.hpp"

namespace {

gaintable::Table table29() {
    return gaintable::build({ 0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254,
                              280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496 });
}

struct Station {
    bool  am         = false;
    bool  hasHd      = true;
    float inputDb    = -40.0f;    // carrier at 0 dB gain
    float rmsOffDb   = 2.0f;      // broadband RMS relative to carrier
    float floorDb    = -64.0f;    // noise floor dBFS
    float compGainDb = 26.0f;     // gain where carrier compression begins
    float clipGainDb = 32.0f;     // gain where clipRate >= 1e-4 begins
    float hdPeakDb   = 15.0f;     // FM sideband / AM P1 peak SNR above floor
    bool  spillLower = false;     // optional FM lower-sideband spill
    double lagS      = 0.0;       // optional rtl_tcp command lag (s)
    int   stuckGain  = -1;        // >= 0: tuner stuck at this gain (tenths)
    int   startGain  = 197;       // gain present on the tuner before tune starts
};

gainscan::Reading evalBurst(const Station &st, int gainTenths) {
    gainscan::Reading r;
    r.ok   = true;
    r.gain = gainTenths;
    const float gDb = gainTenths * 0.1f;

    // Linear carrier up to compGainDb, heavily compressed above (slope 0.15).
    const float overComp = std::max(0.0f, gDb - st.compGainDb);
    const float carDb    = st.inputDb + gDb - 0.85f * overComp;
    const float rmsDb    = std::min(-2.0f, carDb + st.rmsOffDb + 0.45f * overComp);
    const float overClip = gDb - st.clipGainDb;
    const float clipRate = (overClip >= 0.0f)
                               ? std::min(0.4f, 2e-4f * std::pow(10.0f, overClip * 0.30f))
                               : 0.0f;
    const float peakDb   = std::min(0.0f, rmsDb + 10.0f);
    const float flDb     = st.floorDb + 1.4f * overComp + (clipRate >= 1e-4f ? 10.0f : 0.0f);
    const float cfDb     = std::max(0.0f, carDb - flDb);

    // HD SNR rises smoothly with gain into a plateau, then falls with compression / clipping.
    const float rise  = std::clamp((gDb - 2.0f) * 0.7f, 0.0f, st.hdPeakDb);
    const float drop  = 1.6f * overComp + (clipRate >= 1e-4f ? 8.0f : 0.0f);
    const float hdSnr = st.hasHd ? std::max(0.0f, rise - drop) : 0.3f;

    if (!st.am) {
        r.fm.valid      = true;
        r.fm.clipRate   = clipRate;
        r.fm.rmsDbfs    = rmsDb;
        r.fm.peakDbfs   = peakDb;
        r.fm.carDb      = carDb;
        r.fm.carFloorDb = cfDb;
        r.fm.sbU        = hdSnr;
        r.fm.adjU       = 1.0f;
        r.fm.rip3U      = 0.3f;
        if (st.spillLower) {
            r.fm.sbL   = hdSnr + 4.0f;
            r.fm.adjL  = hdSnr + 5.0f;
            r.fm.rip3L = 3.5f;
        } else {
            r.fm.sbL   = hdSnr;
            r.fm.adjL  = 1.0f;
            r.fm.rip3L = 0.3f;
        }
        r.fm.dip = false;
    } else {
        r.am.valid    = true;
        r.am.clipRate = clipRate;
        r.am.rmsDbfs  = rmsDb;
        r.am.peakDbfs = peakDb;
        r.am.carDb    = carDb;
        r.am.p1Db     = hdSnr;
        r.am.cnDb     = cfDb;
        r.am.dip      = false;
    }
    return r;
}

struct Trace {
    gainscan::Result res{};
    std::vector<int> checkGains;
    std::vector<int> scanGains;
    int rereads = 0;
    std::vector<std::string> rejectedWhy;
    std::vector<std::string> notes;
};

struct PendingGain {
    double readyAtS = 0.0;
    int    gain     = 0;
};

Trace runScan(const gaintable::Table &t, const Station &st, const gainrecord::Record *rem,
              bool network = false) {
    Trace tr;
    const double burstS = st.am ? 0.20 : 0.05;
    double nowS = 0.0;
    int activeGain = (st.stuckGain >= 0) ? st.stuckGain : st.startGain;
    int cmdGain    = activeGain;
    std::vector<PendingGain> queue;

    auto advanceTo = [&](double targetS) {
        nowS = targetS;
        if (st.stuckGain >= 0) { activeGain = st.stuckGain; return; }
        size_t keep = 0;
        for (size_t i = 0; i < queue.size(); i++) {
            if (queue[i].readyAtS <= nowS + 1e-9) activeGain = queue[i].gain;
            else queue[keep++] = queue[i];
        }
        queue.resize(keep);
    };

    auto applyAndRead = [&](int reqGain, double settleS) -> gainscan::Reading {
        cmdGain = gaintable::nearest(t, reqGain);
        if (st.stuckGain < 0) {
            if (st.lagS <= 0.0) activeGain = cmdGain;
            else queue.push_back({ nowS + st.lagS, cmdGain });
        }
        advanceTo(nowS + settleS);
        gainscan::Reading r = evalBurst(st, activeGain);
        advanceTo(nowS + burstS);
        r.gain = cmdGain;
        return r;
    };

    gainscan::Io io;
    io.network = network;
    io.check = [&](int g, double settleS) {
        tr.checkGains.push_back(g);
        return applyAndRead(g, settleS);
    };
    io.measure = [&](int g, double settleS) {
        tr.scanGains.push_back(g);
        return applyAndRead(g, settleS);
    };
    io.reread = [&](double dropS) {
        tr.rereads++;
        advanceTo(nowS + dropS);
        gainscan::Reading r = evalBurst(st, activeGain);
        advanceTo(nowS + burstS);
        r.gain = cmdGain;
        return r;
    };
    io.note = [&](const char *txt) { if (txt) tr.notes.emplace_back(txt); };
    io.rejected = [&](const char *why) { if (why) tr.rejectedWhy.emplace_back(why); };

    tr.res = st.am ? gainscan::scanAm(t, io, rem) : gainscan::scanFm(t, io, rem);
    return tr;
}

gainrecord::Record recordFromStation(const Station &st, int gainTenths, int clipHi,
                                     int knee = gainrecord::NONE) {
    const gainscan::Reading b = evalBurst(st, gainTenths);
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain    = gainTenths;
    rec.car     = (int)std::lround((st.am ? b.am.carDb : b.fm.carDb) * 10.0);
    rec.rms     = (int)std::lround((st.am ? b.am.rmsDbfs : b.fm.rmsDbfs) * 10.0);
    rec.snr     = st.hasHd ? (int)std::lround((st.am ? b.am.p1Db : gainscan::cleanSbDb(b.fm)) * 10.0)
                           : gainrecord::NONE;
    rec.clipHi  = clipHi;
    rec.knee    = knee;
    rec.hasHd   = st.hasHd ? 1 : 0;
    return rec;
}

bool sameScan(const Trace &a, const Trace &b) {
    return a.res.gain == b.res.gain &&
           a.res.kind == b.res.kind &&
           a.res.bursts == b.res.bursts &&
           a.scanGains == b.scanGains;
}

int g_pass = 0, g_fail = 0;

void report(int num, const char *name, bool ok, const char *detail = "") {
    std::printf("%s  (%2d) %-36s%s%s\n",
                ok ? "PASS" : "FAIL", num, name,
                detail[0] ? "  " : "", detail);
    if (ok) g_pass++; else g_fail++;
}

gainscan::Reading makeFmReading(int gainTenths, float carDb, float rmsDb, float cfDb,
                                float sbDb = 14.0f, float clipRate = 0.0f) {
    gainscan::Reading r;
    r.ok            = true;
    r.gain          = gainTenths;
    r.fm.valid      = true;
    r.fm.clipRate   = clipRate;
    r.fm.carDb      = carDb;
    r.fm.rmsDbfs    = rmsDb;
    r.fm.peakDbfs   = std::min(0.0f, rmsDb + 10.0f);
    r.fm.carFloorDb = cfDb;
    r.fm.sbL        = sbDb;
    r.fm.sbU        = sbDb;
    r.fm.adjL       = 1.0f;
    r.fm.adjU       = 1.0f;
    r.fm.rip3L      = 0.3f;
    r.fm.rip3U      = 0.3f;
    r.fm.dip        = false;
    return r;
}

Trace runCustomVerifyFm(const gaintable::Table &t, const gainrecord::Record &rec,
                        const gainscan::Reading &b0, const gainscan::Reading &b1) {
    Trace tr;
    Station fallback;
    fallback.am = false;
    fallback.hasHd = (rec.hasHd == 1);
    fallback.inputDb = -40.0f;

    gainscan::Io io;
    io.network = false;
    io.check = [&](int g, double) {
        tr.checkGains.push_back(g);
        if (g == b0.gain) return b0;
        if (g == b1.gain) return b1;
        return evalBurst(fallback, g);
    };
    io.measure = [&](int g, double) {
        tr.scanGains.push_back(g);
        return evalBurst(fallback, g);
    };
    io.reread = [&](double) {
        tr.rereads++;
        return b0;
    };
    io.note = [&](const char *txt) { if (txt) tr.notes.emplace_back(txt); };
    io.rejected = [&](const char *why) { if (why) tr.rejectedWhy.emplace_back(why); };

    tr.res = gainscan::scanFm(t, io, &rec);
    return tr;
}

// (25) FM low-step 12.5 -> 3.7 linear slope 0.625 -> VERIFIED (FAILS on old code).
void testFmLowStep12p5LinearVerified(const gaintable::Table &t29) {
    const auto b0 = makeFmReading(125, -25.0f, -15.0f, 30.0f, 14.0f);
    const auto b1 = makeFmReading(37,  -30.5f, -20.5f, 24.5f, 13.0f); // dg=8.8, sCar=0.625
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain = 125; rec.car = -250; rec.rms = -150; rec.snr = 140;
    rec.clipHi = 254; rec.knee = gainrecord::NONE; rec.hasHd = 1;

    const Trace tr = runCustomVerifyFm(t29, rec, b0, b1);
    const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                    tr.res.gain == 125 && tr.checkGains.size() == 2 && tr.scanGains.empty();
    report(25, "fm_low_step_12p5_linear_verified", ok, tr.res.metrics);
}

// (26) FM low-step 15.7 -> 8.7 linear slope 0.56 -> VERIFIED (FAILS on old code).
void testFmLowStep15p7To8p7LinearVerified(const gaintable::Table &t29) {
    const auto b0 = makeFmReading(157, -24.0f, -14.0f, 27.0f, 14.0f);
    const auto b1 = makeFmReading(87,  -27.92f, -17.92f, 20.0f, 13.5f); // dg=7.0, sCar=0.56
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain = 157; rec.car = -240; rec.rms = -140; rec.snr = 140;
    rec.clipHi = 254; rec.knee = gainrecord::NONE; rec.hasHd = 1;

    const Trace tr = runCustomVerifyFm(t29, rec, b0, b1);
    const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                    tr.res.gain == 157 && tr.checkGains.size() == 2 && tr.scanGains.empty();
    report(26, "fm_low_step_15p7_8p7_verified", ok, tr.res.metrics);
}

// (27) FM 16.6 -> 8.7 (high >= 16.0 dB) with slope 0.55 -> still REJECTED (< 0.65).
void testFmHighStep16p6To8p7Slope0p55Rejected(const gaintable::Table &t29) {
    const auto b0 = makeFmReading(166, -24.0f, -14.0f, 28.0f, 14.0f);
    const auto b1 = makeFmReading(87,  -28.345f, -18.345f, 20.0f, 13.5f); // dg=7.9, sCar=0.55
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain = 166; rec.car = -240; rec.rms = -140; rec.snr = 140;
    rec.clipHi = 254; rec.knee = gainrecord::NONE; rec.hasHd = 1;

    const Trace tr = runCustomVerifyFm(t29, rec, b0, b1);
    const bool ok = tr.res.remembered == gainscan::Result::REJECTED &&
                    tr.checkGains.size() == 2 && !tr.rejectedWhy.empty() &&
                    tr.rejectedWhy[0].find("slope") != std::string::npos;
    report(27, "fm_16p6_8p7_slope_0p55_rejected", ok,
           tr.rejectedWhy.empty() ? "" : tr.rejectedWhy[0].c_str());
}

// (28) FM low-step 12.5 -> 3.7 compressed analog-only (sCar=0.28, sRms=0.30) -> REJECTED.
void testFmLowStep12p5CompressedRejected(const gaintable::Table &t29) {
    const auto b0 = makeFmReading(125, -25.0f, -15.0f, 30.0f, 0.3f);
    const auto b1 = makeFmReading(37,  -27.464f, -17.64f, 27.5f, 0.3f); // dg=8.8, sCar=0.28, sRms=0.30
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain = 125; rec.car = -250; rec.rms = -150; rec.snr = gainrecord::NONE;
    rec.clipHi = 254; rec.knee = gainrecord::NONE; rec.hasHd = 0;

    const Trace tr = runCustomVerifyFm(t29, rec, b0, b1);
    const bool ok = tr.res.remembered == gainscan::Result::REJECTED &&
                    tr.checkGains.size() == 2 && !tr.rejectedWhy.empty() &&
                    tr.rejectedWhy[0].find("slope") != std::string::npos;
    report(28, "fm_low_step_12p5_comp_rejected", ok,
           tr.rejectedWhy.empty() ? "" : tr.rejectedWhy[0].c_str());
}

// (29) FM low-step noise-floor guard uses max(sCar, sRms) (sub-cases a & b FAIL on old code).
void testFmLowStepNoiseFloorRmsGuard(const gaintable::Table &t29) {
    gainrecord::Record rec;
    rec.version = gainrecord::VERSION;
    rec.gain = 125; rec.car = -430; rec.rms = -140; rec.snr = 100;
    rec.clipHi = 254; rec.knee = gainrecord::NONE; rec.hasHd = 1;

    const auto b0 = makeFmReading(125, -43.0f, -14.0f, 15.0f, 10.0f);

    // (a) cf=9.0 < 12.0, sCar=0.34, sRms=0.62 -> VERIFIED.
    const auto b1a = makeFmReading(37, -45.992f, -19.456f, 9.0f, 9.5f);
    const Trace tra = runCustomVerifyFm(t29, rec, b0, b1a);
    const bool okA = tra.res.remembered == gainscan::Result::VERIFIED && tra.res.gain == 125;

    // (b) cf=9.8 < 12.0, sCar=0.58, sRms=0.44 -> VERIFIED via max(sCar, sRms) = 0.58.
    const auto b1b = makeFmReading(37, -48.104f, -17.872f, 9.8f, 9.5f);
    const Trace trb = runCustomVerifyFm(t29, rec, b0, b1b);
    const bool okB = trb.res.remembered == gainscan::Result::VERIFIED && trb.res.gain == 125;

    // (c) cf=9.0 < 12.0, sCar=0.34, sRms=0.28 -> REJECTED with "slope 0.34".
    const auto b1c = makeFmReading(37, -45.992f, -16.464f, 9.0f, 9.5f);
    const Trace trc = runCustomVerifyFm(t29, rec, b0, b1c);
    const bool okC = trc.res.remembered == gainscan::Result::REJECTED &&
                     !trc.rejectedWhy.empty() &&
                     trc.rejectedWhy[0].find("slope 0.34") != std::string::npos;

    report(29, "fm_low_step_noise_floor_guard", okA && okB && okC,
           trc.rejectedWhy.empty() ? "" : trc.rejectedWhy[0].c_str());
}

}  // namespace

int main() {
    const gaintable::Table t29 = table29();

    // Base stations for reuse across verify / reject / parity tests.
    Station fmHd;
    fmHd.am = false; fmHd.hasHd = true; fmHd.inputDb = -40.0f; fmHd.compGainDb = 26.0f; fmHd.clipGainDb = 32.0f;
    const gainrecord::Record fmHdRec = recordFromStation(fmHd, 197, 297);

    Station amHd;
    amHd.am = true; amHd.hasHd = true; amHd.inputDb = -48.0f; amHd.compGainDb = 30.0f; amHd.clipGainDb = 42.0f;
    const gainrecord::Record amHdRec = recordFromStation(amHd, 280, 402, 280);

    Station fmAn;
    fmAn.am = false; fmAn.hasHd = false; fmAn.inputDb = -36.0f; fmAn.compGainDb = 24.0f; fmAn.clipGainDb = 30.0f;
    const gainrecord::Record fmAnRec = recordFromStation(fmAn, 166, 280);

    // (1) Right FM HD record -> VERIFIED, 2 check bursts, 0 scan bursts.
    {
        const Trace tr = runScan(t29, fmHd, &fmHdRec);
        const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                        tr.res.kind == gainscan::HD &&
                        tr.res.gain == 197 &&
                        tr.checkGains.size() == 2 && tr.scanGains.empty() &&
                        tr.res.bursts == 2 && tr.res.reads == 2 &&
                        tr.res.winLo == 137 && tr.res.winHi == 227 &&
                        tr.res.clipHi == 297 && tr.res.quality > 0;
        report(1, "fm_hd_right_record_verified", ok, tr.res.metrics);
    }

    // (2) Right AM HD record -> VERIFIED, 2 check bursts, 0 scan bursts.
    {
        const Trace tr = runScan(t29, amHd, &amHdRec);
        const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                        tr.res.kind == gainscan::HD &&
                        tr.res.gain == 280 &&
                        tr.checkGains.size() == 2 && tr.scanGains.empty() &&
                        tr.res.bursts == 2 && tr.res.reads == 2 &&
                        tr.res.knee == 280 && tr.res.clipHi == 402;
        report(2, "am_hd_right_record_verified", ok, tr.res.metrics);
    }

    // (3) Right analog FM record -> VERIFIED, kind ANALOG, quality 0.
    {
        const Trace tr = runScan(t29, fmAn, &fmAnRec);
        const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                        tr.res.kind == gainscan::ANALOG &&
                        tr.res.gain == 166 &&
                        tr.checkGains.size() == 2 && tr.scanGains.empty() &&
                        tr.res.quality == 0;
        report(3, "fm_analog_right_record_verified", ok, tr.res.metrics);
    }

    // (4) Signal 6 dB stronger -> REJECTED after 1 check burst.
    Station fmStrong = fmHd;
    fmStrong.inputDb += 6.0f;
    const Trace tr4 = runScan(t29, fmStrong, &fmHdRec);
    {
        const bool ok = tr4.res.remembered == gainscan::Result::REJECTED &&
                        tr4.checkGains.size() == 1 && !tr4.rejectedWhy.empty();
        report(4, "signal_6db_stronger_reject_1", ok,
               tr4.rejectedWhy.empty() ? "" : tr4.rejectedWhy[0].c_str());
    }

    // (5) Signal 6 dB weaker -> REJECTED after 1 check burst.
    Station fmWeak = fmHd;
    fmWeak.inputDb -= 6.0f;
    const Trace tr5 = runScan(t29, fmWeak, &fmHdRec);
    {
        const bool ok = tr5.res.remembered == gainscan::Result::REJECTED &&
                        tr5.checkGains.size() == 1 && !tr5.rejectedWhy.empty();
        report(5, "signal_6db_weaker_reject_1", ok,
               tr5.rejectedWhy.empty() ? "" : tr5.rejectedWhy[0].c_str());
    }

    // (6) Burst 0 clips -> REJECTED after 1 check burst.
    Station fmClip = fmHd;
    fmClip.clipGainDb = 18.0f;
    const Trace tr6 = runScan(t29, fmClip, &fmHdRec);
    {
        const bool ok = tr6.res.remembered == gainscan::Result::REJECTED &&
                        tr6.checkGains.size() == 1 && !tr6.rejectedWhy.empty() &&
                        tr6.rejectedWhy[0].find("clip") != std::string::npos;
        report(6, "burst0_clips_reject_1", ok,
               tr6.rejectedWhy.empty() ? "" : tr6.rejectedWhy[0].c_str());
    }

    // (7) Carrier compresses at rem's gain -> burst 0 matches levels, burst 1 REJECTED by slope.
    Station fmComp = fmHd;
    fmComp.compGainDb = 12.5f;   // 19.7 is compressed relative to 12.5 -> slope ~0.15 < 0.65
    const gainrecord::Record fmCompRec = recordFromStation(fmComp, 197, 297);
    const Trace tr7 = runScan(t29, fmComp, &fmCompRec);
    {
        const bool ok = tr7.res.remembered == gainscan::Result::REJECTED &&
                        tr7.checkGains.size() == 2 && !tr7.rejectedWhy.empty() &&
                        tr7.rejectedWhy[0].find("slope") != std::string::npos;
        report(7, "carrier_compressed_reject_slope", ok,
               tr7.rejectedWhy.empty() ? "" : tr7.rejectedWhy[0].c_str());
    }

    // (8) hasHd == 1 but sidebands are gone -> REJECTED after 1 check burst.
    Station fmNoSb = fmHd;
    fmNoSb.hasHd = false;
    const Trace tr8 = runScan(t29, fmNoSb, &fmHdRec);
    {
        const bool ok = tr8.res.remembered == gainscan::Result::REJECTED &&
                        tr8.checkGains.size() == 1 && !tr8.rejectedWhy.empty() &&
                        tr8.rejectedWhy[0].find("sb") != std::string::npos;
        report(8, "hd_sidebands_gone_reject_1", ok,
               tr8.rejectedWhy.empty() ? "" : tr8.rejectedWhy[0].c_str());
    }

    // (9) Null, version 1 and version 0 records -> NOT_ASKED, 0 check bursts.
    gainrecord::Record recV1 = fmHdRec; recV1.version = 1;
    gainrecord::Record recV0 = fmHdRec; recV0.version = 0;
    const Trace tr9Null = runScan(t29, fmHd, nullptr);
    const Trace tr9V1   = runScan(t29, fmHd, &recV1);
    const Trace tr9V0   = runScan(t29, fmHd, &recV0);
    {
        const bool ok = tr9Null.res.remembered == gainscan::Result::NOT_ASKED && tr9Null.checkGains.empty() &&
                        tr9V1.res.remembered   == gainscan::Result::NOT_ASKED && tr9V1.checkGains.empty() &&
                        tr9V0.res.remembered   == gainscan::Result::NOT_ASKED && tr9V0.checkGains.empty();
        report(9, "null_v1_v0_not_asked_0_checks", ok);
    }

    // (10) Every rejected case (4..8) and (9): identical pick, bursts and scan gain order vs rem==nullptr.
    {
        const bool ok = sameScan(tr4, runScan(t29, fmStrong, nullptr)) &&
                        sameScan(tr5, runScan(t29, fmWeak,   nullptr)) &&
                        sameScan(tr6, runScan(t29, fmClip,   nullptr)) &&
                        sameScan(tr7, runScan(t29, fmComp,   nullptr)) &&
                        sameScan(tr8, runScan(t29, fmNoSb,   nullptr)) &&
                        sameScan(tr9V1, tr9Null) &&
                        sameScan(tr9V0, tr9Null);
        report(10, "rejected_and_v0v1_match_fresh_scan", ok);
    }

    // (11) Fixed table -> NOT_ASKED, 0 checks, FIXED.
    {
        const gaintable::Table tf = gaintable::build({ 197 });
        const Trace tr = runScan(tf, fmHd, &fmHdRec);
        const bool ok = tr.res.remembered == gainscan::Result::NOT_ASKED &&
                        tr.res.kind == gainscan::FIXED &&
                        tr.checkGains.empty() && tr.scanGains.empty();
        report(11, "fixed_table_not_asked", ok);
    }

    // (12) rtl_tcp, 0.4 s lag, right record -> VERIFIED via g0->g1->g0 round-trip (FM & AM, stale gain).
    {
        Station fmLag = fmHd; fmLag.lagS = 0.40; fmLag.startGain = 37;
        Station amLag = amHd; amLag.lagS = 0.40; amLag.startGain = 87;
        const Trace trFm = runScan(t29, fmLag, &fmHdRec, /*network=*/true);
        const Trace trAm = runScan(t29, amLag, &amHdRec, /*network=*/true);
        const bool ok = trFm.res.remembered == gainscan::Result::VERIFIED && trFm.res.gain == 197 &&
                        trFm.checkGains.size() == 3 && trFm.checkGains[2] == 197 &&
                        trFm.scanGains.empty() && trFm.rereads >= 1 &&
                        trAm.res.remembered == gainscan::Result::VERIFIED && trAm.res.gain == 280 &&
                        trAm.checkGains.size() == 3 && trAm.checkGains[2] == 280 &&
                        trAm.scanGains.empty() && trAm.rereads >= 1;
        report(12, "rtltcp_0p4s_lag_right_rec_verified", ok);
    }

    // (13) rtl_tcp, stuck gain -> not VERIFIED, falls through to scan -> STUCK_FALLBACK.
    {
        Station fmStuck = fmHd; fmStuck.stuckGain = 197;
        const Trace tr = runScan(t29, fmStuck, &fmHdRec, /*network=*/true);
        const bool ok = tr.res.remembered == gainscan::Result::REJECTED &&
                        tr.res.kind == gainscan::STUCK_FALLBACK &&
                        !tr.scanGains.empty();
        report(13, "rtltcp_stuck_gain_fallback", ok,
               tr.rejectedWhy.empty() ? "" : tr.rejectedWhy[0].c_str());
    }

    // (14) rem's gain < 7.7 dB -> burst 1 is >= 6 dB higher.
    {
        Station fmLow = fmHd;
        fmLow.inputDb = -26.0f; fmLow.compGainDb = 16.0f; fmLow.clipGainDb = 22.0f;
        const gainrecord::Record lowRec = recordFromStation(fmLow, 37, 197);
        const Trace tr = runScan(t29, fmLow, &lowRec);
        const bool ok = tr.res.remembered == gainscan::Result::VERIFIED &&
                        tr.res.gain == 37 &&
                        tr.checkGains.size() == 2 &&
                        tr.checkGains[0] == 37 &&
                        tr.checkGains[1] >= 97;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "g0=%.1f g1=%.1f",
                      tr.checkGains.size() > 0 ? tr.checkGains[0] * 0.1f : -1.0f,
                      tr.checkGains.size() > 1 ? tr.checkGains[1] * 0.1f : -1.0f);
        report(14, "low_gain_burst1_is_higher", ok, buf);
    }

    // (15) Keeper: steady HD 60 s -> exactly 1 record, at 20 s.
    {
        gainrecord::Keeper kp(true);
        gainrecord::Second s;
        s.gain = 197; s.synced = true; s.busy = false; s.clipRate = 0.0f;
        s.carDb = -20.3f; s.rmsDbfs = -18.3f; s.snrDb = 14.2f; s.clipHi = 297;
        std::vector<int> saveSecs;
        gainrecord::Record last;
        for (int t = 1; t <= 60; t++) {
            s.stableS = t;
            gainrecord::Record out;
            if (kp.tick(s, out)) { saveSecs.push_back(t); last = out; }
        }
        const bool ok = saveSecs.size() == 1 && saveSecs[0] == 20 &&
                        last.valid() && last.hasHd == 1 && last.gain == 197 &&
                        last.car == -203 && last.rms == -183 && last.snr == 142;
        report(15, "keeper_steady_hd_60s_saves_at_20", ok);
    }

    // (16) Keeper: a SET at 15 s -> saved 20 s after it (at t = 35).
    {
        gainrecord::Keeper kp(true);
        gainrecord::Second s;
        s.gain = 197; s.synced = true; s.busy = false; s.clipRate = 0.0f;
        s.carDb = -20.0f; s.rmsDbfs = -18.0f; s.snrDb = 13.0f; s.clipHi = 297;
        std::vector<int> saveSecs;
        gainrecord::Record last;
        int stable = 0;
        for (int t = 1; t <= 50; t++) {
            if (t == 15) { s.gain = 229; s.carDb = -16.8f; s.rmsDbfs = -14.8f; stable = 0; }
            else stable++;
            s.stableS = stable;
            gainrecord::Record out;
            if (kp.tick(s, out)) { saveSecs.push_back(t); last = out; }
        }
        const bool ok = saveSecs.size() == 1 && saveSecs[0] == 35 && last.gain == 229;
        report(16, "keeper_set_at_15s_saves_at_35", ok);
    }

    // (17) Keeper: a clipped second, a busy second, and a sync loss each delay or stop the save.
    {
        auto runDisruption = [](int mode) {
            gainrecord::Keeper kp(true);
            gainrecord::Second s;
            s.gain = 197; s.synced = true; s.busy = false; s.clipRate = 0.0f;
            s.carDb = -20.0f; s.rmsDbfs = -18.0f; s.snrDb = 13.0f; s.clipHi = 297;
            int firstSave = -1;
            int stable = 0;
            for (int t = 1; t <= 40; t++) {
                s.clipRate = (mode == 0 && t == 10) ? 2e-4f : 0.0f;
                s.busy     = (mode == 1 && t == 10);
                s.synced   = !(mode == 2 && t == 10) && !(mode == 3 && t >= 10);
                if (s.clipRate >= 1e-4f || s.busy) stable = 0;
                else stable++;
                s.stableS = stable;
                gainrecord::Record out;
                if (kp.tick(s, out) && firstSave < 0) firstSave = t;
            }
            return firstSave;
        };
        const int tClip     = runDisruption(0);
        const int tBusy     = runDisruption(1);
        const int tSync     = runDisruption(2);
        const int tSyncStop = runDisruption(3);
        const bool ok = (tClip == 30) && (tBusy == 30) && (tSync == 30) && (tSyncStop == -1);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "clip=%d busy=%d sync=%d stop=%d", tClip, tBusy, tSync, tSyncStop);
        report(17, "keeper_clip_busy_sync_delay_save", ok, buf);
    }

    // (18) Keeper: scan saw HD, never synced -> nothing saved; analog -> hasHd 0.
    {
        gainrecord::Keeper kpHd(true);
        gainrecord::Keeper kpAn(false);
        gainrecord::Second s;
        s.gain = 166; s.synced = false; s.busy = false; s.clipRate = 0.0f;
        s.carDb = -22.0f; s.rmsDbfs = -20.0f; s.snrDb = -99.0f; s.clipHi = 280;
        int hdSaves = 0, anSaves = 0;
        gainrecord::Record anRec;
        for (int t = 1; t <= 40; t++) {
            s.stableS = t;
            gainrecord::Record out;
            if (kpHd.tick(s, out)) hdSaves++;
            if (kpAn.tick(s, out)) { anSaves++; anRec = out; }
        }
        const bool ok = hdSaves == 0 && anSaves == 1 &&
                        anRec.valid() && anRec.hasHd == 0 && anRec.snr == gainrecord::NONE;
        report(18, "keeper_hd_unsynced_vs_analog", ok);
    }

    // (19) Keeper: levels move 3 dB for good -> saved again once.
    {
        gainrecord::Keeper kp(true);
        gainrecord::Second s;
        s.gain = 197; s.synced = true; s.busy = false; s.clipRate = 0.0f;
        s.carDb = -20.0f; s.rmsDbfs = -18.0f; s.snrDb = 13.0f; s.clipHi = 297;
        std::vector<int> saveSecs;
        gainrecord::Record last;
        for (int t = 1; t <= 80; t++) {
            if (t >= 26) { s.carDb = -17.0f; s.rmsDbfs = -15.0f; }
            s.stableS = t;
            gainrecord::Record out;
            if (kp.tick(s, out)) { saveSecs.push_back(t); last = out; }
        }
        const bool ok = saveSecs.size() == 2 && saveSecs[0] == 20 && saveSecs[1] > 25 &&
                        last.car <= -170 && last.car >= -180;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "saves=%zu (%d,%d)", saveSecs.size(),
                      saveSecs.size() > 0 ? saveSecs[0] : -1,
                      saveSecs.size() > 1 ? saveSecs[1] : -1);
        report(19, "keeper_3db_shift_resaves_once", ok, buf);
    }

    // (20) End-to-end: record saved by Keeper is VERIFIED by the scan on the same station (FM & AM).
    {
        auto roundTrip = [&](const Station &st) -> bool {
            const Trace initial = runScan(t29, st, nullptr);
            if (initial.res.kind != gainscan::HD) return false;

            gainrecord::Keeper kp(initial.res.kind == gainscan::HD);
            gainrecord::Record saved;
            bool gotSave = false;
            const gainscan::Reading live = evalBurst(st, initial.res.gain);
            for (int t = 1; t <= 25; t++) {
                gainrecord::Second s;
                s.gain     = initial.res.gain;
                s.synced   = true;
                s.busy     = false;
                s.stableS  = t;
                s.clipRate = st.am ? live.am.clipRate : live.fm.clipRate;
                s.rmsDbfs  = st.am ? live.am.rmsDbfs  : live.fm.rmsDbfs;
                s.carDb    = st.am ? live.am.carDb    : live.fm.carDb;
                s.snrDb    = st.am ? live.am.p1Db     : gainscan::cleanSbDb(live.fm);
                s.clipHi   = initial.res.clipHi;
                s.knee     = initial.res.hasKnee() ? initial.res.knee : gainrecord::NONE;
                if (kp.tick(s, saved)) gotSave = true;
            }
            if (!gotSave || !saved.valid()) return false;

            const Trace verified = runScan(t29, st, &saved);
            return verified.res.remembered == gainscan::Result::VERIFIED &&
                   verified.res.gain == initial.res.gain &&
                   verified.res.kind == initial.res.kind &&
                   verified.checkGains.size() == 2 &&
                   verified.scanGains.empty();
        };
        const bool okFm = roundTrip(fmHd);
        const bool okAm = roundTrip(amHd);
        report(20, "keeper_to_scan_roundtrip_fm_am", okFm && okAm);
    }

    // (21) rtl_tcp, right record at lag 0.0 s and 0.4 s (stale low & high startGain) -> VERIFIED (FM & AM).
    {
        bool ok = true;
        for (bool isAm : { false, true }) {
            const Station &baseSt = isAm ? amHd : fmHd;
            const gainrecord::Record &rec = isAm ? amHdRec : fmHdRec;
            const int g0 = rec.gain;
            for (double lag : { 0.0, 0.40 }) {
                for (int startG : { 37, g0, 297 }) {
                    Station st = baseSt;
                    st.lagS = lag;
                    st.startGain = startG;
                    const Trace tr = runScan(t29, st, &rec, /*network=*/true);
                    if (tr.res.remembered != gainscan::Result::VERIFIED ||
                        tr.res.gain != g0 ||
                        tr.checkGains.size() != 3 ||
                        !tr.scanGains.empty()) {
                        ok = false;
                    }
                    if (lag == 0.0 && tr.rereads != 0) ok = false;
                }
            }
        }
        report(21, "rtltcp_right_rec_lag0_and_0p4", ok);
    }

    // (22) rtl_tcp Case A: old gain LOWER than rem, wrong record 4/6/8/10 dB too low (matches old gain),
    //      AM and FM at lag 0.5 / 0.7 / 1.0 s -> NEVER VERIFIED.
    {
        int badAccepts = 0;
        int totalRuns  = 0;
        for (bool isAm : { false, true }) {
            Station st = isAm ? amHd : fmHd;
            const int gOld = isAm ? 229 : 144;
            const int gRem = isAm ? 297 : 197;
            st.startGain = gOld;
            for (float offDb : { -4.0f, -6.0f, -8.0f, -10.0f }) {
                gainrecord::Record wrong = recordFromStation(st, gRem, isAm ? 402 : 297);
                wrong.car += (int)std::lround(offDb * 10.0f);
                wrong.rms += (int)std::lround(offDb * 10.0f);
                for (double lag : { 0.50, 0.70, 1.00 }) {
                    st.lagS = lag;
                    const Trace tr = runScan(t29, st, &wrong, /*network=*/true);
                    totalRuns++;
                    if (tr.res.remembered == gainscan::Result::VERIFIED ||
                        tr.res.remembered != gainscan::Result::REJECTED ||
                        tr.scanGains.empty()) {
                        badAccepts++;
                    }
                }
            }
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "runs=%d bad=%d", totalRuns, badAccepts);
        report(22, "rtltcp_caseA_wrong_low_rejected", badAccepts == 0 && totalRuns == 24, buf);
    }

    // (23) rtl_tcp Case B (mirror): old gain HIGHER (22.9) than rem (16.6), wrong record 6 dB stronger
    //      (matches old gain; late g0 arrival mimics downward step), FM & AM at lag 0.5/0.7/1.0 s -> NEVER VERIFIED.
    {
        int badAccepts = 0;
        int totalRuns  = 0;
        for (bool isAm : { false, true }) {
            Station st = isAm ? amHd : fmHd;
            st.startGain = 229;
            gainrecord::Record wrong = recordFromStation(st, 166, isAm ? 402 : 297);
            wrong.car += 60;   // +6.0 dB stronger place -> matches old gain 22.9
            wrong.rms += 60;
            for (double lag : { 0.50, 0.70, 1.00 }) {
                st.lagS = lag;
                const Trace tr = runScan(t29, st, &wrong, /*network=*/true);
                totalRuns++;
                if (tr.res.remembered == gainscan::Result::VERIFIED ||
                    tr.res.remembered != gainscan::Result::REJECTED ||
                    tr.scanGains.empty()) {
                    badAccepts++;
                }
            }
        }
        char buf[32];
        std::snprintf(buf, sizeof(buf), "runs=%d bad=%d", totalRuns, badAccepts);
        report(23, "rtltcp_caseB_wrong_high_rejected", badAccepts == 0 && totalRuns == 6, buf);
    }

    // (24) USB (io.network == false): exact same burst & read counts as before S6B (2/2 verify, 1/1 reject).
    {
        const Trace tFmOk  = runScan(t29, fmHd,     &fmHdRec, /*network=*/false);
        const Trace tAmOk  = runScan(t29, amHd,     &amHdRec, /*network=*/false);
        const Trace tAnOk  = runScan(t29, fmAn,     &fmAnRec, /*network=*/false);
        const Trace tRej   = runScan(t29, fmStrong, &fmHdRec, /*network=*/false);
        const Trace tFresh = runScan(t29, fmStrong, nullptr,  /*network=*/false);
        const bool ok =
            tFmOk.res.remembered == gainscan::Result::VERIFIED &&
            tFmOk.res.bursts == 2 && tFmOk.res.reads == 2 && tFmOk.checkGains.size() == 2 && tFmOk.rereads == 0 &&
            tAmOk.res.remembered == gainscan::Result::VERIFIED &&
            tAmOk.res.bursts == 2 && tAmOk.res.reads == 2 && tAmOk.checkGains.size() == 2 && tAmOk.rereads == 0 &&
            tAnOk.res.remembered == gainscan::Result::VERIFIED &&
            tAnOk.res.bursts == 2 && tAnOk.res.reads == 2 && tAnOk.checkGains.size() == 2 && tAnOk.rereads == 0 &&
            tRej.res.remembered == gainscan::Result::REJECTED &&
            tRej.checkGains.size() == 1 && tRej.rereads == 0 &&
            tRej.res.bursts == tFresh.res.bursts &&
            tRej.res.reads == tFresh.res.reads + 1 &&
            sameScan(tRej, tFresh);
        report(24, "usb_exact_bursts_and_reads", ok);
    }

    testFmLowStep12p5LinearVerified(t29);
    testFmLowStep15p7To8p7LinearVerified(t29);
    testFmHighStep16p6To8p7Slope0p55Rejected(t29);
    testFmLowStep12p5CompressedRejected(t29);
    testFmLowStepNoiseFloorRmsGuard(t29);

    std::printf("remembersim: %d/%d pass\n", g_pass, g_pass + g_fail);
    return g_fail == 0 ? 0 : 1;
}
