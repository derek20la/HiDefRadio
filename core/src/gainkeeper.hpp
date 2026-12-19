// gainkeeper.hpp - the gain watchdog for the AUTO gain (Milestone 10c), in the engine.
//
// macOS port, step 2a-1: a line-by-line C++ port of the Android app's GainKeeper.kt (build 43),
// so both apps run ONE watchdog. Same constants, same state, same rules in the same order; every
// decision is the Kotlin one (proven by tools/harness/gainkeeperdiff: both run side by side on the
// same readings, tick for tick). Where Kotlin's arithmetic has its own rules, they are copied:
//   - Kotlin's Float is 32-bit, and Float + Float is a 32-bit sum: so is ours (float).
//   - Kotlin's average() adds the Floats as Doubles and divides as a Double (avg() below); where
//     Kotlin then compares that Double, so do we, and where it calls .toFloat() first, so do we.
//   - Kotlin's maxOrNull() / maxOf() on Floats are Java's Math.max (NaN wins, +0 beats -0):
//     javaMax() below.
// The explanation below is GainKeeper.kt's, as it was written there.
//
// ---------------------------------------------------------------------------------------------
// Milestone 10c: the gain watchdog for the AUTO gain.
//
// Auto-gain picks a gain once, when you tune. But signals change while you
// listen (tropo, moving the phone, a car going by), so the app calls
// tick() once a second with the gain now set, the LOUDEST peak of that
// second and the latest MER. tick() answers with the gain to switch to, or
// NO_CHANGE. The app then sets it on the engine thread (live, no gap).
//
// The rules (0 dBFS = the dongle uses its whole 0..255 range = clipping):
//  1. Overload guard: peak above OVERLOAD_DBFS -> one step DOWN, right away.
//     The step that overloaded is then off-limits for UP_BLOCK_MS, so we
//     don't climb straight back into the overload (no ping-pong).
//  2. Too quiet: if for QUIET_TICKS seconds even the loudest peak was so low
//     that one step up would STILL stay below TARGET_DBFS -> one step UP.
//     (Same target as the auto-gain search in engine.cpp.)
//  3. (Step 2) MER tries: now and then, while synced, TRY one step up or down
//     for a few seconds. Is the MER at least KEEP_MARGIN_DB better there?
//     Keep it (and soon try one more step the same way). Otherwise go back,
//     and wait longer before the next try. The peak can't see everything:
//     a very strong station just OUTSIDE our 1.5 MHz window can overload the
//     tuner while our Peak looks fine - only the MER shows that.
//     A gain that turned out worse becomes a "ceiling" for CEILING_MS, so
//     rule 2 doesn't climb right back up to it.
//  After every change, the next SETTLE_TICKS peak reading and the next MER
//  reading are ignored: they're half old gain, half new.
//
// Build 39 - FM stations with HD. The tune's auto-gain now looks at the HD
// sidebands themselves and picks the gain where they stand out of the noise
// best (the "quality sweep", doAutoGainFm in engine.cpp; tick()'s
// sweepChose says it did). That gain may be well below what the peak allows:
// on 103.5 KOST at a test site the HD is best at a peak of -9 dBFS and gone
// at -3. Rule 2 knows nothing of that - "quiet, so up" is exactly what put
// KOST back on the gain that kills its HD. So after a sweep:
//  - Rule 2 doesn't go ABOVE the sweep's gain. A MER try (rule 3) still may,
//    and if it is kept, that gain is the new limit ("the highest tested gain").
//    If HD hasn't been in sync for SWEEP_LIFT_MS, the limit is dropped: the
//    signal has changed (or gone), and the peak is all there is to go by.
//  - A try UP that loses the MER altogether (the HD dropped out up there)
//    counts as "worse": that step becomes a ceiling, like a try with a worse MER.
//  - gainTrusted() says whether the gain now set is a TESTED one: chosen by
//    the sweep, or by a MER try that was kept - and not moved by rule 1 or 2
//    since. The app remembers only such a gain (GainMemory).
// Without a sweep (AM, FM stations without HD) nothing here differs from build 38.
//
// Build 41 - FM only (tick()'s fm; AM is exactly as in build 40). Two things seen in
// a test site on 11-20, where strong stations overloaded the tuner:
//  - Rule 1, a REAL clip. At a peak of CLIP_DBFS or more the dongle's converter is
//    flat out (0 dBFS = every one of its 256 levels in use) and the signal is being cut
//    off - how far too loud it is, the peak can no longer say. One step down at a time
//    took 11 steps (some 20 s of clipping) on 94.7 KTWV. Now a clip goes down
//    CLIP_DROP_TENTHS (6 dB) at once; rule 2 brings it back up a step at a time if
//    that was too much. (-1.5 ... -0.5 dBFS: one step, as before - until "later the same day".)
//  - Rule 3, an EARLY try down. Synced, but the MER below zero on BOTH sidebands for
//    EARLY_READINGS readings (~10 s): the HD is in trouble, and on 11-20 the cause was
//    overload the peak couldn't see (95.5 KLOS: peak -10.9 dBFS, MER -11). Don't wait for
//    the next scheduled try - try about 3 dB down (EARLY_DROP_TENTHS) now. Kept (the MER
//    got better): again ~10 s later if it is still below zero, so it walks down while that
//    helps. Not kept: no more early tries on this station (a WEAK station can have a MER
//    that low too, and less gain only makes it worse) - the usual tries go on as before.
//    And while the MER is below zero, rule 2 does not go up on the peak alone: more gain
//    is what hurts an overloaded tuner.
//  Stations that never sync (no HD) only see the rule 1 change.
//
// Build 41, later the same day (after the LA set, 99.1 KGGI at night and Auto live at a test site):
//  - Rule 1's 6 dB only for a converter that is FULL (FULL_SCALE_DBFS, 0.0 dBFS) two seconds
//    running. A weak station next to loud ones can be at its best just under that: 99.1 KGGI at
//    28.0 dB read -0.0 ... -0.6 dBFS every second, a full 0.0 in only 6-22 % of them, and its HD
//    was better there than anywhere else. The 6 dB took it to 22.9 dB (BER 4.8 -> 6.5 %); one
//    step, as before, to 25.4 (5.9 %). A real clip reads 0.0 every second and still goes 6 dB.
//    In practice: the first full second after a calmer one -> one step; still full at that next
//    gain -> 6 dB. ("Running" counts the half-and-half second after a change, which reads full if
//    the gain before it clipped: a gain just below one that clipped needs one full second of its own.)
//  - Rule 1, LOUD but not clipping (-1.5 ... -0.5 dBFS), FM: one step down only if it is so in
//    NEAR_CLIP_COUNT of the last NEAR_CLIP_SECONDS seconds at this gain. Under -0.5 dBFS no
//    sample was cut off, so nothing is lost by waiting; a real clip still acts at once. 99.1 KGGI
//    at 7 PM at a test site is at its best at 19.7 dB (BER 7 %), but its neighbours push the peak
//    over -1.5 now and then (one second in 29, -0.9 at the most): one such second took it to
//    14.4 dB (BER 22 %) and kept it off 19.7 for two minutes - over and over ("Auto kept going
//    lower"). Replayed on the 7 PM recordings: BER 20.6 % -> 7.7 %, on 19.7 at the end of every
//    run. A gain that is loud ALL the time still goes down, as before: in downtown LA, KOST at
//    14.4 dB (-1.1 ... -1.6 every second, and overloaded) - and also KPCC at 28.0 and KDAY at
//    14.4, which were as good as anything there (-0.4 ... -1.4 every second): a little lost, as
//    in every build. How loud is too loud for the HD is a question for another day.
//  - The "no sync -> lower" walk (rule 4 below). The tune's search picked a gain for its HD (or
//    a remembered one) but the HD never syncs. An overload the peak can't see can look like HD
//    to the search: on 103.5 KOST in downtown LA the overloaded tuner's own mixing products fill
//    the HD sidebands' place at 40.2 dB ("HD" 7-9 dB over the floor) while the real HD has no
//    sync at all there. Those recordings clip, but scaled down to a calm peak - what strong
//    stations OUTSIDE our 1.5 MHz did at a test site on 11-20 - the search took 40.2 dB in 6 of
//    16 tunes, and nothing else in here could help: no MER readings, a calm peak.
//  4. After a gain chosen for HD, no sync since the tune for NOSYNC_MS (8 s): try
//     SYNC_DROP_TENTHS (6 dB) lower, wait up to SYNC_WAIT_MS for sync, again lower if there
//     is none - until it syncs (stay there: rule 2 doesn't climb back above it, a MER try may),
//     the peak gets quiet (WALK_MIN_PEAK_DBFS), or SYNC_WALK_END_MS (26 s) have gone by since
//     the tune: then back to where the walk started. Once per tune. Only:
//       - at the START of a tune, before the HD has ever synced. HD that synced and then faded
//         is a weak signal, not an overload, and less gain would only make it weaker.
//       - while the HD decoder runs (tick()'s hdDecoding: Auto or Digital only - in Analog only
//         it is off, so "never synced" means nothing there).
//       - within the HD search's first 30 s: after that it rests (hdsearch.hpp) and would not
//         notice the HD at a new gain anyway.
//     The analog FM's quieting is the safety check (Auto: that is what you hear meanwhile).
//     Measured on the 11-23 recordings at every gain: on an OVERLOADED tuner the quieting gets
//     much worse too (LA KOST -15 ... -18 dB at 20.7-40.2, -44 at 7.7; LA KLOS -27 at 40.2, -47 at 8.7),
//     and less gain makes it better. On a tuner that is NOT overloaded it hardly changes with the
//     gain (KGGI -26 ... -29 from 3.7 to 28.0 dB; KPCC LA -33 ... -39 from 8.7 to 33.8). So if a
//     step makes the quieting QUIET_WORSE_DB worse than before the walk, this is no overload:
//     back at once, no more steps. (Digital only: no analog, no check - and nothing to lose.)
//
// Build 42 - AM (tick()'s am; left out = AM exactly as in build 41). The tune's auto-gain on
// AM now looks at the HD too (doAutoGainAm in engine.cpp), because on the V4's AM input the
// peak says little about the gain: past ~30 dB it hardly moves (the tuner chain compresses - on
// XEKAM 950 the peak never reached -4 dBFS, so the old search went to the top step, 49.6 dB,
// where the HD doesn't decode), and the V4's own oscillator, leaking through at the bottom of the
// AM band, can be the loudest thing on screen at -1 ... -3 dBFS without doing any harm (KBRT 740
// at 33.8 dB, its best gain). Two rules had to follow:
//  - Rule 1 on AM acts only on a REAL clip, CLIP_DBFS (-0.5) or louder - as the tune's search
//    does. Then one step down, or CLIP_DROP_TENTHS at once for a converter that is full two
//    seconds running (as on FM). -1.5 ... -0.5 dBFS on AM is that leak, not an overload.
//  - Rule 2 on AM never climbs above the gain the tune chose (tick()'s sweepChose is true for every
//    AM tune now, with or without HD), and that limit is never lifted: "quiet, so up" is exactly
//    how the old AM rules ended on 49.6 dB. Below it, rule 2 works as before (back up after rule 1
//    stepped down, once it is quiet again).
//  Rules 3 and 4 never run on AM: nrsc5 sends no MER on AM, and rule 4 is FM only.
//  (Build 43: they do now - see below.)
//
// Build 43 - AM: "the decoder has the last word" (tick()'s berCount / ber / amByHd / amSnrDb; left
// out, AM is exactly as in build 42). Build 42 picks the AM gain by how far the HD sidebands stand
// out of the noise. In a test site (11-30) that was fooled: KVNR 1480 (5 kW, a few miles away) mixes
// in the V4's tuner with KBRT 740 and the tuner's own 28.8 MHz leak, and from 28.0 dB up the
// product lands ON KBRT, 7 Hz from its carrier, at -16 dBc - a second station on top of ours. The
// sidebands still look fine (the figure can't tell a co-channel product from the HD), so the search
// took 33.8 / 38.6 dB, where the HD's BER was 11-12 % ("HD is another station's", no alignment);
// at 22.9-25.4 dB it was 3.4-5.9 %. The same at a test site one step above 43.4 dB (43.9:
// BER 10 %, 4 % at 43.4). AM sends no MER, but nrsc5 sends a BER reading about once a second, and
// the very first one after sync already tells the two apart (11.5 % against 4-7 %).
//  3 (AM). The BER try: synced, the last BER_READINGS BER readings all BER_BAD (9 %) or worse,
//     and not at the lowest step -> walk DOWN, BER_DROP_TENTHS (5 dB) or more a step. At each step
//     the first reading is skipped (half old gain, half new), the next BER_TRY_READINGS judge it.
//     Clearly better than before the walk - BER_KEEP_RATIO (0.7) of it or less, or BER_KEEP_POINTS
//     (2 points) lower: keep that gain, a tested one (gainTrusted), and rule 2's ceiling from now on
//     (it never climbs back up into the overload). Not better: the next step down, up to
//     BER_MAX_STEPS; none better (or the sync lost on the way): back to where the walk began,
//     and no new walk for BER_FAIL_WAIT_MS (2 minutes). a test site: 33.8 dB (11.4 %) -> 28.0
//     (11.65 %, no) -> 22.9 (3.4 %, kept): some 6-8 s. Where the HD is simply weak, BER 9 %+ at every
//     gain, it costs one walk of 3 steps (~10 s) every 2 minutes, then back where it was. At a test
//     site (BER 4-6 %) it never starts.
//     (The details screen's "MER tries" are "BER tries" on AM: the same counters - MER tries never
//     run on AM.)
//  4 (AM). Rule 4's "no sync -> lower" walk, for an AM tune whose gain the search chose BY ITS HD
//     figure (tick()'s amByHd): no sync 8 s after the tune -> 6 dB lower, and so on, exactly as on
//     FM. An overload bad enough to stop the sync altogether would otherwise never be found - there
//     are no BER readings without sync. The analog's safety check is AM's own S-meter (amSnrDb, the
//     carrier-to-noise in 5 kHz; quieting is FM only): 3 dB worse than before the walk = no
//     overload, back at once. A tune where the search saw no HD (an analog-only station) never walks.
//
// Which MER? The BETTER of the two sidebands. The worse one is often limited
// by a station next door (e.g. KKGO's upper sideband by 105.3 KIOZ), which no
// gain setting can fix, and it jumps around - it would only add noise.
//
// Plain C++17, no platform in it, so it can be tested on its own. Used on the control thread
// only (no locking inside).
// ---------------------------------------------------------------------------------------------
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <vector>

