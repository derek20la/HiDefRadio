// blend.hpp - the analog <-> HD blend for the "HD Radio: Auto" setting.
//
// What a car radio does: play the analog FM at once, and switch to the HD audio
// when it's there and good - without a skip, because the station delays its
// analog by the same ~2.5 s the HD decoder needs (the "diversity delay").
// nrsc5 is faster than a car radio, so here the HD audio comes out ~2.5 s
// BEFORE the matching analog audio (the exact figure and the loudness
// difference are measured by aligner.hpp - they differ per station:
// KRTH 2485 ms, KLOS 2432 ms and +4.2 dB).
//
// THE TRICK THIS FILE IS BUILT ON - a radio that can see the future:
//
//     time line ->              now (what you hear)
//     analog  ......................|............
//     HD      .........|.......................XXXX......   (XXXX = a dropout)
//                      |<- 2.5 s ->|
//                 same sound as "now"         ^ known 2.5 s before it would be heard
//
// Because the HD audio for any moment arrives ~2.5 s before the analog audio of that
// moment, we always hold 2.5 s of HD audio "from the future". A car radio only learns
// about a dropout when it happens and must cover it in a hurry; here every dropout is
// seen coming, so the blend fades to the analog BEFORE the gap, smoothly, and the
// listener never hears the gap at all.
//
// So this class keeps
//   - the analog audio (from fmdemod via engine.cpp, stereo) in a ring, indexed
//     by analog frame number since the tune (frame n = IQ time n * 33.75), and
//   - the HD1 audio (stereo, from nrsc5) in a bigger ring, indexed by the
//     aligner's time line (the same frame numbers, see Aligner::pushHd),
//     with one flag per frame: good, or "bad" (a 2,048-frame piece that is all
//     zero = a dropout, a damaged packet or a sync loss - nrsc5 fills those
//     with silence) or not received (yet).
// The play position `play_` walks along the ANALOG time line. The HD frame
// that carries the same sound is play_ - offset (offset = the aligner's
// offsetFrames, > 0 = HD ahead). Because the HD is ~2.5 s ahead, we can look
// AHEAD in the HD: a dropout is known 2.5 s before it would be heard, so the
// blend fades to analog before the gap and comes back once the next 2 s of HD
// are clean. Output = (1 - g) * analog * gainMatch + g * HD (per channel), where g ramps
// with a raised cosine over FADE_FRAMES (0.5 s, approved by ear on the first blends; a
// raised cosine - half a cosine wave from 0 to 1 - starts and ends gently, so the fade has
// no corner you could hear) and
// gainMatch brings the analog to the HD's loudness (so the HD sounds exactly
// as it does in "Digital only").
//
// States: ANALOG -> TO_HD -> HD -> TO_ANALOG -> ANALOG. A fade can reverse
// half-way (the ramp position just runs the other way).
//
// "Unaligned" HD: if the aligner never finds a match (the HD on this frequency
// is another station's - see Radio World, "An unintended consequence of digital
// radio" - or the station processes its HD so differently that the two don't
// correlate), the "unmatched HD" setting decides: play the HD anyway (offset chosen
// so the HD plays ~0.3 s behind live, like Digital only: a one-time jump of
// ~2.5 s) or stay on the analog.
//
// "The HD plays alone": two stations can share a frequency (KDSC's HD and the
// analog of XETRA-FM, "91X", on 91.1 west of LA, 2026-10-09). Then the analog is
// NOT this HD's programme, and falling back on it in every dropout swaps between two
// stations - five times a minute that evening. stationid.hpp works out when that is the
// case (setAnalogForeign), and while it is, the HD is treated like an HD2 sub-channel,
// which has no analog either:
//   - the HD comes in once it has been good for 2 s (a normal 0.5 s crossfade from the
//     other station, which is what was playing), unaligned, 0.6 s behind live;
//   - a dropout ahead -> the HD fades out to SILENCE (fast: the look-ahead is only 0.2 s);
//     the HD back -> the HD again at once. No waiting times in this mode;
//   - safety net: 10 s of silence -> the other station's analog is given back (someone who
//     drives out of the HD's range must not sit in silence for ever), and the HD returns
//     only after it has been good for 5 s;
//   - with the setting "stay on analog" the HD is never put on;
//   - the contest over -> a fade back to the analog and the ordinary, aligned blend.
// The silence is made by a second gain on the analog leg (aGain_, 1 = heard, 0 = muted)
// that is only applied when it is not 1 - so on every ordinary station the samples come
// out exactly as before.
//
// THE AM HOLD (build 43): AM holds onto the HD. Everything above was tuned on FM, where a
// dropout is usually the start of a bad patch (a hill, an underpass, multipath while driving):
// fade to the analog, wait (0 / 3 / 8 / 15 s, longer each time it happens again soon), and
// come back only when 2 s of clean HD lie ahead. AM HD fails differently. On XEKAM 950 and
// KBRT 740 at a test site and a test site (recordings of 11-28 ... 11-30) the HD is
// good - BER ~5 % - but loses a single audio frame (2,048 samples = 92.9 ms; now and then two
// or three: 139-278 ms) 10-25 times a minute, often in pairs 0.3-0.9 s apart, with clean HD
// on both sides. With the FM rules each of those cost a 0.5 s fade to the analog plus the
// wait, so Auto spent long stretches (up to 15.7 s) on AM's 5 kHz mono analog for a 0.09 s
// hole: on the HD only 74 % of the time after it first came in (34 files; worst 26.5 %).
// And on AM the analog is a big step down - you hear every one of those trips.
// So on AM (setAmHold, engine.cpp sets it on every AM tune) a SHORT gap gets a "quick dip":
//
//     HD      ======================XX=================   (XX = 0.09 s lost; 0.5 s+ clean after)
//     heard   HD HD HD HD HD HD HD \__/ HD HD HD HD HD     a 50 ms fade down to the aligned,
//                                  ^dip                    level-matched analog, and straight back
//
//   - It is seen coming (the look-ahead, above), but the blend STAYS on the HD until the gap is
//     close: the dip starts when the gap is within 50 ms (the fade) + 10 ms + the length of the
//     current read, so the fade is down before the gap however big a buffer the audio player
//     asks for. The 50 ms fades are raised cosines, like the 0.5 s ones, just 10x as fast.
//   - "Short" = at most 0.3 s, and followed by at least 0.5 s of clean HD.
//   - Gaps close together share ONE dip (merging): another short gap with less than 0.5 s of
//     good HD before it joins the dip, up to 1 s in all. (Two dips 0.4 s apart sound busier
//     than one a little longer - and that pattern is common: 950 at 16:33 on 11-28 had 25 gaps
//     in under a minute.)
//   - Back up once the next 0.5 s of HD are clean.
//   - A dip is not a "return" to the analog: no wait after it, the escalating wait doesn't
//     count it, and the "HD held for 10 s" counter carries on. At least 0.5 s of HD between
//     two dips. Not back on the HD within 1.3 s -> the gap was not short after all: it becomes an
//     ordinary fallback (counted in "to analog", the wait starts - as if it had been one all along).
//   - Dips are counted (Status::dips): the signal details say "quick dips 7x".
// AM also gets its own, shorter waits after an ordinary fallback - 0 / 1 / 3 / 6 s, and 1 s of
// clean HD ahead to come back (FM: 0 / 3 / 8 / 15 s and 2 s). The analog is what costs on AM, and
// AM's long gaps (a car passing, a sync loss) are over quickly.
// Result on the 34 AM recordings, Auto, time on the HD after it first came in: 73.9 % -> 93.4 %
// (worst file 26.5 % -> 43.2 %); the longest stretch of analog went from 9-16 s to usually under
// 1 s. The dips are what matters: dips alone 90.2 %, AM's waits alone 77.2 %. Stations whose HD
// is unusable anyway (BER 10-12 %: three of the files) stay on the analog, as before.
// FM is not touched by any of this: there a lost frame comes with a bad patch, and the FM analog
// (stereo, 15 kHz) is a far smaller step down from the HD.
//
// A STATION WITH A SHORT DELAY (build 43): the blend fades to the HD only when the next 2 s
// (CLEAN_FRAMES) of HD are clean - so 2 s of HD must lie ahead of the play point at all. On a
// normal FM station that is 0.3 s (we play 0.3 s behind live) + the station's analog delay
// (~2.5 s) = ~2.8 s. 104.5 XHLTN (MX, heard at a test site 11-29) delays its analog
// by only 1.53 s: 1.8 s ahead, less than the 2 s asked for, so Auto could NEVER go to its HD
// (the aligner was happy, the HD clean). Now, when a station's delay leaves less than 2.1 s
// ahead, the blend asks for what there is minus 0.1 s - at least 1 s (cleanNeed()). Every normal
// station has 2.1 s or more and is untouched. (XHLTN in Auto: never on the HD -> 99 % of the time.)
//
// Threads: pushAnalog/pushHd on the streaming thread, read() on the audio
// thread, status()/reset() from wherever. One mutex (m_), a LEAF lock: it is
// taken while engine.cpp holds g_statusMutex (pushHd) - never the other way.
// Plain C++17, no dependencies except aligner.hpp's Status struct.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdlib>       // std::llabs
#include <vector>
#include <string>
#include <algorithm>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include "aligner.hpp"

