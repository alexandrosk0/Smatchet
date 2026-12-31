#pragma once

// A wall-clock bound fails on a slow or busy runner and, raised far enough to pass there, stops catching anything on a
// fast one (#3592). A scan that is quadratic shows in how the time grows with the input, which neither changes.

#include <chrono>

namespace smatchet_test {

/// Seconds `work` takes, the fastest of `runs` calls: a neighbour on the runner only ever makes a call slower.
template <class Work> double FastestSeconds(const Work& work, int runs) {
    double fastest = 0.0;
    for (int run = 0; run < runs; ++run) {
        const auto start = std::chrono::steady_clock::now();
        work();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (run == 0 || seconds < fastest) {
            fastest = seconds;
        }
    }
    return fastest;
}

/// How much longer an input 8 times as large may take: linear work takes about 8 times, quadratic work about 64.
constexpr int kGrowthInputFactor = 8;
constexpr double kGrowthTimeLimit = 20.0;
/// So that a pause while timing an input of a few milliseconds does not count as growth.
constexpr double kGrowthSlackSeconds = 1.0;

/// The longest the large input may take, given the time of the small one.
inline double GrowthLimitSeconds(double smallSeconds) { return kGrowthTimeLimit * smallSeconds + kGrowthSlackSeconds; }

} // namespace smatchet_test
