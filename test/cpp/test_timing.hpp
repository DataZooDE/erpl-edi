#pragma once
// Wall-time checks of the hostile-input tests. They are hang guards: the guarantees are the limits the tests assert
// next to them. A sanitizer build (make sanitize) runs the same code 5-20x slower, so its budgets are scaled.
#include <chrono>

namespace edi_test {

#if defined(__SANITIZE_ADDRESS__)
constexpr double kTimeScale = 20.0;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
constexpr double kTimeScale = 20.0;
#else
constexpr double kTimeScale = 1.0;
#endif
#else
constexpr double kTimeScale = 1.0;
#endif

inline double Seconds(std::chrono::steady_clock::time_point t0) {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

//! The budget for this build: `seconds` in a normal build, scaled under sanitizers.
constexpr double Budget(double seconds) {
	return seconds * kTimeScale;
}

} // namespace edi_test