namespace blend {

static const int RATE = 44100;
static const size_t ANALOG_RING = (size_t)RATE * 8;       // 8 s of analog (stereo frames; FM: only ~0.3 s is ever waiting, AM ~3 s)
static const size_t HD_RING = (size_t)RATE * 6;           // 6 s of stereo: holds the ~2.5 s delay + look-ahead
static const long long FADE_FRAMES = RATE / 2;            // 0.5 s crossfade (raised cosine)
static const long long GUARD_FRAMES = RATE * 3 / 20;      // the fade must END this long (0.15 s) before a bad frame
static const long long CLEAN_FRAMES = RATE * 2;           // HD must be good this far ahead before we fade to it
static const long long RESTART_LATENCY = RATE * 3 / 10;   // play 0.3 s behind the newest analog after a (re)start (FM; see setRestartLatency)
static const long long FALL_BEHIND = RATE * 36 / 10;      // the reader this far behind its usual place (3.6 s: it was paused?) skips forward
static const long long UNALIGNED_LATENCY = RATE * 3 / 10; // unaligned HD plays this far behind live (like Digital only)
// The silent re-base (2026-12-20, 104.5 XHLTN: a station whose HD-to-analog delay creeps ~10 ms a minute
// and snaps back once a minute; before this, every move was a "re-aligning" fade out and back in).
// FM only. Fully on aligned HD, a new alignment moves the play point and the offset by the same amount:
// the HD read point (play_ - offset_) - what is heard - continues sample for sample, and only the muted
// analog read point moves. The output's lag behind live changes by the step (a few ms).
//   - A move bigger than REBASE_MAX is not a drift: today's fade, as before.
//   - Backwards (the analog read point goes back) needs the analog still in the ring: REBASE_MARGIN
//     from its oldest end and from the FALL_BEHIND point.
//   - Forwards needs analog that has ARRIVED: the audio player takes the analog as soon as it is there
//     (the 0.3 s FM latency sits in the device's buffer, not in our ring), so a forward move waits for a
//     read with enough analog ready (REBASE_MIN_READY left over) - one push of the IQ is ~90 ms. If it
//     can't happen within REBASE_WAIT of play, today's fade instead.
static const long long REBASE_MAX = RATE / 10;            // 100 ms
static const long long REBASE_MARGIN = RATE / 4;          // 0.25 s from the back end of the analog ring
static const long long REBASE_MIN_READY = 64;             // frames still ready after a forward move
static const long long REBASE_WAIT = RATE;                // 1 s
// A forward move makes the reader skip analog it would have played, so it reaches the newest analog that
// much sooner and waits: the device's buffer gives it up. Backward moves pay it back (104.5's snap-back,
// once a minute). REBASE_DRAIN_MAX = the most the silent re-bases may have taken in all (net); a forward
// move beyond it fades instead (a fade jumps the HD read point and costs the device buffer nothing).
static const long long REBASE_DRAIN_MAX = RATE / 10;      // 100 ms
// The early first blend (2026-12-20, FM only): before the aligner says "ok", its close pair (two strong
// results within 2.9 ms, aligner.hpp Status::closePair) is enough to fade to the HD - if the HD has been
// clean for EARLY_BEHIND behind the read point as well as the usual 2 s ahead (4.5 s in all; straight
// ahead there is only ~2.5 s of HD on FM).
static const long long EARLY_BEHIND = RATE * 5 / 2;       // 2.5 s
static const long long UNALIGNED_CLEAN = RATE / 5;        // ... so only this much look-ahead exists then
static const long long NOMATCH_FRAMES = RATE * 20;        // "no match" counts from this long after tuning
static const long long HD_HELD_RESET = RATE * 10;         // HD held this long = the flapping counter starts over
static const int OFFSET_TOLERANCE = 3;                    // the aligner's median may wobble this much (frames) - FM
static const int OFFSET_TOLERANCE_AM = 200;               // ... AM (envelope alignment, aligner.hpp): 4.5 ms
static const float GAIN_SLEW_DB_PER_S = 2.0f;             // how fast the analog level follows the measured match
static const float MAX_MATCH_DB = 12.0f;                  // never scale the analog by more than this either way
// After a fade back to analog, wait this long before trying HD again - longer
// each time it happens again soon (a signal on the edge would otherwise flap).
// (Tuned on 20 recordings with the antenna moved every ~10 s, 2026-09-28: 5/15/30 s and a
//  60 s reset kept the analog playing far longer than the dropouts themselves.)
static const long long DWELL_FRAMES[] = { 0, RATE * 3, RATE * 8, RATE * 15 };
// The AM hold (build 43; see the top of the file). The numbers come from the harness runs on the
// a test site / a test site recordings of 11-28 ... 11-30 (34 AM files with HD):
static const long long DIP_FADE_FRAMES = RATE / 20;       // a quick dip fades in 50 ms each way (raised cosine) ...
static const long long DIP_STEP = FADE_FRAMES / DIP_FADE_FRAMES;   // ... = the 0.5 s ramp run 10 steps at a time
static const long long DIP_MAX_GAP = RATE * 3 / 10;       // a gap of at most 0.3 s is "short" (AM loses 0.09-0.28 s) ...
static const long long DIP_CLEAN_AFTER = RATE / 2;        // ... when 0.5 s of clean HD follows it. Also: back up on the
                                                          //   HD once 0.5 s ahead is clean, and a gap with less good HD
                                                          //   than this before it joins the dip before it (merging)
static const long long DIP_MAX_SPAN = RATE;               // one dip covers at most 1 s, merged gaps and all
static const long long DIP_SPACING = RATE / 2;            // at least 0.5 s of HD between two dips
static const long long DIP_LEAD = DIP_FADE_FRAMES + RATE / 100;   // start the dip when the gap is this close (60 ms)
                                                          //   + the length of the read being made (decide's `reading`)
static const long long DIP_GIVE_UP = RATE * 13 / 10;      // not back on the HD 1.3 s after the dip began -> an ordinary
                                                          //   fallback (the longest dip, 1 s, plus its fades and a margin)
// AM's own waits after an ordinary fallback (FM: DWELL_FRAMES, CLEAN_FRAMES), and the clean HD
// ahead it asks for to come back.
static const long long DWELL_FRAMES_AM[] = { 0, RATE * 1, RATE * 3, RATE * 6 };
static const long long CLEAN_FRAMES_AM = RATE;            // 1 s
// A station with a short delay (build 43, 104.5 XHLTN; see the top of the file and cleanNeed()):
static const long long SHORT_AHEAD_SPARE = RATE / 10;     // ask for what lies ahead minus 0.1 s ...
static const long long SHORT_AHEAD_MIN = RATE;            // ... but never for less than 1 s
// "The HD plays alone" (see the top of the file):
static const long long ALONE_FIRST_GOOD = RATE * 2;       // the HD must have been good this long before it comes in
static const long long ALONE_NET_FRAMES = RATE * 65;      // this much silence -> the other station's analog is given back
                                                          // (1.5.2: only a backstop; it was 10 s. After 60 s without
                                                          // usable HD mismatch.hpp ends this mode altogether)
static const long long ALONE_NET_GOOD = RATE * 5;         // ... and the HD must then be good this long to return
static const long long ALONE_LATENCY = RATE * 6 / 10;      // the HD alone plays this far behind live. More than the 0.3 s
                                                          // of UNALIGNED_LATENCY: nrsc5 hands its audio over in steps
                                                          // of ~0.09 s, and with only 0.1 s to spare a late step looked
                                                          // like a dropout (seen in the harness: one false fade). There
                                                          // is nothing to keep in time with here, so the room is free.
static const long long ALONE_FAST = 4;                    // fade to / from silence 4x as fast as a crossfade: 0.125 s
                                                          // (0.125 s + one decision every 0.05 s < the 0.2 s look-ahead)

enum State { ANALOG = 0, TO_HD = 1, HD = 2, TO_ANALOG = 3 };

// "Is the HD the same station as the analog?" (setSameStation)
enum SameStation { SAME_UNKNOWN = 0, SAME_YES = 1, SAME_NO = 2 };

struct Status {
    State state = ANALOG;
    bool aligned = false;         // HD (when playing) is time-aligned with the analog
    bool mismatch = false;        // the aligner says the HD1 and the analog don't match (another station?)
    int toHd = 0, toAnalog = 0;   // fades started, since the tune
    int dips = 0;                 // build 43: quick dips over short HD gaps (AM), since the tune
    int rebases = 0;              // 2026-12-20: silent re-bases (FM, a new alignment taken while on HD), since the tune
    long long hdFrames = 0;      // frames played from the HD (blended) since the tune
    long long hdSince = 0;        // frames since the current HD stretch began (0 when not on HD)
    float matchDb = 0;            // the analog level correction in use (dB, negative = turned down)
    std::string reason;           // why the last fade happened (for the details)
    // The analog on this frequency is another station's (setAnalogForeign)
    bool alone = false;           // ... and the HD stands alone: it plays, or the silence waits for it
    bool silent = false;          // ... the silence is waiting right now
    long long silentFrames = 0;   // ... for this long
    int silences = 0;             // fades to silence, since the tune
};

class Blender {
public:
    Blender() { reset(); }