namespace gainkeeper {

// ---- the constants (GainKeeper.kt's companion object, unchanged) ----
constexpr int NO_CHANGE = -1;
// Why the last change was made (lastCause()) - for the recording's gain log only, never part of a
// decision. The same numbers as HIDEF_GAIN_... in engine.h (engine.cpp checks).
constexpr int CAUSE_CLIP = 1;           // rule 1, a real clip (or AM's overload)
constexpr int CAUSE_NEAR_TOP = 2;       // rule 1, loud but not clipping (FM)
constexpr int CAUSE_QUIET_UP = 3;       // rule 2, quiet -> up
constexpr int CAUSE_SYNC_WALK = 4;      // rule 4, no HD sync -> a step down
constexpr int CAUSE_BACK = 5;           // a try or walk that didn't help -> back
constexpr int CAUSE_TRY = 6;            // rule 3 MER try (FM), early try, BER try (AM)
constexpr float OVERLOAD_DBFS = -1.5f;          // rule 1 (the screen warns from -1.0)
constexpr float TARGET_DBFS = -4.0f;            // rule 2 (= native AUTO_TARGET_DBFS)
constexpr int QUIET_TICKS = 10;                 // rule 2: seconds of "quiet" before going up
constexpr int64_t UP_BLOCK_MS = 120000;         // rule 1: 2 minutes
constexpr int SETTLE_TICKS = 1;

// Rule 3 (MER tries). MER comes every ~1.5 s, so a try takes ~5 s.
constexpr int64_t FIRST_TRY_MS = 30000;         // first try this long after tuning
constexpr int64_t TRY_AGAIN_MS = 20000;         // after a try that was better
constexpr int64_t TRY_FAIL_WAIT_MS = 60000;     // after a try that wasn't: 1, 2, 4, 8 minutes
constexpr int64_t TRY_FAIL_WAIT_MAX_MS = 480000;
constexpr int BASE_READINGS = 3;                // MER readings before a try (the "before")
constexpr int TRY_READINGS = 2;                 // MER readings at the tried gain (the "after")
constexpr float KEEP_MARGIN_DB = 0.5f;          // keep only if at least this much better
constexpr int64_t TRY_TIMEOUT_MS = 10000;       // no MER at the tried gain -> go back
constexpr float TRY_PEAK_MAX_DBFS = -2.5f;      // try up only if the peak would stay below this
constexpr int64_t CEILING_MS = 600000;          // a worse gain stays off-limits for 10 minutes

// Build 39 (after a quality sweep)
constexpr int64_t SWEEP_LIFT_MS = 60000;        // HD out of sync this long -> rule 2 may go above the sweep's gain again

// Build 41 (FM only, see the top)
constexpr float CLIP_DBFS = -0.5f;              // rule 1: a peak this loud is a real clip (as native GAIN_NO_EFFECT_CLIP_DBFS;
                                                //   build 42: AM's only overload, = native AM_CLIP_DBFS)
constexpr int CLIP_DROP_TENTHS = 60;            // ... -> this far down at once (6 dB; on the 11-23 recordings
                                                //   28.0, 33.8 and 40.2 dB all read 0.0 dBFS on KLOS, KOST and KDAY)
constexpr float EARLY_MER_DB = 0.0f;            // rule 3: "the HD is in trouble" = the better MER is below this ...
constexpr int EARLY_READINGS = 6;               // ... for this many readings in a row (one every ~1.5 s: ~10 s)
// Build 41, later (see the top)
constexpr float FULL_SCALE_DBFS = -0.05f;       // rule 1: "the converter is full" = the peak reads 0.0 dBFS
constexpr int NEAR_CLIP_SECONDS = 5;            // rule 1, FM, loud but not clipping: step down only if it was so
constexpr int NEAR_CLIP_COUNT = 3;              //   in this many of the last NEAR_CLIP_SECONDS seconds at this gain
constexpr int64_t NOSYNC_MS = 8000;             // rule 4: no sync this long after the tune -> walk down (nrsc5
                                                //   syncs within half a second where it can: hdsearch.hpp)
constexpr int64_t SYNC_WAIT_MS = 6000;          // rule 4: wait this long for sync at each step
constexpr int64_t SYNC_WALK_END_MS = 26000;     // rule 4: no step after this long since the tune (the HD search
                                                //   rests at 30 s and wouldn't see HD at the new gain)
constexpr int SYNC_DROP_TENTHS = 60;            // rule 4: each step this far down (6 dB; LA KOST: none at 20.7, fine at 14.4)
constexpr float WALK_MIN_PEAK_DBFS = -16.0f;    // rule 4: not below a peak this quiet (as native SWEEP_MIN_PEAK_DBFS)
constexpr int QUIET_READINGS = 3;               // rule 4: quieting readings (~1 s each) at a step before it is judged
constexpr int QUIET_REF_READINGS = 5;           // ... and before the walk, at most (the reference)
constexpr float QUIET_WORSE_DB = 3.0f;          // ... this much worse than the reference = no overload: back
                                                //   (one reading scatters +-2-3 dB; 6 dB less gain on a tuner that
                                                //   is NOT overloaded: 0-3 dB worse on the 11-23 sets, 8 on one)
constexpr int EARLY_DROP_TENTHS = 30;           // the early try goes at least this far down (3 dB: on an overloaded tuner
                                                //   one 1-2 dB step moves the MER less than its scatter, +-1-2 dB)

// Build 43, AM: rule 3 is the BER try (see the top). nrsc5 sends a BER reading about once a
// second while synced; the numbers are from a test site / a test site, 11-30.
constexpr float BER_BAD = 0.09f;                // "decodes badly": 9 % or worse (overloaded there: 10-12 %; fine: 3.4-7 %,
                                                //   even in the first reading after sync)
constexpr int BER_READINGS = 2;                 // ... in this many readings in a row at one gain
constexpr int BER_DROP_TENTHS = 50;             // each step at least this far down (5 dB: 33.8 -> 28.0 -> 22.9, 43.9 -> 38.6)
constexpr int BER_TRY_READINGS = 2;             // readings at a step (after the skipped one) before it is judged
constexpr float BER_KEEP_RATIO = 0.7f;          // keep a step whose BER is this share of the "before" or less ...
constexpr float BER_KEEP_POINTS = 0.02f;        // ... or at least 2 points lower (11.4 % -> 9.4 %)
constexpr int BER_MAX_STEPS = 3;                // at most this many steps in one walk
constexpr int64_t BER_TRY_TIMEOUT_MS = 6000;    // no readings at a step for this long (the sync lost): back
constexpr int64_t BER_FAIL_WAIT_MS = 120000;    // no step was better: no new walk for 2 minutes
constexpr int64_t BER_TRY_AGAIN_MS = 20000;     // a step was kept: the next walk (if it's still bad) not before this
constexpr float NO_DATA_DBFS = -90.0f;

// ---- Kotlin's arithmetic, copied (see the top) ----

// Java's Math.max(float, float) - what Kotlin's maxOf() and maxOrNull() on Floats use: a NaN
// wins, and +0 beats -0.
inline float javaMax(float a, float b) {
    if (a != a) return a;
    if (a == 0.0f && b == 0.0f && std::signbit(a)) return b;
    return a >= b ? a : b;
}

// Kotlin's maxOrNull() on Floats; `found` = false for an empty list (Kotlin's null).
template <typename C>
inline float maxOrNull(const C &values, bool *found) {
    *found = !values.empty();
    if (values.empty()) return 0.0f;
    auto it = values.begin();
    float m = *it;
    for (++it; it != values.end(); ++it) m = javaMax(m, *it);
    return m;
}

// Kotlin's average() on Floats: each added as a Double, the sum divided as a Double. Over the
// last `n` values when n >= 0 (takeLast(n).average()), else over all of them.
template <typename C>
inline double avg(const C &values, int n = -1) {
    const size_t count = n < 0 || (size_t)n > values.size() ? values.size() : (size_t)n;
    if (count == 0) return std::numeric_limits<double>::quiet_NaN();
    double sum = 0.0;
    for (size_t k = values.size() - count; k < values.size(); k++) sum += (double)values[k];
    return sum / (double)count;
}

// ---------------------------------------------------------------------------------------------

class GainKeeper {
public:
    // The tuner's gain steps in tenths of a dB (sorted here, low to high: e.g. 0, 9, 14 ... 496).
    explicit GainKeeper(std::vector<int> steps) : steps_(std::move(steps)) {
        std::sort(steps_.begin(), steps_.end());
    }

