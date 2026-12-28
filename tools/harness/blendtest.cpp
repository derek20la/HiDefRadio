// 13b step 2 test: the Blender alone, with made-up audio whose every sample says where it came from.
//   analog frame f  -> L = R = 1000 (constant)          HD frame h -> L = (h % 20000) - 10000 (never 1000 +- 0 for long), R = -L
// so the output tells exactly which stream (and which HD frame) is playing.
#include <cstdio>
#include <cstdlib>
#include "blend.hpp"
using namespace blend;
static Blender b;
static long long aW = 0;                       // analog frames pushed = "now"
static const long long OFF = 109597;           // 2485.2 ms: the analog lags the HD by this
static int16_t hdL(long long h) { return (int16_t)((h % 20000) - 10000); }
static bool dropAt(long long h, long long from, long long to) { return h >= from && h < to; }
static long long dropFrom = -1, dropTo = -1;
static void pushSecond(double secs) {          // the streaming thread: both streams arrive
    long long n = (long long)(secs * RATE);
    static std::vector<float> a(2048 * 2, 1000.0f / 32767.0f);
    static std::vector<int16_t> h(2048 * 2);
    for (long long done = 0; done < n; done += 2048) {
        b.pushAnalog(a.data(), 2048);
        bool drop = dropAt(aW, dropFrom, dropTo);
        for (int i = 0; i < 2048; i++) { h[2 * i] = drop ? 0 : hdL(aW + i); h[2 * i + 1] = drop ? 0 : (int16_t)-h[2 * i]; }
        b.pushHd(h.data(), 2048 * 2, aW);      // HD audio index = its place on the IQ time line
        aW += 2048;
    }
}
static align::Status al;
static std::vector<int16_t> out(2048 * 2);
// plays `secs` like the audio thread does: pushes and reads in step. Returns the last state.
static int play(double secs, long long *firstHdFrame = nullptr, int *firstState = nullptr, bool *pureHd = nullptr) {
    long long n = (long long)(secs * RATE);
    bool first = true;
    for (long long done = 0; done < n; done += 2048) {
        pushSecond(2048.0 / RATE);
        size_t got = b.read(out.data(), 2048, 0, al);
        Status st = b.status();
        if (first && got > 0) {
            first = false;
            if (firstState) *firstState = st.state;
            if (pureHd) { *pureHd = true; for (size_t i = 0; i < got; i++) if (out[2 * i] != (int16_t)-out[2 * i + 1] || out[2*i] == 1000) *pureHd = false; }
            (void)firstHdFrame;
        }
    }
    return b.status().state;
}
static int fails = 0;
static void check(const char *what, bool ok) { if (!ok) fails++; printf("%s %s\n", ok ? "ok  " : "FAIL", what); }
int main() {
    b.setUnmatchedPlaysHd(false);
    // --- a tune: analog first (nothing measured yet), HD once aligned
    al = align::Status();
    int fs = -1; bool pure = false;
    play(3.0, nullptr, &fs, &pure);
    check("after a tune: starts on the analog", fs == ANALOG && b.status().state == ANALOG && b.status().toHd == 0);
    al.state = 2; al.offsetFrames = OFF; al.accepted = 9; al.gainDb = 0;
    play(4.0);
    check("aligned: crossfades to the HD (counted once)", b.status().state == HD && b.status().toHd == 1);

    // --- HD1 -> sub-channel for 6 s (nobody reads the blender) -> back to HD1
    pushSecond(6.0);
    b.restart();
    play(2048.0 / RATE, nullptr, &fs, &pure);
    check("back from a sub-channel: on the HD at the first read", fs == HD);
    check("... and that first block is pure HD audio (no analog mixed in)", pure);
    check("... not counted as a fade (still 1), no fade to analog", b.status().toHd == 1 && b.status().toAnalog == 0);
    check("... aligned flag kept", b.status().aligned);
    // the HD frame played must be the time-aligned one: output frame p plays HD frame p - OFF
    { pushSecond(2048.0 / RATE); long long before = aW; size_t got = b.read(out.data(), 2048, 0, al);
      // play position = aWritten - RESTART_LATENCY at the restart, advanced by what was read since; find it from the sample:
      bool cont = got > 1; for (size_t i = 1; i < got; i++) if ((int16_t)(out[2*i] - out[2*(i-1)]) != 1 && out[2*i] != -10000) cont = false;
      check("... consecutive HD frames (no jump inside a block)", cont); (void)before; }
    play(3.0);
    check("stays on the HD afterwards", b.status().state == HD && b.status().toHd == 1 && b.status().toAnalog == 0);

    // --- sub-channel again, but the HD1 had a dropout 1 s before coming back -> analog first, as before
    pushSecond(4.0);
    dropFrom = aW; dropTo = aW + RATE / 2; pushSecond(1.5);
    b.restart();
    play(2048.0 / RATE, nullptr, &fs, &pure);
    check("back while a dropout is ahead: starts on the analog", fs == ANALOG);
    play(6.0);
    check("... and crossfades to the HD once it is clean (counted: 2)", b.status().state == HD && b.status().toHd == 2);

    // --- the aligner lost its measurement meanwhile (state measuring) -> analog first
    pushSecond(3.0); al.state = 1; b.restart();
    play(2048.0 / RATE, nullptr, &fs, &pure);
    check("back with no valid alignment: starts on the analog", fs == ANALOG && b.status().state == ANALOG);
    al.state = 2; play(1.0);
    check("... fades to the HD when the alignment is back (counted: 3)", (b.status().state == HD || b.status().state == TO_HD) && b.status().toHd == 3);

    // --- the resume chance is only the FIRST decision after a restart
    play(3.0); pushSecond(3.0); al.state = 1; b.restart(); play(0.5); al.state = 2;
    play(2048.0 / RATE, nullptr, &fs, &pure);
    check("alignment arrives 0.5 s after the restart: a normal crossfade, not a jump", b.status().state == TO_HD && b.status().toHd == 4);

    // --- a new tune: reset() -> analog first even with a stale 'ok' status passed in by mistake
    b.reset(); aW = 0; dropFrom = dropTo = -1;
    play(2048.0 / RATE, nullptr, &fs, &pure);
    check("after reset(): on the analog (the HD ring is empty)", fs == ANALOG);

    // ================= build 10: the analog on this frequency is ANOTHER station's =================
    // ("the HD plays alone", blend.hpp). Same made-up audio: analog = 1000 on both channels,
    // HD = a ramp with R = -L, silence = 0 / 0 - every output frame says what was heard.
    struct Heard { long long analog = 0, hd = 0, silent = 0, mixed = 0; };
    auto hear = [&](double secs) {
        Heard h; long long n = (long long)(secs * RATE);
        for (long long done = 0; done < n; done += 2048) {
            pushSecond(2048.0 / RATE);
            size_t got = b.read(out.data(), 2048, 0, al);
            for (size_t i = 0; i < got; i++) {
                int16_t l = out[2 * i], r = out[2 * i + 1];
                if (l == 1000 && r == 1000) h.analog++;
                else if (l == 0 && r == 0) h.silent++;        // (one HD frame in 20,000 is 0 / 0 too)
                else if (l == (int16_t)-r) h.hd++;
                else h.mixed++;
            }
        }
        return h;
    };
    b.reset(); aW = 0; dropFrom = dropTo = -1;
    b.setUnmatchedPlaysHd(true);                   // the app's default: "play the HD anyway"
    b.setAnalogForeign(true);
    al = align::Status(); al.state = 3;            // the aligner: no match (it is not asked in this mode)
    Heard h = hear(1.5);
    check("foreign: the other station's analog first (HD not yet good for 2 s)", b.status().state == ANALOG && h.hd == 0 && h.silent == 0 && h.analog > 0);
    hear(1.5);
    check("... then a crossfade to the HD, counted once", (b.status().state == HD || b.status().state == TO_HD) && b.status().toHd == 1);
    hear(0.5); h = hear(2.0);
    check("... the HD alone: pure HD, flagged 'alone'", b.status().state == HD && b.status().alone && !b.status().silent && h.analog == 0 && h.mixed == 0 && h.hd > 80000);
    // a 3 s dropout: silence, never the other station
    dropFrom = aW + RATE / 2; dropTo = dropFrom + 3 * RATE;
    h = hear(3.0);
    check("dropout: fades to SILENCE - not one frame of the analog", h.analog == 0 && h.silent > 2 * RATE && b.status().silent && b.status().alone);
    check("... counted as a silence, not as a fade to analog", b.status().silences == 1 && b.status().toAnalog == 0);
    h = hear(1.5);
    check("the HD back: HD again within a second, no waiting time", b.status().state == HD && !b.status().silent && h.analog == 0 && b.status().toHd == 1);
    // a 68 s dropout: after 65 s of silence the analog is given back (1.5.2; it was 10 s); the HD returns after 5 s good
    hear(1.0); dropFrom = aW; dropTo = aW + 68 * RATE;
    h = hear(64.0);
    check("64 s without HD: still silence", b.status().silent && h.analog == 0);
    h = hear(3.5);
    check("65 s without HD: the other station's analog is given back (safety net)", !b.status().silent && !b.status().alone && h.analog > 0 && b.status().toAnalog == 1 && b.status().state == ANALOG);
    h = hear(4.0);                                 // the HD has been back for ~3.5 s now
    check("... the HD good for 3.5 s: not yet (5 s needed after the net)", b.status().state == ANALOG && h.hd == 0);
    hear(3.0);
    check("... the HD good for 5 s: back on the HD, alone", b.status().state == HD && b.status().alone && b.status().toHd == 2);
    // the setting "stay on analog": the HD is never put on
    b.setUnmatchedPlaysHd(false);
    hear(1.0); h = hear(5.0);
    check("'stay on analog': the analog plays, the HD never comes", b.status().state == ANALOG && !b.status().alone && h.hd == 0 && h.silent == 0 && h.analog > 4 * RATE);
    b.setUnmatchedPlaysHd(true);
    hear(1.5); h = hear(1.0);
    check("... setting back to 'play the HD': the HD alone again", b.status().state == HD && b.status().alone && h.analog == 0);
    // the contest is over: back to the analog, then the ordinary ALIGNED blend
    al.state = 2; al.offsetFrames = OFF; al.accepted = 9; al.gainDb = 0;
    b.setAnalogForeign(false);
    hear(0.7);
    check("contest over: fades back to the analog", b.status().state == ANALOG || b.status().state == TO_HD);
    hear(4.0); h = hear(1.0);
    check("... and from there the ordinary aligned blend", b.status().state == HD && b.status().aligned && !b.status().alone && h.analog == 0 && h.silent < 10);
    // foreign while the ALIGNED HD is playing: it stays, a dropout gives silence
    b.setAnalogForeign(true); al.state = 3;
    h = hear(1.0);
    check("foreign while the aligned HD plays: the HD stays on (no fade)", b.status().state == HD && b.status().alone && h.analog == 0 && h.mixed == 0);
    dropFrom = aW + RATE / 2; dropTo = dropFrom + 2 * RATE;
    h = hear(4.0);
    // (The aligned HD plays 2.5 s behind live. When its dropout comes up, the HD at the live
    //  position is already good again - so the silence is a moment, and the HD goes on from
    //  there, unaligned. Third silence of this test: 3 s, 68 s, and this one.)
    check("... and its dropout is a moment of silence, then the live HD - never the analog",
          h.analog == 0 && h.silent > 100 && b.status().silences == 3 && b.status().state == HD && !b.status().aligned);
    // the HD decoder is switched off for 6 s (Analog only and back): no stale HD from the ring
    hear(2.0);
    { static std::vector<float> an(2048 * 2, 1000.0f / 32767.0f);
      for (int k = 0; k < 6 * RATE / 2048; k++) { b.pushAnalog(an.data(), 2048); aW += 2048; }   // analog goes on, no HD comes
      b.restart();
      long long stale = 0; size_t got;
      for (int k = 0; k < 10; k++) { b.pushAnalog(an.data(), 2048); aW += 2048; got = b.read(out.data(), 2048, 0, al);
          for (size_t i = 0; i < got; i++) if (out[2 * i] != 0 && out[2 * i] != 1000) stale++; }
      // (1.5.2: the analog, which was playing already, goes on until the HD has synced. Before: silence.)
      check("the HD decoder off for 6 s: nothing old is played from the ring (the analog)", stale == 0 && !b.status().silent); }
    hear(3.0); h = hear(1.0);
    check("... and the HD is back once it really arrives again", b.status().state == HD && b.status().alone && h.analog == 0);
    b.setAnalogForeign(false); b.setUnmatchedPlaysHd(false);

    // ================= 1.5.2: the other station's analog has a button of its own =================
    {
        // steps = jumps of more than 50 from one output frame to the next. The made-up HD jumps by itself
        // once in 20,000 frames, the analog and the silence never.
        int steps = 0; int16_t last = 0; bool haveLast = false;
        auto heard = [&](double secs) {
            Heard h; steps = 0;
            for (long long done = 0; done < (long long)(secs * RATE); done += 2048) {
                pushSecond(2048.0 / RATE);
                size_t got = b.read(out.data(), 2048, 0, al);
                for (size_t i = 0; i < got; i++) {
                    int16_t l = out[2 * i], r = out[2 * i + 1];
                    if (haveLast && std::abs(l - last) > 50) steps++;
                    last = l; haveLast = true;
                    if (l == 1000 && r == 1000) h.analog++; else if (l == 0 && r == 0) h.silent++;
                    else if (l == (int16_t)-r) h.hd++; else h.mixed++;
                }
            }
            return h;
        };
        // A tune with the HD playing alone.
        auto alone = [&](bool playHd = true) {
            b.reset(); aW = 0; dropFrom = dropTo = -1; al = align::Status(); al.state = 3; haveLast = false;
            b.setAnalogForeign(false); b.setUnmatchedPlaysHd(playHd); b.setAnalogForeign(true); heard(5.0);
        };
        auto on = [&](State s) { return b.status().state == s; };
        Heard h;

        alone(); b.setAnalogForeign(false);
        check("no other station: the analog can't be selected", !b.setAnalogPinned(true) && !b.analogPinned());

        alone(); check("(the HD alone plays)", on(HD) && b.status().alone);
        b.setAnalogPinned(true); h = heard(1.0);
        check("selected from the HD: a 0.5 s crossfade to the analog", on(ANALOG) && h.mixed > 20000 && h.mixed < 23000 && h.silent < 5);
        check("... without a jump", steps <= 3);
        h = heard(30.0); check("... and it stays there", h.analog > 29 * RATE && h.hd == 0 && steps == 0);
        dropFrom = aW; dropTo = aW + 100 * RATE; h = heard(100.0);
        check("... also for 100 s without HD", h.analog > 99 * RATE && steps == 0);
        heard(3.0); b.setAnalogPinned(false); h = heard(1.0);
        check("HD1 tapped, the HD ready: a crossfade back, no silence", on(HD) && h.silent < 5 && h.mixed > 20000 && steps <= 3);
        h = heard(2.0); check("... and the HD plays alone again", h.analog == 0 && b.status().alone);

        alone(); b.setAnalogPinned(true); heard(2.0); dropFrom = aW; dropTo = aW + 20 * RATE; heard(3.0);
        b.setAnalogPinned(false); h = heard(1.0);
        check("HD1 tapped without HD: the analog fades out, no jump", h.hd == 0 && steps == 0 && b.status().silent);
        h = heard(10.0); check("... silence, not the other station", h.analog == 0 && b.status().silent);
        heard(6.5); h = heard(1.5); check("... and the HD as soon as it is back", on(HD) && h.analog == 0);

        // The silence before the analog was selected doesn't count afterwards.
        alone(); dropFrom = aW; dropTo = aW + 200 * RATE; heard(50.0); check("(50 s of silence)", b.status().silent);
        b.setAnalogPinned(true); h = heard(1.0); check("selected from the silence: fades in, no jump", steps == 0 && h.analog > 20000);
        heard(5.0); b.setAnalogPinned(false); heard(1.0); h = heard(55.0);
        check("... HD1 again: the silence is counted from the start", h.analog == 0 && b.status().silent);

        alone(); dropFrom = aW + RATE / 4; dropTo = dropFrom + 5 * RATE;
        while (!on(TO_ANALOG)) heard(2048.0 / RATE);
        b.setAnalogPinned(true); h = heard(2.0); check("selected during the fade to silence: the analog, no jump", h.analog > RATE && steps <= 1);

        alone(); dropFrom = aW; dropTo = aW + 2 * RATE; heard(1.8);
        while (!on(TO_HD)) heard(2048.0 / RATE);
        b.setAnalogPinned(true); h = heard(2.0); check("selected while the HD comes back: the analog, no jump", h.analog > RATE && steps <= 1 && on(ANALOG));

        alone(); b.setAnalogPinned(true); heard(0.2); check("(halfway to the analog)", on(TO_ANALOG));
        b.setAnalogPinned(false); h = heard(1.0); check("HD1 tapped during the fade: it turns round", on(HD) && h.silent < 5 && h.analog == 0 && steps <= 3);
        alone(); b.setAnalogPinned(true); b.setAnalogPinned(false); h = heard(1.0); check("both taps between two reads: the HD plays on", on(HD) && h.mixed == 0);

        alone(false); check("'stay on the analog': the analog is selected by itself", b.analogPinned() && on(ANALOG));
        b.setAnalogPinned(false); h = heard(1.5); check("... HD1 tapped: the HD plays", on(HD) && b.status().alone);
        b.setUnmatchedPlaysHd(false); heard(1.0); check("... the setting set to what it was: nothing changes", on(HD));
        b.setUnmatchedPlaysHd(true); b.setUnmatchedPlaysHd(false); heard(1.0); check("... changed: it decides again", b.analogPinned() && on(ANALOG));

        // HD1 tapped, and a dropout while the fade is still running: silence, not back to the other station.
        alone(); dropFrom = aW; dropTo = aW + 6 * RATE; b.setAnalogPinned(true); heard(0.2); b.setAnalogPinned(false); heard(0.05);
        check("(turned round, on the way to the HD)", on(TO_HD));
        heard(0.7); h = heard(3.0); check("a dropout while it turns round: silence", h.analog == 0 && h.mixed == 0 && h.hd == 0 && b.status().silent);
        alone(); b.setAnalogPinned(true); heard(3.0); dropFrom = aW + 3000; dropTo = aW + 6 * RATE; b.setAnalogPinned(false); heard(0.2);
        check("(HD1 tapped, the crossfade runs)", on(TO_HD));
        heard(1.0); h = heard(3.0); check("a dropout during the crossfade to HD1: silence", h.analog == 0 && h.mixed == 0 && h.hd == 0 && b.status().silent);

        // The setting changed to "play the HD" while there is none.
        alone(false); dropFrom = aW; dropTo = aW + 10 * RATE; heard(3.0); check("('stay on the analog', the HD gone)", on(ANALOG) && !b.status().silent);
        b.setUnmatchedPlaysHd(true); h = heard(1.0); check("the setting changed to 'play the HD' without HD: the analog fades out, no jump", steps == 0 && b.status().silent);
        h = heard(3.0); check("... silence", h.analog == 0 && b.status().silent);

        // Auto (the HD alone) -> Analog only -> Auto: nobody reads the blender in between.
        for (int again = 0; again < 2; again++) {
            alone(); b.setAnalogForeign(false); dropFrom = aW; dropTo = aW + 1000LL * RATE; pushSecond(6.0);
            if (again) b.setAnalogForeign(true);
            b.restart(); h = heard(1.0); if (!again) b.setAnalogForeign(true);
            Heard h2 = heard(4.0);
            check(again ? "... also when the mismatch is found before the first read" : "Auto, Analog only, Auto: the analog until the HD is there",
                  h.silent == 0 && h.mixed == 0 && h2.silent == 0 && h2.analog > 3 * RATE);
        }

        // From HD2 (nobody reads the blender meanwhile).
        b.reset(); aW = 0; dropFrom = dropTo = -1; al = align::Status(); al.state = 3; haveLast = false;
        b.setAnalogForeign(false); b.setUnmatchedPlaysHd(true); heard(2.0);
        pushSecond(30.0); b.setAnalogForeign(true); b.restart(true); h = heard(1.0);
        check("found while HD2 played, back to HD1: at once the HD, not one frame of the analog", on(HD) && h.analog == 0 && h.mixed == 0);
        b.setAnalogPinned(true); heard(2.0); b.setAnalogPinned(false); pushSecond(5.0); b.restart(true); h = heard(1.0);
        check("analog, HD2, HD1: the same", on(HD) && h.analog == 0 && h.mixed == 0);
        pushSecond(5.0); b.setAnalogPinned(true); b.restart(true); h = heard(1.5);
        check("HD2, then the analog: the analog, no HD", on(ANALOG) && h.hd == 0 && h.analog > RATE / 2);
        b.setAnalogPinned(false); dropFrom = aW; dropTo = aW + 8 * RATE; pushSecond(3.0); b.restart(true); h = heard(2.0);
        check("back to HD1 while it has a dropout: silence", h.analog == 0 && h.hd == 0 && b.status().silent);

        // Analog only -> Auto: the HD has to sync first, the analog plays meanwhile.
        b.reset(); aW = 0; dropFrom = 0; dropTo = 1000LL * RATE; haveLast = false; b.restart(); h = heard(5.0);
        check("the source set to Auto: the analog until the HD is there", h.analog > 4 * RATE && h.silent == 0);

        // A match while the analog is selected: the ordinary blend.
        alone(); b.setAnalogPinned(true); heard(2.0);
        al.state = 2; al.offsetFrames = OFF; al.accepted = 9; al.gainDb = 0; b.setAnalogForeign(false);
        check("a match: nothing is selected any more", !b.analogPinned());
        h = heard(5.0); printf("     (%lld zero frames, %d steps)\n", h.silent, steps);
        check("... and the ordinary aligned blend, no silence", on(HD) && b.status().aligned && h.silent < 5 * RATE / 20000 + 2 && steps <= 12);

        // The 20 s rule has the HD on already when the mismatch is found.
        b.reset(); aW = 0; dropFrom = dropTo = -1; al = align::Status(); al.state = 3; haveLast = false;
        b.setAnalogForeign(false); b.setUnmatchedPlaysHd(true); heard(40.0); check("(no match for 20 s: the HD plays anyway)", on(HD) && !b.status().alone);
        b.setAnalogForeign(true); h = heard(1.0); check("found at 40 s: the HD plays on", on(HD) && b.status().alone && h.mixed == 0);
        dropFrom = aW; dropTo = aW + 3 * RATE; h = heard(3.0); check("... and a dropout is silence", h.analog == 0 && h.silent > 2 * RATE);
        check("hdGoodNow: not in a dropout", !b.hdGoodNow()); heard(2.0); check("... and again after a second of HD", b.hdGoodNow());
        b.setAnalogForeign(false); b.setUnmatchedPlaysHd(false); dropFrom = dropTo = -1;
    }

    // --- build 18, AM: the HD IN STEP with the analog (offset ~0), the blend 3 s behind live ---
    // On FM the HD runs 2.5 s ahead, so a 0.3 s latency leaves 2 s of look-ahead. On AM there
    // is no such lead: nrsc5's AM audio comes out in step with the station's analog, so the
    // blend plays ~3 s behind the newest analog (setRestartLatency) - from the first read on,
    // not only after a restart - and the look-ahead is the same 2 s.
    {
        b.reset(); al = align::Status(); aW = 0;                 // (the time line starts over with the tune)
        b.setRestartLatency(RATE * 3); b.setOffsetTolerance(200);
        b.setAm(true);                                           // (2026-12-20: an AM tune - no silent re-base)
        // the HD now arrives at its own index = the analog's (offset 0): change hdL's anchor
        auto pushAm = [&](double secs) {
            long long n = (long long)(secs * RATE);
            static std::vector<float> a(2048 * 2, 1000.0f / 32767.0f);
            static std::vector<int16_t> hh(2048 * 2);
            for (long long done = 0; done < n; done += 2048) {
                b.pushAnalog(a.data(), 2048);
                bool drop = dropAt(aW, dropFrom, dropTo);
                for (int i = 0; i < 2048; i++) { hh[2 * i] = drop ? 0 : hdL(aW + i); hh[2 * i + 1] = drop ? 0 : (int16_t)-hh[2 * i]; }
                b.pushHd(hh.data(), 2048 * 2, aW);
                aW += 2048;
            }
        };
        auto playAm = [&](double secs) {
            long long n = (long long)(secs * RATE), got = 0;
            for (long long done = 0; done < n; done += 2048) { pushAm(2048.0 / RATE); got += (long long)b.read(out.data(), 2048, 0, al); }
            return got;
        };
        dropFrom = dropTo = -1;
        long long got = playAm(2.5);
        check("AM: the first 2.7 s after the tune nothing is played yet (the hold-back fills)", got == 0 && b.available() == 0);
        got = playAm(1.0);
        check("AM: then the analog plays, ~3 s behind live", got > 0 && b.status().state == ANALOG);
        al.state = 2; al.offsetFrames = 0; al.accepted = 2; al.gainDb = 0;     // in step: offset 0
        playAm(3.0);
        check("AM: aligned at offset 0 -> the HD, with the 2 s look-ahead the hold-back gives", b.status().state == HD && b.status().toHd == 1 && b.status().aligned);
        // a dropout ~3.9 s ahead of the play position: 3.3 s later it is 0.6 s ahead and the
        // fade to analog has started (as on FM, 0.5 s fade + 0.15 s guard before the gap)
        dropFrom = aW + (long long)(0.4 * RATE); dropTo = dropFrom + RATE;
        playAm(3.3);
        check("AM: a dropout ahead is seen coming - fading to the analog before it plays", b.status().state == ANALOG || b.status().state == TO_ANALOG);
        dropFrom = dropTo = -1;
        playAm(6.0);
        check("AM: ... and the HD again once the next 2 s are clean", b.status().state == HD && b.status().toHd == 2);
        // the aligner's figure wobbles by 100 frames (an envelope alignment): no re-alignment on AM
        al.offsetFrames = 150; playAm(1.0);
        check("AM: the alignment moving by 150 frames does not re-align (tolerance 200)", b.status().state == HD && b.status().toAnalog == 1);
        al.offsetFrames = 500; playAm(2.0);
        check("AM: ... 500 frames does (as 3 would on FM)", b.status().toAnalog == 2);
        // 2026-12-20, the silent re-base (FM only): fully on the HD, a new alignment moves the play
        // point and the offset together - the HD heard goes on, no fade. Same rig, now as an FM tune.
        b.setAm(false);
        playAm(6.0);                                             // back on the HD after the 500-frame re-alignment
        check("FM: back on the HD after the re-alignment", b.status().state == HD && b.status().toAnalog == 2);
        al.offsetFrames = 500 + 441; playAm(1.0);                // ~10 ms, a station's creep (forward)
        check("FM: a 441-frame move on the HD is taken silently (a re-base, no fade)", b.status().state == HD && b.status().toAnalog == 2 && b.status().rebases == 1);
        al.offsetFrames = 500 + 441 + 5000; playAm(2.0);         // over REBASE_MAX (100 ms): not a drift
        check("FM: a 5,000-frame move still fades out and back in, as before", b.status().toAnalog == 3 && b.status().rebases == 1);
        b.setRestartLatency(RESTART_LATENCY); b.setOffsetTolerance(OFFSET_TOLERANCE); b.setAm(false); b.reset(); al = align::Status(); aW = 0;
        got = playAm(0.5);
        check("back to FM's figures: audio from the first block again (hold-back 0)", got > 0);
        // 2026-12-20, the early first blend (FM): the aligner is still "measuring" but has its close pair.
        // The blend goes to the HD once there are 2.5 s of clean HD BEHIND the read point as well as the
        // look-ahead - not on AM, and not with a close pair of an older epoch. (The same rig as AM's: the
        // analog plays 3 s behind live and the HD arrives at its own index, offset 0.)
        auto earlyRig = [&](bool am, int closeEpoch) {
            b.setRestartLatency(RATE * 3); b.setOffsetTolerance(200); b.setAm(am); b.reset(); al = align::Status(); aW = 0;
            dropFrom = dropTo = -1;
            playAm(4.0);                                         // the analog plays, ~1 s of it so far
            al.state = 1; al.accepted = 2; al.gainDb = 0; al.offsetFrames = 0;
            al.closePair = true; al.closeOffset = 0; al.closeEpoch = closeEpoch; al.epoch = 0;
        };
        earlyRig(false, 0);
        playAm(0.5);
        check("FM early blend: not yet - less than 2.5 s of HD behind the read point", b.status().state == ANALOG && b.status().toHd == 0);
        playAm(2.5);
        check("FM early blend: then the HD, on the close pair (\"measuring\")", b.status().state == HD && b.status().toHd == 1 && b.status().aligned
              && b.status().reason == "HD is good (early)");
        earlyRig(true, 0);
        playAm(4.0);
        check("AM: no early blend on a close pair", b.status().state == ANALOG && b.status().toHd == 0);
        earlyRig(false, -1);
        playAm(4.0);
        check("FM early blend: not on a close pair of an older epoch", b.status().state == ANALOG && b.status().toHd == 0);
        // a gap in the HD behind the read point: the early blend waits until it is more than 2.5 s back
        {
            b.setAm(false);
            b.setRestartLatency(RATE * 3); b.setOffsetTolerance(200); b.reset(); al = align::Status(); aW = 0;
            dropFrom = (long long)(2.0 * RATE); dropTo = dropFrom + 4096;            // a short HD gap 2 s after the tune
            playAm(4.0); dropFrom = dropTo = -1;
            al.state = 1; al.accepted = 2; al.offsetFrames = 0; al.closePair = true; al.closeOffset = 0; al.closeEpoch = 0; al.epoch = 0;
            playAm(2.0);                                         // read point ~3 s: the gap is ~1 s behind it
            check("FM early blend: waits while a gap lies within 2.5 s behind the read point", b.status().state == ANALOG && b.status().toHd == 0);
            playAm(2.0);                                         // the gap is now > 2.5 s behind
            check("FM early blend: ... and goes once it is further back", b.status().state == HD && b.status().toHd == 1);
        }
        b.setRestartLatency(RESTART_LATENCY); b.setOffsetTolerance(OFFSET_TOLERANCE); b.setAm(false); b.reset(); al = align::Status(); aW = 0;
    }
    // ---- 2026-12-20: the silent re-base on the FM rig (latency 0.3 s, hold-back 0: the reader takes the
    // analog as soon as it is there, as the app's audio player does). "Silent" is checked sample by sample:
    // the heard HD frame must run on by exactly one per output frame (hdL counts up), across the move.
    {
        long long prevL = LLONG_MIN; bool smooth = true;
        auto rd = [&](size_t want) {
            size_t got = b.read(out.data(), want, 0, al);
            for (size_t i = 0; i < got; i++) {
                long long L = out[2 * i];
                if (prevL != LLONG_MIN && L != ((prevL + 10000 + 1) % 20000) - 10000) smooth = false;
                prevL = L;
            }
            return got;
        };
        auto run = [&](double secs) { for (long long d = 0; d < (long long)(secs * RATE); d += 2048) { pushSecond(2048.0 / RATE); rd(2048); } };
        auto watch = [&]() { prevL = LLONG_MIN; smooth = true; };
        auto fmRig = [&](long long off) {
            b.setRestartLatency(RESTART_LATENCY); b.setOffsetTolerance(OFFSET_TOLERANCE); b.setAm(false);
            b.reset(); al = align::Status(); aW = 0; dropFrom = dropTo = -1;
            al.state = 2; al.offsetFrames = off; al.accepted = 2; al.gainDb = 0;
            run(12.0);
        };
        fmRig(OFF);
        check("FM rig: on the aligned HD", b.status().state == HD && b.status().toHd == 1);
        watch(); al.offsetFrames = OFF + 441; run(1.0);       // the creep direction (forward)
        check("FM: a 441-frame forward move: silent re-base, the HD runs on", b.status().rebases == 1 && b.status().toAnalog == 0 && smooth);
        // a small backward move while fewer than 64 frames of analog are ready (the end of a push)
        watch(); pushSecond(2048.0 / RATE); rd(2048 - 30);    // 30 frames left
        al.offsetFrames -= 10; rd(2048);
        run(0.5);
        check("FM: a small backward move with < 64 frames ready: silent (Gemini's #1)", b.status().rebases == 2 && b.status().toAnalog == 0 && smooth);
        // a forward move bigger than one push's analog: waits for a read with enough, then silent
        watch(); al.offsetFrames += 3000;
        pushSecond(2048.0 / RATE); rd(2048);
        check("FM: a 3,000-frame forward move waits (one push's analog is not enough)", b.status().rebases == 2 && b.status().state == HD);
        pushSecond(2 * 2048.0 / RATE); rd(2048);
        run(0.5);
        check("FM: ... and is made silently once two pushes are ready", b.status().rebases == 3 && b.status().toAnalog == 0 && smooth);
        // the drain cap: net forward so far 441 - 10 + 3000 = 3431 frames. Back 3000 pays it back;
        // forward 2646 (60 ms) is then fine; another 2646 would make the net 5723 > 4410 (100 ms): a fade.
        watch(); al.offsetFrames -= 3000; run(0.5);
        check("FM drain cap: a backward move pays the drain back (silent)", b.status().rebases == 4 && b.status().toAnalog == 0 && smooth);
        watch(); al.offsetFrames += 2646; pushSecond(2 * 2048.0 / RATE); rd(2048); run(0.5);
        check("FM drain cap: +60 ms with the net at 431 frames: silent", b.status().rebases == 5 && b.status().toAnalog == 0 && smooth);
        al.offsetFrames += 2646; pushSecond(2 * 2048.0 / RATE); rd(2048); run(0.5);
        check("FM drain cap: another +60 ms would drain more than 100 ms: a fade", b.status().rebases == 5 && b.status().toAnalog == 1);
        // a forward move that can't be made within 1 s (one push's analog each time): a fade
        fmRig(OFF);
        al.offsetFrames = OFF + 3000; run(1.5);
        check("FM: a forward move that finds no room within 1 s: a fade", b.status().rebases == 0 && b.status().toAnalog == 1);
        // a backward move past the back end of the analog (the reader 3.6 s behind; offset 2.05 s so the HD is still there)
        fmRig(RATE * 205 / 100);
        check("FM rig (offset 2.05 s): on the HD", b.status().state == HD);
        pushSecond(3.6);                                       // pushed, not read: the reader falls 3.6 s behind
        al.offsetFrames -= 4000; rd(2048);
        check("FM: a backward move past the analog's back end: a fade (re-aligning)", b.status().rebases == 0 && b.status().toAnalog == 1
              && b.status().reason == "re-aligning");
        // a polarity flip with the move: a fade (hdSign_ is only taken up on full analog)
        fmRig(OFF);
        al.inverted = true; al.offsetFrames = OFF + 441; run(1.0);
        check("FM: a move with a polarity flip: a fade, not a re-base", b.status().rebases == 0 && b.status().toAnalog == 1);
        // a move while fading to the HD waits, then is made silently on the HD
        b.setRestartLatency(RESTART_LATENCY); b.setOffsetTolerance(OFFSET_TOLERANCE); b.setAm(false);
        b.reset(); al = align::Status(); aW = 0; dropFrom = dropTo = -1;
        al.state = 2; al.offsetFrames = OFF; al.accepted = 2; al.gainDb = 0;
        for (int i = 0; i < 400 && b.status().state != TO_HD; i++) run(2048.0 / RATE);
        check("FM rig: fading to the HD", b.status().state == TO_HD);
        al.offsetFrames = OFF + 441; run(0.2);
        check("FM: a move during the fade: no fade back, still going to the HD", b.status().toAnalog == 0 && b.status().rebases == 0);
        watch(); run(1.0);
        check("FM: ... taken silently once fully on the HD", b.status().state == HD && b.status().rebases == 1 && b.status().toAnalog == 0);
        // "measuring" with the close pair: the early blend, then re-bases on the close pair's offset
        b.reset(); al = align::Status(); aW = 0; dropFrom = dropTo = -1;
        al.state = 1; al.accepted = 2; al.gainDb = 0; al.offsetFrames = OFF;
        al.closePair = true; al.closeOffset = OFF; al.closeEpoch = 0; al.epoch = 0;
        run(12.0);
        check("FM \"measuring\": the early blend on the close pair", b.status().state == HD && b.status().reason == "HD is good (early)");
        watch(); al.closeOffset = OFF + 441; run(1.0);
        check("FM \"measuring\": a close-pair move: silent re-base", b.status().rebases == 1 && b.status().toAnalog == 0 && smooth);
        al.closeOffset = OFF + 441 + 5000; run(1.0);
        check("FM \"measuring\": a close-pair move over 100 ms: a fade", b.status().rebases == 1 && b.status().toAnalog == 1);
        b.reset(); al = align::Status(); aW = 0;
    }
    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails;
}