    // A new tune: everything starts over. (Not while read() may be running with
    // stale indices - engine.cpp stops the audio player before it retunes.)
    void reset() {
        std::lock_guard<std::mutex> lock(m_);
        analog_.assign(ANALOG_RING * 2, 0);
        hd_.assign(HD_RING * 2, 0);
        hdGood_.assign(HD_RING, 0);
        aWritten_ = 0; hdFrontier_ = 0; hdOldest_ = 0;
        play_ = 0; restart_ = true; fromProgram_ = false; unpinned_ = hd1Tapped_ = false;
        hdSign_ = 1.0f;
        state_ = ANALOG; ramp_ = 0; offset_ = 0; aligned_ = false;
        returns_ = 0; dwellUntil_ = 0; hdStreak_ = 0;
        matchDb_ = 0; matchTargetDb_ = 0;
        alone_ = false; heardAnalog_ = true; aGain_ = 1.0f; rampStep_ = 1;     // "the HD plays alone" 
        hdGoodRun_ = 0; silentFrames_ = 0; needGood_ = ALONE_FIRST_GOOD;
        dip_ = false; sinceDip_ = DIP_SPACING; dipStart_ = 0;   // the AM hold (build 43): the first dip may come at once
        rebaseRefused_ = false; rebaseWaiting_ = false; rebaseSince_ = 0; rebaseNet_ = 0;
        st_ = Status();
    }

    // The "unmatched HD" setting: play the HD even when it doesn't match the analog.
    void setUnmatchedPlaysHd(bool yes) {
        std::lock_guard<std::mutex> lock(m_);
        if (foreign_ && yes != unmatchedPlaysHd_) pin(!yes);         // 1.5.2: the setting changed: it decides again
        unmatchedPlaysHd_ = yes;
    }

    // Is the HD the same station as the analog? Judged by engine.cpp (stationid.hpp) from the
    // analog's RDS PI code and the HD's call sign: SAME_UNKNOWN / SAME_YES / SAME_NO. Only matters
    // when the aligner finds NO match: SAME_YES = it's this station's HD, just processed so
    // differently that the audio doesn't correlate (KKLQ) -> play it whatever the setting
    // says; otherwise the "unmatched HD" setting decides, as before. A match always wins
    // (a PI can be out of date). Not cleared by reset() - engine.cpp sets it on every tune.
    void setSameStation(int verdict) {
        std::lock_guard<std::mutex> lock(m_);
        sameStation_ = verdict;
    }

    // The analog on this frequency is ANOTHER station's than the HD (judged by
    // stationid.hpp from the RDS codes and the audio) - see "the HD plays alone" at the top.
    // Not cleared by reset() - engine.cpp sets it on every tune, like setSameStation.
    void setAnalogForeign(bool yes) {
        std::lock_guard<std::mutex> lock(m_);
        // 1.5.2: with "stay on the analog" the analog starts out selected; HD1 can still be tapped.
        if (yes != foreign_) { pinned_ = yes && !unmatchedPlaysHd_; unpinned_ = hd1Tapped_ = false; }
        foreign_ = yes;
    }

    // 1.5.2, the analog's own button: play the other station's analog (true), or the HD again (false:
    // HD1 was tapped). Exists only while the analog is another station's; returns false when it isn't.
    bool setAnalogPinned(bool yes) {
        std::lock_guard<std::mutex> lock(m_);
        if (!foreign_) return false;
        pin(yes);
        return true;
    }
    bool analogPinned() const {
        std::lock_guard<std::mutex> lock(m_);
        return pinned_;
    }

    // 1.5.2: is usable HD1 audio arriving - a second of it without a hole, and up to now?
    bool hdGoodNow() const {
        std::lock_guard<std::mutex> lock(m_);
        return hdGoodRun_ >= RATE && hdFrontier_ >= aWritten_ - RATE;
    }

