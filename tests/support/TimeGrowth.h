#pragma once

// Checks that work grows with the size of its input and not with its square, without a time limit in seconds: a
// coverage or sanitizer build can be a hundred times slower than a release build.

#include <algorithm>
#include <cstddef>
#include <ctime>

namespace smatchet_tests {

/// How many times as long `work(4 * size)` takes as `work(size)`: about 4 when linear, 16 when quadratic. Prepare the
/// input for both sizes outside `work`.
///
/// Another program on the same processor must not change the result. So both sides do the same amount of work, for at
/// least 0.1 s, and count processor time where `std::clock` does (MSVC's counts all time). Each keeps its shortest
/// round, and more rounds follow while the result is not below `limit`.
template <typename Work> double TimeGrowth(const Work& work, std::size_t size, double limit) {
    const auto seconds = [&work](std::size_t count, std::size_t times) {
        const std::clock_t start = std::clock();
        for (std::size_t i = 0; i < times; ++i)
            work(count);
        return static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
    };
    std::size_t times = 1;
    double small = seconds(size, 4);
    while (small < 0.1 && times < 1000000) {
        times *= 2;
        small = seconds(size, 4 * times);
    }
    double large = seconds(4 * size, times);
    double growth = 4 * large / (std::max)(small, 1e-6);
    for (int round = 1; round < 10 && (round < 2 || growth >= limit); ++round) {
        small = (std::min)(small, seconds(size, 4 * times));
        large = (std::min)(large, seconds(4 * size, times));
        growth = 4 * large / (std::max)(small, 1e-6);
    }
    return growth;
}

} // namespace smatchet_tests