    // What the details screen shows, for the station you're on.
    int downs() const { return downs_; }          // changes that stayed (rules 1-2, and MER tries that were kept)
    int ups() const { return ups_; }
    int lastFrom() const { return lastFrom_; }    // the last change that stayed: from ... to ... (tenths of a dB), -1 = none
    int lastTo() const { return lastTo_; }
    int64_t lastAtMs() const { return lastAtMs_; } // ... and when (the same clock as tick()'s nowMs)
    int tries() const { return tries_; }          // rule 3: MER tries on this station ...
    int kept() const { return kept_; }            // ... and how many of them were better

    // The gain being tried right now (tenths of a dB), or -1.
    int lastCause() const { return lastCause_; }   // why the last change (CAUSE_...)
    int tryingTo() const { return tryTo_ >= 0 ? steps_[(size_t)tryTo_] : -1; }
    // Build 41: the try running now is a step of rule 4's walk (no HD sync since the tune - see the top).
    bool walking() const { return trySync_; }
    // Build 43: the try running now is a step of AM's BER try (rule 3 on AM - see the top).
    bool berTrying() const { return tryBer_; }
    // The gain now set was chosen by the quality sweep or by a kept MER try (and not moved by rule 1 or 2 since).
    bool gainTrusted() const { return gainTrusted_; }

