// gainburst.hpp - pure per-burst RF measurements for auto-gain 1.5.2 (C1, C9, C10, C14, C15, C17, C23, C24).
//
// Input: interleaved unsigned 8-bit I/Q (cu8, offset 127.5), `samples` complex pairs,
//        station at baseband centre, nominal sample rate 1,488,375 sps.
// Pure functions, no engine state, std only (no FFTW).
//
// Gain-log reasons expected from the caller's single gain choke point / burst loop (section 3, C4, C8, C9, C22):
//   Gain changes: "remembered check", "remembered verified", "tune search", "tune search pick",
//                 "AM knee check", "stage 2 trim", "clipping", "overload down",
//                 "no-sync walk down", "too quiet (up)", "MER/BER try", "walk back",
//                 "set by hand"
//   Notes / mode: "remembered rejected", "fixed gain", "dip retry",
//                 "rtl_tcp lag retry (moved)", "rtl_tcp lag retry (steady)",
//                 "rtl_tcp stuck fallback", "mode Auto", "mode Manual"
#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace gainburst {

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static constexpr double DEFAULT_SAMPLE_RATE = 1488375.0;

// Standard burst lengths in complex IQ samples (C1): FM 50 ms, AM 200 ms.
static constexpr int FM_BURST_SAMPLES = 74419;    // 0.05 s at 1,488,375 sps
static constexpr int AM_BURST_SAMPLES = 297675;   // 0.20 s at 1,488,375 sps

// FFT parameters (C10, C14).
static constexpr int FM_FFT = 512;
static constexpr int FM_HOP = 256;
static constexpr int AM_FFT = 65536;
static constexpr int AM_HOP = 32768;

// FM spill flag thresholds (C10).
static constexpr float SPILL_ADJ_MIN_DB = 6.0f;
static constexpr float SPILL_ADJ_REL_DB = 3.0f;
static constexpr float SPILL_RIP3_DB    = 1.0f;

// Dip-guard threshold (C9, C17): piece 0 more than 3 dB below median of last 3 pieces.
static constexpr float DIP_DROP_DB = 3.0f;

struct FmBurst {
    float clipRate   = 0.0f;      // fraction of raw I/Q bytes at 0 or 255
    float rmsDbfs    = -99.0f;    // per-I/Q-value RMS in dBFS (app convention, C14)
    float peakDbfs   = -99.0f;    // full-scale swing in dBFS (matches measurePeak)
    float carDb      = -99.0f;    // integrated channel power within +-100 kHz (dBFS)
    float carFloorDb = -99.0f;    // mean bin power in +-100 kHz over 5th-pct floor (C23)
    float sbL        = -99.0f;    // lower HD sideband (135..195 kHz) over floor (dB)
    float sbU        = -99.0f;    // upper HD sideband (135..195 kHz) over floor (dB)
    float rip3L      = 0.0f;      // lower sideband 3-third ripple max/min (dB, C10)
    float rip3U      = 0.0f;      // upper sideband 3-third ripple max/min (dB, C10)
    float thNormL[3] = { 1.0f, 1.0f, 1.0f };  // normalised thirds (inner, mid, outer) for pooling (C15)
    float thNormU[3] = { 1.0f, 1.0f, 1.0f };
    float adjL       = -99.0f;    // lower adjacent (200..260 kHz) over floor (dB)
    float adjU       = -99.0f;    // upper adjacent (200..260 kHz) over floor (dB)
    bool  dip        = false;     // C9/C17: first 10 ms piece > 3 dB under median of pieces 2..4
    bool  valid      = false;     // false if too few samples for 1 FFT
};

struct AmBurst {
    float clipRate = 0.0f;        // fraction of raw I/Q bytes at 0 or 255
    float rmsDbfs  = -99.0f;      // per-I/Q-value RMS in dBFS (app convention, C14)
    float peakDbfs = -99.0f;      // full-scale swing in dBFS
    float carDb    = -99.0f;      // integrated carrier power within +-50 Hz of peak (dBFS)
    float p1Db     = -99.0f;      // primary sidebands (10.5..14.5 kHz) over floor (16.5..19 kHz) (dB)
    float cnDb     = -99.0f;      // carrier over floor (quiet50.py convention: sum / (fl * 100)) (dB)
    bool  dip      = false;       // C9/C17: first 50 ms piece > 3 dB under median of pieces 1..3
    bool  valid    = false;       // false if too few samples for 1 FFT
};

