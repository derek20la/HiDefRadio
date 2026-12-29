// Tests mismatch.hpp alone: when the analog gets a button of its own (1.5.2).
#include <cmath>
#include <cstdio>
#include "mismatch.hpp"
using namespace mismatch;

static int fails = 0;
static void check(const char *what, bool ok) { if (!ok) fails++; printf("%s %s\n", ok ? "ok  " : "FAIL", what); }

struct Sim {
    Detector d;
    double t = 0, next = 8;
    bool hd = true, rds = false, byRds = false, same = false, selected = false, on = false;
    Try x;
    Sim() { foreign(); }
    void foreign() { x = Try(); x.corr = 0.06f; x.hdCover = 1; x.quietDb = -30; x.analogDb = x.hdDb = -15; x.clipped = 0; }
    void own() { foreign(); x.accepted = true; x.corr = 0.95f; }
    // Runs `secs`; returns the time the answer changed, or -1.
    double run(double secs) {
        double changed = -1;
        for (double end = t + secs; t < end; t += 0.1) {
            d.tick(t, rds, hd);
            if (hd && t >= next) { next = t + 2; x.t = t; d.onTry(x); }
            bool now = d.decide(byRds, same, selected);
            if (now != on) { on = now; changed = t; }
        }
        return changed;
    }
};
// Exactly n more tries.
static void tries(Sim &s, int n) { for (int i = 0; i < n; i++) { s.next = s.t; s.run(0.05); } }
template <class F> static bool never(F change) { Sim s; change(s); s.run(180); return !s.on; }

