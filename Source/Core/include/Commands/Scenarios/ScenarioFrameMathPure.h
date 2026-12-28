#ifndef SMATCHET_COMMANDS_SCENARIOS_SCENARIO_FRAME_MATH_PURE_H
#define SMATCHET_COMMANDS_SCENARIOS_SCENARIO_FRAME_MATH_PURE_H

// Arithmetic on the numbers a scenario takes from its arguments. A scenario accepts every int (ScenarioRunner), so
// the sum of two of them can be beyond int, and signed overflow is undefined behaviour.

#include <limits>

namespace smatchet {
namespace cmd {

/// a + b, held at the end of int's range that the sum would pass.
inline int SaturatingAdd(int a, int b) {
    if (b > 0 && a > (std::numeric_limits<int>::max)() - b) {
        return (std::numeric_limits<int>::max)();
    }
    if (b < 0 && a < (std::numeric_limits<int>::min)() - b) {
        return (std::numeric_limits<int>::min)();
    }
    return a + b;
}

/// Every how many of `count` rows one is marked so that about `ratio` of them are: at least 1, and `count` (one
/// stride past the last row, so none is marked) for a ratio that is zero, negative, not a number, or too small.
inline int StrideForRatio(int count, float ratio) {
    const int none = count > 1 ? count : 1;
    if (!(ratio > 0.0f)) {
        return none;
    }
    const float stride = 1.0f / ratio;
    if (!(stride < static_cast<float>(none))) {
        return none;
    }
    return stride < 1.0f ? 1 : static_cast<int>(stride);
}

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_SCENARIOS_SCENARIO_FRAME_MATH_PURE_H