    // How far behind the newest analog the blend plays after a (re)start. FM: 0.3 s
    // (RESTART_LATENCY, the default) - the HD runs ~2.5 s ahead of the analog there, so the
    // 2 s look-ahead costs no latency. AM (1.1): nrsc5's AM audio comes out IN STEP with the
    // station's analog (measured on KMZT 1260: 0 +- 0.1 s - the station's analog delay happens
    // to equal nrsc5's AM decoding latency), so the only way to see a dropout 2 s ahead is to
    // play the analog ~3 s behind live. Analog only is not affected (it plays from its own
    // ring, live). Not cleared by reset() - engine.cpp sets it on every tune.
    void setRestartLatency(long long frames) {
        std::lock_guard<std::mutex> lock(m_);
        latency_ = std::max(0LL, std::min((long long)ANALOG_RING - RATE, frames));
        // The reader always keeps this much back (0 on FM, as ever): right after a tune the ring
        // is empty, so without it the reader would simply play everything as it arrives and the
        // latency would be one block, not 3 s.
        holdBack_ = std::max(0LL, latency_ - RESTART_LATENCY);
    }
    // Build 43: the AM hold (see the top of the file) - quick dips over short HD gaps, and AM's
    // own shorter waits after a real dropout. engine.cpp turns it on for every AM tune and off
    // for FM (the harness can switch it off to compare: AMHOLD=off). Off = everything exactly as
    // in build 42. Not cleared by reset() - engine.cpp sets it on every tune.
    void setAmHold(bool on) {
        std::lock_guard<std::mutex> lock(m_);
        amHold_ = on;
    }
    // AM or FM (2026-12-20): the silent re-base is FM only. Not the AM hold above - that is an option.
    // Not cleared by reset() - engine.cpp sets it on every tune.
    void setAm(bool on) {
        std::lock_guard<std::mutex> lock(m_);
        am_ = on;
    }
    // How far the aligner's figure may move before the blend re-aligns (fade out, new offset,
    // fade in): 3 frames on FM, where the alignment is good to a fraction of a frame; 100 on
    // AM, where it is an envelope alignment good to a millisecond or two (aligner.hpp).
    // Not cleared by reset() - engine.cpp sets it on every tune.
    void setOffsetTolerance(int frames) {
        std::lock_guard<std::mutex> lock(m_);
        tolerance_ = std::max(0, frames);
    }

    // Streaming thread: analog audio as it comes out of the demodulator (stereo,
    // interleaved L R, `frames` frames; already scaled and clamped to -1..1 - the
    // aligner gets the same audio as mono).
    void pushAnalog(const float *stereo, size_t frames) {
        {
            std::lock_guard<std::mutex> lock(m_);
            for (size_t i = 0; i < frames; i++) {
                size_t slot = (size_t)(aWritten_ % (long long)ANALOG_RING);
                analog_[slot * 2] = (int16_t)(stereo[2 * i] * 32767.0f);
                analog_[slot * 2 + 1] = (int16_t)(stereo[2 * i + 1] * 32767.0f);
                aWritten_++;
            }
        }
        cv_.notify_one();
    }

    // Streaming thread: one HD1 audio piece from nrsc5 (16-bit stereo interleaved,
    // `count` values), placed at frame `index` of the aligner's time line.
    void pushHd(const int16_t *stereo, size_t count, long long index) {
        std::lock_guard<std::mutex> lock(m_);
        size_t frames = count / 2;
        if (index < hdFrontier_) return;                 // never goes backwards (the aligner's anchor rule)
        // A gap (first audio, or a new run after a sync loss): those frames were never received.
        for (long long f = std::max(hdFrontier_, index - (long long)HD_RING); f < index; f++)
            hdGood_[(size_t)(f % (long long)HD_RING)] = 0;
        if (index > hdFrontier_) hdGoodRun_ = 0;          // a gap ends the run of good HD
        // A piece that is all zero is one nrsc5 filled in for a missing or damaged
        // packet (or a sync loss): a dropout, not music.
        bool silent = true;
        for (size_t i = 0; i < count; i++) if (stereo[i] != 0) { silent = false; break; }
        for (size_t i = 0; i < frames; i++) {
            size_t slot = (size_t)((index + (long long)i) % (long long)HD_RING);
            hd_[slot * 2] = stereo[2 * i];
            hd_[slot * 2 + 1] = stereo[2 * i + 1];
            hdGood_[slot] = silent ? 0 : 1;
        }
        hdFrontier_ = index + (long long)frames;
        hdOldest_ = std::max(hdOldest_, hdFrontier_ - (long long)HD_RING);
        hdGoodRun_ = silent ? 0 : hdGoodRun_ + (long long)frames;   // how long the HD has been good without a break
    }

    // The demodulator was switched on while the stream was already running
    // (Digital only -> Auto): the analog time line must stay in step with the
    // IQ time line, so jump the analog frame counter forward to `frame`.
    void skipAnalogTo(long long frame) {
        std::lock_guard<std::mutex> lock(m_);
        if (frame <= aWritten_) return;
        // The frames in between were never received: silence, not what the ring still held
        // from a lap ago. (Found in build 18's bit-for-bit check: until then the first 0.3 s
        // after Digital only -> Auto came out of the ring as it stood - analog audio from 4 s
        // earlier, or from the Analog-only period before - which is why that run's audio
        // changed when the ring grew to 8 s. The only FM audio build 18 changes.)
        for (long long f = std::max(aWritten_, frame - (long long)ANALOG_RING); f < frame; f++) {
            size_t slot = (size_t)(f % (long long)ANALOG_RING);
            analog_[slot * 2] = 0; analog_[slot * 2 + 1] = 0;
        }
        aWritten_ = frame; restart_ = true; fromProgram_ = false;
    }

    // The next read() starts afresh near the newest analog (after a program
    // switch back to HD1, or a change of the audio-source setting).
    // fromProgram (1.5.2) = the listener was on another HD program: while the analog is another
    // station's, HD1 then starts from silence and not from that station.
    void restart(bool fromProgram = false) {
        std::lock_guard<std::mutex> lock(m_);
        restart_ = true; fromProgram_ = fromProgram;
    }

    // Analog frames ready to play (for the audio player's pre-buffer).
    size_t available() const {
        std::lock_guard<std::mutex> lock(m_);
        long long p = restart_ ? std::max(0LL, aWritten_ - latency_) : play_;
        return (size_t)std::max(0LL, aWritten_ - holdBack_ - p);
    }

    // Audio thread: up to `frames` stereo frames into `out` (interleaved). Waits up
    // to timeoutMs for analog audio if there is none. `al` = the aligner's status
    // right now (fetched by the caller BEFORE calling, so this lock stays a leaf).
    // Returns the number of frames written (0 = nothing arrived in time).
    size_t read(int16_t *out, size_t frames, int timeoutMs, const align::Status &al) {
        std::unique_lock<std::mutex> lock(m_);
        if (restart_) {
            play_ = std::max(0LL, aWritten_ - latency_);
            restart_ = false;
            rebaseNet_ = 0; rebaseWaiting_ = false;       // (2026-12-20) the reader starts over: nothing drained
            if (state_ != ANALOG) { state_ = ANALOG; ramp_ = 0; }   // start on the analog...
            if (dip_) { dip_ = false; rampStep_ = 1; }    // (build 43: a quick dip that was running is over)
            hdStreak_ = 0; dwellUntil_ = 0;
            // ...unless the HD is ready this very moment (see decide): coming back
            // to HD1 from a sub-channel, the aligner still has its measurement and the HD ring
            // kept filling, so the first decide() below puts us straight on the HD - no detour
            // through 0.5 s of analog and a crossfade. After a tune nothing is measured yet,
            // so there this changes nothing.
            resume_ = true;
        }
        if (play_ < aWritten_ - latency_ - FALL_BEHIND) {
            // The reader fell far behind (it was paused?): skip forward, like the rings do.
            // (FM: 3.9 s behind the newest analog, exactly as before the latency became settable.)
            play_ = aWritten_ - latency_;
            rebaseNet_ = 0; rebaseWaiting_ = false;       // (2026-12-20) as after a restart
        }
        cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return aWritten_ - holdBack_ > play_; });
        if (aWritten_ - holdBack_ > play_) rebase(al);    // 2026-12-20: FM, a new alignment taken silently while on HD
        const long long ready = aWritten_ - holdBack_ - play_;   // (negative while the hold-back fills, AM)
        if (ready <= 0) return 0;
        size_t n = (size_t)std::min<long long>((long long)frames, ready);

