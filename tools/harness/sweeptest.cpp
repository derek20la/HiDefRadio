// sweeptest.cpp - the gain sweep's sequencer and .csv rows (core/src/sweep.hpp; T3-pre, build 64),
// alone: no recording, no engine. Plays the app's and the engine's part second by second - hands
// over the files when asked, "retunes" when asked, ends each IQ file at its length - and checks
// that the steps, gains, timings and file names are the plan's, that every way of failing ends
// the sweep with a message (so the app restores the radio), and that the .csv rows fit their
// header. Prints "all N passed" or each failure; exit 1 if any failed.
// 1.5.2: also the Dense and Latency plans - the grids, the shuffle, the reference steps' places,
// the pre-scan's rules (reference gain, latency gains) and its file, the toggles and the gain log,
// and the .csv's clip-rate and RMS columns.
//
//   build/sweeptest
#include "sweep.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

static int g_checks = 0, g_failed = 0;

static void check(bool ok, const std::string &what) {
    g_checks++;
    if (!ok) { g_failed++; printf("FAIL %s\n", what.c_str()); }
}

static int columns(const std::string &line) {
    int n = 1;
    for (char c : line) if (c == ',') n++;
    return n;
}

// One whole sweep that goes to plan. Returns the steps' names, in order.
static std::vector<std::string> runToPlan(bool am, int *seconds, std::string *message) {
    sweep::Sequencer s;
    std::vector<std::string> names;
    int64_t now = 1000;
    check(s.start(am, now), "start");
    check(!s.start(am, now), "a second start is refused while one runs");
    int recordedFor = -1, iqLeft = -1, rows = 0, gainSet = -1;
    for (int t = 0; t < 2000 && s.running(); t++, now += 1000) {
        sweep::In in;
        in.nowMs = now;
        if (iqLeft == 0) { in.iqEnded = true; in.iqReason = sweep::REASON_LIMIT; iqLeft = -1; }
        sweep::Out o = s.tick(in);
        if (o.setGainTenths >= 0) gainSet = o.setGainTenths;
        if (o.action == sweep::OPEN_FILES) { names.push_back(o.name); s.filesReady(); }
        if (o.action == sweep::RETUNE_AUTO) {
            check(s.step() == 0, "RETUNE_AUTO only for step 0");
            int secs = 0;
            check(s.streamStarted(now + 500, &secs), "step 0 records from the new stream");
            iqLeft = secs; recordedFor = secs;
            rows++;                                   // the engine's 0 s row, at the file's start
            check(secs == sweep::plan(am)[0].seconds, "step 0's length");
        }
        if (o.startIq) {
            const sweep::Step &p = sweep::plan(am)[s.step()];
            check(o.iqSeconds == p.seconds, "step " + std::to_string(s.step()) + "'s length");
            check(gainSet == p.gainTenths, "step " + std::to_string(s.step()) + "'s gain was set before its file");
            iqLeft = o.iqSeconds; recordedFor = o.iqSeconds;
            rows++;                                   // the engine's 0 s row, at the file's start
        }
        if (o.writeRow) rows++;
        if (iqLeft > 0) iqLeft--;
        if (o.action == sweep::RESTORE) *message = o.message;
    }
    (void)recordedFor;
    *seconds = rows;
    check(!s.running(), "the sweep ends");
    return names;
}

