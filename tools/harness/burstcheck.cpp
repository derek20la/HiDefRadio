// Harness only (step S1): runs gainburst.hpp over cu8 recordings, one burst every 0.25 s,
// printing mean / sd / p95 / range columns matching burst2.py, sbmode.py and quiet50.py.
//   build/burstcheck file.cu8 [more.cu8 ...]
// Band: AM if env AM=1 or filename contains "AM_"; FM otherwise (AM=0 forces FM).
// Optional env overrides: SKIP=<seconds> (default 1.0, falls back to 0.0 on short files),
//                         STEP=<seconds> (default 0.25).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "gainburst.hpp"

namespace {

struct Stats {
    std::vector<double> vals;
    void add(double v) { vals.push_back(v); }
    double mean() const {
        if (vals.empty()) return 0.0;
        double s = 0.0;
        for (double v : vals) s += v;
        return s / (double)vals.size();
    }
    double sd() const {
        if (vals.empty()) return 0.0;
        const double m = mean();
        double s = 0.0;
        for (double v : vals) { const double d = v - m; s += d * d; }
        return std::sqrt(s / (double)vals.size());
    }
    double range() const {
        if (vals.empty()) return 0.0;
        auto mm = std::minmax_element(vals.begin(), vals.end());
        return *mm.second - *mm.first;
    }
    double pct(double p) const {
        if (vals.empty()) return 0.0;
        std::vector<double> tmp = vals;
        std::sort(tmp.begin(), tmp.end());
        const double pos = (p / 100.0) * (double)(tmp.size() - 1);
        const size_t i0 = (size_t)pos;
        const size_t i1 = std::min(i0 + 1, tmp.size() - 1);
        const double f = pos - (double)i0;
        return tmp[i0] * (1.0 - f) + tmp[i1] * f;
    }
};

// Display-only single-burst sideband mode (C10 + C11) for diffing against sbmode.py.
char burstSbMode(const gainburst::FmBurst &b) {
    const bool spL = gainburst::isFmSpill(b.sbL, b.adjL, b.rip3L);
    const bool spU = gainburst::isFmSpill(b.sbU, b.adjU, b.rip3U);
    if (!spL && !spU) return 'B';
    if (!spL) return 'L';
    if (!spU) return 'U';
    if (b.sbL >= 3.0f && b.sbU < 2.0f) return 'L';
    if (b.sbU >= 3.0f && b.sbL < 2.0f) return 'U';
    const float dL = b.sbL - b.adjL;
    const float dU = b.sbU - b.adjU;
    if (std::fabs(dL - dU) >= 1.5f) return dL > dU ? 'L' : 'U';
    return b.rip3L < b.rip3U ? 'L' : 'U';
}

const char *baseName(const char *path) {
    const char *s = std::strrchr(path, '/');
    return s ? s + 1 : path;
}

bool detectAm(const char *path) {
    if (const char *env = std::getenv("AM")) {
        if (env[0] == '1') return true;
        if (env[0] == '0') return false;
    }
    return std::strstr(baseName(path), "AM_") != nullptr;
}

double envDouble(const char *name, double defVal) {
    const char *env = std::getenv(name);
    if (!env || !env[0]) return defVal;
    char *end = nullptr;
    const double v = std::strtod(env, &end);
    return (end && end != env && v >= 0.0) ? v : defVal;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s file.cu8 [more.cu8 ...]\n", argv[0]);
        return 1;
    }
    const double FS = gainburst::DEFAULT_SAMPLE_RATE;
    const double skipCfg = envDouble("SKIP", 1.0);
    const double stepS   = std::max(0.01, envDouble("STEP", 0.25));

