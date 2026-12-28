// pstest.cpp - build 37: checks psstitch.hpp (the scrolling PS put back together) on made-up
// frame sequences: the cases the 10-26 recordings don't have. Prints each case and PASS / FAIL.
//
//   cd tools/harness && sh build.sh && build/pstest
//
// The real recordings are checked with apptest (its log prints `RDS: PS text "..."`).
#include "psstitch.hpp"
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;

struct Feed {
    rds::PsStitch st; double t = 0;
    explicit Feed(int khz) { st.setFreqKhz(khz); }
    // one PS frame, padded to 8 characters, shown for `hold` seconds
    void ps(const char *s, double hold = 2.0) {
        uint8_t f[8]; std::string p(s); p.resize(8, ' ');
        for (int i = 0; i < 8; i++) f[i] = (uint8_t)p[i];
        st.onFrame(f, t); t += hold;
    }
    void rt(const char *s) { std::string r(s); st.onRt((const uint8_t *)r.data(), (int)r.size()); }
    void all(const std::vector<const char *> &m, int times = 1) { for (int k = 0; k < times; k++) for (const char *s : m) ps(s); }
    std::string text() const { return std::string(st.text().begin(), st.text().end()); }
    std::string other() const { return std::string(st.rtOther().begin(), st.rtOther().end()); }
};

static void check(const char *what, const std::string &got, const std::string &want) {
    bool ok = got == want;
    if (!ok) failures++;
    std::printf("%s  %-52s \"%s\"%s\n", ok ? "PASS" : "FAIL", what, got.c_str(),
                ok ? "" : (std::string("  (wanted \"") + want + "\")").c_str());
}

