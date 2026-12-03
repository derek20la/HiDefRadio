#!/usr/bin/env python3
"""gainkeeperdiff.py - the GainKeeper comparison (macOS port, step 2a-1; harness only).

Plays a tuner and a station, second by second, and gives every reading to TWO gain watchdogs at
once: the app's Kotlin GainKeeper (gainkeeperdiff.kt) and the engine's C++ port
(core/src/gainkeeper.hpp, gainkeeperdiff.cpp). Their answers - the new gain and everything the app
reads from the keeper - must be identical, every second; the answer is then the next second's
gain, so the run goes wherever the watchdog takes it. Stops at the first difference and shows it.
Run by gainkeeperdiff.sh:

    python3 gainkeeperdiff.py <kotlin command> <c++ command> [runs] [first seed]

The station model is rough on purpose - it is there to drive the watchdog through all its rules,
not to be a radio: the peak rises with the gain (on AM it flattens above 30 dB); the HD's MER is
best at one gain and falls off on either side, steeply above an "overload" gain; the HD syncs
only where the MER allows, and some stations never sync at the tune's gain (rule 4); AM sends a
BER reading a second, bad when overloaded (the BER try); the analog's quieting (FM) / C/N (AM)
gets worse when overloaded (rule 4's check). Plus clips and full-scale bursts (rule 1), slow
fades, readings without samples, restarts, and jumps in time (ceilings and blocks running out).
At the end: how often each rule fired, from the answers.
"""
import random
import subprocess
import sys

# The RTL-SDR Blog V4's (R828D) gain steps, tenths of a dB - as the app gets them.
V4_STEPS = [0, 9, 14, 27, 37, 77, 87, 125, 144, 157, 166, 197, 207, 229, 254, 280, 297, 328,
            338, 364, 372, 386, 402, 421, 434, 439, 445, 480, 496]
# An E4000's - a different set of steps, for variety.
E4K_STEPS = [-10, 15, 40, 65, 90, 115, 140, 165, 190, 215, 240, 290, 340, 420]


class Side:
    """One watchdog, as a program: a line in, a line out."""

    def __init__(self, cmd):
        self.p = subprocess.Popen(cmd, shell=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  text=True, bufsize=1)

    def send(self, line):
        self.p.stdin.write(line + "\n")

    def flush(self):
        self.p.stdin.flush()

    def answer(self):
        a = self.p.stdout.readline()
        if not a:
            sys.exit("a watchdog program stopped (see its messages above)")
        return a.strip()

    def close(self):
        self.p.stdin.close()
        self.p.wait()


def f(x):
    """A float as text: 6 significant digits are plenty, and both sides parse the same text."""
    return "%.6g" % x


