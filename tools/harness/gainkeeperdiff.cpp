// Harness only (macOS port, step 2a-1): the other side of the GainKeeper comparison - the C++
// port (core/src/gainkeeper.hpp), driven by the same lines on stdin as gainkeeperdiff.kt (the
// Kotlin original), answering with the same line. See gainkeeperdiff.kt for the line formats;
// gainkeeperdiff.py runs both in lockstep. Built by gainkeeperdiff.sh.
#include "gainkeeper.hpp"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

int main() {
    std::unique_ptr<gainkeeper::GainKeeper> keeper;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream in(line);
        std::vector<std::string> f;
        std::string w;
        while (in >> w) f.push_back(w);
        if (f.empty()) continue;
        if (f[0] == "S") {
            std::vector<int> steps;
            for (size_t k = 1; k < f.size(); k++) steps.push_back(std::atoi(f[k].c_str()));
            keeper.reset(new gainkeeper::GainKeeper(steps));
            continue;
        }
        if ((f[0] != "R" && f[0] != "T") || !keeper) { std::fprintf(stderr, "bad line: %s\n", line.c_str()); return 1; }
        gainkeeper::GainKeeper &k = *keeper;
        const int64_t now = std::strtoll(f[1].c_str(), nullptr, 10);
        int answer = -1;
        if (f[0] == "R") {
            k.restart(now);
        } else {
            if (f.size() < 17) { std::fprintf(stderr, "short T line: %s\n", line.c_str()); return 1; }
            auto F = [&](size_t i) { return std::strtof(f[i].c_str(), nullptr); };
            auto I = [&](size_t i) { return std::atoi(f[i].c_str()); };
            auto B = [&](size_t i) { return f[i] == "1"; };
            answer = k.tick(now, I(2), F(3), B(4), I(5), F(6), F(7),
                            B(8), B(9), B(10), F(11), B(12), I(13), F(14), B(15), F(16));
        }
        std::printf("%d %d %d %d %d %lld %d %d %d %d %lld %d %d\n", answer, k.tryingTo(), k.walking() ? 1 : 0,
                    k.berTrying() ? 1 : 0, k.gainTrusted() ? 1 : 0, (long long)k.stableForMs(now), k.downs(),
                    k.ups(), k.lastFrom(), k.lastTo(), (long long)k.lastAtMs(), k.tries(), k.kept());
        std::fflush(stdout);
    }
    return 0;
}