        // Level match (analog -> HD loudness), aimed at the aligner's measurement.
        if (al.accepted > 0) matchTargetDb_ = std::max(-MAX_MATCH_DB, std::min(MAX_MATCH_DB, -al.gainDb));
        else matchTargetDb_ = 0;
        if (foreign_) matchTargetDb_ = 0;                 // that measurement belongs to another programme
        // 1.5.1 (the polarity fix): some stations' HD is their analog upside down (aligner.hpp,
        // POLARITY_MARGIN). The HD is then inverted here, so the crossfade adds instead of
        // cancelling. A new polarity is only taken up while the HD can't be heard (all analog),
        // so the waveform never flips in mid-play; it is measured anew on every tune.
        if (state_ == ANALOG && ramp_ == 0) hdSign_ = al.inverted ? -1.0f : 1.0f;
        decide(al, (long long)n);                         // state changes, once per read (every ~46 ms)
        const float aTarget = heardAnalog_ ? 1.0f : 0.0f; // the analog leg, heard or muted
        const float aStep = 1.0f / (float)FADE_FRAMES;

        const float slew = GAIN_SLEW_DB_PER_S / RATE;
        for (size_t i = 0; i < n; i++) {
            // analog sample, level-matched
            if (matchDb_ < matchTargetDb_) matchDb_ = std::min(matchTargetDb_, matchDb_ + slew);
            else if (matchDb_ > matchTargetDb_) matchDb_ = std::max(matchTargetDb_, matchDb_ - slew);
            if (i % 441 == 0) matchLin_ = std::pow(10.0f, matchDb_ / 20.0f);   // dB -> factor, every 10 ms is plenty
            size_t aslot = (size_t)(play_ % (long long)ANALOG_RING);
            float l = analog_[aslot * 2] * matchLin_, r = analog_[aslot * 2 + 1] * matchLin_;   // stereo
            if (aGain_ != 1.0f || aTarget != 1.0f) {      // only when the analog is (being) muted
                if (aGain_ < aTarget) aGain_ = std::min(aTarget, aGain_ + aStep);
                else if (aGain_ > aTarget) aGain_ = std::max(aTarget, aGain_ - aStep);
                l *= aGain_; r *= aGain_;
            }
            if (state_ != ANALOG) {
                // the blend ramp: 0 = analog, 1 = HD (rampStep_ is 1, or 4 to and from silence,
                // or 10 in a quick dip - build 43)
                if (state_ == TO_HD && ramp_ < FADE_FRAMES) ramp_ = std::min(FADE_FRAMES, ramp_ + rampStep_);
                else if (state_ == TO_ANALOG && ramp_ > 0) ramp_ = std::max(0LL, ramp_ - rampStep_);
                float g = 0.5f - 0.5f * std::cos((float)M_PI * (float)ramp_ / (float)FADE_FRAMES);
                long long h = play_ - offset_;
                float hl = 0, hr = 0;
                if (h >= hdOldest_ && h < hdFrontier_) {
                    size_t slot = (size_t)(h % (long long)HD_RING);
                    hl = hdSign_ * hd_[slot * 2]; hr = hdSign_ * hd_[slot * 2 + 1];
                }
                l = (1 - g) * l + g * hl;
                r = (1 - g) * r + g * hr;
                if (state_ == TO_HD && ramp_ == FADE_FRAMES) {
                    state_ = HD;
                    // Build 43: back up from a quick dip - the dip is over. Fades go back to
                    // 0.5 s, and the 0.5 s before the next dip may start counts from here.
                    if (dip_) { dip_ = false; rampStep_ = 1; sinceDip_ = 0; }
                }
                if (state_ == TO_ANALOG && ramp_ == 0 && dip_) {
                    // Build 43: down in a quick dip (the AM hold) - the analog stands in for a
                    // short gap. Not a "return" to the analog: no wait, the counters untouched;
                    // decide() brings the HD back as soon as the gap is behind us.
                    state_ = ANALOG;
                } else if (state_ == TO_ANALOG && ramp_ == 0) {
                    state_ = ANALOG;
                    // Came back to analog: wait before trying HD again (longer each time it
                    // happens again soon - a signal on the edge would otherwise flap).
                    if (alone_) { silentFrames_ = 0; }    // no waiting times while the HD stands alone
                    else {
                    if (hdStreak_ >= HD_HELD_RESET) returns_ = 0;
                    if (reversible_) {                    // came back because of a dropout
                        dwellUntil_ = play_ + dwellFor(returns_);   // (build 43: AM's own waits on AM)
                        returns_++;
                    }
                    }
                    hdStreak_ = 0;
                }
                if (state_ == HD || state_ == TO_HD) { st_.hdFrames++; hdStreak_++; }
                if (state_ == HD) sinceDip_++;            // build 43: HD played since the last quick dip
            }
            out[2 * i] = clip(l);
            out[2 * i + 1] = clip(r);
            play_++;
        }
        // The silence is counted while it lasts (decideAlone's safety net reads it).
        const bool silentNow = alone_ && !heardAnalog_ && state_ == ANALOG;
        if (silentNow) silentFrames_ += (long long)n;
        st_.alone = alone_ && !heardAnalog_;
        st_.silent = silentNow;
        st_.silentFrames = silentNow ? silentFrames_ : 0;
        st_.state = state_;
        st_.aligned = aligned_;
        st_.matchDb = matchDb_;
        st_.hdSince = (state_ == HD || state_ == TO_HD) ? hdStreak_ : 0;
        return n;
    }

    Status status() const {
        std::lock_guard<std::mutex> lock(m_);
        return st_;
    }