    // Start over (a new station, gain set by hand, radio off...).
    void restart(int64_t nowMs) {
        downs_ = 0;
        ups_ = 0;
        lastFrom_ = -1;
        lastTo_ = -1;
        lastAtMs_ = 0;
        tries_ = 0;
        kept_ = 0;
        stableSinceMs_ = nowMs;
        settle_ = 0;
        recent_.clear();
        blockedIndex_ = -1;
        blockedUntilMs_ = 0;
        lastMerCount_ = -1;
        skipMer_ = 0;
        merHere_.clear();
        endTry();
        nextTryMs_ = nowMs + FIRST_TRY_MS;
        failWaitMs_ = TRY_FAIL_WAIT_MS;
        preferUp_ = true;
        ceilingIndex_ = -1;
        ceilingUntilMs_ = 0;
        checkPending_ = false;
        gainTrusted_ = false;
        first_ = true;
        sweepTop_ = -1;
        lastLockedMs_ = nowMs;
        earlyOn_ = true;
        lastPeak_ = -99.0f;
        tunedAtMs_ = nowMs;
        everLocked_ = false;
        syncWalkOn_ = true;
        walkFrom_ = -1;
        quietHere_.clear();
        quietRef_ = std::numeric_limits<float>::quiet_NaN();
        loudHere_.clear();
        amHd_ = false;                      // build 43
        lastBerCount_ = -1;
        skipBer_ = 0;
        berHere_.clear();
        berWalkFrom_ = -1;
        berSteps_ = 0;
        nextBerTryMs_ = nowMs;
    }

    // How long the gain has stayed the same (ms). 0 while a try is running.
    int64_t stableForMs(int64_t nowMs) const { return tryFrom_ >= 0 ? 0 : nowMs - stableSinceMs_; }