int main() {
    { Sim s; double at = s.run(60); printf("     on after %.0f s\n", at); check("two stations: on after 30-45 s", at >= 38 && at <= 45); }
    check("r 0.22 is no evidence", never([](Sim &s) { s.x.corr = 0.22f; }));
    check("a search near the expected offset is no evidence", never([](Sim &s) { s.x.fullSearch = false; }));
    check("70 % of the HD there is no evidence", never([](Sim &s) { s.x.hdCover = 0.7f; }));
    check("a noisy analog is no evidence", never([](Sim &s) { s.x.quietDb = -18; }));
    check("quieting not measured yet (-99) is no evidence", never([](Sim &s) { s.x.quietDb = -99; }));
    check("a silent analog is no evidence", never([](Sim &s) { s.x.analogDb = -48; }));
    check("a silent HD is no evidence", never([](Sim &s) { s.x.hdDb = -60; }));
    check("an overloaded dongle is no evidence", never([](Sim &s) { s.x.clipped = 0.05f; }));
    check("an RDS code: the rule without RDS stays out", never([](Sim &s) { s.rds = true; }));
    check("'the same station' (RDS): never", never([](Sim &s) { s.same = true; }));
    check("a true match: never", never([](Sim &s) { s.own(); }));

    { Sim s; s.run(25); s.x.corr = 0.26f; s.run(2); s.foreign(); double at = s.run(60);
      check("r 0.26 once: the count starts over", at >= 25 + 30); }
    { Sim s; s.run(25); s.x.corr = 0.22f; s.run(6); s.foreign(); double at = s.run(60);
      check("r 0.22 for 6 s: neither for nor against", at > 0 && at < 52); }
    { Sim s; s.run(60); s.rds = true; s.run(30); check("RDS arriving afterwards: stays", s.on);
      s.same = true; s.run(1); check("... until it says 'the same station'", !s.on); }
    { Sim s; s.run(60); s.own(); s.run(1.5); bool one = s.on; s.run(4); check("off after two matches, not after one", one && !s.on); }

    { Sim s; s.own(); s.run(30); s.foreign(); s.run(45); check("a 45 s local break after a match: nothing", !s.on);
      s.own(); s.run(10); check("... and nothing after it", !s.on);
      s.foreign(); double t0 = s.t, at = s.run(120); check("driving from the station's own analog into another: after 60-70 s", at - t0 >= 60 && at - t0 <= 70);
      s.own(); s.run(6); check("... and back: off", !s.on); }

    { Sim s; s.run(60); s.hd = false; double t0 = s.t, at = s.run(90);
      check("60 s without HD: off", !s.on && at - t0 > 58 && at - t0 < 61);
      s.hd = true; s.run(20); check("... the HD back: the count starts over", !s.on); s.run(30); check("... and on again", s.on); }
    { Sim s; s.run(60); s.selected = true; s.hd = false; s.run(600); check("analog selected, 10 min without HD: stays", s.on);
      s.selected = false; double t0 = s.t, at = s.run(90); check("... HD1 tapped then: 60 s from there", at - t0 > 58 && at - t0 < 61); }

    { Sim s; s.byRds = s.rds = true; s.run(1); check("by RDS: at once", s.on);
      s.byRds = false; s.run(1); check("... the contest ends: off", !s.on); }
    { Sim s; s.byRds = s.rds = true; s.run(1); s.selected = true; s.run(1); s.byRds = false; s.run(60);
      check("the contest ends while the analog is selected: stays", s.on);
      s.own(); s.run(6); check("... until a match", !s.on); }
    { Sim s; s.byRds = s.rds = true; s.hd = false; s.run(70); check("by RDS without HD: off after 60 s", !s.on);
      s.hd = true; s.run(1); check("... and on when the HD comes", s.on && s.d.hdSeen()); }
    { Sim s; s.run(60); s.d.leaveAuto(); s.run(1); check("the source left Auto: off", !s.on); s.run(45); check("... back in Auto: counted from the start", s.on); }
    { Sim s; s.run(60); s.d.newTune(); check("a new tune: everything forgotten", !s.d.decide(false, false, false) && s.d.count() == 0 && !s.d.hdSeen()); }

    // Matches count only close together.
    { Sim s; s.run(60); s.own(); tries(s, 1); s.foreign(); s.x.corr = 0.22f; s.run(60); s.own(); tries(s, 1); check("two matches a minute apart, doubtful tries between: stays", s.on);
      tries(s, 1); check("... off with the next one", !s.on); }
    { Sim s; s.run(60); s.own(); tries(s, 1); s.foreign(); s.x.corr = 0.28f; tries(s, 1); s.own(); tries(s, 1); check("a weak likeness between two matches: off all the same", !s.on); }
    { Sim s; s.own(); s.run(20); s.foreign(); s.x.quietDb = -15; s.byRds = s.rds = true; s.run(60); s.selected = true; s.run(2); s.byRds = false; s.run(2);
      s.own(); tries(s, 1); check("held, one stray match long after the first ones: stays", s.on); tries(s, 1); check("... two: off", !s.on); }
    // Thresholds, each just inside and just outside.
    { auto ev = [](float r, float cover, float quiet, float an, float hd, float clipped) { Try x; x.corr = r; x.hdCover = cover; x.quietDb = quiet; x.analogDb = an; x.hdDb = hd; x.clipped = clipped; return evidence(x); };
      check("the limits: just inside", ev(0.199f, 0.80f, -20, -40, -40, 0.0099f));
      check("... just outside", !ev(0.20f, 0.80f, -20, -40, -40, -1) && !ev(0.199f, 0.79f, -20, -40, -40, -1) && !ev(0.199f, 0.80f, -19.9f, -40, -40, -1)
            && !ev(0.199f, 0.80f, -98, -40, -40, -1) && !ev(0.199f, 0.80f, -20, -40.1f, -40, -1) && !ev(0.199f, 0.80f, -20, -40, -40.1f, -1) && !ev(0.199f, 0.80f, -20, -40, -40, 0.01f)); }
    // The clip share: the last 10 s, or what there is since the tune.
    { ClipShare c; check("no samples yet: 0", c.mean() == 0.f); auto sec = [&](double share) { for (int i = 0; i < 11; i++) c.add(1000, 1000 * share, 11000); };
      sec(0.02); sec(0); check("2 s after the tune: their mean", std::fabs(c.mean() - 0.01f) < 1e-4f);
      for (int i = 0; i < 7; i++) sec(0); check("... after 9 s", std::fabs(c.mean() - 0.02f / 9) < 1e-4f);
      for (int i = 0; i < 3; i++) sec(0); check("... forgotten after 12 s", c.mean() == 0.f); }
    { Detector d; d.tick(0, false, true); Try x; x.corr = 0.05f; x.hdCover = 1; x.quietDb = -30; x.analogDb = x.hdDb = -15; x.clipped = 0;
      for (int i = 0; i < 20; i++) { x.t = 10 + i; d.onTry(x); } d.tick(30, false, true); check("20 tries in 19 s: not yet", !d.decide(false, false, false));
      x.t = 40; d.onTry(x); d.tick(40, false, true); check("... with 30 s between the first and the last: on", d.decide(false, false, false)); }
    // No whole second of HD yet.
    { Detector d; Try x; x.corr = 0.05f; x.hdCover = 0.9f; x.quietDb = -30; x.analogDb = x.hdDb = -15; x.clipped = 0; bool any = false;
      for (int i = 0; i < 25; i++) { x.t = 2 * i; d.tick(x.t, false, false); d.onTry(x); any |= d.decide(false, false, false); }
      check("the HD only in bits: no answer without a button", !any); d.tick(50, false, true); check("... on with the first whole second", d.decide(false, false, false)); }
    { Sim s; s.byRds = s.rds = s.selected = true; s.hd = false; s.run(70); check("by RDS, 'stay on the analog', no HD at all: off after 60 s", !s.on); }
    { Sim s; s.byRds = s.rds = s.selected = true; s.run(5); s.d.leaveAuto(); s.d.enterAuto(); check("back in Auto: no button before the HD is back", !s.d.hdSeen());
      s.hd = false; s.on = true; s.run(70); check("... and without HD it is over after 60 s, 'stay on the analog' or not", !s.on);
      s.hd = true; s.run(1); check("... the HD back: the button too", s.on && s.d.hdSeen()); }
    // The source left Auto for ten minutes without ticks (Digital only).
    { Sim s; s.byRds = s.rds = true; s.run(5); s.d.leaveAuto(); s.t += 600; s.d.enterAuto(); s.hd = false; s.on = false; s.run(1); check("back in Auto after 10 min: the 60 s start again", s.on); }

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
