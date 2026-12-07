// sweeptest.cpp - the gain sweep's sequencer and .csv rows (core/src/sweep.hpp; T3-pre, build 64),
// alone: no recording, no engine. Plays the app's and the engine's part second by second - hands
// over the files when asked, "retunes" when asked, ends each IQ file at its length - and checks
// that the steps, gains, timings and file names are the plan's, that every way of failing ends
// the sweep with a message (so the app restores the radio), and that the .csv rows fit their
// header. Prints "all N passed" or each failure; exit 1 if any failed.
//
//   build/sweeptest
#include "sweep.hpp"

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
    const std::string fmRow = sweep::csvRow(fmSignal, "off", "14:22:07", 12.0, 3);
    check(columns(fmRow.substr(0, fmRow.size() - 1)) == cols, "an FM row has the header's columns");
    check(fmRow.find("14:22:07,12,3,28.0,manual,1,MP1,8.2,7.9,0.012000,3,-6.5,41.2,,off,hd,4321.5,0.950,4,5")
          == 0, "the FM row: " + fmRow);
    const std::string amSignal = "synced=0\nmode=MA1\nmerLower=0.0\nmerUpper=0.0\nber=-1.000000\ncrcErrors=0\n"
        "gainDb=36.4\ngainAuto=1\npeakDbfs=-99.0\ngainRemembered=1\nam=1\nfmQuietDb=-99.0\namSnrDb=31.0\n"
        "blendState=analog\nalignMs=0.0\nalignCorr=0.000\nalignCount=0\nalignTries=2\n";
    const std::string amRow = sweep::csvRow(amSignal, "28.0->25.4 trying", "09:00:00", 0.0, 0);
    check(columns(amRow.substr(0, amRow.size() - 1)) == cols, "an AM row has the header's columns");
    check(amRow.find("09:00:00,0,0,36.4,remembered,0,MA1,,,,0,,,31.0,28.0->25.4 trying,analog,") == 0,
          "the AM row (no MER, no BER yet, no peak, no FM quieting): " + amRow);
    check(sweep::csvRow("gainAuto=1\ngainRemembered=0\n", "steady", "x", 0, 0).find(",searched,") != std::string::npos,
          "Auto without a remembered gain = searched");

    if (g_failed == 0) printf("all %d passed\n", g_checks);
    else printf("%d of %d FAILED\n", g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