    // One reading, once a second.
    // gainTenths = the gain now set, peakDbfs = the loudest peak since the
    // last reading (-99 = no samples), locked = HD sync right now,
    // merCount / merLower / merUpper = native's MER counter and the latest MER.
    // sweepChose (build 39) = this tune's gain came from the FM quality sweep
    // (Signal.gainSwept); looked at on the first reading after restart() only.
    // fm (build 41) = the station is on FM: the clip rule and the early tries (see the
    // top). false = AM, every answer as in build 40.
    // hdDecoding (build 41) = the HD decoder runs (Auto or Digital only, not Analog only), and
    // quietDb = the analog FM's quieting (Signal.fmQuietDb, -99 = not measured): rule 4.
    // Left out, rule 4 never runs.
    // am (build 42) = the station is on AM: rule 1 only for a real clip, rule 2 never above the
    // tune's gain (see the top). false = every answer as in build 41 (fm = false was "AM" until then).
    // Build 43, AM (see the top): berCount / ber = native's BER reading counter and the latest
    // reading (Signal.berCount / Signal.ber, 0..1) - the BER try; -1 = not given, no BER try.
    // amByHd = this AM tune's gain was chosen by its HD figure (Signal.gainQuality >= 0; looked at
    // on the first reading after restart() only) - rule 4's walk on AM; amSnrDb = the analog AM's
    // carrier-to-noise (Signal.amSnrDb, -99 = not measured) - that walk's safety check.
    // All left out = every answer as in build 42.
    // Returns the gain to switch to (tenths of a dB), or NO_CHANGE.
    int tick(int64_t nowMs, int gainTenths, float peakDbfs,
             bool locked, int merCount, float merLower, float merUpper,
             bool sweepChose = false, bool fm = false,
             bool hdDecoding = false, float quietDb = -99.0f, bool am = false,
             int berCount = -1, float ber = -1.0f, bool amByHd = false, float amSnrDb = -99.0f) {
        if (steps_.empty()) return NO_CHANGE;

        // Build 39: a new station - did the quality sweep choose its gain?
        if (first_) {
            first_ = false;
            lastLockedMs_ = nowMs;
            tunedAtMs_ = nowMs;
            if (sweepChose) {
                sweepTop_ = nearestIndex(gainTenths);
                gainTrusted_ = true;
            }
            amHd_ = am && sweepChose && amByHd;     // build 43: rule 4 may walk on this AM tune
        }
        if (locked) { lastLockedMs_ = nowMs; everLocked_ = true; }

        // Build 43, AM: a NEW BER reading (about one a second while synced)? Collect it for the BER try.
        if (berCount >= 0 && berCount != lastBerCount_) {
            const bool isNew = lastBerCount_ >= 0 && berCount > lastBerCount_;
            lastBerCount_ = berCount;
            if (isNew && locked && ber >= 0.0f) {
                if (skipBer_ > 0) skipBer_--; else berHere_.push_back(ber);
            }
        }

        // A NEW MER reading (one every ~1.5 s)? Collect it for rule 3.
        if (merCount != lastMerCount_) {
            const bool isNew = lastMerCount_ >= 0 && merCount > lastMerCount_;
            lastMerCount_ = merCount;
            if (isNew && locked) {
                if (skipMer_ > 0) skipMer_--; else merHere_.push_back(javaMax(merLower, merUpper));
            }
        }

        if (peakDbfs < NO_DATA_DBFS) return NO_CHANGE;
        const float prevPeak = lastPeak_;   // build 41: the second before this one (any gain - see the top)
        lastPeak_ = peakDbfs;
        if (settle_ > 0) {
            settle_--;
            return NO_CHANGE;
        }
        // Rule 4's analog check (not the half-and-half second): FM's quieting - or, build 43, AM's
        // carrier-to-noise turned round, so that higher = worse on both (-30 dB quieting is worse
        // than -40; 20 dB C/N is worse than 26 -> -20 > -26).
        const float analogWorse = am ? (amSnrDb > NO_DATA_DBFS ? -amSnrDb : -99.0f) : quietDb;
        if (analogWorse > NO_DATA_DBFS) quietHere_.push_back(analogWorse);
        const int i = nearestIndex(gainTenths);
        loudHere_.push_back(peakDbfs > OVERLOAD_DBFS);
        while ((int)loudHere_.size() > NEAR_CLIP_SECONDS) loudHere_.pop_front();
        // Build 41, FM: loud but not clipping - only if it keeps happening (see the top).
        const bool waitAndSee = fm && peakDbfs < CLIP_DBFS &&
                                std::count(loudHere_.begin(), loudHere_.end(), true) < NEAR_CLIP_COUNT;

        // Rule 1: overload -> down, now. (Also ends a try.)
        // Build 41, FM: a real clip -> CLIP_DROP_TENTHS down in one go, else one step.
        // Build 42, AM: only a real clip counts as an overload (see the top).
        const bool overload = am ? peakDbfs >= CLIP_DBFS : (peakDbfs > OVERLOAD_DBFS && !waitAndSee);
        if (overload) {
            endTry();
            if (i == 0) return NO_CHANGE;           // already at the lowest gain
            blockedIndex_ = i;
            blockedUntilMs_ = nowMs + UP_BLOCK_MS;
            gainTrusted_ = false;                   // build 39: moved by the peak, not tested
            // ... and only for a converter that is FULL two seconds running: just under that, one step
            // (99.1 KGGI is at its best at 28.0 dB, -0.0 ... -0.6 dBFS - see the top).
            const bool fullScale = peakDbfs >= FULL_SCALE_DBFS && prevPeak >= FULL_SCALE_DBFS;
            const int to = ((fm || am) && fullScale) ? stepBelow(i, CLIP_DROP_TENTHS) : i - 1;
            return change(nowMs, i, to, true, (am || fullScale) ? CAUSE_CLIP : CAUSE_NEAR_TOP);
        }

        recent_.push_back(peakDbfs);
        while ((int)recent_.size() > QUIET_TICKS) recent_.pop_front();

        // Rule 3, part 2: a try is running -> better, or back?
        if (tryFrom_ >= 0) return judgeTry(nowMs, i);

        // Rule 4 (build 41), FM: a gain chosen for its HD, and no sync at all since the tune ->
        // walk down until it syncs (see the top). Out of sync there is no HD audio to lose.
        // Build 43: AM too, when the search chose the gain by its HD figure (amHd).
        if ((fm || amHd_) && hdDecoding && !everLocked_ && syncWalkOn_ && sweepTop_ >= 0 && i > 0 &&
                nowMs - tunedAtMs_ >= NOSYNC_MS && nowMs - tunedAtMs_ < SYNC_WALK_END_MS &&
                recentMaxOr(-99.0f) > WALK_MIN_PEAK_DBFS) {
            syncWalkOn_ = false;
            walkFrom_ = i;
            quietRef_ = (int)quietHere_.size() >= QUIET_READINGS
                        ? (float)avg(quietHere_, QUIET_REF_READINGS)
                        : std::numeric_limits<float>::quiet_NaN();
            tryFrom_ = i;
            tryTo_ = stepBelow(i, SYNC_DROP_TENTHS);
            tryStartMs_ = nowMs;
            trySync_ = true;
            return change(nowMs, i, tryTo_, false, CAUSE_SYNC_WALK);
        }

        // Build 43, AM: rule 3 is the BER try - the HD decodes, but badly (the last BER_READINGS
        // readings at this gain all 9 % or worse): walk down to find a gain where it decodes
        // clearly better (see the top). Judged in judgeBerTry.
        if (am && locked && i > 0 && nowMs >= nextBerTryMs_ && (int)berHere_.size() >= BER_READINGS &&
                lastAll(berHere_, BER_READINGS, [](float b) { return b >= BER_BAD; })) {
            tries_++;
            berBase_ = (float)avg(berHere_, BER_READINGS);
            berWalkFrom_ = i;
            berSteps_ = 1;
            tryFrom_ = i;
            tryTo_ = stepBelow(i, BER_DROP_TENTHS);
            tryStartMs_ = nowMs;
            tryBer_ = true;
            return change(nowMs, i, tryTo_, false, CAUSE_TRY);
        }

        // Build 41, FM: the HD's MER is below zero on both sidebands (merHere keeps the better
        // one). merBad = the latest reading says so; early = the last EARLY_READINGS
        // readings at this gain all did - time for an early try down (see the top).
        const bool merBad = fm && locked && !merHere_.empty() && merHere_.back() < EARLY_MER_DB;
        if (merBad && earlyOn_ && i > 0 && (int)merHere_.size() >= EARLY_READINGS &&
                lastAll(merHere_, EARLY_READINGS, [](float m) { return m < EARLY_MER_DB; })) {
            tries_++;
            checkPending_ = false;
            tryBase_ = (float)avg(merHere_, BASE_READINGS);
            tryFrom_ = i;
            tryTo_ = stepBelow(i, EARLY_DROP_TENTHS);
            tryStartMs_ = nowMs;
            tryEarly_ = true;
            return change(nowMs, i, tryTo_, false, CAUSE_TRY);
        }

        // Rule 2: quiet for a while -> up, if the next step still stays under the target
        // (and isn't blocked by an overload or a worse MER a moment ago). While synced,
        // one step at a time: the MER try that checks the last step comes first.
        // Build 39: and not above the gain the quality sweep chose (see the top).
        // Build 41: and not while the MER is below zero (FM).
        if ((int)recent_.size() == QUIET_TICKS && i < lastIndex() && mayGoUpTo(i + 1, nowMs) &&
                !(locked && checkPending_) && sweepAllows(i + 1, nowMs, am) && !merBad) {
            bool found = false;
            const float loudest = maxOrNull(recent_, &found);
            if (!found) return NO_CHANGE;
            if (loudest + rise(i) < TARGET_DBFS) {
                // Went up by the peak alone -> check soon with a MER try DOWN
                // that it really is better up here (see "Which MER?" above).
                preferUp_ = false;
                nextTryMs_ = std::min(nextTryMs_, nowMs + TRY_AGAIN_MS);
                checkPending_ = true;
                gainTrusted_ = false;               // build 39: moved by the peak, not tested
                return change(nowMs, i, i + 1, true, CAUSE_QUIET_UP);
            }
        }

        // Rule 3, part 1: time for a try?
        if (locked && nowMs >= nextTryMs_ && (int)merHere_.size() >= BASE_READINGS) {
            bool found = false;
            const float loudest = maxOrNull(recent_, &found);
            const bool canUp = i < lastIndex() && found &&
                               loudest + rise(i) < TRY_PEAK_MAX_DBFS && mayGoUpTo(i + 1, nowMs);
            const bool canDown = i > 0;
            const bool up = preferUp_ ? canUp : (canUp && !canDown);
            const int target = up ? i + 1 : (canDown ? i - 1 : -1);
            if (target < 0) {
                nextTryMs_ = nowMs + failWaitMs_;   // nowhere to go; look again later
                return NO_CHANGE;
            }
            tries_++;
            checkPending_ = false;
            tryBase_ = (float)avg(merHere_, BASE_READINGS);
            tryFrom_ = i;
            tryTo_ = target;
            tryStartMs_ = nowMs;
            return change(nowMs, i, target, false, CAUSE_TRY);
        }
        return NO_CHANGE;
    }

private:
    // Rule 3: enough MER readings at the tried gain? Keep it or go back.
    int judgeTry(int64_t nowMs, int i) {
        if (trySync_) return judgeSyncWalk(nowMs, i);       // rule 4 (build 41)
        if (tryBer_) return judgeBerTry(nowMs, i);          // rule 3 on AM (build 43)
        const int from = tryFrom_;
        const int to = tryTo_;
        const bool up = to > from;
        if ((int)merHere_.size() >= TRY_READINGS) {
            const float mer = (float)avg(merHere_);
            if (mer >= tryBase_ + KEEP_MARGIN_DB) {
                // Better: stay here. Soon try one more step the same way.
                kept_++;
                record(nowMs, from, to);
                gainTrusted_ = true;                // build 39: a tested gain ...
                if (sweepTop_ >= 0) sweepTop_ = to; // ... and rule 2's new limit
                // The higher gain was worse: stay below it. (Build 41: to + 1 - the same step as
                // [from] for a one-step try; for an early try, every step between was above the
                // gain that turned out better, so it counts as "worse" too.)
                if (!up) setCeiling(to + 1, nowMs);
                preferUp_ = up;
                failWaitMs_ = TRY_FAIL_WAIT_MS;
                nextTryMs_ = nowMs + TRY_AGAIN_MS;
                endTry();
                return NO_CHANGE;                   // (merHere = this gain's readings: the next base)
            }
            // Not better: back to where we were, and wait longer before the next try.
            if (tryEarly_) return earlyFailed(nowMs, i, from);  // build 41
            if (up) setCeiling(to, nowMs);
            preferUp_ = !up;
            nextTryMs_ = nowMs + failWaitMs_;
            failWaitMs_ = std::min(failWaitMs_ * 2, TRY_FAIL_WAIT_MAX_MS);
            endTry();
            return change(nowMs, i, from, false, CAUSE_BACK);
        }
        if (nowMs - tryStartMs_ > TRY_TIMEOUT_MS) { // no MER readings (sync lost?) -> back
            if (tryEarly_) return earlyFailed(nowMs, i, from);  // build 41
            // Build 39: after a quality sweep, "the HD dropped out up there" is as good a
            // "worse" as a lower MER: stay below that step for a while.
            if (up && sweepTop_ >= 0) setCeiling(to, nowMs);
            nextTryMs_ = nowMs + failWaitMs_;
            endTry();
            return change(nowMs, i, from, false, CAUSE_BACK);
        }
        return NO_CHANGE;
    }