// A whole Dense or Latency run that goes to plan, with `scan` handed over as the pre-scan in step
// 0's retune. Fills the steps' names (and third files), the gains set before each file, the gain
// calls logged, and the rows; returns the sequencer's step list after the pre-scan.
struct Run {
    std::vector<std::string> names, logNames;
    std::vector<int> fileGains;                 // the gain set before each file (-1 = Auto)
    std::vector<sweep::Out> gainCalls;          // the logged gain calls, in order
    std::vector<double> callT;                  // ... their second in the file (-1 = before it)
    std::vector<sweep::Step> steps;
    int rows = 0;
    std::string message, prescan;
    sweep::Reference ref;
    sweep::Pair pair{0, 0};
};
static Run runKind(sweep::Kind kind, bool am, const std::vector<sweep::ScanPoint> &scan, uint32_t seed) {
    Run r;
    sweep::Sequencer s;
    int64_t now = 1000;
    check(s.start(kind, am, now, seed), "start");
    int iqLeft = -1, gainSet = -1;
    bool recording = false;
    for (int t = 0; t < 3000 && s.running(); t++, now += 1000) {
        sweep::In in;
        in.nowMs = now;
        if (iqLeft == 0) { in.iqEnded = true; in.iqReason = sweep::REASON_LIMIT; iqLeft = -1; recording = false; }
        sweep::Out o = s.tick(in);
        if (o.setGainTenths >= 0) gainSet = o.setGainTenths;
        if (o.logGain) { r.gainCalls.push_back(o); r.callT.push_back(recording ? o.rowT : -1); }
        if (o.action == sweep::OPEN_FILES) { r.names.push_back(o.name); r.logNames.push_back(o.logName); s.filesReady(); }
        if (o.action == sweep::RETUNE_AUTO) {
            if (kind != sweep::STANDARD) {
                check(s.wantsPrescan(), "the pre-scan is wanted in step 0's retune");
                const std::vector<int> g = s.prescanGains();
                check(g.size() == 14 && g.front() == 496 && g.back() == 0, "the pre-scan goes high to low over the grid");
                r.prescan = s.setPrescan(scan);
                check(!s.wantsPrescan(), "... and only once");
            } else {
                check(!s.wantsPrescan(), "Standard: no pre-scan");
            }
            int secs = 0;
            check(s.streamStarted(now + 500, &secs), "step 0 records from the new stream");
            iqLeft = secs; recording = true;
            r.fileGains.push_back(-1);
            r.rows++;
        }
        if (o.startIq) {
            check(o.iqSeconds == s.current().seconds, "step " + std::to_string(s.step()) + "'s length");
            r.fileGains.push_back(gainSet);
            iqLeft = o.iqSeconds; recording = true;
            r.rows++;
        }
        if (o.writeRow) r.rows++;
        if (iqLeft > 0) iqLeft--;
        if (o.action == sweep::RESTORE) r.message = o.message;
        if (s.running()) { r.steps = s.stepList(); r.ref = s.reference(); r.pair = s.pair(); }
    }
    check(!s.running(), "the run ends");
    return r;
}

// A pre-scan: every grid gain read, clipping from `clipFrom` up (rate 1e-3), clean below it.
static std::vector<sweep::ScanPoint> scanClipFrom(bool am, int clipFrom) {
    std::vector<sweep::ScanPoint> v;
    for (int g : sweep::grid(am)) {
        sweep::ScanPoint p;
        p.gainTenths = g; p.ok = true; p.readMs = 60;
        p.clipRate = clipFrom >= 0 && g >= clipFrom ? 1e-3 : 0.0;
        p.rmsDbfs = -30 + g / 10.0; p.peakDbfs = std::min(0.0, -12 + g / 10.0);
        v.push_back(p);
    }
    return v;
}
static sweep::ScanPoint *at(std::vector<sweep::ScanPoint> &v, int g) {
    for (auto &p : v) if (p.gainTenths == g) return &p;
    return nullptr;
}