// Per-sideband spill predicate (C10).
inline bool isFmSpill(float sbDb, float adjDb, float rip3Db) {
    return adjDb >= SPILL_ADJ_MIN_DB &&
           adjDb >= sbDb - SPILL_ADJ_REL_DB &&
           rip3Db >= SPILL_RIP3_DB;
}

namespace detail {

inline float toDb(double v) {
    return (float)(10.0 * std::log10(v + 1e-20));
}

inline float median3(float a, float b, float c) {
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return b;
}

// Common time-domain stats over `samples` complex pairs (2 * samples bytes).
inline void measureCommon(const uint8_t *iq, int samples,
                          float &clipRate, float &rmsDbfs, float &peakDbfs) {
    const size_t nBytes = (size_t)samples * 2;
    size_t clips = 0;
    uint8_t minS = 255, maxS = 0;
    double sumSq = 0.0;
    for (size_t j = 0; j < nBytes; j++) {
        const uint8_t u = iq[j];
        if (u == 0 || u == 255) clips++;
        if (u < minS) minS = u;
        if (u > maxS) maxS = u;
        const double v = ((double)u - 127.5) / 127.5;
        sumSq += v * v;
    }
    clipRate = (float)((double)clips / (double)nBytes);
    rmsDbfs  = (float)(10.0 * std::log10(sumSq / (double)nBytes + 1e-20));
    peakDbfs = (float)(20.0 * std::log10((double)(maxS - minS + 1) / 256.0));
}

// Mean complex power of IQ slice [startSample, startSample + count).
inline double slicePower(const uint8_t *iq, int startSample, int count) {
    const uint8_t *p = iq + (size_t)startSample * 2;
    double sum = 0.0;
    for (int i = 0; i < count; i++) {
        const double re = ((double)p[2 * i]     - 127.5) / 127.5;
        const double im = ((double)p[2 * i + 1] - 127.5) / 127.5;
        sum += re * re + im * im;
    }
    return sum / (double)count;
}

// Dip guard (C9, C17): compare piece 0 against median of the last 3 pieces.
// FM: 5 pieces of <= 10 ms (compare 0 vs median of 2, 3, 4).
// AM: 4 pieces of <= 50 ms (compare 0 vs median of 1, 2, 3).
inline bool detectDip(const uint8_t *iq, int samples, double sampleRate, bool isAm) {
    const int nPieces = isAm ? 4 : 5;
    const double maxPieceS = isAm ? 0.050 : 0.010;
    const int maxPieceSamples = (int)std::lround(maxPieceS * sampleRate);
    const int pieceLen = std::min(samples / nPieces, maxPieceSamples);
    if (pieceLen < 16) return false;

    const double p0 = slicePower(iq, 0, pieceLen);
    const int refStart = nPieces - 3;   // FM: 2..4, AM: 1..3
    const float refMed = median3(
        (float)slicePower(iq, (refStart + 0) * pieceLen, pieceLen),
        (float)slicePower(iq, (refStart + 1) * pieceLen, pieceLen),
        (float)slicePower(iq, (refStart + 2) * pieceLen, pieceLen));
    if (refMed <= 1e-12f) return false;
    const float ratioDb = (float)(10.0 * std::log10((p0 + 1e-20) / (double)refMed));
    return ratioDb < -DIP_DROP_DB;
}

struct FftTables {
    std::vector<std::complex<float>> twiddle;
    std::vector<float> window;
    double normFactor = 1.0;   // converts mean(|X[k]|^2) to Parseval complex power
};

inline FftTables makeFftTables(int N) {
    FftTables t;
    t.twiddle.resize((size_t)(N / 2));
    for (int k = 0; k < N / 2; k++) {
        const double ang = -2.0 * M_PI * (double)k / (double)N;
        t.twiddle[(size_t)k] = std::complex<float>((float)std::cos(ang), (float)std::sin(ang));
    }
    // Symmetric Hann window matching numpy.hanning(N); normFactor = 1 / (N * sum(w^2))
    // so sum_k P[k] == E[|x|^2] (matches burst2.py's / N / N * 2.67 within 0.005 dB).
    t.window.resize((size_t)N);
    double sumW2 = 0.0;
    for (int n = 0; n < N; n++) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * (double)n / (double)(N - 1));
        t.window[(size_t)n] = (float)w;
        sumW2 += w * w;
    }
    t.normFactor = 1.0 / ((double)N * sumW2);
    return t;
}