    // Rule 4 (build 41): one step of the "no sync -> lower" walk is running (see the top).
    //  - In sync (the first time since the tune): stay. A tested gain now - the HD syncs here and
    //    not where the walk began - and rule 2's limit: it doesn't climb back blind, a MER try may.
    //  - The analog got clearly worse than before the walk: no overload - back, and the walk ends.
    //  - No sync after SYNC_WAIT_MS: one more step down while there is room, time and level;
    //    else back to where the walk began.
    int judgeSyncWalk(int64_t nowMs, int i) {
        if (everLocked_) {
            const int from = walkFrom_;
            endTry();
            record(nowMs, from, i);
            gainTrusted_ = true;
            sweepTop_ = i;
            return NO_CHANGE;
        }
        // (Kotlin: a Double average > a Float sum - the Float is widened, as here.)
        if (!std::isnan(quietRef_) && (int)quietHere_.size() >= QUIET_READINGS &&
                avg(quietHere_, QUIET_READINGS) > (double)(quietRef_ + QUIET_WORSE_DB)) return endWalk(nowMs, i);
        if (nowMs - tryStartMs_ < SYNC_WAIT_MS) return NO_CHANGE;
        if (i > 0 && nowMs - tunedAtMs_ < SYNC_WALK_END_MS && recentMaxOr(-99.0f) > WALK_MIN_PEAK_DBFS) {
            tryTo_ = stepBelow(i, SYNC_DROP_TENTHS);
            tryStartMs_ = nowMs;
            return change(nowMs, i, tryTo_, false, CAUSE_SYNC_WALK);
        }
        return endWalk(nowMs, i);
    }