def run(rnd, sides, counts):
    """One station (a run of 10-30 minutes): returns the number of ticks."""
    steps = E4K_STEPS if rnd.random() < 0.1 else V4_STEPS
    if rnd.random() < 0.01:
        steps = []                                              # no gain steps: the keeper does nothing
    for s in sides:
        s.send("S " + " ".join(str(x) for x in steps))

    def new_station():
        st = {}
        st["am"] = rnd.random() < 0.4
        st["p0"] = rnd.uniform(-45, -5)                         # peak at 0 dB gain
        st["has_hd"] = rnd.random() < 0.75
        st["g_opt"] = rnd.uniform(5, 45)                        # best gain for the HD (dB)
        st["g_over"] = st["g_opt"] + rnd.uniform(2, 18)         # above this: overload
        st["mer_max"] = rnd.uniform(-6, 16)                     # some weak: MER below 0 (early tries)
        st["hd_dead_above"] = st["g_over"] + rnd.uniform(0, 8) if rnd.random() < 0.4 else 999  # rule 4
        st["sweep"] = st["am"] or (st["has_hd"] and rnd.random() < 0.7)
        st["am_by_hd"] = st["am"] and st["has_hd"] and rnd.random() < 0.8
        st["hd_decoding"] = rnd.random() < 0.9
        st["gain_no_effect"] = st["am"] and rnd.random() < 0.05  # (an rtl_tcp server on AM: no BER try)
        return st

    st = new_station()
    # The app's readings come as text with few decimals (MER "11.6"), so averages can land EXACTLY
    # on a threshold - where 32-bit against 64-bit arithmetic decides. So most runs round their
    # readings coarsely, to make such ties common (a float-instead-of-double slip is caught then).
    q_mer = rnd.choice([None, 0.1, 0.5, 1.0])                   # MER, quieting, C/N (dB)
    q_ber = rnd.choice([None, 0.001, 0.01])                     # BER
    q_peak = rnd.choice([None, None, 0.1])                      # peak (dBFS)

    def rq(x, q):
        return x if q is None else round(x / q) * q

    def tune_gain():
        # the tune's gain: near the HD's best (a sweep), sometimes far above it (rule 4's case)
        if not steps:
            return 0
        if rnd.random() < 0.3:
            target = st["g_over"] + rnd.uniform(0, 10)
        else:
            target = st["g_opt"] + rnd.uniform(-4, 4)
        return min(steps, key=lambda g: abs(g / 10 - target))

    now = rnd.randint(10**6, 10**9)
    gain = tune_gain()
    tuned = now
    mer_count = 0
    ber_count = 0
    locked = False
    burst = 0
    fade = 0.0
    for s in sides:
        s.send("R %d" % now)
    flush_and_compare(sides, "R %d" % now, counts, None)
    ticks = rnd.randint(600, 1800)
    prev = None
    for t in range(ticks):
        now += 1000 + rnd.randint(-30, 60)
        if rnd.random() < 0.004:
            now += rnd.randint(5000, 300000)                    # a jump in time
        # slow fades of the whole signal
        fade = max(-25.0, min(10.0, fade + rnd.gauss(0, 0.3)))
        g = gain / 10
        # the peak
        rise = g if not st["am"] or g < 30 else 30 + 0.3 * (g - 30)
        peak = st["p0"] + rise + fade + rnd.gauss(0, 1.5)
        if burst > 0:
            burst -= 1
            peak = max(peak, rnd.choice([0.0, 0.0, -0.02, -0.3, -1.0, -1.2]))
        elif rnd.random() < 0.01:
            burst = rnd.randint(2, 15)
        peak = min(peak, 0.0)
        if rnd.random() < 0.01:
            peak = -99.0                                        # no samples this second
        # the HD
        over = max(0.0, g - st["g_over"])
        mer = st["mer_max"] - 0.25 * abs(g - st["g_opt"]) - 2.0 * over + fade * 0.5 + rnd.gauss(0, 1.0)
        can_sync = st["has_hd"] and st["hd_decoding"] and g < st["hd_dead_above"] and mer > -8
        if can_sync and now - tuned > 2000:
            locked = locked or rnd.random() < 0.5               # takes a moment to sync
        else:
            locked = False
        if locked and rnd.random() < 0.05:
            locked = False                                      # a short drop-out
        if locked and not st["am"] and rnd.random() < 0.67:
            mer_count += 1                                      # one MER reading every ~1.5 s (FM)
        mer_lower = mer + rnd.gauss(-1, 1.5)
        mer_upper = mer + rnd.gauss(0, 1.5)
        if locked and st["am"]:
            ber_count += 1                                      # about one BER reading a second (AM)
        ber = min(0.5, max(0.0, 0.04 + (0.08 + 0.01 * over if over > 0 else 0) + rnd.gauss(0, 0.01)))
        if st["am"] and rnd.random() < 0.2:
            ber = rnd.uniform(0.0, 0.2)                         # noise in the readings
        quiet = -35 + (15 if over > 0 else 0) + rnd.gauss(0, 2) if not st["am"] else -99.0
        snr = 25 - (6 if over > 0 else 0) + rnd.gauss(0, 1.5) if st["am"] else -99.0
        if rnd.random() < 0.1:
            quiet = -99.0
            snr = -99.0
        if peak > -90:
            peak = min(rq(peak, q_peak), 0.0)
        mer_lower, mer_upper = rq(mer_lower, q_mer), rq(mer_upper, q_mer)
        ber = rq(ber, q_ber)
        if quiet > -90:
            quiet = rq(quiet, q_mer)
        if snr > -90:
            snr = rq(snr, q_mer)
        # what RadioService.watchGain() passes (FM: no BER try; AM: no quieting)
        am = st["am"]
        line = "T %d %d %s %d %d %s %s %d %d %d %s %d %d %s %d %s" % (
            now, gain, f(peak), locked, mer_count, f(mer_lower), f(mer_upper),
            1 if st["sweep"] else 0,                              # (Signal.gainSwept: the tune's)
            0 if am else 1, 1 if st["hd_decoding"] else 0, f(quiet), 1 if am else 0,
            ber_count if (am and not st["gain_no_effect"]) else -1, f(ber),
            1 if (am and not st["gain_no_effect"] and st["am_by_hd"]) else 0, f(snr if am else -99.0))
        for s in sides:
            s.send(line)
        a = flush_and_compare(sides, line, counts, prev)
        prev = a
        answer = int(a.split()[0])
        if answer != -1:
            gain = answer                                       # the watchdog's gain is the next second's
        # now and then: a new station (a retune) or the gain set by hand and back (a restart)
        if rnd.random() < 0.002:
            if rnd.random() < 0.6:
                st = new_station()
                gain = tune_gain()
            tuned = now
            locked = False
            for s in sides:
                s.send("R %d" % now)
            prev = flush_and_compare(sides, "R %d" % now, counts, None)
    return ticks