inline const FftTables &fmTables() {
    static const FftTables kTables = makeFftTables(FM_FFT);
    return kTables;
}

inline const FftTables &amTables() {
    static const FftTables kTables = makeFftTables(AM_FFT);
    return kTables;
}

// In-place radix-2 Cooley-Tukey FFT (power-of-2 N, uses precomputed twiddle[0..N/2-1]).
inline void fftInPlace(std::complex<float> *x, int N, const std::vector<std::complex<float>> &twiddle) {
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (int len = 2; len <= N; len <<= 1) {
        const int half = len >> 1;
        const int step = N / len;
        for (int i = 0; i < N; i += len) {
            for (int k = 0; k < half; k++) {
                const std::complex<float> a = x[i + k];
                const std::complex<float> b = x[i + k + half] * twiddle[(size_t)(k * step)];
                x[i + k]        = a + b;
                x[i + k + half] = a - b;
            }
        }
    }
}

// Signed bin index range [kLo, kHi] matching exact half-open frequency interval [loHz, hiHz).
inline void binRange(double loHz, double hiHz, double binHz, int N, int &kLo, int &kHi) {
    const int minK = -(N / 2);
    const int maxK =  (N / 2) - 1;
    int lo = (int)std::ceil(loHz / binHz);
    while (lo > minK && (double)(lo - 1) * binHz >= loHz) lo--;
    while (lo <= maxK && (double)lo * binHz < loHz) lo++;
    int hi = (int)std::ceil(hiHz / binHz) - 1;
    while (hi < maxK && (double)(hi + 1) * binHz < hiHz) hi++;
    while (hi >= minK && (double)hi * binHz >= hiHz) hi--;
    kLo = std::max(lo, minK);
    kHi = std::min(hi, maxK);
}

inline double bandSum(const double *power, int N, int kLo, int kHi, int &count) {
    if (kLo > kHi) { count = 0; return 0.0; }
    const int mask = N - 1;
    double sum = 0.0;
    for (int k = kLo; k <= kHi; k++)
        sum += power[(k + N) & mask];
    count = kHi - kLo + 1;
    return sum;
}

inline double bandMean(const double *power, int N, double loHz, double hiHz, double binHz) {
    int kLo = 0, kHi = -1, cnt = 0;
    binRange(loHz, hiHz, binHz, N, kLo, kHi);
    const double s = bandSum(power, N, kLo, kHi, cnt);
    return cnt > 0 ? s / (double)cnt : 0.0;
}

// Exact linear-interpolation percentile matching numpy.percentile(v, pct).
inline double percentile(std::vector<double> &v, double pct) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const double pos = (pct / 100.0) * (double)(v.size() - 1);
    const size_t i0 = (size_t)pos;
    const size_t i1 = std::min(i0 + 1, v.size() - 1);
    const double frac = pos - (double)i0;
    return v[i0] * (1.0 - frac) + v[i1] * frac;
}

}  // namespace detail