    // Rule 3 on AM (build 43): one step of the BER try is running (see the top).
    //  - BER_TRY_READINGS readings here (after the skipped one), clearly better than before the
    //    walk: keep this gain. It is a tested one now, and rule 2's ceiling: on AM that is never
    //    lifted, so the watchdog doesn't climb back into the overload on this tune.
    //  - Not better: one step further down while there are steps left in this walk, else back.
    //  - No readings for BER_TRY_TIMEOUT_MS (the sync was lost down here): back.
    int judgeBerTry(int64_t nowMs, int i) {
        if ((int)berHere_.size() >= BER_TRY_READINGS) {
            const float here = (float)avg(berHere_, BER_TRY_READINGS);
            if (here <= berBase_ * BER_KEEP_RATIO || here <= berBase_ - BER_KEEP_POINTS) {
                kept_++;
                const int from = berWalkFrom_;
                endTry();
                record(nowMs, from, i);             // counted as one change: from where the walk began to here
                gainTrusted_ = true;
                sweepTop_ = i;
                nextBerTryMs_ = nowMs + BER_TRY_AGAIN_MS;
                return NO_CHANGE;                   // (berHere = this gain's readings: the next "before")
            }
            if (berSteps_ < BER_MAX_STEPS && i > 0) {
                berSteps_++;
                tryTo_ = stepBelow(i, BER_DROP_TENTHS);
                tryStartMs_ = nowMs;
                return change(nowMs, i, tryTo_, false, CAUSE_TRY);
            }
            return berTryFailed(nowMs, i);
        }
        if (nowMs - tryStartMs_ > BER_TRY_TIMEOUT_MS) return berTryFailed(nowMs, i);
        return NO_CHANGE;
    }

    // Rule 3 on AM (build 43): no step was better - back to where the walk began, and no new one for a while.
    int berTryFailed(int64_t nowMs, int i) {
        const int back = berWalkFrom_;
        endTry();
        nextBerTryMs_ = nowMs + BER_FAIL_WAIT_MS;
        return change(nowMs, i, back, false, CAUSE_BACK);
    }

    // Rule 4: the walk found nothing - back to where it began (the tune's gain, untouched).
    int endWalk(int64_t nowMs, int i) {
        const int back = walkFrom_;
        endTry();
        return change(nowMs, i, back, false, CAUSE_BACK);
    }

    // Build 41: an early try down (see the top) did not help - back to step [from]. No more
    // early tries on this station; the usual tries go on as if this one had not happened
    // (the same direction and waits), only not sooner than TRY_AGAIN_MS from now.
    int earlyFailed(int64_t nowMs, int i, int from) {
        earlyOn_ = false;
        nextTryMs_ = std::max(nextTryMs_, nowMs + TRY_AGAIN_MS);
        endTry();
        return change(nowMs, i, from, false, CAUSE_BACK);
    }

    // Not blocked by an overload (rule 1) or a worse MER (rule 3) right now?
    bool mayGoUpTo(int index, int64_t nowMs) const {
        const bool blocked = blockedIndex_ >= 0 && blockedIndex_ <= index && nowMs < blockedUntilMs_;
        const bool capped = ceilingIndex_ >= 0 && ceilingIndex_ <= index && nowMs < ceilingUntilMs_;
        return !blocked && !capped;
    }

    // Build 39, rule 2 only: after a quality sweep, not above the highest tested step -
    // unless HD has been out of sync for SWEEP_LIFT_MS (then the peak is all we have).
    // Build 42: on AM (am) never - there the peak is no guide to more gain at all (see the top).
    bool sweepAllows(int index, int64_t nowMs, bool am) const {
        return sweepTop_ < 0 || index <= sweepTop_ || (!am && nowMs - lastLockedMs_ >= SWEEP_LIFT_MS);
    }

    void setCeiling(int index, int64_t nowMs) {
        ceilingIndex_ = index;
        ceilingUntilMs_ = nowMs + CEILING_MS;
    }

    void endTry() {
        tryFrom_ = -1;
        tryTo_ = -1;
        tryEarly_ = false;
        trySync_ = false;
        tryBer_ = false;                    // build 43
    }

