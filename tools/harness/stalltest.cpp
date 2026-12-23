// Harness only (1.5.2): iq::TcpSource against a server that goes silent (rtltcp_stall.py). Run by
// stalltest.sh, one case per server: stalltest PORT pauses|silent|drip|idle|close|nohello
#include "iqsource_tcp.hpp"
#include <cstdio>
static std::atomic<long> bytes{0};
static void cb(unsigned char *, uint32_t len, void *) { bytes += len; }
static int fails = 0;
static std::string name;
static void chk(bool ok, const char *w) { printf("[%s] %s: %s\n", ok ? " ok " : "FAIL", name.c_str(), w); if (!ok) fails++; }
static double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void sleepS(double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s)); }
int main(int, char **argv) {
    name = argv[2];
    std::string rep;
    const double t0 = now();
    if (name == "nohello") {
        std::thread t([] { sleepS(1.0); iq::TcpSource::cancelOpen(); });
        auto s = iq::TcpSource::open("127.0.0.1", atoi(argv[1]), &rep);
        const double took = now() - t0;
        t.join();
        chk(s == nullptr && took > 0.9 && took < 1.3, "cancelOpen() ended the wait for the greeting at once");
        const double t1 = now();
        s = iq::TcpSource::open("127.0.0.1", atoi(argv[1]), &rep);
        chk(s == nullptr && now() - t1 > 3.5, "the next open() waits its full time again");
        const int turn = iq::TcpSource::cancelOpen();
        iq::TcpSource::cancelOpen();                        // Stop, before the open() has even begun
        const double t2 = now();
        s = iq::TcpSource::open("127.0.0.1", atoi(argv[1]), &rep, turn);
        chk(s == nullptr && now() - t2 < 0.1, "an open() cancelled before it began doesn't wait");
        return fails;
    }
    auto s = iq::TcpSource::open("127.0.0.1", atoi(argv[1]), &rep);
    chk(s != nullptr, "connected"); if (!s) return 1;
    s->setSampleRate(1488375); s->setFrequency(101100000); s->flush();
    if (name == "idle") { sleepS(7.5); chk(!s->lost(), "silent for 7.5 s while nobody streams: not lost"); }
    std::atomic<bool> done{false}; int r = 0;
    const double t1 = now();
    std::thread t([&] { r = s->stream(cb, nullptr); done = true; });
    const double limit = name == "pauses" ? 14.0 : name == "drip" ? 9.0 : 7.0;
    while (!done && now() - t1 < limit) sleepS(0.02);
    const double took = now() - t1;
    printf("   %s: stream %s after %.1f s, %ld bytes\n", name.c_str(), done ? "ended" : "still running", took, bytes.load());
    if (name == "pauses" || name == "drip") chk(!done && !s->lost(), "never lost");
    if (name == "silent") chk(done && r == -1 && s->lost() && s->stalled() && took > 5.8 && took < 6.8, "stalled ~5 s after the last sample (at 1 s)");
    if (name == "idle") chk(done && s->stalled() && took > 4.7 && took < 5.7, "stalled 5 s after the stream began, not before");
    if (name == "close") chk(done && s->lost() && !s->stalled(), "closed by the server: lost, not stalled");
    s->cancel(); t.join();
    return fails;
}