    for (int a = 1; a < argc; a++) {
        FILE *f = std::fopen(argv[a], "rb");
        if (!f) { std::printf("%s: can't open\n", argv[a]); continue; }
        fseeko(f, 0, SEEK_END);
        const off_t fileBytes = ftello(f);
        const bool isAm = detectAm(argv[a]);
        const int burstSamples = isAm ? gainburst::AM_BURST_SAMPLES : gainburst::FM_BURST_SAMPLES;
        const size_t burstBytes = (size_t)burstSamples * 2;
        const off_t stepBytes = (off_t)std::llround(stepS * FS) * 2;
        off_t pos = (off_t)std::llround(skipCfg * FS) * 2;
        if (pos + (off_t)burstBytes > fileBytes) pos = 0;

        std::vector<uint8_t> buf(burstBytes);
        const char *name = baseName(argv[a]);

        if (!isAm) {
            Stats car, cf, rms, clip, sbL, sbU, adjL, adjU, r3L, r3U;
            int spL = 0, spU = 0, dips = 0, n = 0;
            int modeB = 0, modeL = 0, modeU = 0;
            for (; pos + (off_t)burstBytes <= fileBytes; pos += stepBytes) {
                if (fseeko(f, pos, SEEK_SET) != 0) break;
                if (std::fread(buf.data(), 1, burstBytes, f) != burstBytes) break;
                const gainburst::FmBurst b = gainburst::measureFm(buf.data(), burstSamples, FS);
                if (!b.valid) continue;
                car.add(b.carDb); cf.add(b.carFloorDb); rms.add(b.rmsDbfs); clip.add(b.clipRate);
                sbL.add(b.sbL);   sbU.add(b.sbU);
                adjL.add(b.adjL); adjU.add(b.adjU);
                r3L.add(b.rip3L); r3U.add(b.rip3U);
                if (gainburst::isFmSpill(b.sbL, b.adjL, b.rip3L)) spL++;
                if (gainburst::isFmSpill(b.sbU, b.adjU, b.rip3U)) spU++;
                if (b.dip) dips++;
                const char m = burstSbMode(b);
                if (m == 'B') modeB++; else if (m == 'L') modeL++; else modeU++;
                n++;
            }
            std::fclose(f);
            if (n == 0) { std::printf("%-36s FM  too short\n", name); continue; }
            std::printf("%-36s FM n=%3d | car %6.1f sd %4.2f | cf %5.1f sd %4.2f | rms %5.1f clip %.1e dip %d | mode B/L/U %d/%d/%d\n"
                        "  L: sb %5.1f sd %4.2f adj %5.1f rip3 %3.1f/%3.1f sp %d/%d  |  "
                        "U: sb %5.1f sd %4.2f adj %5.1f rip3 %3.1f/%3.1f sp %d/%d\n",
                        name, n, car.mean(), car.sd(), cf.mean(), cf.sd(), rms.mean(), clip.mean(), dips,
                        modeB, modeL, modeU,
                        sbL.mean(), sbL.sd(), adjL.mean(), r3L.mean(), r3L.pct(95.0), spL, n,
                        sbU.mean(), sbU.sd(), adjU.mean(), r3U.mean(), r3U.pct(95.0), spU, n);
        } else {
            Stats p1, car, cn, rms, clip;
            int dips = 0, n = 0;
            for (; pos + (off_t)burstBytes <= fileBytes; pos += stepBytes) {
                if (fseeko(f, pos, SEEK_SET) != 0) break;
                if (std::fread(buf.data(), 1, burstBytes, f) != burstBytes) break;
                const gainburst::AmBurst b = gainburst::measureAm(buf.data(), burstSamples, FS);
                if (!b.valid) continue;
                p1.add(b.p1Db); car.add(b.carDb); cn.add(b.cnDb);
                rms.add(b.rmsDbfs); clip.add(b.clipRate);
                if (b.dip) dips++;
                n++;
            }
            std::fclose(f);
            if (n == 0) { std::printf("%-36s AM  too short\n", name); continue; }
            std::printf("%-36s AM n=%3d | P1 %5.1f sd %4.2f rng %4.1f | car %6.1f sd %4.2f | C/N %5.1f sd %4.2f rng %4.1f | rms %5.1f clip %.1e dip %d\n",
                        name, n, p1.mean(), p1.sd(), p1.range(), car.mean(), car.sd(),
                        cn.mean(), cn.sd(), cn.range(), rms.mean(), clip.mean(), dips);
        }
    }
    return 0;
}