    // dB from step [i] to the next one up (e.g. 3.7 -> 7.7 dB = 4.0). (Kotlin: Int / Float.)
    float rise(int i) const { return (float)(steps_[(size_t)i + 1] - steps_[(size_t)i]) / 10.0f; }

    // Build 41: the highest step at least [dropTenths] below step [i] (e.g. 40.2 dB, 6 dB ->
    // 33.8 on a V4), or step 0 if there is none that far down. Always at least one step down.
    int stepBelow(int i, int dropTenths) const {
        int k = i - 1;
        while (k > 0 && steps_[(size_t)i] - steps_[(size_t)k] < dropTenths) k--;
        return k;
    }

    // Counts a change that stayed, for the details screen.
    void record(int64_t nowMs, int from, int to) {
        if (to < from) downs_++; else ups_++;
        lastFrom_ = steps_[(size_t)from];
        lastTo_ = steps_[(size_t)to];
        lastAtMs_ = nowMs;
        stableSinceMs_ = nowMs;
    }

    // Switches from step [from] to step [to] and returns the new gain.
    // [stays] = a real change (counted), false = the start or end of a try.
    // [cause] = why, in plain words for the recording's gain log (CAUSE_..., lastCause()).
    int change(int64_t nowMs, int from, int to, bool stays, int cause) {
        if (stays) record(nowMs, from, to);
        lastCause_ = cause;
        settle_ = SETTLE_TICKS;
        recent_.clear();
        merHere_.clear();                   // MER readings belong to one gain
        quietHere_.clear();                 // (and quieting readings - rule 4)
        loudHere_.clear();                  // (and rule 1's loud seconds)
        berHere_.clear();                   // (and BER readings - build 43, AM)
        skipMer_ = 1;                       // the reading in progress is half old, half new
        skipBer_ = 1;                       // (the same for BER)
        return steps_[(size_t)to];
    }

    // The index of the step closest to [gainTenths].
    int nearestIndex(int gainTenths) const {
        int best = 0;
        for (int k = 0; k < (int)steps_.size(); k++) {
            if (std::abs(steps_[(size_t)k] - gainTenths) < std::abs(steps_[(size_t)best] - gainTenths)) best = k;
        }
        return best;
    }

    int lastIndex() const { return (int)steps_.size() - 1; }

    // Kotlin's (recent.maxOrNull() ?: or)
    float recentMaxOr(float orElse) const {
        bool found = false;
        const float m = maxOrNull(recent_, &found);
        return found ? m : orElse;
    }

    // Kotlin's takeLast(n).all { ... }
    template <typename F>
    static bool lastAll(const std::vector<float> &v, int n, F test) {
        const size_t count = (size_t)n > v.size() ? v.size() : (size_t)n;
        for (size_t k = v.size() - count; k < v.size(); k++) if (!test(v[k])) return false;
        return true;
    }

    std::vector<int> steps_;
    int lastCause_ = 0;                     // why the last change (CAUSE_...; the gain log only)

    int downs_ = 0;
    int ups_ = 0;
    int lastFrom_ = -1;
    int lastTo_ = -1;
    int64_t lastAtMs_ = 0;
    int tries_ = 0;
    int kept_ = 0;

    int64_t stableSinceMs_ = 0;             // last change that stayed, or restart
    int settle_ = 0;                        // peak readings still to ignore
    std::deque<float> recent_;              // the last few peaks (rules 2 and 3)
    int blockedIndex_ = -1;                 // rule 1: no going up to this step or higher ...
    int64_t blockedUntilMs_ = 0;            // ... until then

    // Rule 3
    int lastMerCount_ = -1;                 // native's MER counter at the last tick (-1 = not seen yet)
    int skipMer_ = 0;                       // MER readings still to ignore
    std::vector<float> merHere_;            // MER readings at the current gain
    int tryFrom_ = -1;                      // trying: the step we came from (-1 = not trying) ...
    int tryTo_ = -1;                        // ... and the step we're trying
    float tryBase_ = 0.0f;                  // the MER before the try
    int64_t tryStartMs_ = 0;
    int64_t nextTryMs_ = 0;
    int64_t failWaitMs_ = TRY_FAIL_WAIT_MS;
    bool preferUp_ = true;                  // which way to try next
    int ceilingIndex_ = -1;                 // a step that was worse: stay below it ...
    int64_t ceilingUntilMs_ = 0;            // ... until then
    bool checkPending_ = false;             // rule 2 went up; a MER try down should check it first

    // Build 39 (see the top)
    bool gainTrusted_ = false;
    bool first_ = true;                     // the first reading after restart() is still to come
    int sweepTop_ = -1;                     // after a quality sweep: the highest tested step; rule 2 stays at or below it (-1 = no sweep)
    int64_t lastLockedMs_ = 0;              // when HD was last in sync (or the restart)

    // Build 41 (see the top)
    bool earlyOn_ = true;                   // early tries down still allowed on this station (none has failed)
    bool tryEarly_ = false;                 // the try running now is an early one
    // Build 41, later (see the top)
    float lastPeak_ = -99.0f;               // rule 1: the second before this one (any gain)
    int64_t tunedAtMs_ = 0;                 // rule 4: the restart (the tune)
    bool everLocked_ = false;               // rule 4: the HD has been in sync since the tune
    bool syncWalkOn_ = true;                // rule 4: the walk may still run on this station
    bool trySync_ = false;                  // rule 4: the "try" running now is a step of the walk
    int walkFrom_ = -1;                     // rule 4: where the walk started (back there if no step syncs)
    std::vector<float> quietHere_;          // rule 4: analog quieting readings at the current gain
    std::deque<bool> loudHere_;             // rule 1, FM: the last seconds at this gain - louder than OVERLOAD_DBFS?
    float quietRef_ = std::numeric_limits<float>::quiet_NaN();   // rule 4: the quieting before the walk (NaN = not known: no check)
    // Build 43, AM (see the top)
    bool amHd_ = false;                     // rule 4 on AM: this tune's gain was chosen by its HD figure
    int lastBerCount_ = -1;                 // native's BER counter at the last tick (-1 = not seen yet)
    int skipBer_ = 0;                       // BER readings still to ignore (the one half old gain, half new)
    std::vector<float> berHere_;            // BER readings at the current gain (0..1)
    bool tryBer_ = false;                   // the try running now is a step of the BER try (rule 3, AM)
    float berBase_ = 0.0f;                  // ... the BER before the walk began
    int berWalkFrom_ = -1;                  // ... the step it began on (back there if no step is better)
    int berSteps_ = 0;                      // ... steps taken so far
    int64_t nextBerTryMs_ = 0;              // no BER try before this
};

}  // namespace gainkeeper
