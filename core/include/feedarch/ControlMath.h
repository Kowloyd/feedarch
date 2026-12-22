#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "feedarch/Parameters.h"

namespace feedarch {

using ParameterValues = std::array<float, kNumParams>;

// Movement is calculated on a 0-1 scale on which equal steps sound equal: logarithmic for
// frequencies and times, linear for the rest.
inline bool isLogarithmic(const ParameterInfo& i) noexcept {
    return i.min > 0.0f && i.unit[1] != '\0' ? (i.unit[0] == 'H' || (i.unit[0] == 'm' && i.unit[1] == 's')) : (i.min > 0.0f && i.unit[0] == 's' && i.unit[1] == '\0');
}
inline double toNormal(const ParameterInfo& i, double v) noexcept {
    return isLogarithmic(i) ? std::log(v / i.min) / std::log(static_cast<double>(i.max) / i.min) : (v - i.min) / (static_cast<double>(i.max) - i.min);
}
inline double fromNormal(const ParameterInfo& i, double n) noexcept {
    n = std::clamp(n, 0.0, 1.0);
    return isLogarithmic(i) ? i.min * std::pow(static_cast<double>(i.max) / i.min, n) : i.min + n * (static_cast<double>(i.max) - i.min);
}

// Random numbers that depend only on (seed, stream, position). Nothing is stored, so any moment
// of an evolving sound can be recalculated.
inline double hashed(std::uint32_t seed, std::uint32_t stream, std::int64_t position) noexcept { // 0 <= x < 1
    std::uint64_t z = (static_cast<std::uint64_t>(seed) << 32 | stream) + static_cast<std::uint64_t>(position) * 0x9E3779B97F4A7C15u;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    z ^= z >> 31;
    return static_cast<double>(z >> 11) * 0x1.0p-53;
}
inline double steppedNoise(std::uint32_t seed, std::uint32_t stream, double x) noexcept { // -1 to 1
    return 2.0 * hashed(seed, stream, static_cast<std::int64_t>(std::floor(x))) - 1.0;
}
inline double smoothNoise(std::uint32_t seed, std::uint32_t stream, double x) noexcept { // -1 to 1
    const double f = x - std::floor(x), s = f * f * (3.0 - 2.0 * f);
    const double a = steppedNoise(seed, stream, x), b = steppedNoise(seed, stream, x + 1.0);
    return a + s * (b - a);
}

struct Transport {
    bool playing = false;
    double seconds = 0.0; // song position at the start of the block
    double beats = 0.0;
    double bpm = 120.0;
};

// Time as the control modules see it, at one control step.
struct ControlTime {
    double seconds = 0.0; // since the start; follows the song position while the host plays
    double step = 0.0;    // length of one control step in seconds
    double beats = 0.0, bpm = 120.0;
};

} // namespace feedarch