int main() {
    // ---- the plan, the space, the names ----
    check(sweep::plan(false).size() == 8 && sweep::plan(true).size() == 8, "8 steps on FM and AM");
    check(sweep::plan(false)[3].gainTenths == 144 && sweep::plan(true)[1].gainTenths == 364, "the shuffled gains");
    check(sweep::plan(false)[7].gainTenths == sweep::plan(false)[1].gainTenths, "FM step 7 = step 1's gain (drift check)");
    check(sweep::plan(true)[7].gainTenths == sweep::plan(true)[1].gainTenths, "AM step 7 = step 1's gain");
    const long long fm = sweep::bytesNeeded(false), am = sweep::bytesNeeded(true);
    check(fm > 530000000LL && fm < 545000000LL, "FM needs ~536 MB (" + std::to_string(fm) + ")");
    check(am > 770000000LL && am < 785000000LL, "AM needs ~774 MB (" + std::to_string(am) + ")");
    check(sweep::suffix(0, -1) == "sweep0_auto", "name sweep0_auto");
    check(sweep::suffix(3, 144) == "sweep3_14.4dB", "name sweep3_14.4dB");
    check(sweep::suffix(5, 87) == "sweep5_8.7dB", "name sweep5_8.7dB");
    check(sweep::gainText(-1) == "Auto" && sweep::gainText(402) == "40.2 dB", "progress gain text");

    // ---- a whole FM sweep and a whole AM sweep, to plan ----
    for (int a = 0; a < 2; a++) {
        const bool isAm = a == 1;
        int rows = 0;
        std::string message;
        std::vector<std::string> names = runToPlan(isAm, &rows, &message);
        const auto &p = sweep::plan(isAm);
        check(names.size() == p.size(), std::string(isAm ? "AM" : "FM") + ": a file pair per step");
        for (size_t i = 0; i < names.size() && i < p.size(); i++)
            check(names[i] == sweep::suffix((int)i, p[i].gainTenths), "name of step " + std::to_string(i));
        int planned = 0;
        for (const auto &st : p) planned += st.seconds;
        check(rows == planned, std::string(isAm ? "AM" : "FM") + ": a .csv row per recorded second ("
              + std::to_string(rows) + " of " + std::to_string(planned) + ")");
        check(message.find("done") != std::string::npos, "ends with \"done\": " + message);
    }

    // ---- the ways it can end early: each ends with RESTORE and a message ----
    {   // the IQ file ends for another reason (the radio stopped, the storage ...)
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(false, now);
        s.tick({now += 1000});                 // OPEN_FILES
        s.filesReady();
        s.tick({now += 1000});                 // RETUNE_AUTO
        int secs = 0;
        s.streamStarted(now, &secs);
        s.tick({now += 1000});
        sweep::In in{now += 1000, true, 5};
        sweep::Out o = s.tick(in);
        check(o.action == sweep::RESTORE && !s.running(), "IQ ended early -> RESTORE");
        check(o.message.find("changed station") != std::string::npos, "... saying why: " + o.message);
        check(!o.stopIq, "... nothing left to stop");
    }
    {   // the files never come
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(true, now);
        sweep::Out o;
        for (int t = 0; t < 60 && s.running(); t++) o = s.tick({now += 1000});
        check(o.action == sweep::RESTORE && !s.running(), "no files -> RESTORE after the timeout");
    }
    {   // the station never comes back after the retune
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(false, now);
        s.tick({now += 1000});
        s.filesReady();
        sweep::Out o;
        for (int t = 0; t < 90 && s.running(); t++) o = s.tick({now += 1000});
        check(o.action == sweep::RESTORE && !s.running(), "no stream -> RESTORE after the timeout");
    }
    {   // the IQ file can't start (the engine says so): ends at the next tick, nothing to stop
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(false, now);
        s.tick({now += 1000});
        s.filesReady();
        s.tick({now += 1000});
        int secs = 0;
        s.streamStarted(now, &secs);
        s.failed("its IQ file could not start (2)");
        sweep::Out o;
        check(s.takeFailure(o) && o.action == sweep::RESTORE, "a failed start -> RESTORE");
        check(o.stopIq, "... and the file is ended if it recorded");
    }
    {   // Cancel: over at once, nothing more asked
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(false, now);
        s.cancel();
        check(!s.running() && s.tick({now += 1000}).action == sweep::NONE, "Cancel: nothing more asked");
        check(s.start(false, now), "a new sweep after Cancel");
    }
    {   // a stream started while no sweep waits for it changes nothing
        sweep::Sequencer s;
        int secs = 0;
        check(!s.streamStarted(5000, &secs), "streamStarted() without a sweep does nothing");
    }

    // ---- the .csv ----
    const std::string header = sweep::csvHeader();
    const int cols = columns(header.substr(0, header.size() - 1));
    const std::string fmSignal = "synced=1\nmode=MP1\nmerLower=8.2\nmerUpper=7.9\nber=0.012000\ncrcErrors=3\n"
        "gainDb=28.0\ngainAuto=0\npeakDbfs=-6.5\ngainRemembered=0\nam=0\nfmQuietDb=41.2\n"
        "blendState=hd\nalignState=ok\nalignMs=4321.5\nalignCorr=0.950\nalignCount=4\nalignTries=5\n";
    const std::string fmRow = sweep::csvRow(fmSignal, "off", "14:22:07", 12.0, 3, 0.0000123, -12.34);
    check(columns(fmRow.substr(0, fmRow.size() - 1)) == cols, "an FM row has the header's columns");
    check(fmRow.find("14:22:07,12,3,28.0,manual,1,MP1,8.2,7.9,0.012000,3,-6.5,41.2,,off,hd,4321.5,0.950,4,5")
          == 0, "the FM row: " + fmRow);
    check(fmRow.size() > 17 && fmRow.substr(fmRow.size() - 17) == ",0.0000123,-12.3\n", "the FM row's clip rate and RMS: " + fmRow);
    check(header.find(",clip_rate,rms_dbfs\n") != std::string::npos, "the header ends with clip_rate, rms_dbfs");
    const std::string amSignal = "synced=0\nmode=MA1\nmerLower=0.0\nmerUpper=0.0\nber=-1.000000\ncrcErrors=0\n"
        "gainDb=36.4\ngainAuto=1\npeakDbfs=-99.0\ngainRemembered=1\nam=1\nfmQuietDb=-99.0\namSnrDb=31.0\n"
        "blendState=analog\nalignMs=0.0\nalignCorr=0.000\nalignCount=0\nalignTries=2\n";
    const std::string amRow = sweep::csvRow(amSignal, "28.0->25.4 trying", "09:00:00", 0.0, 0, -1, 0);
    check(columns(amRow.substr(0, amRow.size() - 1)) == cols, "an AM row has the header's columns");
    check(amRow.find("09:00:00,0,0,36.4,remembered,0,MA1,,,,0,,,31.0,28.0->25.4 trying,analog,") == 0,
          "the AM row (no MER, no BER yet, no peak, no FM quieting): " + amRow);
    check(amRow.size() > 3 && amRow.substr(amRow.size() - 3) == ",,\n", "no samples this second: clip rate and RMS blank");
    check(sweep::csvRow("gainAuto=1\ngainRemembered=0\n", "steady", "x", 0, 0, 0, -40).find(",searched,") != std::string::npos,
          "Auto without a remembered gain = searched");


    // ==== 1.5.2: the Dense and Latency plans ====
    const std::vector<int> fmGrid = {0, 27, 37, 77, 87, 125, 144, 166, 197, 229, 280, 338, 402, 496};
    const std::vector<int> amGrid = {0, 37, 87, 125, 144, 166, 197, 229, 254, 280, 328, 364, 402, 496};
    check(sweep::grid(false) == fmGrid, "the FM grid (test plan v2.2)");
    check(sweep::grid(true) == amGrid, "the AM grid (test plan v2.2)");

    // ---- the shuffle ----
    {
        std::vector<int> a = sweep::shuffled(fmGrid, 12345), b = sweep::shuffled(fmGrid, 12345), c = sweep::shuffled(fmGrid, 777);
        std::vector<int> sorted = a;
        std::sort(sorted.begin(), sorted.end());
        check(sorted == fmGrid, "the shuffle keeps every grid gain once");
        check(a == b, "the same seed, the same order");
        check(a != c, "another seed, another order");
        check(a != fmGrid, "shuffled, not the grid's order");
    }

    // ---- the reference rule ----
    {
        auto v = scanClipFrom(false, 280);                       // FM clips from 28.0
        sweep::Reference r = sweep::chooseReference(v, false);
        check(r.rule == sweep::REF_NORMAL && r.firstClipTenths == 280 && r.gainTenths == 197,
              "FM clips from 28.0: reference 19.7 (<= 22.0) (" + std::to_string(r.gainTenths) + ")");
        at(v, 197)->clipRate = 5e-5;                             // 19.7 neither clean nor clipping
        r = sweep::chooseReference(v, false);
        check(r.rule == sweep::REF_NORMAL && r.gainTenths == 166, "19.7 not clean: reference 16.6");
        at(v, 166)->ok = false;                                  // 16.6 not read: skipped
        r = sweep::chooseReference(v, false);
        check(r.gainTenths == 144, "16.6 not read: reference 14.4");

        v = scanClipFrom(true, 496);                             // AM clips only at 49.6
        r = sweep::chooseReference(v, true);
        check(r.rule == sweep::REF_NORMAL && r.gainTenths == 229, "AM capped at 22.9 (" + std::to_string(r.gainTenths) + ")");
        v = scanClipFrom(true, 197);                             // AM clips from 19.7
        r = sweep::chooseReference(v, true);
        check(r.rule == sweep::REF_NORMAL && r.gainTenths == 125, "AM clips from 19.7: reference 12.5 (<= 13.7)");

        r = sweep::chooseReference(scanClipFrom(false, -1), false);
        check(r.rule == sweep::REF_NONE_CLIPS && r.gainTenths == 166 && r.firstClipTenths == -1, "FM nothing clips: 16.6");
        r = sweep::chooseReference(scanClipFrom(true, -1), true);
        check(r.rule == sweep::REF_NONE_CLIPS && r.gainTenths == 229, "AM nothing clips: 22.9");

        r = sweep::chooseReference(scanClipFrom(false, 37), false);  // clean only 0.0 and 2.7
        check(r.rule == sweep::REF_CLIPS_LOW && r.gainTenths == 27, "FM clips from 3.7: the highest clean gain, 2.7");
        r = sweep::chooseReference(scanClipFrom(true, 0), true);
        check(r.rule == sweep::REF_CLIPS_LOW && r.gainTenths == 0, "AM clips everywhere: 0.0");
        r = sweep::chooseReference(scanClipFrom(false, 77), false);  // 0.0 is 7.7 below: the rule holds
        check(r.rule == sweep::REF_NORMAL && r.gainTenths == 0, "FM clips from 7.7: 0.0 (>= 6 dB below)");

        r = sweep::chooseReference({}, false);
        check(r.rule == sweep::REF_NO_READ && r.gainTenths == 87, "FM no reading: 8.7");
        v = scanClipFrom(true, 280);
        for (auto &p : v) p.ok = false;
        r = sweep::chooseReference(v, true);
        check(r.rule == sweep::REF_NO_READ && r.gainTenths == 229, "AM nothing read: 22.9");
    }

    // ---- the latency gains ----
    {
        sweep::Pair p = sweep::latencyPair(scanClipFrom(false, 280), false);
        check(p.lo == 37 && p.hi == 144, "FM latency 3.7 <-> 14.4");
        p = sweep::latencyPair(scanClipFrom(true, 280), true);
        check(p.lo == 87 && p.hi == 229, "AM latency 8.7 <-> 22.9");
        p = sweep::latencyPair(scanClipFrom(false, 144), false);     // 14.4 clips: 12.5, and ~1.8 -> 2.7
        check(p.lo == 27 && p.hi == 125, "FM 14.4 clips: 2.7 <-> 12.5 (" + std::to_string(p.lo) + "/" + std::to_string(p.hi) + ")");
        p = sweep::latencyPair(scanClipFrom(true, 229), true);       // 22.9 clips: 19.7, and ~5.5 -> 3.7
        check(p.lo == 37 && p.hi == 197, "AM 22.9 clips: 3.7 <-> 19.7 (" + std::to_string(p.lo) + "/" + std::to_string(p.hi) + ")");
        p = sweep::latencyPair({}, false);
        check(p.lo == 37 && p.hi == 144, "nothing read: the usual two");
    }

    // ---- the pre-scan's file ----
    {
        auto v = scanClipFrom(false, 280);
        std::reverse(v.begin(), v.end());                        // as read: high to low
        at(v, 402)->ok = false;
        const std::string f = sweep::prescanCsv(v, false, sweep::DENSE);
        const int hcols = columns(f.substr(0, f.find('\n')));
        int lines = 0, bad = 0;
        for (size_t a = 0; a < f.size(); ) {
            size_t e = f.find('\n', a);
            if (columns(f.substr(a, e - a)) != hcols) bad++;
            lines++; a = e + 1;
        }
        check(lines == 15 && bad == 0, "prescan.csv: a header and 14 rows, all with its columns");
        check(f.find("19.7,1,0.0000000,-10.3,0.0,60,reference (normal)\n") != std::string::npos, "the reference's row: " + f);
        check(f.find("28.0,1,0.0010000,") != std::string::npos && f.find(",first_clip\n") != std::string::npos, "the first clip's row");
        check(f.find("40.2,0,,,,60,\n") != std::string::npos, "a gain not read: blank figures");
        check(f.find("49.6,") < f.find("0.0,1,"), "rows in the order read");
        const std::string l = sweep::prescanCsv(scanClipFrom(false, 280), false, sweep::LATENCY);
        check(l.find(",latency_low\n") != std::string::npos && l.find(",latency_high\n") != std::string::npos
              && l.find("reference") == std::string::npos, "Latency: its two gains marked, no reference");
    }

    // ---- names ----
    check(sweep::stepName(sweep::DENSE, 0, {-1, 45}) == "sweepD0_auto", "name sweepD0_auto");
    check(sweep::stepName(sweep::DENSE, 3, {144, 15}) == "sweepD3_14.4dB", "name sweepD3_14.4dB");
    check(sweep::stepName(sweep::DENSE, 5, {87, 15, true}) == "sweepD5_8.7dB_ref", "name sweepD5_8.7dB_ref");
    check(sweep::stepName(sweep::LATENCY, 0, {-1, 10}) == "latency0_auto", "name latency0_auto");
    check(sweep::stepName(sweep::LATENCY, 1, {37, 30, false, 144}) == "latency_3.7-14.4dB", "name latency_3.7-14.4dB");
    check(sweep::stepName(sweep::STANDARD, 3, {144, 20}) == "sweep3_14.4dB", "Standard names as before");

    // ---- what the plans need ----
    {
        const long long dfm = sweep::bytesNeeded(sweep::DENSE, false), dam = sweep::bytesNeeded(sweep::DENSE, true);
        const long long lfm = sweep::bytesNeeded(sweep::LATENCY, false);
        check(dfm > 930000000LL && dfm < 945000000LL, "Dense FM needs ~0.94 GB (315 s) (" + std::to_string(dfm) + ")");
        check(dam > 1245000000LL && dam < 1260000000LL, "Dense AM needs ~1.25 GB (420 s) (" + std::to_string(dam) + ")");
        check(lfm > 118000000LL && lfm < 121000000LL, "Latency needs ~119 MB (40 s) (" + std::to_string(lfm) + ")");
        check(sweep::bytesNeeded(sweep::STANDARD, true) == sweep::bytesNeeded(true), "Standard as before");
        check(sweep::secondsNeeded(sweep::DENSE, false) == 415 && sweep::secondsNeeded(sweep::DENSE, true) == 520,
              "Dense takes ~7 min FM, ~8.7 min AM");
        check(sweep::secondsNeeded(sweep::LATENCY, true) == 55, "Latency takes ~1 min");
    }

    // ---- whole Dense runs, FM and AM ----
    for (int a = 0; a < 2; a++) {
        const bool isAm = a == 1;
        const std::string band = isAm ? "AM " : "FM ";
        Run r = runKind(sweep::DENSE, isAm, scanClipFrom(isAm, 280), 4242);
        const int ref = isAm ? 197 : 197;                        // clips from 28.0: <= 22.0 (AM also <= 22.9)
        check(r.ref.gainTenths == ref, band + "the reference from the pre-scan");
        check(r.names.size() == 19 && r.steps.size() == 19, band + "19 files (" + std::to_string(r.names.size()) + ")");
        check(r.message.find("Gain sweep done: 19") == 0, band + "ends with \"done\": " + r.message);
        int planned = 0;
        for (const auto &st : r.steps) planned += st.seconds;
        check(planned == (isAm ? 420 : 315), band + "IQ seconds");
        check(r.rows == planned, band + "a .csv row per recorded second (" + std::to_string(r.rows) + " of " + std::to_string(planned) + ")");
        check(r.steps[0].gainTenths == -1 && r.steps[0].seconds == (isAm ? 60 : 45), band + "step 0 Auto, as Standard's");
        const int refAt[4] = {5, 10, 15, 18};
        std::vector<int> gridSeen;
        for (size_t i = 1; i < r.steps.size(); i++) {
            const bool shouldRef = i == 5 || i == 10 || i == 15 || i == 18;
            check(r.steps[i].ref == shouldRef, band + "step " + std::to_string(i) + (shouldRef ? " is" : " isn't") + " a reference step");
            check(r.steps[i].seconds == (isAm ? 20 : 15), band + "step " + std::to_string(i) + "'s length");
            if (shouldRef) check(r.steps[i].gainTenths == ref, band + "reference step " + std::to_string(i) + "'s gain");
            else gridSeen.push_back(r.steps[i].gainTenths);
        }
        (void)refAt;
        std::vector<int> sortedSeen = gridSeen;
        std::sort(sortedSeen.begin(), sortedSeen.end());
        check(sortedSeen == sweep::grid(isAm), band + "every grid gain once");
        check(gridSeen == sweep::shuffled(sweep::grid(isAm), 4242), band + "in the seed's shuffled order");
        for (size_t i = 0; i < r.names.size() && i < r.steps.size(); i++)
            check(r.names[i] == sweep::stepName(sweep::DENSE, (int)i, r.steps[i]), band + "name of step " + std::to_string(i));
        check(r.logNames.size() == 19 && r.logNames[0] == "sweepD0_auto_prescan", band + "step 0 has the pre-scan file");
        bool othersNone = true;
        for (size_t i = 1; i < r.logNames.size(); i++) if (!r.logNames[i].empty()) othersNone = false;
        check(othersNone, band + "no third file after step 0");
        check(r.names.size() > 5 && r.names[5].find("_ref") != std::string::npos, band + "step 5's name says ref: " + (r.names.size() > 5 ? r.names[5] : ""));
        check(r.fileGains.size() == 19, band + "a file per step");
        bool gainsOk = true;
        for (size_t i = 0; i < r.fileGains.size() && i < r.steps.size(); i++) if (r.fileGains[i] != r.steps[i].gainTenths) gainsOk = false;
        check(gainsOk, band + "each step's gain set before its file");
        check(r.gainCalls.empty(), band + "no gain calls logged");
        check(r.prescan.find("reference (normal)") != std::string::npos, band + "the pre-scan's text came back");
    }
    // ---- whole Light runs, FM and AM ----
    for (int a = 0; a < 2; a++) {
        const bool isAm = a == 1;
        const std::string band = isAm ? "Light AM " : "Light FM ";
        Run r = runKind(sweep::LIGHT, isAm, scanClipFrom(isAm, 280), 99);
        check(r.ref.gainTenths == 197, band + "the reference from the (whole-grid) pre-scan");
        check(r.names.size() == 10 && r.steps.size() == 10, band + "10 files (" + std::to_string(r.names.size()) + ")");
        int planned = 0;
        for (const auto &st : r.steps) planned += st.seconds;
        check(planned == (isAm ? 220 : 165), band + "IQ seconds (" + std::to_string(planned) + ")");
        check(r.rows == planned, band + "a .csv row per recorded second");
        check(r.steps[0].gainTenths == -1 && r.steps[0].seconds == (isAm ? 40 : 30), band + "step 0 Auto, FM 30 s / AM 40 s");
        std::vector<int> seen;
        for (size_t i = 1; i < r.steps.size(); i++) {
            const bool shouldRef = i == 5 || i == 9;
            check(r.steps[i].ref == shouldRef, band + "step " + std::to_string(i) + (shouldRef ? " is" : " isn't") + " a reference step");
            check(r.steps[i].seconds == (isAm ? 20 : 15), band + "step " + std::to_string(i) + "'s length");
            if (shouldRef) check(r.steps[i].gainTenths == 197, band + "reference step's gain");
            else seen.push_back(r.steps[i].gainTenths);
        }
        check(seen == sweep::shuffled(sweep::lightGrid(isAm), 99), band + "its 7 gains once each, shuffled");
        bool inGrid = true;
        for (int g : sweep::lightGrid(isAm))
            if (std::find(sweep::grid(isAm).begin(), sweep::grid(isAm).end(), g) == sweep::grid(isAm).end()) inGrid = false;
        check(inGrid && sweep::lightGrid(isAm).size() == 7, band + "7 gains, all on the Dense grid");
        check(r.names[0] == "sweepL0_auto" && r.logNames[0] == "sweepL0_auto_prescan", band + "sweepL0_auto + its pre-scan file");
        check(r.names[5].find("sweepL5_19.7dB_ref") == 0, band + "step 5: " + r.names[5]);
        check(r.prescan.find("reference (normal)") != std::string::npos, band + "the pre-scan file marks the reference");
    }
    check(sweep::secondsNeeded(sweep::LIGHT, false) == 220 && sweep::secondsNeeded(sweep::LIGHT, true) == 275,
          "Light takes ~3.7 min FM, ~4.6 min AM");
    {
        const long long lf = sweep::bytesNeeded(sweep::LIGHT, false), la = sweep::bytesNeeded(sweep::LIGHT, true);
        check(lf > 488000000LL && lf < 495000000LL && la > 650000000LL && la < 660000000LL,
              "Light needs ~0.49 GB FM, ~0.66 GB AM (" + std::to_string(lf) + ", " + std::to_string(la) + ")");
    }

    {   // no pre-scan reading (e.g. direct sampling): the fallback reference
        Run r = runKind(sweep::DENSE, false, {}, 1);
        check(r.ref.rule == sweep::REF_NO_READ && r.steps.size() == 19 && r.steps[18].gainTenths == 87, "no reading: the reference 8.7");
    }

    // ---- whole Latency runs ----
    for (int a = 0; a < 2; a++) {
        const bool isAm = a == 1;
        const std::string band = isAm ? "AM " : "FM ";
        Run r = runKind(sweep::LATENCY, isAm, scanClipFrom(isAm, 280), 9);
        const int lo = isAm ? 87 : 37, hi = isAm ? 229 : 144;
        check(r.names.size() == 2 && r.names[0] == "latency0_auto" && r.names[1] == sweep::stepName(sweep::LATENCY, 1, {lo, 30, false, hi}),
              band + "two files: latency0_auto, then the latency file");
        check(r.logNames.size() == 2 && r.logNames[0] == "latency0_auto_prescan" && r.logNames[1] == r.names[1] + "_gainlog",
              band + "the pre-scan file, then the gain log");
        check(r.steps.size() == 2 && r.steps[0].seconds == 10 && r.steps[1].seconds == 30, band + "10 s Auto, then 30 s");
        check(r.rows == 40, band + "a .csv row per second (" + std::to_string(r.rows) + ")");
        check(r.message.find("Latency test done") == 0, band + "ends: " + r.message);
        check(r.fileGains.size() == 2 && r.fileGains[1] == lo, band + "the file starts at the low gain");
        check(r.gainCalls.size() == 15, band + "15 gain calls logged: 1 before the file + 14 toggles (" + std::to_string(r.gainCalls.size()) + ")");
        bool order = true, timing = true;
        for (size_t i = 0; i < r.gainCalls.size(); i++) {
            const sweep::Out &o = r.gainCalls[i];
            if (o.gainCall != (int)i) order = false;
            if (o.setGainTenths != (i % 2 == 1 ? hi : lo)) order = false;
            if (i == 0 && r.callT[i] != -1) timing = false;
            if (i > 0 && r.callT[i] != 2.0 * (double)i) timing = false;
        }
        check(order, band + "calls numbered 0..14, low, high, low ...");
        check(timing, band + "call 0 before the file, toggles at 2, 4 ... 28 s");
    }
    {   // a tick that comes late (every 1.3 s): still one toggle per 2 s, none at 30 s or later
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(sweep::LATENCY, false, now, 1);
        int toggles = 0;
        double last = 0;
        for (int t = 0; t < 400 && s.running(); t++) {
            now += 1300;
            sweep::In in;
            in.nowMs = now;
            if (s.phase() == sweep::RECORDING && s.secondsLeft(now) == 0) {
                if (s.step() == 1) break;                        // the file's 30 s are over
                in.iqEnded = true; in.iqReason = sweep::REASON_LIMIT;
            }
            sweep::Out o = s.tick(in);
            if (o.action == sweep::OPEN_FILES) s.filesReady();
            if (o.action == sweep::RETUNE_AUTO) { s.setPrescan({}); int secs; s.streamStarted(now, &secs); }
            if (o.logGain && o.gainCall > 0) { toggles++; last = o.rowT; }
        }
        s.cancel();
        check(toggles == 14 && last < 30.0, "late ticks: 14 toggles, the last before 30 s (" + std::to_string(toggles) + ", " + std::to_string(last) + ")");
    }

    {   // ticks a hair early (every 999 ms, as the app's timer can be): the toggles still every ~2 s
        sweep::Sequencer s;
        int64_t now = 0;
        s.start(sweep::LATENCY, false, now, 1);
        std::vector<double> at;
        for (int t = 0; t < 400 && s.running(); t++) {
            now += 999;
            sweep::In in;
            in.nowMs = now;
            if (s.phase() == sweep::RECORDING && s.secondsLeft(now) == 0) {
                if (s.step() == 1) break;
                in.iqEnded = true; in.iqReason = sweep::REASON_LIMIT;
            }
            sweep::Out o = s.tick(in);
            if (o.action == sweep::OPEN_FILES) s.filesReady();
            if (o.action == sweep::RETUNE_AUTO) { s.setPrescan({}); int secs; s.streamStarted(now, &secs); }
            if (o.logGain && o.gainCall > 0) at.push_back(o.rowT);
        }
        s.cancel();
        bool even = at.size() == 14 && at[0] > 1.4 && at[0] < 2.1;
        for (size_t i = 1; i < at.size(); i++) if (at[i] - at[i - 1] < 1.5 || at[i] - at[i - 1] > 2.5) even = false;
        check(even, "early ticks: the first toggle at ~2 s, then every ~2 s (" + std::to_string(at.size()) + " toggles, first at "
              + (at.empty() ? std::string("-") : std::to_string(at[0])) + ")");
    }

    // ---- the gain log ----
    {
        sweep::GainCall c;
        c.index = 3; c.tFile = 6; c.fromTenths = 144; c.toTenths = 37; c.setTenths = 37;
        c.wallMsBefore = 1765200000123LL; c.wallMsAfter = 1765200000125LL;
        c.steadyUsBefore = 5000000; c.steadyUsAfter = 5001850;
        c.samplesBefore = 8912896; c.samplesAfter = 8912896; c.source = "usb";
        const std::string h = sweep::gainlogHeader(), row = sweep::gainlogRow(c);
        check(columns(row.substr(0, row.size() - 1)) == columns(h.substr(0, h.size() - 1)), "a gain log row has the header's columns");
        check(row == "3,6,14.4,3.7,3.7,1765200000123,1765200000125,5000000,5001850,1850,8912896,8912896,usb\n", "the gain log row: " + row);
    }

    // ---- Standard is unchanged by the plans ----
    {
        Run r = runKind(sweep::STANDARD, false, {}, 0);
        check(r.names.size() == 8 && r.names[3] == "sweep3_14.4dB", "Standard via the new start: the old names");
        bool none = true;
        for (const auto &l : r.logNames) if (!l.empty()) none = false;
        check(none && r.gainCalls.empty(), "Standard: no third file, no gain log");
    }

    if (g_failed == 0) printf("all %d passed\n", g_checks);
    else printf("%d of %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