HISTORY = []


def flush_and_compare(sides, line, counts, prev):
    for s in sides:
        s.flush()
    answers = [s.answer() for s in sides]
    HISTORY.append((line, answers[0]))
    del HISTORY[:-12]
    if answers[0] != answers[1]:
        print("DIFFERENT ANSWERS")
        print("  the last lines (input -> Kotlin's answer):")
        for l, a in HISTORY[:-1]:
            print("    %s\n      -> %s" % (l, a))
        print("  this line: %s" % line)
        print("    Kotlin: %s" % answers[0])
        print("    C++:    %s" % answers[1])
        sys.exit(1)
    count_rules(answers[0], prev, counts)
    return answers[0]


def count_rules(a, prev, counts):
    """Which rule fired, judged from the answers (good enough to see that each one ran)."""
    v = [int(x) for x in a.split()]
    answer, trying_to, walking, ber_trying = v[0], v[1], v[2], v[3]
    downs, ups, tries, kept = v[6], v[7], v[11], v[12]
    if prev is None:
        return
    p = [int(x) for x in prev.split()]
    if walking and not p[2]:
        counts["rule 4: no-sync walk started"] += 1
    if ber_trying and not p[3]:
        counts["rule 3 (AM): BER try started"] += 1
    if trying_to >= 0 and p[1] < 0 and not walking and not ber_trying:
        counts["rule 3: MER try (or early try) started"] += 1
    if kept > p[12]:
        counts["a try was kept"] += 1
    if tries > p[11] and answer == -1:
        pass
    if answer != -1 and trying_to < 0 and p[1] >= 0:
        counts["a try / walk ended: back"] += 1
    if downs > p[6] and p[1] < 0 and not walking:
        counts["rule 1: down (overload / clip)"] += 1
    if ups > p[7] and p[1] < 0 and trying_to < 0:
        counts["rule 2: up (quiet)"] += 1
    if v[4] and not p[4]:
        counts["gainTrusted became true"] += 1


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    runs = int(sys.argv[3]) if len(sys.argv) > 3 else 300
    first = int(sys.argv[4]) if len(sys.argv) > 4 else 1
    sides = [Side(sys.argv[1]), Side(sys.argv[2])]
    counts = {k: 0 for k in ["rule 1: down (overload / clip)", "rule 2: up (quiet)",
                             "rule 3: MER try (or early try) started", "rule 3 (AM): BER try started",
                             "rule 4: no-sync walk started", "a try was kept", "a try / walk ended: back",
                             "gainTrusted became true"]}
    ticks = 0
    for seed in range(first, first + runs):
        ticks += run(random.Random(seed), sides, counts)
    for s in sides:
        s.close()
    print("IDENTICAL: %d runs (seeds %d-%d), %d ticks, every answer the same" % (runs, first, first + runs - 1, ticks))
    print("how often each rule fired:")
    for k, n in counts.items():
        print("  %7d  %s" % (n, k))


if __name__ == "__main__":
    main()
