// Harness only (step S3): deterministic unit test of gainstage2.hpp over synthetic 1 Hz ticks.
// Exercises all 13 FM and AM stage-2 branches without GAINFILES length or file-switch limits.
// Exit 0 if all cases pass, 1 on any failure.
//   c++ -std=c++17 -O2 -Wall -Wextra -Icore/src tools/harness/stage2sim.cpp -o build/stage2sim
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>
#include "gainstage2.hpp"

namespace {

struct FmProfile {
    bool synced = true;
    float merL = 13.0f, merU = 13.0f, ber = 0.0f, clip = 0.0f, car = -20.0f, rms = -18.0f;
    int crcPerSec = 0;
};

struct AmProfile {
    bool synced = true, p3 = false;
    float p1Ber = 0.03f, p1Crc = 1.0f, p1Mer = 16.0f, secMer = 13.0f, clip = 0.0f, rms = -14.0f;
};

struct Trace {
    bool done = false;
    int finalGain = -1, probes = 0, lastTick = 0;
    std::vector<int> sets;
    std::vector<gainstage2::Reason> reasons;
    gainstage2::Baseline base{};
};

FmProfile fmP(float merL, float merU, float ber, float clip = 0.0f, float car = -20.0f, int crc = 0) {
    FmProfile p;
    p.merL = merL; p.merU = merU; p.ber = ber; p.clip = clip; p.car = car; p.crcPerSec = crc;
    return p;
}

AmProfile amP(float ber, float crc, float mer, bool p3 = false, float secMer = 13.0f, float clip = 0.0f) {
    AmProfile p;
    p.p1Ber = ber; p.p1Crc = crc; p.p1Mer = mer; p.p3 = p3; p.secMer = secMer; p.clip = clip;
    return p;
}

gaintable::Table table29() {
    return gaintable::build({ 0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254,
                              280, 297, 328, 338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496 });
}

gainscan::Result makeScan(int gain, int winLo, int winHi, int knee = gainscan::NO_KNEE,
                          char sbMode = 'B', float carDb = -20.0f) {
    gainscan::Result r;
    r.gain = gain; r.kind = gainscan::HD; r.clipHi = winHi; r.knee = knee;
    r.winLo = winLo; r.winHi = winHi; r.carDb = carDb; r.rmsDbfs = -16.0f; r.sbMode = sbMode;
    return r;
}

Trace runFm(const gaintable::Table &t, const gainscan::Result &r,
            std::function<FmProfile(int gain, int sec)> fn, int resetAtSec = -1) {
    gainstage2::Stage2 s2(t, r, false);
    gainstage2::Tick k;
    int cur = r.gain;
    Trace tr;
    for (int sec = 1; sec <= 50 && !s2.done(); sec++) {
        if (sec == resetAtSec) { k.merCount = 0; k.berCount = 0; k.berSum = 0.0; k.crcErrors = 0; }
        const FmProfile p = fn(cur, sec);
        k.t = (double)sec; k.gain = cur; k.synced = p.synced;
        k.clipRate = p.clip; k.rmsDbfs = p.rms; k.carDb = p.car;
        if (p.synced) {
            k.merLower = p.merL; k.merUpper = p.merU; k.merCount++;
            k.berSum += p.ber; k.berCount++;
            k.crcErrors += p.crcPerSec;
        }
        const gainstage2::Action a = s2.tick(k);
        tr.lastTick = sec;
        if (a.kind == gainstage2::Action::SET) {
            tr.sets.push_back(a.gain);
            tr.reasons.push_back(a.reason);
            cur = a.gain;
        }
    }
    tr.done = s2.done(); tr.finalGain = s2.finalGain(); tr.probes = s2.probes(); tr.base = s2.baseline();
    return tr;
}

Trace runAm(const gaintable::Table &t, const gainscan::Result &r,
            std::function<AmProfile(int gain, int sec)> fn) {
    gainstage2::Stage2 s2(t, r, true);
    gainstage2::Tick k;
    int cur = r.gain;
    Trace tr;
    for (int sec = 1; sec <= 60 && !s2.done(); sec++) {
        const AmProfile p = fn(cur, sec);
        k.t = (double)sec; k.gain = cur; k.synced = p.synced;
        k.clipRate = p.clip; k.rmsDbfs = p.rms; k.carDb = -99.0f;
        if (p.synced) {
            k.am.frames++;
            k.am.p1Bits += 10000.0;
            k.am.p1Errors += 10000.0 * p.p1Ber;
            k.am.pkt[0] += 10;
            k.am.pktOk[0] += (long long)std::llround(10.0 * p.p1Crc);
            const double p1Err = 100.0 / std::pow(10.0, (double)p.p1Mer * 0.1);
            k.am.merCount[0] += 100.0; k.am.merErr[0] += p1Err;
            k.am.merCount[1] += 100.0; k.am.merErr[1] += p1Err;
            if (p.p3) {
                k.am.p3Frames++;
                k.am.pkt[1] += 10; k.am.pktOk[1] += 10;
                k.am.merCount[2] += 100.0;
                k.am.merErr[2] += 100.0 / std::pow(10.0, (double)p.secMer * 0.1);
            }
        }
        const gainstage2::Action a = s2.tick(k);
        tr.lastTick = sec;
        if (a.kind == gainstage2::Action::SET) {
            tr.sets.push_back(a.gain);
            tr.reasons.push_back(a.reason);
            cur = a.gain;
        }
    }
    tr.done = s2.done(); tr.finalGain = s2.finalGain(); tr.probes = s2.probes(); tr.base = s2.baseline();
    return tr;
}

int g_pass = 0, g_fail = 0;
void check(const char *name, bool ok) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (ok) g_pass++; else g_fail++;
}

}  // namespace

