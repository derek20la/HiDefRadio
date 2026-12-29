// mismatch.hpp - when does the analog on this frequency get a button of its own? (1.5.2)
//
// THE PROBLEM
// The analog and the HD on one frequency can be two different stations. stationid.hpp finds that
// out from the RDS codes. An analog that sends no RDS leaves only the audio: the aligner finds no
// match, try after try. "No match" alone proves little, though - the HD may be full of holes, the
// analog noisy, or the station's own processing so heavy that the match is weak.
//
// THE RULE WITHOUT RDS
// A try of the aligner is EVIDENCE for "two different stations" when it could have found a match
// and found nothing at all: see evidence(). Unrelated programmes measured r 0.18 at most (2,100
// tries); a station's own analog gave 0.26 and more, with one exception (0.17) in 200 recordings.
//   on   NEED tries of evidence, the first and the last NEED_S apart, with no RDS code since the
//        tune (with one, stationid.hpp decides). After a match in the same tune: NEED_AGAIN and
//        NEED_AGAIN_S, so that a local break in one of the two feeds doesn't do it.
//   0    a match, or r of RESET_CORR and more with half of the HD there, starts the count again.
//   off  two matches close together with no evidence between them, or "the same station" from
//        stationid.hpp. (A doubtful try between them doesn't matter: on a heavily processed station
//        matches and near misses take turns, and there a wrong button has to go.)
// A wrong button is worse than a late one: every doubtful try is left out, neither for nor against.
//
// WITH EITHER WAY (decide)
//   - No usable HD for HD_GONE_S: no button, an ordinary analog station from then on. While the
//     listener has the analog selected this clock stands still: what is being listened to does
//     not disappear because the HD did.
//   - The RDS contest ends while the analog is selected: the button stays until a match.
//
// Time = seconds of samples since the tune, not the wall clock (as in hdsearch.hpp), so a
// recording gives the same answer every time. Plain C++17, no locks: engine.cpp keeps it under
// g_rdsMutex, next to the judge of stationid.hpp.
#pragma once
#include <algorithm>

namespace mismatch {

static const float  EVIDENCE_CORR = 0.20f;   // below this = nothing alike
static const float  RESET_CORR    = 0.25f;   // from here on = something alike
static const float  RESET_COVER   = 0.50f;
static const float  MIN_COVER     = 0.80f;   // this much of the searched HD must be real audio
static const float  MAX_QUIET_DB  = -20.0f;  // the analog's quieting: this good or better ...
static const float  NOT_MEASURED  = -98.0f;  // ... and measured (-99 = not yet)
static const float  MIN_LEVEL_DB  = -40.0f;  // both sides must have sound (dBFS)
static const float  MAX_CLIPPED   = 0.01f;   // share of clipped samples over the last CLIP_S: a crushed station can look clean
static const int    CLIP_S        = 10;      // (the aligner compares audio from about this long)
static const int    NEED = 12,   NEED_AGAIN = 24;
static const double NEED_S = 30, NEED_AGAIN_S = 60;
static const int    MATCHES_OFF = 2;
static const double MATCH_KEEP_S = 15;       // ... and no more than this between them (a try comes every 2-5 s)
static const double HD_GONE_S = 60;

// One finished attempt of the aligner, and the reception at that moment.
struct Try {
    double t = 0;                // seconds since the tune
    bool   accepted = false;
    bool   fullSearch = true;    // false = looked only near the expected offset
    float  corr = 0, hdCover = 0;
    float  quietDb = -99, analogDb = -99, hdDb = -99;
    float  clipped = 0;          // ClipShare::mean()
};

inline bool evidence(const Try &x) {
    return !x.accepted && x.fullSearch && x.corr < EVIDENCE_CORR && x.hdCover >= MIN_COVER
        && x.quietDb > NOT_MEASURED && x.quietDb <= MAX_QUIET_DB
        && x.analogDb >= MIN_LEVEL_DB && x.hdDb >= MIN_LEVEL_DB && x.clipped < MAX_CLIPPED;
}

// The share of clipped samples over the last CLIP_S seconds, or since the tune if that is less. Not the
// peak: that is one short block's, and a strong station reaches it without harm (build 102: about 20 s lost).
class ClipShare {
public:
    // Every block of samples; perSecond = how many of them make one second.
    void add(double samples, double clipped, double perSecond) {
        if (n_[at_] >= perSecond) { at_ = (at_ + 1) % CLIP_S; n_[at_] = c_[at_] = 0; }
        n_[at_] += samples; c_[at_] += clipped;
    }
    float mean() const {
        double n = 0, c = 0;
        for (int i = 0; i < CLIP_S; i++) { n += n_[i]; c += c_[i]; }
        return n > 0 ? (float)(c / n) : 0.f;
    }
private:
    double n_[CLIP_S] = {}, c_[CLIP_S] = {};
    int at_ = 0;
};

class Detector {
public:
    void newTune() { *this = Detector(); }

