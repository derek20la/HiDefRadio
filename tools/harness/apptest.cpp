// Harness only: runs the app's whole native engine (engine.cpp) on a PC against a .cu8
// recording. Usage:  IQFILE=x.cu8 IQPACE=1 ./apptest <freqHz> <source 0 hd/1 analog/2 auto> <seconds> [events...]
//   WAVOUT=out.wav also saves the audio the app would play.
//   CALLS="KGGI KJNY" = the calls the FCC list has on this frequency (for the RDS call rules).
//   GAIN=auto = start with the app's auto-gain (default: a manual 30.0 dB; GAINREC=... = a remembered gain, see below);  DONGLE=V3 = see rtl_stub.c.
//   GAINFILES="37:a.cu8,87:b.cu8,..." (build 39) = one recording per tuner gain instead of IQFILE, so the gain the app sets
//     changes the signal it gets (rtl_stub.c);  GAINSTEPS=files = the fake tuner has only those gains.
//   IQSTEP=1 = "virtual time": no waiting, the same numbers every run (see below);  PRINT=1 = a status line every second
//   DRIFT=off = no clock correction (drift.hpp);  SIGDUMP=20 = print the app's whole status text once, at 20 s
//   HDREST=off = the HD search never rests (hdsearch.hpp) - the engine as it was before build 9
//   AMHOLD=off = build 43: no AM hold (blend.hpp: quick dips over short HD gaps, AM's own waits) -
//                  the AM blend exactly as in build 42, for before / after comparisons
//   GAINLOG=1 = 1.5.2 S6: the gain log an app would write if a recording started with the stream: the header (with the
//                  tune's own lines) and then every line as it comes, each after "GAINLOG <t> |" with t = seconds of
//                  RECORDING time (the line's own time is the real clock, which means nothing with IQSTEP=1)
//   UNMATCHED=hd = the app's default for "If the HD signal is another station's": play it anyway
//                  (not set = stay on the analog, as every test before build 9 ran)
//   IQLOOP=1 = play the recording round and round (rtl_stub.c)
//   SOURCE=tcp:127.0.0.1:1234 = 1.2: take the samples from an rtl_tcp server (rtltcp_replay.py) through
//                  iq::TcpSource instead of the fake USB dongle; IQSTEP works with it too
//   OWNER="KDSC 19C2" = what the app remembers from the saved logo of this frequency: the HD
//                  station's name and its own RDS code ("KDSC" alone = the code is not known)
//   SPEEDTEST=5 = start the app's speed test (build 12: the "Run speed test" button) 5 s into
//                  the run and print its result at the end. It needs 10 more seconds of the
//                  recording; the "whole harness" figure of the COST line then includes it.
//   events: "t:prog:N" = select program N (0 = HD1) at t seconds;  "t:src:N" = change the audio source
//           "t:gain:N" = the manual gain setting -> N tenths of a dB (setGainNative);
//           "t:again:N" = the gain watchdog moves the auto gain to N (setAutoGainNative)   (build 17)
//           "t:rec:N" = start an IQ recording into $IQREC (default iqrec.cu8), N s limit (0 = none);
//           "t:analog:1" = tap the analog's own button (hidef_select_analog, 1.5.2); "t:prog:0" goes back
//           "t:recstop:0" = stop it (startIqRecordNative / stopIqRecordNative, 1.3)
// Prints one line per 0.25 s with the keys of interest from getSignalNative(), and at the end
// what the run cost: the two loads the app shows in its signal details (demod, HD decode),
// averaged over the run, and the processor time of the whole harness per second of radio.
#include "engine.cpp"       // the whole engine; since 0b-2 called through its plain-C API (hidef/engine.h), as the Mac app will
extern "C" { extern void (*rtl_stub_after_block)(double seconds); extern volatile int rtl_stub_eof; }
#include <map>
#include <sstream>
#include <sys/resource.h>      // getrusage: the processor time this program has used
#include <fcntl.h>             // open (1.3: the IQ recording's file)
// Seconds of processor time used so far (all threads).
static double cpuSeconds() {
    struct rusage u; getrusage(RUSAGE_SELF, &u);
    return (double)u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + (double)u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
// 0b-2: the harness calls the engine's plain-C API (hidef/engine.h) directly, exactly as the Mac
// app will - no fake JNIEnv any more (until 0b-1 it called the Kotlin-named JNI functions).
// engine.h hands text out malloc'd: take it as a std::string and give the engine's copy back.
static std::string text(char *t) { std::string s = t != nullptr ? t : ""; hidef_free(t); return s; }
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage\n"); return 1; }
    int hz = atoi(argv[1]), src = atoi(argv[2]); double secs = atof(argv[3]);
    struct Ev { double t; std::string what; int n; bool done; };
    std::vector<Ev> evs;
    for (int a = 4; a < argc; a++) { std::stringstream ss(argv[a]); std::string t, w, n; getline(ss, t, ':'); getline(ss, w, ':'); getline(ss, n, ':'); evs.push_back({ atof(t.c_str()), w, atoi(n.c_str()), false }); }
    if (const char *t = getenv("SOURCE"); t && strncmp(t, "tcp:", 4) == 0) {
        // 1.2: SOURCE=tcp:127.0.0.1:1234 = through iq::TcpSource to an rtl_tcp server
        // (rtltcp_replay.py), instead of the fake USB dongle. IQFILE is then not used.
        std::string where = t + 4; size_t colon = where.rfind(':');
        static std::string host; host = where.substr(0, colon);
        int port = colon == std::string::npos ? 1234 : atoi(where.c_str() + colon + 1);
        fprintf(stderr, "%s\n", text(hidef_open_tcp(host.c_str(), port, hidef_cancel_open())).c_str());
    } else
        fprintf(stderr, "%s\n", text(hidef_open_usb_fd(3)).c_str());
    {   // build 17: the gain steps as Kotlin's GainKeeper gets them (getGainStepsNative)
        int n = 0;
        int *g = hidef_get_gain_steps(&n);
        printf("gain steps: %zu (%d ... %d)\n", (size_t)n, n == 0 ? -1 : g[0], n == 0 ? -1 : g[n - 1]);
        hidef_free(g);
    }
    hidef_set_audio_source(src);
    hidef_set_blend_unmatched(getenv("UNMATCHED") && strcmp(getenv("UNMATCHED"), "hd") == 0);
    // HDREST=off: the HD search never rests (hdsearch.hpp) - the engine as it was before build 9.
    if (getenv("HDREST") && strcmp(getenv("HDREST"), "off") == 0) hidef_set_hd_rest(false);
    if (getenv("AMHOLD") && strcmp(getenv("AMHOLD"), "off") == 0) hidef_set_am_hold(false);   // build 43
    // STEREO=mono / STEREO=stereo: the FM stereo setting (default Auto, as the app ships)
    // build 21: NRSC-1 de-emphasis on analog AM - on unless AMDEEMPH=off (the app's default is on)
    hidef_set_am_deemphasis(!(getenv("AMDEEMPH") && strcmp(getenv("AMDEEMPH"), "off") == 0));
    hidef_set_enhanced_audio(getenv("P3AUDIO") ? 1 : 0);   // P3 audio (dev): the AM enhanced layer
    hidef_set_stereo_mode(getenv("STEREO") && strcmp(getenv("STEREO"), "mono") == 0 ? 1 : getenv("STEREO") && strcmp(getenv("STEREO"), "stereo") == 0 ? 2 : 0);
    // DRIFT=off: no clock correction (drift.hpp) - the engine as it was before build 6.
    if (getenv("DRIFT") && strcmp(getenv("DRIFT"), "off") == 0) hidef_set_clock_correction(false);
    // CALLS="KGGI KJNY ...": the call letters licensed on this frequency, as the app's FCC list
    // gives them (Stations.callsOn). Not set = "no list for this frequency".
    std::string calls = getenv("CALLS") ? getenv("CALLS") : "";
    hidef_set_channel_calls(calls.c_str(), getenv("CALLS") != nullptr);
    // OWNER="KDSC 19C2": the owner in the saved logo's file name (LogoCache.kt) - build 10.
    {
        std::string owner = getenv("OWNER") ? getenv("OWNER") : "", name = owner.substr(0, owner.find(' '));
        int pi = owner.find(' ') == std::string::npos ? -1 : (int)strtol(owner.c_str() + owner.find(' ') + 1, nullptr, 16);
        hidef_set_hd_owner(name.c_str(), pi);
    }
    const char *gainEnv = getenv("GAIN");
    int gain = (gainEnv && strcmp(gainEnv, "auto") == 0) ? -1 : 300;
    // GAINREC="2;297;-200;-180;120;496;-10000;1" (1.5.2 S5): with GAIN=auto, the record "remembered" for this frequency,
    // as the apps store it (hidef_gain_record's 8 ints); anything that isn't 8 ints = none
    hidef_gain_record rec{};
    const char *recEnv = getenv("GAINREC");
    const bool hasRec = recEnv && sscanf(recEnv, "%d;%d;%d;%d;%d;%d;%d;%d", &rec.version, &rec.gain, &rec.car, &rec.rms,
                                         &rec.snr, &rec.clipHi, &rec.knee, &rec.hasHd) == 8;
    fprintf(stderr, "%s\n", text(hidef_start_stream(hz, gain, hasRec ? &rec : nullptr)).c_str());
    // WAVOUT=file.wav: keep what the "AudioPlayer" hears (16-bit stereo, 44,100 Hz)
    static FILE *wav; static uint32_t wavBytes = 0;
    const char *wavName = getenv("WAVOUT");
    wav = wavName ? fopen(wavName, "wb") : nullptr;
    auto header = [] {
        uint32_t rate = 44100, byteRate = rate * 4, fmtLen = 16, riffLen = 36 + wavBytes; uint16_t pcm = 1, ch = 2, align = 4, bits = 16;
        fseek(wav, 0, SEEK_SET);
        fwrite("RIFF", 1, 4, wav); fwrite(&riffLen, 4, 1, wav); fwrite("WAVEfmt ", 1, 8, wav); fwrite(&fmtLen, 4, 1, wav);
        fwrite(&pcm, 2, 1, wav); fwrite(&ch, 2, 1, wav); fwrite(&rate, 4, 1, wav); fwrite(&byteRate, 4, 1, wav);
        fwrite(&align, 2, 1, wav); fwrite(&bits, 2, 1, wav); fwrite("data", 1, 4, wav); fwrite(&wavBytes, 4, 1, wav);
    };
    if (wav) header();
    static std::vector<Ev> *events; events = &evs;
    static double nextAlign = 2.0, nextPrint, printEvery;
    // What the run cost. The engine publishes its two loads once a second (demod = the FM
    // demodulator, hd = nrsc5, each in % of real time); every tick adds the latest figures.
    static double loadTicks = 0, loadFm = 0, loadHd = 0, restTicks = 0, lastT = 0;
    static const double cpuAtStart = cpuSeconds();
    printEvery = getenv("PRINT") ? atof(getenv("PRINT")) : 0.25;
    nextPrint = printEvery;
    // GAINLOG=1 (1.5.2 S6): what Recorder.kt / Recorder.swift do - drop what is queued from before, write the header,
    // then take the new lines as they come. t < 0 = the stream has stopped: only what is left.
    static double gainLogT = 0;
    static auto gainLog = [hz](double t) {
        static int64_t startMs = -1;
        if (t >= 0) gainLogT = t;
        auto lines = [](const std::string &s, bool own) {
            std::stringstream ss(s); std::string l;
            while (getline(ss, l)) {
                size_t sp = own ? l.find("s  ") : std::string::npos;        // cut "   0.0s  ", the real-clock time
                printf("GAINLOG %.2f | %s\n", gainLogT, sp == std::string::npos ? l.c_str() : l.c_str() + sp + 3);
            }
        };
        if (startMs < 0) {
            if (t < 0) return;                      // the stream never ran
            startMs = hidef_clock_ms();
            text(hidef_gain_log_take(0));
            lines(text(hidef_gain_log_header(hz, "", 0, "IQ")), false);
        }
        lines(text(hidef_gain_log_take(startMs)), true);
    };
    // One "moment" of the app's life at time t (seconds): the user's actions, Kotlin's alignment
    // watcher (every 2 s) and the status line.
    static auto tick = [](double t) {
        for (Ev &e : *events) if (!e.done && t >= e.t) {
            e.done = true;
            if (e.what == "prog") hidef_set_program(e.n);
            else if (e.what == "analog") printf("        the analog's button -> %d\n", hidef_select_analog() ? 1 : 0);   // 1.5.2
            else if (e.what == "gain") printf("        manual gain -> %d\n", hidef_set_gain(e.n));      // build 17
            else if (e.what == "again") printf("        watchdog gain -> %d\n", hidef_set_auto_gain(e.n));
            else if (e.what == "rec") {               // 1.3: "t:rec:N" = start an IQ recording into $IQREC, N s limit (0 = none)
                // Like Recorder.kt: an earlier recording that ended by itself is collected first; each
                // recording gets a file of its own (iqrec.cu8, iqrec.cu8.2, ...).
                if (int64_t r[2]; hidef_take_iq_record(r))
                    printf("        IQ recording saved: %lld bytes, reason %lld\n", (long long)r[0], (long long)r[1]);
                static int recs = 0;
                std::string name = getenv("IQREC") ? getenv("IQREC") : "iqrec.cu8";
                if (++recs > 1) name += "." + std::to_string(recs);
                int fd = open(name.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                printf("        IQ recording -> %d (0 = recording)\n", hidef_start_iq_record(fd, e.n));
            } else if (e.what == "recstop") {         // "t:recstop:0" = the ⏺ button again
                hidef_stop_iq_record();
                int64_t r[2];
                if (hidef_take_iq_record(r)) printf("        IQ recording saved: %lld bytes, reason %lld\n", (long long)r[0], (long long)r[1]);
            }
            else hidef_set_audio_source(e.n);
            printf("%7.2f  >>> %s %d\n", t, e.what.c_str(), e.n);
        }
        if (t >= nextAlign) { nextAlign += 2.0; hidef_measure_alignment(); }   // Kotlin's alignWatcher
        // Build 41: FMTRACE=1 prints, once a second, what RadioService hands the gain watchdog
        // (GainKeeper.tick): the second's loudest peak, sync, the MER reading count and values -
        // so the watchdog can be replayed on real recordings (and a file's MER / BER read off).
        static double nextTrace = 1.0;
        if (getenv("FMTRACE") && t >= nextTrace) {
            nextTrace += 1.0;
            const float peakMax = hidef_take_peak_max();
            std::string sig = text(hidef_get_signal());
            std::map<std::string, std::string> kv; std::stringstream ss(sig); std::string line;
            while (getline(ss, line)) { size_t eq = line.find('='); if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1); }
            // (Build 41 final: + the analog FM's quieting and carrier level - the "no sync -> lower" walk's guard)
            printf("TRACE %.2f peak %.1f synced %s merCount %s merLower %s merUpper %s ber %s berAvg %s quiet %s carrier %s crc %s\n", t, peakMax,
                   kv["synced"].c_str(), kv["merCount"].c_str(), kv["merLower"].c_str(), kv["merUpper"].c_str(), kv["ber"].c_str(), kv["berAvg"].c_str(),
                   kv["fmQuietDb"].c_str(), kv["fmCarrierDb"].c_str(), kv["crcErrors"].c_str());
        }
        // GAINWATCH=1 (1.5.2 S5): asks hidef_watch_gain() once a second, as the apps do, and prints each record to remember
        // (in GAINREC's form). Not with FMTRACE: both take the peak.
        static double nextWatch = 1.0;
        if (getenv("GAINWATCH") && t >= nextWatch) {
            nextWatch += 1.0;
            hidef_gain_watch w;
            hidef_watch_gain((int64_t)(t * 1000), &w);
            const hidef_gain_record &r = w.record;
            // Build 97: the details' "Watchdog" row, each time it changes
            char row[96];
            snprintf(row, sizeof row, "down %d up %d last %d>%d tries %d kept %d trying %d", w.downs, w.ups,
                     w.lastFromTenths, w.lastToTenths, w.tries, w.kept, w.tryingToTenths);
            static std::string lastRow;
            if (lastRow != row) { lastRow = row; printf("WATCHROW %.2f %s\n", t, row); }
            if (w.remember) printf("REMEMBER %.2f %d Hz %d;%d;%d;%d;%d;%d;%d;%d\n", t, w.freqHz, r.version, r.gain, r.car, r.rms, r.snr, r.clipHi, r.knee, r.hasHd);
        }
        if (getenv("GAINLOG")) gainLog(t);          // 1.5.2 S6
        static bool speedStarted = false;           // SPEEDTEST=5: press the button once, at 5 s
        if (getenv("SPEEDTEST") && !speedStarted && t >= atof(getenv("SPEEDTEST"))) {
            speedStarted = true;
            printf("%7.2f  >>> speed test: %d (0 = started)\n", t, hidef_start_speed_test());
        }
        loadTicks += 1; loadFm += g_fmLoadPct.load(); loadHd += g_hdLoadPct.load(); lastT = t;
        if (g_hdRest.load() == hdsearch::RESTING) restTicks += 1;
        if (t >= nextPrint) {
            nextPrint += printEvery;
            std::string sig = text(hidef_get_signal());
            static bool dumped = false;                 // SIGDUMP=20: print the whole status text once, at 20 s
            if (getenv("SIGDUMP") && !dumped && t >= atof(getenv("SIGDUMP"))) { dumped = true; printf("---- getSignalNative at %.2f s ----\n%s----\n", t, sig.c_str()); }
            std::map<std::string, std::string> kv; std::stringstream ss(sig); std::string line;
            while (getline(ss, line)) { size_t eq = line.find('='); if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1); }
            printf("%7.2f  prog %d  synced %s  hd %-4s %2s%% demod %2s%%  align %-9s %7s ms %s fr r %s n=%s/%s  blend %-8s toHd %s toAnalog %s dips %s  '%s'  clock %s ppm (%s, in use %s, err %s fr, tuning says %s%s%s%s, scatter x%s) carrier %s Hz  rds %s '%s'%s%s same %s '%s' contest %s own %s%s%s\n", t, hidef_get_program(),
                   kv["synced"].c_str(), kv["hdSearch"].c_str(), kv["hdLoadPct"].c_str(), kv["fmLoadPct"].c_str(),
                   kv["alignState"].c_str(), kv["alignMs"].c_str(), kv["alignFrames"].c_str(), kv["alignCorr"].c_str(), kv["alignCount"].c_str(), kv["alignTries"].c_str(),
                   kv["blendState"].c_str(), kv["blendToHd"].c_str(), kv["blendToAnalog"].c_str(), kv["blendDips"].c_str(), kv["blendReason"].c_str(),
                   kv["clockPpm"].c_str(), kv["clockState"].c_str(), kv["clockUsePpm"].c_str(), kv["clockErr"].c_str(), kv["clockGuessPpm"].c_str(),
                   kv["clockUnused"].empty() ? "" : "; NOT USED: ", kv["clockUnused"].c_str(), kv["clockUnused"].empty() ? "" : (" " + kv["clockUnusedPpm"]).c_str(),
                   kv["clockScatter"].c_str(), kv["fmOffsetHz"].c_str(),
                   kv["rdsPi"].c_str(), kv["rdsCall"].c_str(), kv["rdsCallMaybe"].empty() ? "" : " maybe ", kv["rdsCallMaybe"].c_str(),
                   kv["hdSame"].c_str(), kv["hdSameCall"].c_str(), kv["hdContest"].c_str(), kv["hdOwnPi"].empty() ? "-" : kv["hdOwnPi"].c_str(),
                   kv["blendSilent"] == "1" ? ("  SILENT " + kv["blendSilentSecs"] + " s").c_str() : "",
                   kv["analogProgram"] != "1" ? "" : kv["analogSelected"] == "1" ? "  [ANALOG]" : "  [analog]");   // 1.5.2: its button
            if (kv["am"] == "1")       // AM: the HD figures, and (build 18) the analog AM demodulator's
                printf("        AM  mode %s  ber %s  kbps %s  gain %s dB (auto %s)  direct sampling %s  peak %s dBFS  '%s'  | analog: locked %s carrier %s dBFS C/N %s dB offset %s Hz pilot %s (%s %%) stereo %s %% bw %s\n",
                       kv["mode"].c_str(), kv["ber"].c_str(), kv["kbps"].c_str(), kv["gainDb"].c_str(), kv["gainAuto"].c_str(), kv["direct"].c_str(), kv["peakDbfs"].c_str(), kv["station"].c_str(),
                       kv["amLocked"].c_str(), kv["amCarrierDb"].c_str(), kv["amSnrDb"].c_str(), kv["amOffsetHz"].c_str(), kv["amPilot"].c_str(), kv["amPilotPct"].c_str(), kv["amStereoPct"].c_str(), kv["amBandwidth"].c_str());
            fflush(stdout);
        }
    };
    static std::vector<int16_t> audio(4096);    // the AudioPlayer's buffer
    static auto pull = [](int timeoutMs) {            // like the AudioPlayer: takes what is ready
        int n = hidef_read_audio(audio.data(), (int)audio.size(), timeoutMs);
        if (wav && n > 0) { fwrite(audio.data(), 2, (size_t)n, wav); wavBytes += (uint32_t)n * 2; }
        return n;
    };
    if (getenv("IQSTEP")) {
        // Virtual time: the fake dongle calls us after every block of the recording, and
        // everything else happens right there, on the streaming thread - the "player" takes
        // all the audio that is ready, the alignment watcher runs every 2 s of RECORDING time.
        // No waiting, and the same run gives the same numbers every time (unlike IQPACE,
        // where the threads race as they do on the phone). Times the app measures with the
        // real clock (sync after ... ms) mean nothing in this mode.
        static double limit; limit = secs;
        static std::atomic<bool> done{false};
        rtl_stub_after_block = [](double t) {
            if (done) return;
            tick(t);
            while (pull(0) > 0) {}
            if (t >= limit) done = true;
        };
        while (!done && !rtl_stub_eof) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        done = true;
    } else {
        std::atomic<bool> run{true};
        std::thread reader([&] { while (run) pull(100); });
        auto t0 = std::chrono::steady_clock::now();
        auto now = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
        while (now() < secs) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            tick(now());
        }
        run = false; reader.join();
    }
    if (getenv("SPEEDTEST")) {
        // The speed test works on its own thread: say how it is getting on, wait, print the result.
        std::string last;
        for (int waited = 0; hidef_is_speed_test_busy() && waited < 3000; waited++) {
            std::string now = text(hidef_get_speed_test());
            if (now != last) { printf("%s\n", now.c_str()); last = now; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        printf("---- speed test ----\n%s\n----\n", text(hidef_get_speed_test()).c_str());
    }
    if (getenv("P3")) {
        // P3 line (dev builds, 2026-12-11): the AM frame figures since the tune, and the last
        // ~15 s window, as the signal text gives them to the apps. Only with P3=1, so the
        // regression outputs stay as they are.
        std::string sig = text(hidef_get_signal());
        std::map<std::string, std::string> kv; std::stringstream ss(sig); std::string line;
        while (getline(ss, line)) { size_t eq = line.find('='); if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1); }
        auto k = [&](const char *key) { return kv[key].c_str(); };
        printf("P3 since tune: AM frames %s, with P3 %s; P3 headers %s/%s, packets CRC ok %s/%s, stream 1 headers %s; "
               "MER primary %s / %s, secondary %s, tertiary %s dB; BER P1 %s, P3 %s; "
               "P1 headers %s/%s, packets CRC ok %s/%s\n",
               k("amFrames"), k("p3Frames"), k("p3TotHdrOk"), k("p3TotHdr"), k("p3TotPktOk"), k("p3TotPkt"), k("p3TotEnh"),
               k("amTotMerLower"), k("amTotMerUpper"), k("p3TotMerS"), k("p3TotMerT"), k("p1TotBer"), k("p3TotBer"),
               k("p1TotHdrOk"), k("p1TotHdr"), k("p1TotPktOk"), k("p1TotPkt"));
        printf("P3 last %s frames: P3 headers %s/%s, packets CRC ok %s/%s; MER primary %s / %s, secondary %s, tertiary %s dB; "
               "BER P1 %s, P3 %s\n",
               k("amWinFrames"), k("p3HdrOk"), k("p3Hdr"), k("p3PktOk"), k("p3Pkt"),
               k("amMerLower"), k("amMerUpper"), k("p3MerS"), k("p3MerT"), k("p1Ber"), k("p3Ber"));
    }
    hidef_stop_stream();
    if (getenv("GAINLOG")) gainLog(-1);
    if (int64_t r[2]; hidef_take_iq_record(r))      // 1.3: a recording still going on ends with the stream
        printf("IQ recording saved: %lld bytes, reason %lld\n", (long long)r[0], (long long)r[1]);
    hidef_close_dongle();
    // What it cost. "whole harness" = everything this program did (nrsc5, the demodulator,
    // the aligner, the blend, this status text), in % of one core of THIS computer.
    if (loadTicks > 0 && lastT > 0)
        printf("COST over %.1f s: demod %.1f %%, HD decode %.1f %% of real time (as in the app's signal details); "
               "HD search resting %.0f %% of the time; whole harness %.1f %% of one core\n",
               lastT, loadFm / loadTicks, loadHd / loadTicks, 100.0 * restTicks / loadTicks,
               100.0 * (cpuSeconds() - cpuAtStart) / lastT);
    if (wav) { header(); fclose(wav); }
    return 0;
}
