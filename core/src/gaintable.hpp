// gaintable.hpp - tuner gain table utilities and stage-1 coarse grids (auto-gain 1.5.2, C22).
// Pure functions, no engine state. All gains are in tenths of a dB (e.g. 496 = 49.6 dB).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace gaintable {

struct Table {
    std::vector<int> steps;   // sorted ascending, deduplicated, tenths of a dB
    int gMin = 0;
    int gMax = 0;
};

inline Table build(std::vector<int> rawSteps) {
    Table t;
    std::sort(rawSteps.begin(), rawSteps.end());
    rawSteps.erase(std::unique(rawSteps.begin(), rawSteps.end()), rawSteps.end());
    t.steps = std::move(rawSteps);
    if (!t.steps.empty()) {
        t.gMin = t.steps.front();
        t.gMax = t.steps.back();
    }
    return t;
}

// True when the tuner has <= 1 gain step (fixed gain: skip auto-gain moves).
inline bool isFixed(const Table &t) {
    return t.steps.size() <= 1;
}

// Index of the nearest step in t.steps (-1 if empty). Tie-break: lower step.
inline int stepIndex(const Table &t, int tenths) {
    if (t.steps.empty()) return -1;
    auto it = std::lower_bound(t.steps.begin(), t.steps.end(), tenths);
    if (it == t.steps.begin()) return 0;
    if (it == t.steps.end()) return (int)t.steps.size() - 1;
    const int hi = (int)(it - t.steps.begin());
    const int lo = hi - 1;
    return (tenths - t.steps[(size_t)lo] <= t.steps[(size_t)hi] - tenths) ? lo : hi;
}

// Nearest available gain step (returns tenths unchanged if table is empty).
inline int nearest(const Table &t, int tenths) {
    const int idx = stepIndex(t, tenths);
    return idx >= 0 ? t.steps[(size_t)idx] : tenths;
}

// Lowest available step >= tenths, else gMax (returns tenths unchanged if empty).
inline int nextStepAtLeast(const Table &t, int tenths) {
    if (t.steps.empty()) return tenths;
    auto it = std::lower_bound(t.steps.begin(), t.steps.end(), tenths);
    return it != t.steps.end() ? *it : t.gMax;
}

// Highest available step <= tenths, else gMin (returns tenths unchanged if empty).
inline int prevStepAtMost(const Table &t, int tenths) {
    if (t.steps.empty()) return tenths;
    auto it = std::upper_bound(t.steps.begin(), t.steps.end(), tenths);
    return it != t.steps.begin() ? *(it - 1) : t.gMin;
}

// True when a step exists at least minDropTenths below fromTenths (C22).
inline bool hasStepBelow(const Table &t, int fromTenths, int minDropTenths) {
    if (t.steps.size() <= 1) return false;
    return prevStepAtMost(t, fromTenths - minDropTenths) <= fromTenths - minDropTenths;
}

namespace detail {

inline std::vector<int> buildCoarseGrid(const Table &t, const int *refTargets, int refCount) {
    if (t.steps.size() <= 6) return t.steps;

    std::vector<int> grid;
    grid.reserve(6);
    if (t.gMin <= 20 && t.gMax >= 420) {
        // Standard ~40-50 dB range: snap reference coarse targets, deduplicate, ascending.
        for (int i = 0; i < refCount; i++) {
            const int s = nearest(t, refTargets[i]);
            if (grid.empty() || s > grid.back()) grid.push_back(s);
        }
    } else {
        // Narrow or shifted table: 6 evenly spaced targets across [gMin, gMax],
        // snapped, deduplicated, dropping points within 1.5 dB of the previous kept step.
        constexpr int kTargets = 6;
        constexpr int kMinSepTenths = 15;
        for (int i = 0; i < kTargets; i++) {
            const double frac = (double)i / (double)(kTargets - 1);
            const int target = (int)std::lround((double)t.gMin + frac * (double)(t.gMax - t.gMin));
            const int s = nearest(t, target);
            if (grid.empty() || s - grid.back() > kMinSepTenths)
                grid.push_back(s);
        }
        if (grid.size() < 2 && t.gMax > grid.back())
            grid.push_back(t.gMax);
    }
    return grid;
}

}  // namespace detail

// Stage-1 coarse grids (C22), strictly ascending, tenths of a dB.
inline std::vector<int> coarseGridFm(const Table &t) {
    static constexpr int kFmRef[6] = { 37, 125, 197, 280, 364, 445 };
    return detail::buildCoarseGrid(t, kFmRef, 6);
}

inline std::vector<int> coarseGridAm(const Table &t) {
    static constexpr int kAmRef[6] = { 87, 166, 229, 297, 364, 434 };
    return detail::buildCoarseGrid(t, kAmRef, 6);
}

// Fallback gain for stuck-server recovery (C8, C22): snap 14.4 dB FM / 22.9 dB AM,
// or midpoint step if the tuner's max gain is below 22.9 dB.
inline int fallbackGain(const Table &t, bool isAm) {
    if (t.steps.empty()) return isAm ? 229 : 144;
    if (t.gMax < 229) return t.steps[t.steps.size() / 2];
    return nearest(t, isAm ? 229 : 144);
}

// Minimum upward coarse span for stuck-server detection in tenths of a dB (C22).
inline int stuckBottomSpanTenths(const Table &t) {
    return std::min(140, (t.gMax - t.gMin) / 2);
}

}  // namespace gaintable