inline FmBurst measureFm(const uint8_t *iq, int samples, double sampleRate = DEFAULT_SAMPLE_RATE) {
    FmBurst out;
    if (!iq || samples < FM_FFT || sampleRate <= 0.0) return out;

    detail::measureCommon(iq, samples, out.clipRate, out.rmsDbfs, out.peakDbfs);
    out.dip = detail::detectDip(iq, samples, sampleRate, /*isAm=*/false);

    const auto &tbl = detail::fmTables();
    const int frames = (samples - FM_FFT) / FM_HOP + 1;
    double power[FM_FFT] = { 0.0 };
    std::complex<float> x[FM_FFT];
    const float inv1275 = 1.0f / 127.5f;

    for (int f = 0; f < frames; f++) {
        const uint8_t *p = iq + (size_t)f * FM_HOP * 2;
        for (int n = 0; n < FM_FFT; n++) {
            const float w = tbl.window[(size_t)n] * inv1275;
            x[n] = std::complex<float>(((float)p[2 * n] - 127.5f) * w,
                                       ((float)p[2 * n + 1] - 127.5f) * w);
        }
        detail::fftInPlace(x, FM_FFT, tbl.twiddle);
        for (int k = 0; k < FM_FFT; k++) {
            const double re = x[k].real(), im = x[k].imag();
            power[k] += re * re + im * im;
        }
    }
    const double scale = tbl.normFactor / (double)frames;
    for (int k = 0; k < FM_FFT; k++) power[k] *= scale;

    const double binHz = sampleRate / (double)FM_FFT;

    // 5th-percentile floor within |f| < 650 kHz.
    int flLo = 0, flHi = -1;
    detail::binRange(-650000.0, 650000.0, binHz, FM_FFT, flLo, flHi);
    // Strict |f| < 650 kHz (exclude exact -650 kHz boundary if it ever lands on a bin).
    while (flLo <= flHi && std::abs((double)flLo * binHz) >= 650000.0) flLo++;
    std::vector<double> floorBins;
    floorBins.reserve((size_t)std::max(0, flHi - flLo + 1));
    for (int k = flLo; k <= flHi; k++)
        floorBins.push_back(power[(k + FM_FFT) & (FM_FFT - 1)]);
    const double fl = std::max(detail::percentile(floorBins, 5.0), 1e-20);

    // Channel power (|f| < 100 kHz): total power (carDb) and mean-over-floor (carFloorDb, C23).
    int chLo = 0, chHi = -1, chCnt = 0;
    detail::binRange(-100000.0, 100000.0, binHz, FM_FFT, chLo, chHi);
    while (chLo <= chHi && std::abs((double)chLo * binHz) >= 100000.0) chLo++;
    const double chSum = detail::bandSum(power, FM_FFT, chLo, chHi, chCnt);
    out.carDb = detail::toDb(chSum);
    out.carFloorDb = chCnt > 0 ? detail::toDb((chSum / (double)chCnt) / fl) : -99.0f;

    // Sidebands (135..195 kHz), 3 x 20 kHz thirds (C10/C15), and adjacents (200..260 kHz).
    auto evalSide = [&](int sign, float &sbDb, float &rip3Db, float thNorm[3], float &adjDb) {
        auto meanBand = [&](double a, double b) {
            return sign > 0 ? detail::bandMean(power, FM_FFT, a, b, binHz)
                            : detail::bandMean(power, FM_FFT, -b, -a, binHz);
        };
        const double sbMean  = meanBand(135000.0, 195000.0);
        const double adjMean = meanBand(200000.0, 260000.0);
        const double th[3] = {
            meanBand(135000.0, 155000.0),
            meanBand(155000.0, 175000.0),
            meanBand(175000.0, 195000.0)
        };
        sbDb  = detail::toDb(sbMean / fl);
        adjDb = detail::toDb(adjMean / fl);
        const double thMax = std::max({ th[0], th[1], th[2] });
        const double thMin = std::min({ th[0], th[1], th[2] });
        rip3Db = detail::toDb(thMax / std::max(thMin, 1e-20));
        const double thAvg = (th[0] + th[1] + th[2]) / 3.0;
        if (thAvg > 1e-20) {
            for (int j = 0; j < 3; j++) thNorm[j] = (float)(th[j] / thAvg);
        } else {
            thNorm[0] = thNorm[1] = thNorm[2] = 1.0f;
        }
    };
    evalSide(-1, out.sbL, out.rip3L, out.thNormL, out.adjL);
    evalSide(+1, out.sbU, out.rip3U, out.thNormU, out.adjU);

    out.valid = true;
    return out;
}

