#pragma once
#include "feedarch/SoundSculptor.h"

namespace feedarch {

// Which parameters may evolve on their own, and between which values.
struct EvolutionRange {
    bool allowed = false;
    float lowest = 0.0f, highest = 0.0f;
};
using EvolutionRanges = std::array<EvolutionRange, kNumSoundParams>;

// A musically safe selection: colour, movement, density and connections of all lines. Levels,
// global mix, delay times and on/off switches stay as the user set them.
EvolutionRanges defaultEvolutionRanges() noexcept;

// Moves the allowed parameters around the values the user has set.
//
//   speed       how fast                      depth      how far, as a share of the allowed range
//   complexity  how many at the same time     stability  how much of the time they rest
//   randomness  regular waves to wandering    growth, decay  slow drift to more or less energy
//   amount      scales everything
class EvolutionEngine {
public:
    EvolutionEngine() { setRanges(defaultEvolutionRanges()); }
    void setRanges(const EvolutionRanges& r) noexcept;
    static bool active(const ParameterValues& base) noexcept;
    void restart(const ParameterValues& base, const ControlTime& t) noexcept;
    void step(const ParameterValues& base, const ControlTime& t, const SoundSculptor& sculptor) noexcept;

    // `value(index)` is where a parameter stands on the 0-1 scale before evolution.
    template <typename Value, typename Set> void apply(Value&& value, Set&& set) const noexcept {
        for (std::size_t k = 0; k < count_; ++k) {
            const Target& t = targets_[k];
            const double from = value(t.param);
            // A value the user has set outside the range stays reachable.
            set(t.param, std::clamp(from + offsets_[k], std::min(t.low, from), std::max(t.high, from)));
        }
    }

private:
    struct Target {
        std::size_t param = 0;
        std::uint32_t id = 0;
        double low = 0.0, high = 0.0, energy = 0.0;
    };
    std::array<Target, kNumSoundParams> targets_{};
    std::array<double, kNumSoundParams> offsets_{};
    std::size_t count_ = 0;
    double phase_ = 0.0, drift_ = 0.0;
};

} // namespace feedarch
