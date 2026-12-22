#include "feedarch/ModulationEngine.h"

#include <numbers>

namespace feedarch {

namespace {
double value(const ParameterValues& v, Param p) noexcept { return static_cast<double>(v[static_cast<std::size_t>(p)]); }
double cyclesPerBeat(const ParameterValues& v, int lfo) noexcept {
    return 1.0 / kDivisionBeats[static_cast<std::size_t>(std::lround(value(v, lfoParam(lfo, LfoParam::Division))))];
}
bool synced(const ParameterValues& v, int lfo) noexcept { return value(v, lfoParam(lfo, LfoParam::Sync)) >= 0.5; }
} // namespace

int ModulationEngine::findTarget(std::uint32_t id) noexcept {
    // IDs of the sound parameters, looked up through a table built by the compiler.
    static constexpr auto table = [] {
        std::array<std::int16_t, 4096> t{};
        for (auto& x : t) x = -1;
        for (std::size_t i = 0; i < kNumSoundParams; ++i) t[kParameterInfo[i].id] = static_cast<std::int16_t>(i);
        return t;
    }();
    return id < table.size() ? table[id] : -1;
}

bool ModulationEngine::active(const ParameterValues& base) noexcept {
    for (int s = 0; s < kNumSlots; ++s)
        if (value(base, slotParam(s, SlotParam::Source)) >= 0.5 && value(base, slotParam(s, SlotParam::Amount)) != 0.0
            && findTarget(static_cast<std::uint32_t>(std::lround(value(base, slotParam(s, SlotParam::Target))))) >= 0) return true;
    return false;
}

void ModulationEngine::restart(const ParameterValues& base, const ControlTime& t) noexcept {
    for (int i = 0; i < kNumLfos; ++i)
        phase_[static_cast<std::size_t>(i)] = synced(base, i) ? t.beats * cyclesPerBeat(base, i) : t.seconds * value(base, lfoParam(i, LfoParam::Rate));
    level_.fill(0.0);
    outputs_.fill(0.0);
}

void ModulationEngine::step(const ParameterValues& base, const ControlTime& t, double inputPeak, double outputPeak) noexcept {
    const auto seed = static_cast<std::uint32_t>(std::lround(value(base, controlParam(ControlParam::Seed))));
    for (int i = 0; i < kNumLfos; ++i) {
        const auto u = static_cast<std::size_t>(i);
        const double x = phase_[u], f = x - std::floor(x);
        double y = 0.0;
        switch (static_cast<LfoShape>(std::lround(value(base, lfoParam(i, LfoParam::Shape))))) {
            case LfoShape::Triangle: y = 1.0 - 4.0 * std::abs(f - 0.5); break;
            case LfoShape::Saw: y = 2.0 * f - 1.0; break;
            case LfoShape::Square: y = f < 0.5 ? 1.0 : -1.0; break;
            case LfoShape::SampleAndHold: y = steppedNoise(seed, 0x4C460000u + static_cast<std::uint32_t>(i), x); break;
            case LfoShape::SmoothRandom: y = smoothNoise(seed, 0x4C460000u + static_cast<std::uint32_t>(i), x); break;
            case LfoShape::Sine:
            case LfoShape::Count: y = std::sin(2.0 * std::numbers::pi * f); break;
        }
        outputs_[1 + u] = y;
        phase_[u] += t.step * (synced(base, i) ? t.bpm / 60.0 * cyclesPerBeat(base, i) : value(base, lfoParam(i, LfoParam::Rate)));
    }
    for (int i = 0; i < kNumFollowers; ++i) {
        const auto u = static_cast<std::size_t>(i);
        const double gain = std::pow(10.0, value(base, followerParam(i, FollowerParam::Gain)) / 20.0);
        const double peak = std::min(1.0, gain * (value(base, followerParam(i, FollowerParam::Source)) >= 0.5 ? outputPeak : inputPeak));
        const double ms = value(base, followerParam(i, peak > level_[u] ? FollowerParam::Attack : FollowerParam::Release));
        level_[u] += (peak - level_[u]) * (1.0 - std::exp(-1000.0 * t.step / ms));
        outputs_[1 + kNumLfos + u] = level_[u];
    }
}

} // namespace feedarch