private:
    static int16_t clip(float v) {
        if (v > 32767.f) return 32767; if (v < -32768.f) return -32768;
        return (int16_t)v;
    }

    // Are the HD frames [from, from + len) all received and good?
    bool hdClean(long long from, long long len) const {
        if (from < hdOldest_ || from + len > hdFrontier_) return false;
        for (long long f = from; f < from + len; f++)
            if (!hdGood_[(size_t)(f % (long long)HD_RING)]) return false;
        return true;
    }

    // Build 43: is HD frame f received and good? (hdClean for one frame.)
    bool hdGoodAt(long long f) const {
        return f >= hdOldest_ && f < hdFrontier_ && hdGood_[(size_t)(f % (long long)HD_RING)];
    }

    // How long to wait on the analog after a fade back to it, the `returns`-th time in a row:
    // FM 0 / 3 / 8 / 15 s; AM with the hold (build 43) 0 / 1 / 3 / 6 s.
    long long dwellFor(int returns) const {
        return (amHold_ ? DWELL_FRAMES_AM : DWELL_FRAMES)[std::min(returns, 3)];
    }

    // Build 43 - a station with a short delay (104.5 XHLTN, see the top of the file): how much
    // clean HD to ask for before going to it, with the HD `offset` frames ahead of the analog.
    // `want` = the usual figure (2 s, AM 1 s). When this station can't give us want + 0.1 s of
    // HD ahead of the play point - XHLTN ~1.6-1.8 s, normal stations ~2.8 s - ask for what it
    // can give minus 0.1 s (room for nrsc5 handing its audio over in steps: the newest HD
    // frame wanders +-0.08 s around the newest analog one), but never for less than 1 s.
    // "What it can give" comes from the station's delay - how far we play behind the newest
    // analog, plus how far its HD runs ahead of its analog - not from the HD received so far:
    // when the HD stops coming (a sync loss) what is left of it shrinks second by second, and
    // that must not lower the bar. So every station with 2.1 s or more ahead gets `want`,
    // exactly as before, whatever its HD does.
    long long cleanNeed(long long offset, long long want) const {
        const long long ahead = (aWritten_ - play_) + offset;
        if (ahead >= want + SHORT_AHEAD_SPARE) return want;
        return std::max(SHORT_AHEAD_MIN, ahead - SHORT_AHEAD_SPARE);
    }

    void startFade(State to, bool aligned, long long offset, const char *why) {
        if (to == TO_HD) { offset_ = offset; aligned_ = aligned; st_.toHd++; }
        else st_.toAnalog++;
        state_ = to;
        st_.reason = why;
    }

    // From the analog to the HD: a crossfade - or, on the first decision after a (re)start
    // (`resume`: back on HD1 from a sub-channel), straight onto the HD. The listener was
    // hearing digital audio a moment ago and the HD1 is good, so there is nothing to blend
    // from; engine.cpp's short fade-in covers the switch. Not counted as a fade ("to HD 3x").
    void goToHd(bool resume, bool aligned, long long offset, const char *why) {
        if (!resume) { startFade(TO_HD, aligned, offset, why); return; }
        offset_ = offset; aligned_ = aligned;
        state_ = HD; ramp_ = FADE_FRAMES;
        st_.reason = why;
    }

    // 2026-12-20, the silent re-base (see REBASE_MAX). Called with m_ held, once per read(), before the
    // block is sized. Sets rebaseRefused_ when the move can't be made silently: decide() then fades as before.
    void rebase(const align::Status &al) {
        rebaseRefused_ = false;
        const bool close = closeOk(al);
        if (am_ || foreign_ || alone_ || !aligned_ || state_ != HD || ramp_ != FADE_FRAMES || dip_
            || (al.state != 2 && !close)) { rebaseWaiting_ = false; return; }
        const long long target = al.state == 2 ? al.offsetFrames : al.closeOffset;
        const long long tol = std::max((long long)tolerance_, (long long)al.toleranceFrames);
        const long long delta = target - offset_;
        if (std::llabs(delta) <= tol) { rebaseWaiting_ = false; return; }
        auto refuse = [this] { rebaseRefused_ = true; rebaseWaiting_ = false; };
        if (std::llabs(delta) > REBASE_MAX) { refuse(); return; }
        // The polarity changed (a new epoch of the aligner): hdSign_ is only taken up on full analog, so fade.
        if ((al.inverted ? -1.0f : 1.0f) != hdSign_) { refuse(); return; }
        if (delta > 0 && rebaseNet_ + delta > REBASE_DRAIN_MAX) { refuse(); return; }   // the device buffer cap
        const long long np = play_ + delta;
        const long long lo = std::max({0LL, aWritten_ - latency_ - FALL_BEHIND, aWritten_ - (long long)ANALOG_RING}) + REBASE_MARGIN;
        if (np < lo) { refuse(); return; }                 // the analog is gone (either direction)
        const long long hi = aWritten_ - holdBack_ - REBASE_MIN_READY;
        if (delta < 0 || np <= hi) {                       // backwards always fits; forwards once the analog has arrived
            play_ = np; offset_ = target;                  // play_ - offset_ (the heard HD) unchanged
            rebaseNet_ += delta;
            st_.rebases++; rebaseWaiting_ = false;
            return;
        }
        // Forwards, not enough analog ready this time: wait for a read right after the next push.
        if (!rebaseWaiting_) { rebaseWaiting_ = true; rebaseSince_ = play_; }
        else if (play_ - rebaseSince_ > REBASE_WAIT) refuse();
    }

    // 2026-12-20: the aligner's close pair is usable (FM, still "measuring", this epoch).
    bool closeOk(const align::Status &al) const {
        return !am_ && al.state == 1 && al.closePair && al.closeEpoch == al.epoch;
    }

    // Called with m_ held, once per read(): should the blend change direction?
    // `reading` = how many frames this read() is about to play (build 43: a quick dip must be
    // down before the gap, and this read plays on without another decision).
    void decide(const align::Status &al, long long reading) {
        bool alignedOk = al.state == 2;
        bool noMatch = al.state == 3 && play_ >= NOMATCH_FRAMES;
        st_.mismatch = noMatch;
        bool resume = resume_;                            // the first decision after a (re)start
        resume_ = false;
        if (foreign_ || alone_) { decideAlone(resume); return; }   // the analog is another station's
        if (state_ == ANALOG && dip_) {
            // Build 43, the AM hold: down in a quick dip over a short gap. Back up as soon as the
            // next 0.5 s of HD are clean (the gap - or the merged gaps - behind us), with the same
            // 50 ms fade (rampStep_ is still DIP_STEP). The offset stays: the aligner hasn't moved.
            if (hdClean(play_ - offset_, DIP_CLEAN_AFTER)) {
                state_ = TO_HD; st_.reason = "HD back after a short gap";
            } else if (play_ - dipStart_ > DIP_GIVE_UP) {
                // Not back after 1.3 s: the gap was longer than it looked (more frames went
                // missing behind it). From here it is an ordinary fallback, exactly as if the blend
                // had faded down for it: counted as "to analog", the wait (AM's) starts, the
                // escalation counts it, and the "HD held" counter starts over.
                dip_ = false; rampStep_ = 1;
                if (hdStreak_ >= HD_HELD_RESET) returns_ = 0;
                dwellUntil_ = play_ + dwellFor(returns_);
                returns_++; hdStreak_ = 0;
                st_.toAnalog++; st_.reason = "dropout ahead";
            }
            return;
        }
        if (state_ == ANALOG) {
            if (play_ < dwellUntil_) return;
            if (alignedOk) {
                // How much clean HD ahead before fading to it: 2 s (AM with the hold: 1 s) - or,
                // on a station with a short delay, what there is (build 43, cleanNeed).
                if (hdClean(play_ - al.offsetFrames, cleanNeed(al.offsetFrames, amHold_ ? CLEAN_FRAMES_AM : CLEAN_FRAMES)))
                    goToHd(resume, true, al.offsetFrames, "HD is good");
            } else if (closeOk(al)) {
                // 2026-12-20, the early first blend (FM): the close pair, and 2.5 s of clean HD behind
                // the read point besides the usual look-ahead.
                const long long off = al.closeOffset;
                if (hdClean(play_ - off - EARLY_BEHIND, EARLY_BEHIND + cleanNeed(off, CLEAN_FRAMES)))
                    goToHd(resume, true, off, "HD is good (early)");
            } else if (noMatch && (unmatchedPlaysHd_ || sameStation_ == SAME_YES)) {
                // No time alignment possible: play the HD ~0.3 s behind live (a one-time jump).
                long long off = play_ - (hdFrontier_ - UNALIGNED_LATENCY);
                if (hdClean(play_ - off, UNALIGNED_CLEAN))
                    goToHd(resume, false, off, sameStation_ == SAME_YES
                           ? "same station (RDS), audio doesn't line up - playing the HD"
                           : "HD doesn't match the analog - playing it anyway");
            }
            return;
        }
        // On HD, or fading either way: anything wrong ahead -> (keep) fading to analog.
        // "Ahead" = the next 0.65 s of HD (the 0.5 s fade + 0.15 s guard), so the fade is
        // finished before the gap arrives. "Re-aligning": the aligner's figure moved (after a
        // sync loss nrsc5 can come back a whole 2,048-frame piece later) - fade out, take the
        // new figure, fade back in, instead of jumping in the middle of the HD.
        long long look = aligned_ ? FADE_FRAMES + GUARD_FRAMES : UNALIGNED_CLEAN;
        bool bad = !hdClean(play_ - offset_, look);
        // (build 32) The tolerance is the larger of the fixed one and what the aligner says fits
        // its results' scatter: still 3 frames on a normal FM station and 200 on AM, but up to 128
        // (2.9 ms) on a station whose analog is processed differently (KKLQ: the median wanders by
        // 10-40 frames from one measurement to the next, and each move was a "re-aligning" fade).
        // A mismatch of a millisecond or two is heard, if at all, as a brief comb-filter colouring
        // during the 0.5 s crossfade - nothing like a fade out and in.
        long long tol = std::max((long long)tolerance_, (long long)al.toleranceFrames);
        bool realign = aligned_ && alignedOk && std::llabs(al.offsetFrames - offset_) > tol;
        // 2026-12-20: on FM a move is taken silently by rebase() - a fade only when that was refused
        // (too big, or the analog isn't there); during a fade nothing, the re-base waits for full HD.
        if (!am_) realign = aligned_ && state_ == HD && rebaseRefused_;
        // Build 43, the AM hold: something bad ahead while on the (aligned) HD - a short gap that
        // a quick dip can bridge? Then stay on the HD until the gap is close, and dip.
        if (bad && !realign && amHold_ && aligned_ && state_ == HD && sinceDip_ >= DIP_SPACING) {
            switch (shortGapAhead(look, reading)) {
            case GAP_NOT_YET:                             // short, but not close yet: stay on the HD
                return;
            case GAP_DIP_NOW:                             // short and close: down, 50 ms
                state_ = TO_ANALOG; rampStep_ = DIP_STEP; dip_ = true;
                reversible_ = false;                      // (the dip comes back up by its own rule, above)
                dipStart_ = play_; st_.dips++; st_.reason = "short gap - quick dip";
                return;
            case GAP_NOT_SHORT:                           // a real dropout: the ordinary fade, below
                break;
            }
        }
        // After the build 43 field test (2026-12-02): a quick dip on its way back up (TO_HD with
        // dip_ still set) meets another short gap - the same dip goes back down. Before this it took
        // the ordinary path just below, startFade(TO_ANALOG, ..., "dropout ahead"), which counted it
        // as "to analog" and gave it the dropout reason, although it still ran as a dip: rampStep_
        // is still DIP_STEP (50 ms), and at the bottom dip_ sends it to the dip rule at the top of
        // decide() (no wait; back up once the HD ahead is clean). Only the counter and the reason
        // text were wrong (950 12-02 14:10: "to analog 3" that were really 0).
        // - reversible_ stays false, as it was set when the dip began: the ordinary path would set
        //   it true, which lets a fade turn back halfway (the `else if` below). A dip doesn't turn
        //   back; its own rule brings it up from the bottom.
        // - Not counted again in st_.dips: it is the same dip.
        // - DIP_GIVE_UP still counts from the dip's start (dipStart_), so a cluster of gaps longer
        //   than 1.3 s still becomes an ordinary fallback, counted as "to analog" there.
        if (bad && !realign && dip_ && state_ == TO_HD) {
            state_ = TO_ANALOG; reversible_ = false;
            st_.reason = "short gap - quick dip";
            return;
        }
        if (bad || realign) {
            if (state_ != TO_ANALOG) {
                startFade(TO_ANALOG, aligned_, offset_, bad ? "dropout ahead" : "re-aligning");
                reversible_ = bad;                        // a re-alignment must finish (new offset on the way back)
            }
        } else if (state_ == TO_ANALOG && reversible_ && hdClean(play_ - offset_, cleanNeed(offset_, CLEAN_FRAMES))) {
            // The problem ahead went away (a piece arrived late?) and the next 2 s are
            // clean: go straight back up instead of finishing the fade. (Build 43: or, on a
            // station with a short delay, what there is ahead - cleanNeed.)
            state_ = TO_HD; st_.reason = "HD is good again";
        }
    }

    // Build 43, the AM hold - what is the first bad stretch in the next `look` frames of HD?
    //   GAP_DIP_NOW   short (<= 0.3 s, with merging: up to 1 s of short gaps close together),
    //                 followed by 0.5 s of clean HD, and close: time for the quick dip
    //   GAP_NOT_YET   the same, but not close yet - stay on the HD for now
    //   GAP_NOT_SHORT none of that (a long gap, or one we can't see the end of): the ordinary fade
    // "Close" = the gap begins within DIP_LEAD (the 50 ms fade + 10 ms) + `reading` (this read()
    // plays that much before the next decision): the fade is all the way down before the gap.
    //
    //   HD:   ....good....XX..good..XXX....good, 0.5 s or more....
    //                     b0      b1                           (b0 = first bad frame,
    //                     |<- one dip, at most 1 s ->|          b1 = the first good one after
    //                                                            the last gap that joins in)
    // A gap joins the one before it when the good HD between them is less than 0.5 s (the dip
    // would barely be back up before it had to go down again). Frames not received yet count as
    // bad, but a stretch we can't see the end of is never called short.
    enum GapAhead { GAP_NOT_SHORT, GAP_NOT_YET, GAP_DIP_NOW };
    GapAhead shortGapAhead(long long look, long long reading) const {
        const long long h = play_ - offset_;              // the HD frame for the play point
        long long b0 = -1;                                // the first bad frame ahead
        for (long long f = h; f < h + look; f++) if (!hdGoodAt(f)) { b0 = f; break; }
        if (b0 < 0) return GAP_NOT_SHORT;                 // (nothing bad in the look-ahead: not our case)
        long long b1 = b0;                                // walk to the end of this gap ...
        while (b1 < b0 + DIP_MAX_GAP + 1 && !hdGoodAt(b1)) b1++;
        if (b1 - b0 > DIP_MAX_GAP) return GAP_NOT_SHORT;  // ... longer than 0.3 s: a real dropout
        // Merging: while the good HD after the gap is less than 0.5 s, the next gap belongs to
        // this dip too (if it is short itself and the whole dip stays within 1 s).
        while (!hdClean(b1, DIP_CLEAN_AFTER) && b1 - b0 <= DIP_MAX_SPAN) {
            long long g = b1;                             // the next bad frame after this good stretch
            while (g < b1 + DIP_CLEAN_AFTER && hdGoodAt(g)) g++;
            if (g >= hdFrontier_) break;                  // not received yet: can't tell (-> not short, below)
            long long e = g;                              // the end of that gap
            while (e < g + DIP_MAX_GAP + 1 && !hdGoodAt(e)) e++;
            if (e - g > DIP_MAX_GAP) return GAP_NOT_SHORT;   // a long gap behind the short one
            b1 = e;
        }
        if (b1 - b0 > DIP_MAX_SPAN) return GAP_NOT_SHORT; // more than 1 s of gaps: a bad patch, not a blip
        if (!hdClean(b1, DIP_CLEAN_AFTER)) return GAP_NOT_SHORT;   // no 0.5 s of clean HD after it (yet)
        return b0 - h > DIP_LEAD + reading ? GAP_NOT_YET : GAP_DIP_NOW;
    }

    // 1.5.2: the analog selected (true), or HD1 again. Called with m_ held.
    void pin(bool yes) {
        if (yes) unpinned_ = hd1Tapped_ = false;
        else if (pinned_) unpinned_ = hd1Tapped_ = true;
        pinned_ = yes;
    }

    // The decisions while the analog on this frequency is another station's
    // ("the HD plays alone", top of the file). Called with m_ held, once per read().
    // heardAnalog_ says what fills the place of the HD when it is not there: the other
    // station's analog (true - at the start, after the safety net, with "stay on analog",
    // and on the way out) or silence (false).
    void decideAlone(bool resume) {
        if (!alone_) {                                    // coming in: keep what is playing, change the rules
            alone_ = true; heardAnalog_ = true; aGain_ = 1.0f; rampStep_ = 1;
            needGood_ = ALONE_FIRST_GOOD; silentFrames_ = 0;
            dwellUntil_ = 0; returns_ = 0;
            dip_ = false;                                 // (build 43: a quick dip doesn't carry over into these rules)
        }
        if (resume && !fromProgram_) {                    // 1.5.2: the source is Auto again: the analog until the HD has synced
            heardAnalog_ = true; aGain_ = 1.0f; silentFrames_ = 0; needGood_ = ALONE_FIRST_GOOD; unpinned_ = hd1Tapped_ = false;
        }
        if (resume && fromProgram_ && foreign_ && !pinned_) {   // 1.5.2: back on HD1 from HD2...: not one frame of the other station
            heardAnalog_ = false; aGain_ = 0.0f; silentFrames_ = 0; unpinned_ = false;
        }
        const bool onHd = state_ == HD || state_ == TO_HD;
        if (!foreign_ || pinned_) {
            // The contest is over - or the analog is selected (its button, or the setting "stay on
            // the analog"): the analog plays.
            heardAnalog_ = true; rampStep_ = 1;
            if (state_ == HD) aGain_ = 1.0f;              // inaudible here (the HD has all the weight)
            if (onHd) {
                startFade(TO_ANALOG, aligned_, offset_, foreign_ ? "the analog (another station) is selected"
                                                                   : "the analog is this station's again");
                reversible_ = false;
            }
            // Back to the ordinary blend once the analog is fully there.
            if (!foreign_ && state_ == ANALOG && aGain_ == 1.0f) { alone_ = false; needGood_ = ALONE_FIRST_GOOD; }
            return;
        }
        if (unpinned_) {                                  // 1.5.2: HD1 was tapped while the analog was selected
            unpinned_ = false;
            if (!onHd) {
                needGood_ = ALONE_FIRST_GOOD; silentFrames_ = 0;
                if (state_ == TO_ANALOG && hdClean(play_ - offset_, UNALIGNED_CLEAN)) {
                    state_ = TO_HD; st_.reason = "HD1 selected";   // tapped during the fade: it turns round
                    return;
                }
                // The HD ready: a crossfade, below. Not ready: the analog fades out and the silence waits for
                // it - the wrong station must not play on under HD1's name.
                if (state_ != ANALOG || hdGoodRun_ < needGood_ || hdFrontier_ < aWritten_ - RATE) heardAnalog_ = false;
            }
        }
        if (state_ == HD && heardAnalog_) {               // the crossfade from the other station is done:
            heardAnalog_ = false; aGain_ = 0.0f;          // from here the HD stands alone (inaudible switch, see above)
        }
        if (onHd) {
            // A dropout ahead? The fast fade needs 0.125 s; we look 0.2 s ahead.
            if (!hdClean(play_ - offset_, UNALIGNED_CLEAN)) {
                state_ = TO_ANALOG; reversible_ = false;
                if (hd1Tapped_) heardAnalog_ = false;     // 1.5.2: the listener chose HD1: not back to the other station
                if (heardAnalog_) { rampStep_ = 1; st_.toAnalog++; st_.reason = "dropout ahead"; }   // still coming from the other station
                else { rampStep_ = ALONE_FAST; st_.silences++; st_.reason = "HD dropout - silence (the analog here is another station)"; }
            }
            return;
        }
        if (state_ == TO_ANALOG) return;                  // a fade (to silence, or back to the analog) finishes first
        // state_ == ANALOG: the other station's analog is heard, or the silence waits.
        if (!heardAnalog_ && silentFrames_ >= ALONE_NET_FRAMES) {
            heardAnalog_ = true; needGood_ = ALONE_NET_GOOD;   // the safety net: aGain_ comes up over 0.5 s
            st_.toAnalog++;
            st_.reason = "no HD for a minute - back to the analog (another station)";
            return;
        }
        // The HD (again)? Only if it is arriving NOW: while the HD decoder is off ("Analog only",
        // or the rest of the HD search) nothing new comes, and the newest audio in the ring is
        // seconds old - good, clean, and not to be played. (Both streams are counted on one
        // time line, so the HD is live when its newest frame is close to the newest analog one.)
        if (hdFrontier_ < aWritten_ - RATE) return;
        // It plays 0.6 s behind live (see ALONE_LATENCY).
        const long long off = play_ - (hdFrontier_ - ALONE_LATENCY);
        if (!hdClean(play_ - off, UNALIGNED_CLEAN)) return;
        if (heardAnalog_) {
            if (hdGoodRun_ < needGood_) return;
            rampStep_ = 1;                                // from the other station: an ordinary crossfade
            goToHd(false, false, off, "the analog here is another station - the HD plays alone");
        } else {
            rampStep_ = ALONE_FAST;                       // from silence: at once
            goToHd(resume, false, off, "the HD is back (it plays alone)");
            if (!resume) st_.toHd--;                      // not a blend: counted as a silence, not as "to HD"
        }
    }

    mutable std::mutex m_;
    std::condition_variable cv_;
    std::vector<int16_t> analog_, hd_;
    std::vector<uint8_t> hdGood_;
    long long aWritten_ = 0, hdFrontier_ = 0, hdOldest_ = 0;
    long long play_ = 0; bool restart_ = true;
    State state_ = ANALOG; long long ramp_ = 0; long long offset_ = 0; bool aligned_ = false;
    int returns_ = 0; long long dwellUntil_ = 0, hdStreak_ = 0;
    float matchDb_ = 0, matchTargetDb_ = 0, matchLin_ = 1.0f;
    bool unmatchedPlaysHd_ = true; bool reversible_ = false;
    long long latency_ = RESTART_LATENCY;                 // setRestartLatency (FM 0.3 s, AM ~3 s)
    long long holdBack_ = 0;                              // ... and what the reader always keeps back (FM 0, AM 2.7 s)
    int tolerance_ = OFFSET_TOLERANCE;                    // setOffsetTolerance (FM 3, AM 200 frames)
    bool resume_ = false;                                 // a (re)start is waiting for its first decide()
    int sameStation_ = SAME_UNKNOWN;                      // setSameStation
    // "The HD plays alone"
    bool foreign_ = false;                                // the analog is another station's (setAnalogForeign)
    bool pinned_ = false;                                 // ... and it is selected (setAnalogPinned; only while foreign_)
    bool unpinned_ = false;                               // ... HD1 was tapped: decideAlone() hasn't seen it yet
    bool hd1Tapped_ = false;                              // ... and the fade to the HD may not turn back to the analog
    bool fromProgram_ = false;                            // restart(): from another HD program
    float hdSign_ = 1.0f;                                 // 1.5.1: -1 = play the HD inverted (aligner: Status::inverted)
    bool alone_ = false;                                  // ... and decideAlone() is in charge
    bool heardAnalog_ = true;                             // what stands in for the HD: the analog (true) or silence
    float aGain_ = 1.0f;                                  // the analog leg's gain, slewing to 1 (heard) or 0 (muted)
    long long rampStep_ = 1;                              // fade speed: 1 = 0.5 s, ALONE_FAST = 0.125 s, DIP_STEP = 50 ms (build 43)
    long long hdGoodRun_ = 0;                             // frames of good HD in one piece, up to the newest
    long long silentFrames_ = 0, needGood_ = ALONE_FIRST_GOOD;
    // The AM hold (build 43)
    bool amHold_ = false;                                 // setAmHold: quick dips + AM's own waits (AM tunes)
    bool am_ = false;                                     // setAm: an AM tune (no silent re-base)
    bool rebaseRefused_ = false;                          // rebase(): this move can't be silent - decide() fades
    bool rebaseWaiting_ = false; long long rebaseSince_ = 0;   // rebase(): a forward move waiting for analog
    long long rebaseNet_ = 0;                             // rebase(): net frames the silent re-bases moved forward (REBASE_DRAIN_MAX)
    bool dip_ = false;                                    // a quick dip is running (down, or on its way down or up)
    long long sinceDip_ = DIP_SPACING;                    // frames of HD played since the last dip ended
    long long dipStart_ = 0;                              // play_ when the running dip began (DIP_GIVE_UP)
    Status st_;
};

} // namespace blend