int main() {
    const gaintable::Table t29 = table29();

    // 1. Fixed table skips immediately.
    {
        const gaintable::Table tf = gaintable::build({ 144 });
        const auto tr = runFm(tf, makeScan(144, 144, 144), [](int, int) { return fmP(13.0f, 13.0f, 0.0f); });
        check("fixed_table_skip", tr.done && tr.probes == 0 && tr.sets.empty() && tr.lastTick == 1);
    }
    // 2. No lock within 8 s (FM and AM).
    {
        const auto fm = runFm(t29, makeScan(125, 37, 280), [](int, int) { FmProfile p; p.synced = false; return p; });
        const auto am = runAm(t29, makeScan(280, 207, 364), [](int, int) { AmProfile p; p.synced = false; return p; });
        check("no_lock_8s", fm.done && fm.probes == 0 && fm.lastTick == 8 && !fm.base.valid &&
                            am.done && am.probes == 0 && am.lastTick == 8 && !am.base.valid);
    }
    // 3. FM clean two-sided skip (0 probes).
    {
        const auto tr = runFm(t29, makeScan(125, 37, 280), [](int, int) { return fmP(13.5f, 13.0f, 0.0f); });
        check("fm_clean_two_sided", tr.done && tr.probes == 0 && tr.finalGain == 125 && tr.sets.empty() &&
                                    tr.base.valid && tr.base.fmMerMode == 'B');
    }
    // 4. FM clean one-sided skip (dead lower sideband inflates combined BER, still 0 probes).
    {
        const auto tr = runFm(t29, makeScan(280, 197, 280, gainscan::NO_KNEE, 'U'),
                              [](int, int) { return fmP(-10.0f, 11.5f, 0.16f); });
        check("fm_clean_one_sided", tr.done && tr.probes == 0 && tr.finalGain == 280 &&
                                    tr.base.valid && tr.base.fmMerMode == 'U');
    }
    // 5. FM weak trim UP wins (+3 dB).
    {
        const auto tr = runFm(t29, makeScan(166, 77, 280), [](int g, int) {
            return (g >= 197) ? fmP(7.8f, 7.6f, 0.01f, 0.0f, -17.0f)
                              : fmP(5.5f, 5.4f, 0.04f, 0.0f, -20.0f);
        });
        check("fm_trim_up_wins", tr.done && tr.probes == 1 && tr.finalGain == 197 &&
                                 tr.sets.size() == 1 && tr.reasons[0] == gainstage2::TRIM && tr.base.fmEffMer > 7.5f);
    }
    // 6. FM clip early-abort on probe up, then probe down loses -> walk back to base.
    {
        const auto tr = runFm(t29, makeScan(197, 125, 280), [](int g, int) {
            if (g > 197) return fmP(9.0f, 9.0f, 0.005f, 2e-4f, -15.0f);
            if (g < 197) return fmP(4.0f, 4.0f, 0.05f, 0.0f, -23.0f);
            return fmP(6.0f, 6.0f, 0.02f, 0.0f, -20.0f);
        });
        check("fm_clip_abort_and_walk_back",
              tr.done && tr.probes == 2 && tr.finalGain == 197 && tr.sets.size() == 4 &&
              tr.reasons[1] == gainstage2::BACK && tr.reasons[3] == gainstage2::BACK && tr.lastTick < 22);
    }
    // 7. FM linearity guard rejects compressed >= 5 dB step up despite higher MER.
    {
        const gaintable::Table t6 = gaintable::build({ 87, 144, 207, 280 });
        const auto tr = runFm(t6, makeScan(144, 87, 280, gainscan::NO_KNEE, 'B', -20.0f), [](int g, int) {
            if (g == 207) return fmP(8.5f, 8.5f, 0.008f, 0.0f, -18.0f); // +2 dB over 6.3 dB -> s=0.32
            if (g == 87)  return fmP(4.0f, 4.0f, 0.06f, 0.0f, -26.0f);
            return fmP(6.0f, 6.0f, 0.02f, 0.0f, -20.0f);
        });
        check("fm_nonlin_reject", tr.done && tr.probes == 2 && tr.finalGain == 144);
    }
    // 8. FM probe loses sync -> walks back cleanly.
    {
        const auto tr = runFm(t29, makeScan(197, 125, 197), [](int g, int) {
            if (g < 197) { FmProfile p; p.synced = false; return p; }
            return fmP(6.5f, 6.5f, 0.02f);
        });
        check("fm_probe_lost_sync", tr.done && tr.probes == 1 && tr.finalGain == 197 &&
                                    tr.sets.size() == 2 && tr.reasons[1] == gainstage2::BACK);
    }
    // 9. AM clean past-knee skips A1 (0 probes).
    {
        const auto tr = runAm(t29, makeScan(364, 297, 496, /*knee=*/280),
                              [](int, int) { return amP(0.032f, 1.0f, 17.0f); });
        check("am_clean_past_knee_skip", tr.done && tr.probes == 0 && tr.finalGain == 364 && tr.sets.empty());
    }
    // 10. AM intermod night: A1 knee1 (280) wins, still > 5% BER -> knee2 (229) wins.
    {
        const auto tr = runAm(t29, makeScan(364, 297, 496, /*knee=*/280), [](int g, int) {
            if (g >= 364) return amP(0.115f, 0.85f, 12.0f);
            if (g >= 280) return amP(0.062f, 0.96f, 15.0f);
            return amP(0.041f, 0.995f, 17.0f);
        });
        check("am_a1_intermod_knee1_knee2",
              tr.done && tr.probes == 2 && tr.finalGain == 229 &&
              tr.sets.size() == 2 && tr.sets[0] == 280 && tr.sets[1] == 229 &&
              tr.reasons[0] == gainstage2::KNEE && tr.reasons[1] == gainstage2::KNEE);
    }
    // 11. AM A1 knee loses -> walk back; sanity cap blocks > 15 dB knee drop.
    {
        const auto tr1 = runAm(t29, makeScan(364, 297, 364, /*knee=*/280), [](int g, int) {
            return (g >= 364) ? amP(0.052f, 0.97f, 15.5f) : amP(0.068f, 0.94f, 14.0f);
        });
        const auto tr2 = runAm(t29, makeScan(364, 297, 364, /*knee=*/37), [](int g, int) {
            return (g >= 364) ? amP(0.052f, 0.97f, 15.5f) : amP(0.068f, 0.94f, 14.0f);
        });
        bool hit37 = false;
        for (int g : tr2.sets) if (g == 37) hit37 = true;
        check("am_a1_lose_and_sanity_cap",
              tr1.done && tr1.finalGain == 364 && !tr1.reasons.empty() && tr1.reasons[0] == gainstage2::KNEE &&
              tr2.done && tr2.finalGain == 364 && !hit37);
    }
    // 12. AM clean P1 + low P3 secondary MER -> trims up to 328, rejects 364, keeps 328.
    {
        const auto tr = runAm(t29, makeScan(280, 207, 364), [](int g, int) {
            if (g == 328) return amP(0.041f, 1.0f, 16.2f, true, 12.0f);
            if (g >= 364) return amP(0.042f, 1.0f, 16.0f, true, 11.5f);
            return amP(0.040f, 1.0f, 16.0f, true, 10.0f);
        });
        check("am_p3_sec_mer_trim",
              tr.done && tr.probes == 2 && tr.finalGain == 328 &&
              tr.sets.size() == 3 && tr.sets[0] == 328 && tr.sets[1] == 364 && tr.sets[2] == 328 &&
              tr.base.amP3Present && std::fabs(tr.base.amSecMer - 12.0f) < 0.2f);
    }
    // 13. Counter regression mid-window restarts cleanly and finishes.
    {
        const auto tr = runFm(t29, makeScan(125, 37, 280),
                              [](int, int) { return fmP(13.0f, 13.0f, 0.0f); },
                              /*resetAtSec=*/8);
        check("counter_regression_restart",
              tr.done && tr.probes == 0 && tr.finalGain == 125 && tr.lastTick == 12 && tr.base.valid);
    }

    std::printf("stage2sim: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
// EOF stage2sim.cpp (13 tests)