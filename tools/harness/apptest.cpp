// Harness only: runs the app's whole native engine (engine.cpp) on a PC against a .cu8
// recording. Usage:  IQFILE=x.cu8 IQPACE=1 ./apptest <freqHz> <source 0 hd/1 analog/2 auto> <seconds> [events...]
//   WAVOUT=out.wav also saves the audio the app would play.
//   CALLS="KGGI KJNY" = the calls the FCC list has on this frequency (for the RDS call rules).
//   GAIN=auto = start with the app's auto-gain (default: a manual 30.0 dB; GAINHINT=297 = a remembered 29.7 dB);  DONGLE=V3 = see rtl_stub.c.
//   GAINFILES="37:a.cu8,87:b.cu8,..." (build 39) = one recording per tuner gain instead of IQFILE, so the gain the app sets
//     changes the signal it gets (rtl_stub.c);  GAINSTEPS=files = the fake tuner has only those gains.
//   IQSTEP=1 = "virtual time": no waiting, the same numbers every run (see below);  PRINT=1 = a status line every second
//   DRIFT=off = no clock correction (drift.hpp);  SIGDUMP=20 = print the app's whole status text once, at 20 s
//   HDREST=off = the HD search never rests (hdsearch.hpp) - the engine as it was before build 9
//   AMHOLD=off = build 43: no AM hold (blend.hpp: quick dips over short HD gaps, AM's own waits) -
//                  the AM blend exactly as in build 42, for before / after comparisons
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
//           "t:recstop:0" = stop it (startIqRecordNative / stopIqRecordNative, 1.3)
// Prints one line per 0.25 s with the keys of interest from getSignalNative(), and at the end
// what the run cost: the two loads the app shows in its signal details (demod, HD decode),
// averaged over the run, and the processor time of the whole harness per second of radio.
#include "engine.cpp"
#include "jni.cpp"          // 0b: the Android app's JNI wrappers - the J(...) calls below go through them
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
struct FakeArray { std::vector<int16_t> s; std::vector<int8_t> b; std::vector<int32_t> i; std::vector<int64_t> l; };
static jstring JNICALL fNewStringUTF(JNIEnv *, const char *t) { return (jstring) new std::string(t); }
static jstring JNICALL fNewString(JNIEnv *, const jchar *c, jsize n) { auto *s = new std::string; for (jsize k = 0; k < n; k++) s->push_back(c[k] < 128 ? (char)c[k] : '?'); return (jstring)s; }
static const char *JNICALL fGetStringUTFChars(JNIEnv *, jstring s, jboolean *) { return ((std::string *)s)->c_str(); }
static void JNICALL fReleaseStringUTFChars(JNIEnv *, jstring, const char *) {}
static jsize JNICALL fGetArrayLength(JNIEnv *, jarray a) { FakeArray *f = (FakeArray *)a; return (jsize)std::max({f->s.size(), f->b.size(), f->i.size(), f->l.size()}); }
static jlongArray JNICALL fNewLongArray(JNIEnv *, jsize n) { auto *f = new FakeArray; f->l.resize((size_t)n); return (jlongArray)f; }   // 1.3: IQ recording
static void JNICALL fSetLongArrayRegion(JNIEnv *, jlongArray a, jsize st, jsize n, const jlong *buf) { memcpy(((FakeArray *)a)->l.data() + st, buf, (size_t)n * 8); }
static void JNICALL fSetShortArrayRegion(JNIEnv *, jshortArray a, jsize st, jsize n, const jshort *buf) { memcpy(((FakeArray *)a)->s.data() + st, buf, (size_t)n * 2); }
static jbyteArray JNICALL fNewByteArray(JNIEnv *, jsize n) { auto *f = new FakeArray; f->b.resize((size_t)n); return (jbyteArray)f; }
static jintArray JNICALL fNewIntArray(JNIEnv *, jsize n) { auto *f = new FakeArray; f->i.resize((size_t)n); return (jintArray)f; }
static void JNICALL fSetByteArrayRegion(JNIEnv *, jbyteArray a, jsize st, jsize n, const jbyte *buf) { memcpy(((FakeArray *)a)->b.data() + st, buf, (size_t)n); }
static void JNICALL fSetIntArrayRegion(JNIEnv *, jintArray a, jsize st, jsize n, const jint *buf) { memcpy(((FakeArray *)a)->i.data() + st, buf, (size_t)n * 4); }
static std::string str(jstring s) { std::string r = *(std::string *)s; delete (std::string *)s; return r; }
#define J(name) Java_io_github_derek20la_hidefradio_RadioEngine_##name
int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage\n"); return 1; }
    static JNINativeInterface_ table{};
    table.NewStringUTF = fNewStringUTF; table.NewString = fNewString; table.GetStringUTFChars = fGetStringUTFChars;
    table.ReleaseStringUTFChars = fReleaseStringUTFChars; table.GetArrayLength = fGetArrayLength;
    table.SetShortArrayRegion = fSetShortArrayRegion; table.NewByteArray = fNewByteArray; table.NewIntArray = fNewIntArray;
    table.SetByteArrayRegion = fSetByteArrayRegion; table.SetIntArrayRegion = fSetIntArrayRegion;
    table.NewLongArray = fNewLongArray; table.SetLongArrayRegion = fSetLongArrayRegion;
    JNIEnv env; env.functions = &table;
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
        fprintf(stderr, "%s\n", str(J(openTcpNative)(&env, nullptr, (jstring)&host, port)).c_str());
    } else
        fprintf(stderr, "%s\n", str(J(openDongleNative)(&env, nullptr, 3)).c_str());
    {   // build 17: the gain steps as Kotlin's GainKeeper gets them (getGainStepsNative)
        FakeArray *g = (FakeArray *)J(getGainStepsNative)(&env, nullptr);
        printf("gain steps: %zu (%d ... %d)\n", g->i.size(), g->i.empty() ? -1 : g->i.front(), g->i.empty() ? -1 : g->i.back());
    }
    J(setAudioSourceNative)(&env, nullptr, src);
    J(setBlendUnmatchedNative)(&env, nullptr, getenv("UNMATCHED") && strcmp(getenv("UNMATCHED"), "hd") == 0 ? JNI_TRUE : JNI_FALSE);
    // HDREST=off: the HD search never rests (hdsearch.hpp) - the engine as it was before build 9.
    if (getenv("HDREST") && strcmp(getenv("HDREST"), "off") == 0) J(setHdRestNative)(&env, nullptr, JNI_FALSE);
    if (getenv("AMHOLD") && strcmp(getenv("AMHOLD"), "off") == 0) J(setAmHoldNative)(&env, nullptr, JNI_FALSE);   // build 43
    // STEREO=mono / STEREO=stereo: the FM stereo setting (default Auto, as the app ships)
    // build 21: NRSC-1 de-emphasis on analog AM - on unless AMDEEMPH=off (the app's default is on)
    J(setAmDeemphasisNative)(&env, nullptr, getenv("AMDEEMPH") && strcmp(getenv("AMDEEMPH"), "off") == 0 ? JNI_FALSE : JNI_TRUE);
    J(setStereoModeNative)(&env, nullptr, getenv("STEREO") && strcmp(getenv("STEREO"), "mono") == 0 ? 1 : getenv("STEREO") && strcmp(getenv("STEREO"), "stereo") == 0 ? 2 : 0);
    // DRIFT=off: no clock correction (drift.hpp) - the engine as it was before build 6.
    if (getenv("DRIFT") && strcmp(getenv("DRIFT"), "off") == 0) J(setClockCorrectionNative)(&env, nullptr, JNI_FALSE);
    // CALLS="KGGI KJNY ...": the call letters licensed on this frequency, as the app's FCC list
    // gives them (Stations.callsOn). Not set = "no list for this frequency".
    std::string calls = getenv("CALLS") ? getenv("CALLS") : "";
    J(setChannelCallsNative)(&env, nullptr, (jstring)&calls, getenv("CALLS") ? JNI_TRUE : JNI_FALSE);
    // OWNER="KDSC 19C2": the owner in the saved logo's file name (LogoCache.kt) - build 10.
    {
        std::string owner = getenv("OWNER") ? getenv("OWNER") : "", name = owner.substr(0, owner.find(' '));
        int pi = owner.find(' ') == std::string::npos ? -1 : (int)strtol(owner.c_str() + owner.find(' ') + 1, nullptr, 16);
        J(setHdOwnerNative)(&env, nullptr, (jstring)&name, pi);
    }
    const char *gainEnv = getenv("GAIN");
    int gain = (gainEnv && strcmp(gainEnv, "auto") == 0) ? -1 : 300;
    // GAINHINT=297 (build 32): with GAIN=auto, the gain "remembered" for this frequency (GainMemory.kt), in tenths of a dB
    const int gainHint = getenv("GAINHINT") ? atoi(getenv("GAINHINT")) : -1;
    // GAINHINTQ=126 (build 39a, FM): what GainMemory knows about that gain - 126 = tested, its HD sideband stood 12.6 dB
    // over the floor; 0 = tested, no figure; not given = remembered by build 38 or older (-1)
    const int gainHintQ = getenv("GAINHINTQ") ? atoi(getenv("GAINHINTQ")) : -1;
    fprintf(stderr, "%s\n", str(J(startStreamNative)(&env, nullptr, hz, gain, gainHint, gainHintQ)).c_str());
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
    static JNIEnv *E; E = &env;
    static std::vector<Ev> *events; events = &evs;
    static double nextAlign = 2.0, nextPrint, printEvery;
    // What the run cost. The engine publishes its two loads once a second (demod = the FM
    // demodulator, hd = nrsc5, each in % of real time); every tick adds the latest figures.
    static double loadTicks = 0, loadFm = 0, loadHd = 0, restTicks = 0, lastT = 0;
    static const double cpuAtStart = cpuSeconds();
    printEvery = getenv("PRINT") ? atof(getenv("PRINT")) : 0.25;
    nextPrint = printEvery;
    // One "moment" of the app's life at time t (seconds): the user's actions, Kotlin's alignment
    // watcher (every 2 s) and the status line.
    static auto tick = [](double t) {
        for (Ev &e : *events) if (!e.done && t >= e.t) {
            e.done = true;
            if (e.what == "prog") J(setProgramNative)(E, nullptr, e.n);
            else if (e.what == "gain") printf("        manual gain -> %d\n", J(setGainNative)(E, nullptr, e.n));      // build 17
            else if (e.what == "again") printf("        watchdog gain -> %d\n", J(setAutoGainNative)(E, nullptr, e.n));
            else if (e.what == "rec") {               // 1.3: "t:rec:N" = start an IQ recording into $IQREC, N s limit (0 = none)
                // Like Recorder.kt: an earlier recording that ended by itself is collected first; each
                // recording gets a file of its own (iqrec.cu8, iqrec.cu8.2, ...).
                if (FakeArray *r = (FakeArray *)J(takeIqRecordNative)(E, nullptr))
                    printf("        IQ recording saved: %lld bytes, reason %lld\n", (long long)r->l[0], (long long)r->l[1]);
                static int recs = 0;
                std::string name = getenv("IQREC") ? getenv("IQREC") : "iqrec.cu8";
                if (++recs > 1) name += "." + std::to_string(recs);
                int fd = open(name.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                printf("        IQ recording -> %d (0 = recording)\n", (int)J(startIqRecordNative)(E, nullptr, fd, e.n));
            } else if (e.what == "recstop") {         // "t:recstop:0" = the ⏺ button again
                J(stopIqRecordNative)(E, nullptr);
                FakeArray *r = (FakeArray *)J(takeIqRecordNative)(E, nullptr);
                if (r) printf("        IQ recording saved: %lld bytes, reason %lld\n", (long long)r->l[0], (long long)r->l[1]);
            }
            else J(setAudioSourceNative)(E, nullptr, e.n);
            printf("%7.2f  >>> %s %d\n", t, e.what.c_str(), e.n);
        }
        if (t >= nextAlign) { nextAlign += 2.0; J(measureAlignmentNative)(E, nullptr); }   // Kotlin's alignWatcher
        // Build 41: FMTRACE=1 prints, once a second, what RadioService hands the gain watchdog
        // (GainKeeper.tick): the second's loudest peak, sync, the MER reading count and values -
        // so the watchdog can be replayed on real recordings (and a file's MER / BER read off).
        static double nextTrace = 1.0;
        if (getenv("FMTRACE") && t >= nextTrace) {
            nextTrace += 1.0;
            const float peakMax = J(takePeakMaxNative)(E, nullptr);
            std::string sig = str(J(getSignalNative)(E, nullptr));
            std::map<std::string, std::string> kv; std::stringstream ss(sig); std::string line;
            while (getline(ss, line)) { size_t eq = line.find('='); if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1); }
            // (Build 41 final: + the analog FM's quieting and carrier level - the "no sync -> lower" walk's guard)
            printf("TRACE %.2f peak %.1f synced %s merCount %s merLower %s merUpper %s ber %s berAvg %s quiet %s carrier %s crc %s\n", t, peakMax,
                   kv["synced"].c_str(), kv["merCount"].c_str(), kv["merLower"].c_str(), kv["merUpper"].c_str(), kv["ber"].c_str(), kv["berAvg"].c_str(),
                   kv["fmQuietDb"].c_str(), kv["fmCarrierDb"].c_str(), kv["crcErrors"].c_str());
        }
        static bool speedStarted = false;           // SPEEDTEST=5: press the button once, at 5 s
        if (getenv("SPEEDTEST") && !speedStarted && t >= atof(getenv("SPEEDTEST"))) {
            speedStarted = true;
            printf("%7.2f  >>> speed test: %d (0 = started)\n", t, (int)J(startSpeedTestNative)(E, nullptr));
        }
        loadTicks += 1; loadFm += g_fmLoadPct.load(); loadHd += g_hdLoadPct.load(); lastT = t;
        if (g_hdRest.load() == hdsearch::RESTING) restTicks += 1;
        if (t >= nextPrint) {
            nextPrint += printEvery;
            std::string sig = str(J(getSignalNative)(E, nullptr));
            static bool dumped = false;                 // SIGDUMP=20: print the whole status text once, at 20 s
            if (getenv("SIGDUMP") && !dumped && t >= atof(getenv("SIGDUMP"))) { dumped = true; printf("---- getSignalNative at %.2f s ----\n%s----\n", t, sig.c_str()); }
            std::map<std::string, std::string> kv; std::stringstream ss(sig); std::string line;
            while (getline(ss, line)) { size_t eq = line.find('='); if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1); }
            printf("%7.2f  prog %d  synced %s  hd %-4s %2s%% demod %2s%%  align %-9s %7s ms %s fr r %s n=%s/%s  blend %-8s toHd %s toAnalog %s dips %s  '%s'  clock %s ppm (%s, in use %s, err %s fr, tuning says %s%s%s%s, scatter x%s) carrier %s Hz  rds %s '%s'%s%s same %s '%s' contest %s own %s%s\n", t, (int)J(getProgramNative)(E, nullptr),
                   kv["synced"].c_str(), kv["hdSearch"].c_str(), kv["hdLoadPct"].c_str(), kv["fmLoadPct"].c_str(),
                   kv["alignState"].c_str(), kv["alignMs"].c_str(), kv["alignFrames"].c_str(), kv["alignCorr"].c_str(), kv["alignCount"].c_str(), kv["alignTries"].c_str(),
                   kv["blendState"].c_str(), kv["blendToHd"].c_str(), kv["blendToAnalog"].c_str(), kv["blendDips"].c_str(), kv["blendReason"].c_str(),
                   kv["clockPpm"].c_str(), kv["clockState"].c_str(), kv["clockUsePpm"].c_str(), kv["clockErr"].c_str(), kv["clockGuessPpm"].c_str(),
                   kv["clockUnused"].empty() ? "" : "; NOT USED: ", kv["clockUnused"].c_str(), kv["clockUnused"].empty() ? "" : (" " + kv["clockUnusedPpm"]).c_str(),
                   kv["clockScatter"].c_str(), kv["fmOffsetHz"].c_str(),
                   kv["rdsPi"].c_str(), kv["rdsCall"].c_str(), kv["rdsCallMaybe"].empty() ? "" : " maybe ", kv["rdsCallMaybe"].c_str(),
                   kv["hdSame"].c_str(), kv["hdSameCall"].c_str(), kv["hdContest"].c_str(), kv["hdOwnPi"].empty() ? "-" : kv["hdOwnPi"].c_str(),
                   kv["blendSilent"] == "1" ? ("  SILENT " + kv["blendSilentSecs"] + " s").c_str() : "");
            if (kv["am"] == "1")       // AM: the HD figures, and (build 18) the analog AM demodulator's
                printf("        AM  mode %s  ber %s  kbps %s  gain %s dB (auto %s)  direct sampling %s  peak %s dBFS  '%s'  | analog: locked %s carrier %s dBFS C/N %s dB offset %s Hz pilot %s (%s %%) stereo %s %% bw %s\n",
                       kv["mode"].c_str(), kv["ber"].c_str(), kv["kbps"].c_str(), kv["gainDb"].c_str(), kv["gainAuto"].c_str(), kv["direct"].c_str(), kv["peakDbfs"].c_str(), kv["station"].c_str(),
                       kv["amLocked"].c_str(), kv["amCarrierDb"].c_str(), kv["amSnrDb"].c_str(), kv["amOffsetHz"].c_str(), kv["amPilot"].c_str(), kv["amPilotPct"].c_str(), kv["amStereoPct"].c_str(), kv["amBandwidth"].c_str());
            fflush(stdout);
        }
    };
    static FakeArray audio; audio.s.resize(4096);
    static auto pull = [](int timeoutMs) {            // like the AudioPlayer: takes what is ready
        jint n = J(readAudioNative)(E, nullptr, (jshortArray)&audio, timeoutMs);
        if (wav && n > 0) { fwrite(audio.s.data(), 2, (size_t)n, wav); wavBytes += (uint32_t)n * 2; }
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
        for (int waited = 0; J(isSpeedTestBusyNative)(&env, nullptr) == JNI_TRUE && waited < 3000; waited++) {
            std::string now = str(J(getSpeedTestNative)(&env, nullptr));
            if (now != last) { printf("%s\n", now.c_str()); last = now; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        printf("---- speed test ----\n%s\n----\n", str(J(getSpeedTestNative)(&env, nullptr)).c_str());
    }
    J(stopStreamNative)(&env, nullptr);
    if (FakeArray *r = (FakeArray *)J(takeIqRecordNative)(&env, nullptr))      // 1.3: a recording still going on ends with the stream
        printf("IQ recording saved: %lld bytes, reason %lld\n", (long long)r->l[0], (long long)r->l[1]);
    J(closeDongleNative)(&env, nullptr);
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