int main() {
    {   // Derek's 10-26 case on 91X: only two pieces, no frame naming the station; RT = the title
        Feed f(91100);
        f.rt("ROSES");
        for (int k = 0; k < 3; k++) { f.ps("ROSES by", 30); f.ps("CHURCHES", 30); }
        check("two pieces, RadioText gives the start", f.text(), "ROSES by CHURCHES");
        check("  ...under it: nothing (RT is a piece of it)", f.other(), "");
    }
    {   // The same, heard from the middle: still starts at the title
        Feed f(91100);
        f.rt("ROSES");
        f.ps("CHURCHES", 30);
        for (int k = 0; k < 3; k++) { f.ps("ROSES by", 30); f.ps("CHURCHES", 30); }
        check("tuned in mid-message", f.text(), "ROSES by CHURCHES");
    }
    {   // 91X as recorded, with a changeover frame (0.5 s) and one garbled frame in round 2
        Feed f(91100);
        const char *m[] = {"  91X", "  LOVECATS", "by CURE", "on 91X"};
        f.rt("CURE");
        f.ps("  91X"); f.ps("LOVECATS"); f.ps("by CU", 0.5); f.ps("by CURE"); f.ps("on 91X");
        f.ps("  91X"); f.ps("LOVECATS"); f.ps("bF CURE"); f.ps("on 91X");    // garbled, held 2 s
        f.ps("  91X"); f.ps("LOVECATS"); f.ps("by CURE"); f.ps("on 91X");
        check("  (one round after the garbled one: not yet)", f.text(), "LOVECATS bF CURE on 91X");
        f.ps("  91X"); f.ps("LOVECATS"); f.ps("by CURE"); f.ps("on 91X");
        f.ps("  91X");
        (void)m;
        check("garbled frame repaired, changeover dropped", f.text(), "LOVECATS by CURE on 91X");
        f.rt("LISTEN TO 91X ANYTIME DOWNLOAD THE 91X APP");
        f.rt("CURE");
        check("  ...under it: the ad, not \"CURE\"", f.other(), "LISTEN TO 91X ANYTIME DOWNLOAD THE 91X APP");
        // A new song: two frames that aren't in the message -> forgotten, then the new one
        f.ps("CRAZY IN"); f.ps("LOVE by"); f.ps("BEYONCE");
        check("new song: the old line is forgotten", f.text(), "");
        for (int k = 0; k < 2; k++) { f.ps("on 91X"); f.ps("  91X"); f.ps("CRAZY IN"); f.ps("LOVE by"); f.ps("BEYONCE"); }
        f.ps("on 91X"); f.ps("  91X");
        check("  ...then the new one", f.text(), "CRAZY IN LOVE by BEYONCE on 91X");
    }
    {   // One garbled frame while the line is up doesn't clear it
        Feed f(90300);
        for (int k = 0; k < 2; k++) { f.ps(" ROSES"); f.ps("by SAINT"); f.ps(" JHN ON"); f.ps("  Z90"); }
        f.ps(" ROSES"); f.ps("by SAINT");
        std::string before = f.text();
        f.ps(" JHN 0N"); f.ps("  Z90"); f.ps(" ROSES");
        check("one bad frame keeps the line", f.text(), before);
        check("  (the line)", before, "ROSES by SAINT JHN ON Z90");
    }
    {   // Alt 98.7: a sliding 8-letter window
        Feed f(98700);
        for (int k = 0; k < 2; k++) { f.ps("Alt 98.7", 4); f.ps("Justice", 4); f.ps("/ Tame", 4); f.ps("Impala -", 4); f.ps("Neverend", 4); f.ps("verender", 4); }
        f.ps("Alt 98.7", 4); f.ps("Justice", 4); f.ps("/ Tame", 4);
        check("sliding window joined, starts after \"Alt 98.7\"", f.text(), "Justice / Tame Impala - Neverender Alt 98.7");
    }
    {   // A station whose PS is just its name never makes a line
        Feed f(104500);
        for (int k = 0; k < 10; k++) f.ps("XHLTN-FM", 30);
        check("steady name: no line", f.text(), "");
    }
    {   // "1991" in a title is not the station on 99.1 ...
        Feed f(99100);
        for (int k = 0; k < 2; k++) { f.ps("SONGS OF"); f.ps("  1991"); f.ps("by SOMEO"); f.ps("NE"); }
        f.ps("SONGS OF"); f.ps("  1991"); f.ps("by SOMEO");
        check("\"1991\" is not 99.1 (heard order kept)", f.text(), "SONGS OF 1991 by SOMEO NE");
    }
    // 1.5.2: a station that scrolls an ad between its songs (all names invented; the station's
    // frame is letters only, so nothing gives the start of the message).
    const std::vector<const char *> ad = {"QRST", "BIG SALE", "AT BOBS", "555-0100", "CALL NOW"};
    const std::vector<const char *> songA = {"QRST THE", "PAPER", "LANTERNS", "BLUE", "HARBOR"};
    const std::vector<const char *> songB = {"QRST", "MAPLE", "ROAD", "HOME"};
    const std::string lineA = "QRST THE PAPER LANTERNS BLUE HARBOR", lineB = "QRST MAPLE ROAD HOME";
    {   // Ad, song, ad, next song: never ad + the song many times over
        Feed f(100100);
        f.all(ad); f.all(songA, 6);
        check("ad between songs: the song alone", f.text(), lineA);
        f.all(ad);
        check("  ...the ad is back: no line (not ad + 6 rounds)", f.text(), "");
        f.all(songB, 3);
        check("  ...then the next song alone", f.text(), lineB);
    }
    {   // One ad in the middle of a song is not joined to the song
        Feed f(100100);
        f.all(songA, 3); f.all(ad); f.all(songA, 3);
        check("ad in the middle of a song: the song alone", f.text(), lineA);
    }
    {   // The repeat is only visible across the loop's end (three frames, two rounds)
        Feed f(100100);
        f.all({"QRST", "BIG SALE", "AT BOBS"}); f.all({"TINY", "ROBOTS", "QRST"}, 2);
        f.all({"BIG SALE", "AT BOBS"}); f.ps("555-0100");
        check("two rounds of a short song between ads: no line", f.text(), "");
    }
    {   // A two-frame song between ads
        Feed f(100100);
        f.all(ad); f.all({"RIVER by", "THE OAKS"}, 3); f.all(ad);
        check("two-frame song between ads: no ad + 3 rounds", f.text(), "");
    }
    {   // An ad that comes twice in a row is a message of its own
        Feed f(100100);
        f.all(ad); f.all(songA, 2); f.all(ad, 2); f.ps("QRST"); f.ps("BIG SALE");
        check("ad twice in a row: the ad alone", f.text(), "QRST BIG SALE AT BOBS 555-0100 CALL NOW");
    }
    {   // Two garbled frames in a row clear the line; the song comes back once, not doubled
        Feed f(100100);
        f.all(songB, 3); f.ps("QRST"); f.ps("MAPLF"); f.ps("RO4D"); f.ps("HOME"); f.all(songB, 3);
        check("two garbled frames: the song once", f.text(), "HOME QRST MAPLE ROAD");
    }
    {   // The longest loop taken: 16 frames yes, 17 no
        for (int len : {16, 17}) {
            Feed f(100100); std::string want;
            std::vector<std::string> w;
            for (int i = 0; i < len; i++) w.push_back("WORD" + std::to_string(10 + i));
            for (int k = 0; k < 2; k++) for (const std::string &s : w) f.ps(s.c_str());
            if (len == 16) for (const std::string &s : w) want += (want.empty() ? "" : " ") + s;
            check(len == 16 ? "16 frames: still a message" : "17 frames: not one message", f.text(), want);
        }
    }
    {   // A steady name with short glitches is not a two-frame message
        Feed f(104500);
        for (int k = 0; k < 8; k++) { f.ps("QRST-FM"); f.ps("QRST-F?", 0.3); }
        check("steady name with glitches: no line", f.text(), "");
    }
    // The station starts its message over after two frames: the pair is kept once, wherever the
    // loop happens to begin. (Every case ends with "OTHER" so that the frame before it counts.)
    {
        struct { const char *what; std::vector<const char *> frames; const char *want; } cases[] = {
            {"started over at the loop's end",
             {"QRST", "MAPLE", "ROAD", "HOME", "QRST", "MAPLE", "QRST", "MAPLE", "ROAD", "HOME", "OTHER"}, "QRST MAPLE ROAD HOME"},
            {"started over at the loop's start",
             {"QRST", "MAPLE", "QRST", "MAPLE", "ROAD", "HOME", "QRST", "MAPLE", "QRST", "MAPLE", "ROAD", "OTHER"}, "QRST MAPLE ROAD HOME"},
            {"started over in the middle of the loop",
             {"QRST FM", "GET", "THE", "GET", "THE", "FREE", "APP", "QRST FM", "GET", "THE", "GET", "OTHER"}, "QRST FM GET THE FREE APP"},
            {"the doubled pair runs over the seam (1)",
             {"MAPLE", "ROAD", "HOME", "QRST", "MAPLE", "QRST", "MAPLE", "ROAD", "HOME", "OTHER"}, "MAPLE ROAD HOME QRST"},
            {"the doubled pair runs over the seam (2)",
             {"MAPLE", "QRST", "MAPLE", "ROAD", "HOME", "QRST", "MAPLE", "QRST", "MAPLE", "OTHER"}, "QRST MAPLE ROAD HOME"},
            {"a three-frame message started over",
             {"ONE", "TWO", "THREE", "ONE", "TWO", "ONE", "TWO", "THREE", "OTHER"}, "ONE TWO THREE"},
            {"a message that really has a doubled pair: once",
             {"QRST", "LA LA LA", "HEY HEY", "LA LA LA", "HEY HEY", "GOODBYE", "QRST", "LA LA LA", "HEY HEY", "OTHER"}, "QRST LA LA LA HEY HEY GOODBYE"},
        };
        for (const auto &c : cases) { Feed f(100100); f.all(c.frames); check(c.what, f.text(), c.want); }
    }
    {   // The place in the message stays right when a word comes twice: the garbled frame is repaired
        Feed f(100100);
        f.all({"THE", "BAND", "THE", "S0NG", "END"}); f.all({"THE", "BAND", "THE", "SONG", "END"}, 2); f.ps("OTHER");
        check("a word twice, a garbled frame repaired", f.text(), "THE BAND THE SONG END");
    }
    // The first round heard lacks one frame: it is put in after it has come twice more.
    {
        const std::vector<const char *> full = {"QRST", "PAPER", "BOATS", "ON THE", "RIVER", "TONIGHT"};
        Feed f(100100);
        f.all({"QRST", "PAPER", "BOATS", "ON THE", "RIVER"}); f.all(full, 2); f.ps("QRST");
        check("first round cut short: the end not there yet", f.text(), "QRST PAPER BOATS ON THE RIVER");
        f.all({"PAPER", "BOATS", "ON THE", "RIVER", "TONIGHT", "QRST", "PAPER"});
        check("  ...a round later it is", f.text(), "QRST PAPER BOATS ON THE RIVER TONIGHT");
        f.all({"BOATS", "ON THE", "RIVER", "TONIGHT"}); f.all(full, 3);
        check("  ...and it stays", f.text(), "QRST PAPER BOATS ON THE RIVER TONIGHT");
    }
    {   // An extra frame that comes only once (a slow changeover) is not put in
        Feed f(100100);
        f.all(songB, 3); f.all({"QRST", "MAPLE", "GLITCH", "ROAD", "HOME"}); f.all(songB, 2);
        check("one stray frame, once: not put in", f.text(), lineB);
    }
    {   // The frame after the missing one also comes earlier in the message ("THE"): "NEW" is put
        // in before the second "THE", it doesn't push it out
        Feed f(100100);
        f.all({"THE", "BAND", "THE", "END"}, 2); f.all({"THE", "BAND", "NEW", "THE", "END"}, 4); f.ps("THE");
        check("missing frame before a word that comes twice", f.text(), "THE BAND NEW THE END");
    }
    {   // A sliding window with one step missing: joined again once it is there
        Feed f(98700);
        f.all({"Alt 98.7", "Orange", "/ Blue", "Neverend", "verender"});
        f.all({"Alt 98.7", "Orange", "/ Blue", "Lagoon -", "Neverend", "verender"}, 4);
        check("sliding window, one step missing at first", f.text(), "Orange / Blue Lagoon - Neverender Alt 98.7");
    }
    {   // A two-frame loop that turns out to have three
        Feed f(100100);
        f.all({"ONE", "TWO"}, 2); f.all({"ONE", "TWO", "THREE"}, 2); f.all({"ONE", "TWO"});
        check("two frames, then a third", f.text(), "ONE TWO THREE");
    }
    {   // Never longer than 16 frames
        Feed f(100100); std::string want; std::vector<std::string> w;
        for (int i = 0; i < 16; i++) { w.push_back("WORD" + std::to_string(10 + i)); want += (i ? " " : "") + w.back(); }
        for (int k = 0; k < 6; k++) { for (const std::string &s : w) f.ps(s.c_str()); if (k > 1) f.ps("EXTRA"); }
        check("16 frames and one more: stays at 16", f.text(), want);
    }
    std::printf("%s\n", failures ? "SOME FAILED" : "all passed");
    return failures ? 1 : 0;
}