inline AmBurst measureAm(const uint8_t *iq, int samples, double sampleRate = DEFAULT_SAMPLE_RATE) {
    AmBurst out;
    if (!iq || samples < AM_FFT || sampleRate <= 0.0) return out;

    detail::measureCommon(iq, samples, out.clipRate, out.rmsDbfs, out.peakDbfs);
    out.dip = detail::detectDip(iq, samples, sampleRate, /*isAm=*/true);

    const auto &tbl = detail::amTables();
    const int frames = (samples - AM_FFT) / AM_HOP + 1;
    std::vector<double> power(AM_FFT, 0.0);
    std::vector<std::complex<float>> x(AM_FFT);
    const float inv1275 = 1.0f / 127.5f;

    for (int f = 0; f < frames; f++) {
        const uint8_t *p = iq + (size_t)f * AM_HOP * 2;
        for (int n = 0; n < AM_FFT; n++) {
            const float w = tbl.window[(size_t)n] * inv1275;
            x[(size_t)n] = std::complex<float>(((float)p[2 * n] - 127.5f) * w,
                                               ((float)p[2 * n + 1] - 127.5f) * w);
        }
        detail::fftInPlace(x.data(), AM_FFT, tbl.twiddle);
        for (int k = 0; k < AM_FFT; k++) {
            const double re = x[(size_t)k].real(), im = x[(size_t)k].imag();
            power[(size_t)k] += re * re + im * im;
        }
    }
    const double scale = tbl.normFactor / (double)frames;
    for (int k = 0; k < AM_FFT; k++) power[(size_t)k] *= scale;

    const double binHz = sampleRate / (double)AM_FFT;
    const int mask = AM_FFT - 1;

    // Locate carrier peak within |f| < 5 kHz.
    int sLo = 0, sHi = -1;
    detail::binRange(-5000.0, 5000.0, binHz, AM_FFT, sLo, sHi);
    while (sLo <= sHi && std::abs((double)sLo * binHz) >= 5000.0) sLo++;
    int kPeak = 0;
    double pPeak = -1.0;
    for (int k = sLo; k <= sHi; k++) {
        const double v = power[(size_t)((k + AM_FFT) & mask)];
        if (v > pPeak) { pPeak = v; kPeak = k; }
    }
    const double cHz = (double)kPeak * binHz;

    // Carrier power within [c - 50 Hz, c + 50 Hz).
    int cLo = 0, cHi = -1, cCnt = 0;
    detail::binRange(cHz - 50.0, cHz + 50.0, binHz, AM_FFT, cLo, cHi);
    const double carSum = detail::bandSum(power.data(), AM_FFT, cLo, cHi, cCnt);
    out.carDb = detail::toDb(carSum);

    // Symmetric dual-sideband mean helper relative to cHz.
    auto dualMean = [&](double loOff, double hiOff) {
        int uLo = 0, uHi = -1, uCnt = 0;
        int lLo = 0, lHi = -1, lCnt = 0;
        detail::binRange(cHz + loOff, cHz + hiOff, binHz, AM_FFT, uLo, uHi);
        detail::binRange(cHz - hiOff, cHz - loOff, binHz, AM_FFT, lLo, lHi);
        const double uSum = detail::bandSum(power.data(), AM_FFT, uLo, uHi, uCnt);
        const double lSum = detail::bandSum(power.data(), AM_FFT, lLo, lHi, lCnt);
        const int tot = uCnt + lCnt;
        return tot > 0 ? (uSum + lSum) / (double)tot : 0.0;
    };

    const double flMean = std::max(dualMean(16500.0, 19000.0), 1e-20);
    const double p1Mean = dualMean(10500.0, 14500.0);

    out.p1Db = detail::toDb(p1Mean / flMean);
    out.cnDb = detail::toDb(carSum / (flMean * 100.0));  // matches quiet50.py C/N convention

    out.valid = true;
    return out;
}

}  // namespace gainburst