    // The source is no longer Auto: count from the start when it is again.
    void leaveAuto() { drop(); hdSeen_ = false; }        // (and the button waits for an HD beside it again)
    // Auto again: "no HD" counts from the next block on (outside Auto the clock or the HD may stand still).
    void enterAuto() { drop(); hdSeen_ = false; entered_ = true; }

    // Only while the source is Auto, on FM.
    void onTry(const Try &x) {
        if (x.accepted) {
            count_ = 0;
            if (x.t - matchAt_ > MATCH_KEEP_S) matches_ = 0;
            matchAt_ = x.t;
            if (++matches_ >= MATCHES_OFF) { matched_ = true; drop(); }
            return;
        }
        if (x.corr >= RESET_CORR && x.hdCover >= RESET_COVER) { count_ = 0; return; }
        if (!evidence(x)) return;
        matches_ = 0;
        if (count_++ == 0) first_ = x.t;
        last_ = x.t;
    }

    // Every block of samples. rdsCode: a confirmed RDS code is there. hdGood: HD1 plays without holes.
    void tick(double t, bool rdsCode, bool hdGood) {
        now_ = t;
        if (entered_) { goodAt_ = t; entered_ = false; }
        if (rdsCode) rdsSeen_ = true;
        if (hdGood) { goodAt_ = t; hdSeen_ = true; }
    }

    // Is the analog a station of its own right now?
    //   byRds     stationid.hpp says so (the rule before 1.5.2)
    //   same      stationid.hpp says it is the HD's own station, and its code is coming in right now
    //   selected  the listener has the analog selected
    bool decide(bool byRds, bool same, bool selected) {
        if (selected && hdSeen_) goodAt_ = now_;         // (no HD yet = no button yet: nobody chose it)
        if (same) { noRds_ = held_ = wasRds_ = false; count_ = 0; }
        else if (!noRds_ && !rdsSeen_ && hdSeen_ && count_ >= (matched_ ? NEED_AGAIN : NEED)
                 && last_ - first_ >= (matched_ ? NEED_AGAIN_S : NEED_S)) noRds_ = true;
        if (!entered_ && now_ - goodAt_ >= HD_GONE_S) { drop(); return false; }
        held_ = selected && !byRds && !noRds_ && (held_ || wasRds_);
        wasRds_ = byRds;
        return byRds || noRds_ || held_;
    }

    bool hdSeen() const { return hdSeen_; }      // a button makes no sense before there is an HD beside it
    int count() const { return count_; }

private:
    void drop() { noRds_ = held_ = wasRds_ = false; count_ = matches_ = 0; }

    double now_ = 0, goodAt_ = 0, first_ = 0, last_ = 0, matchAt_ = 0;
    bool entered_ = false;
    int  count_ = 0, matches_ = 0;
    bool matched_ = false;       // the two were one station earlier in this tune
    bool rdsSeen_ = false, hdSeen_ = false;
    bool noRds_ = false;         // the rule without RDS says "two stations"
    bool held_ = false, wasRds_ = false;
};

} // namespace mismatch
