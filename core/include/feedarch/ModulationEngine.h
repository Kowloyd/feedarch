#pragma once
#include "feedarch/ControlMath.h"

namespace feedarch {

// Orders are stored in presets. Add new entries at the end.
enum class LfoShape : int { Sine, Triangle, Saw, Square, SampleAndHold, SmoothRandom, Count };
enum class ModSource : int { None, Lfo1, Lfo2, Lfo3, Lfo4, Follower1, Follower2, Count };

// Beats per cycle of a synchronised LFO: 4, 2 and 1 bars of 4/4, then 1/2, 1/4, 1/8, 1/16,
// triplet 1/4, triplet 1/8, dotted 1/4.
inline constexpr std::array<double, 10> kDivisionBeats{16, 8, 4, 2, 1, 0.5, 0.25, 2.0 / 3.0, 1.0 / 3.0, 1.5};

// Four LFOs, two envelope followers and sixteen connections to any sound parameter.
class ModulationEngine {
public:
    void restart(const ParameterValues& base, const ControlTime& t) noexcept;
    static bool active(const ParameterValues& base) noexcept;

    // Peak levels of input and output since the last step.
    void step(const ParameterValues& base, const ControlTime& t, double inputPeak, double outputPeak) noexcept;

    // Adds all connections to `normal`, the parameters on the 0-1 scale.
    template <typename Add> void contribute(const ParameterValues& base, Add&& add) const noexcept {
        for (int s = 0; s < kNumSlots; ++s) {
            const auto get = [&](SlotParam p) { return base[static_cast<std::size_t>(slotParam(s, p))]; };
            const auto source = static_cast<std::size_t>(std::lround(get(SlotParam::Source)));
            const float amount = get(SlotParam::Amount);
            if (source == 0 || amount == 0.0f) continue;
            const int target = findTarget(static_cast<std::uint32_t>(std::lround(get(SlotParam::Target))));
            if (target >= 0) add(static_cast<std::size_t>(target), 0.01 * static_cast<double>(amount) * outputs_[source]);
        }
    }

    // Index of the sound parameter with this permanent ID, or -1.
    static int findTarget(std::uint32_t id) noexcept;
    double output(ModSource s) const noexcept { return outputs_[static_cast<std::size_t>(s)]; }

private:
    std::array<double, kNumLfos> phase_{};     // in cycles, never wrapped: random shapes need the count
    std::array<double, kNumFollowers> level_{};
    std::array<double, static_cast<std::size_t>(ModSource::Count)> outputs_{};
};

} // namespace feedarch
