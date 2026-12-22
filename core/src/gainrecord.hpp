// gainrecord.hpp - remembered auto-gain v2 record and 20 s save gate (auto-gain 1.5.2, section 2.5, C21).
//
// Pure C++17, header-only, std only, includes nothing from the other gain headers.
// All levels and gains in Record are stored as integers in tenths of a dB (e.g. 297 = 29.7 dB,
// -142 = -14.2 dBFS), matching the 8-int format persisted by the Android and macOS apps.
#pragma once

#include <cmath>
#include <cstdlib>
#include <deque>

namespace gainrecord {

static constexpr int VERSION = 2;
static constexpr int NONE    = -10000;   // "no value", same sentinel as gainscan::NO_KNEE

struct Record {                          // all levels in tenths of a dB; apps store these 8 ints
    int version = 0;                     // 2 = valid; anything else = no record (C21)
    int gain    = -1;
    int car     = NONE;
    int rms     = NONE;
    int snr     = NONE;
    int clipHi  = NONE;                  // the watchdog's dynamic ceiling
    int knee    = NONE;                  // FM or AM carrier knee, NONE = none
    int hasHd   = 0;                     // 0 / 1

    bool valid() const {
        if (version != VERSION) return false;
        if (gain < 0 || gain > 1000) return false;
        if (car < -900 || car > 100) return false;
        if (rms < -900 || rms > 100) return false;
        if (clipHi < 0 || clipHi > 1000) return false;
        if (knee != NONE && (knee < 0 || knee > 1000)) return false;
        if (hasHd != 0 && hasHd != 1) return false;
        if (hasHd == 1) {
            if (snr < -100 || snr > 1000) return false;
        } else {
            if (snr != NONE && (snr < -200 || snr > 1000)) return false;
        }
        return true;
    }
};

struct Second {                          // one second of stream time, from the engine, after Watch::tick()
    int   gain     = -1;                 // the gain the tuner has now, tenths
    bool  synced   = false;              // HD sync right now
    bool  busy     = false;              // a watchdog probe is running
    int   stableS  = 0;                  // Watch::stableSeconds(): 0 after every SET and every clipped second
    float clipRate = -1.0f;              // this second's clip rate (-1 = no samples)
    float rmsDbfs  = -99.0f;             // this second's RMS (app convention, C14)
    float carDb    = -99.0f;             // this second's carrier (dBFS); -99 = none
    float snrDb    = -99.0f;             // FM: gainscan::cleanSbDb() of the second's slice; AM: p1Db; -99 = none
    int   clipHi   = NONE;               // watchdog's dynamic ceiling now
    int   knee     = NONE;               // FM or AM carrier knee, NONE = none
};

class Keeper {                           // pure, no clock, no I/O; engine makes a new one with every Watch
public:
    static constexpr int   WINDOW_S        = 20;
    static constexpr int   MIN_HD_SNR_S    = 10;
    static constexpr int   RESAVE_DELTA    = 20;      // 2.0 dB in tenths
    static constexpr float CLIP_LIMIT      = 1e-4f;
    static constexpr float MIN_VALID_CAR   = -90.0f;
    static constexpr float MIN_VALID_RMS   = -90.0f;
    static constexpr float MIN_VALID_SNR   = -20.0f;

    explicit Keeper(bool scanSawHd) : scanSawHd_(scanSawHd) {}

    // Feed one second of stream time. Returns true and fills `out` when a record should be saved now.
    bool tick(const Second &s, Record &out) {
        if (s.synced) everSynced_ = true;

        const bool sampleOk = !s.busy &&
                              s.gain >= 0 && s.gain <= 1000 &&
                              s.clipHi >= 0 && s.clipHi <= 1000 &&
                              (s.knee == NONE || (s.knee >= 0 && s.knee <= 1000)) &&
                              std::isfinite(s.clipRate) && s.clipRate >= 0.0f && s.clipRate < CLIP_LIMIT &&
                              std::isfinite(s.carDb)    && s.carDb >= MIN_VALID_CAR && s.carDb <= 10.0f &&
                              std::isfinite(s.rmsDbfs)  && s.rmsDbfs >= MIN_VALID_RMS && s.rmsDbfs <= 10.0f;

        if (!sampleOk || s.stableS <= 0) {
            win_.clear();
            return false;
        }
        if (!win_.empty() && win_.back().gain != s.gain) {
            win_.clear();
        }

        Entry e;
        e.gain   = s.gain;
        e.synced = s.synced;
        e.carDb  = s.carDb;
        e.rmsDb  = s.rmsDbfs;
        e.hasSnr = std::isfinite(s.snrDb) && s.snrDb >= MIN_VALID_SNR && s.snrDb <= 100.0f;
        e.snrDb  = e.hasSnr ? s.snrDb : 0.0f;

        win_.push_back(e);
        while ((int)win_.size() > WINDOW_S) win_.pop_front();

        if (s.stableS < WINDOW_S || (int)win_.size() < WINDOW_S) return false;

        int syncedCount = 0;
        int snrCount    = 0;
        double carSum   = 0.0;
        double rmsSum   = 0.0;
        double snrSum   = 0.0;
        for (const Entry &x : win_) {
            if (x.synced) syncedCount++;
            carSum += x.carDb;
            rmsSum += x.rmsDb;
            if (x.hasSnr) { snrSum += x.snrDb; snrCount++; }
        }

        const bool allSynced = (syncedCount == WINDOW_S);
        int hasHd = 0;
        if (allSynced) {
            if (snrCount < MIN_HD_SNR_S) return false;
            hasHd = 1;
        } else {
            // An HD station (saw HD at scan or synced earlier in this tune) must not be stored as analog.
            if (everSynced_ || scanSawHd_) return false;
            hasHd = 0;
        }

        Record cand;
        cand.version = VERSION;
        cand.gain    = s.gain;
        cand.car     = (int)std::lround((carSum / (double)WINDOW_S) * 10.0);
        cand.rms     = (int)std::lround((rmsSum / (double)WINDOW_S) * 10.0);
        cand.snr     = (hasHd == 1) ? (int)std::lround((snrSum / (double)snrCount) * 10.0) : NONE;
        cand.clipHi  = s.clipHi;
        cand.knee    = s.knee;
        cand.hasHd   = hasHd;

        if (!cand.valid()) return false;

        if (hasSaved_) {
            const bool structuralChange =
                (cand.gain   != lastSaved_.gain)   ||
                (cand.clipHi != lastSaved_.clipHi) ||
                (cand.knee   != lastSaved_.knee)   ||
                (cand.hasHd  != lastSaved_.hasHd);
            const bool levelMoved =
                (std::abs(cand.car - lastSaved_.car) >= RESAVE_DELTA) ||
                (std::abs(cand.rms - lastSaved_.rms) >= RESAVE_DELTA);
            if (!structuralChange && !levelMoved) return false;
        }

        lastSaved_ = cand;
        hasSaved_  = true;
        out        = cand;
        return true;
    }

private:
    struct Entry {
        int   gain   = -1;
        bool  synced = false;
        float carDb  = -99.0f;
        float rmsDb  = -99.0f;
        bool  hasSnr = false;
        float snrDb  = 0.0f;
    };

    bool scanSawHd_  = false;
    bool everSynced_ = false;
    bool hasSaved_   = false;
    Record lastSaved_{};
    std::deque<Entry> win_;
};

}  // namespace gainrecord
