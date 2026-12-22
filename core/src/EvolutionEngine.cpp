#include "feedarch/EvolutionEngine.h"

#include <numbers>
#include <string_view>

namespace feedarch {

namespace {
double value(const ParameterValues& v, ControlParam p) noexcept { return static_cast<double>(v[static_cast<std::size_t>(controlParam(p))]); }
double share(const ParameterValues& v, ControlParam p) noexcept { return 0.01 * value(v, p); }

struct Rule {
    std::string_view name;
    float lowest, highest;
    double energy; // how the parameter follows growth (+) and decay (-)
};
constexpr Rule kRules[] = {
    {"feedback", 45, 108, 1.0},        {"fine", -25, 25, 0.0},           {"filter", 250, 14000, 0.8},
    {"resonance", 0, 60, 0.3},         {"saturation", 0, 45, 0.7},       {"mod.depth", 0, 35, 0.5},
    {"width", 40, 180, 0.4},           {"pan", -80, 80, 0.0},            {"resonator", 0, 60, 0.4},
    {"resonator.decay", 0.5f, 12, 0.6},{"grain", 0, 70, 0.6},            {"grain.density", 5, 60, 1.0},
    {"grain.spray", 10, 700, 0.5},     {"grain.reverse", 0, 60, 0.2},    {"grain.scatter", 0, 7, 0.4},
    {"spectral.smear", 0, 90, 0.4},    {"spectral.warp", -8, 8, 0.0},    {"space.diffusion", 0, 80, 0.6},
    {"space.swirl", -30, 30, 0.0},     {"space.distance", 0, 50, -0.8},  {"space.movement", 0, 70, 0.3},
    {"reverb", 0, 45, 0.3},
};
const Rule* ruleFor(const ParameterInfo& i) noexcept {
    for (const auto& r : kRules)
        if (r.name == i.name) return &r;
    return nullptr;
}
bool isSend(const ParameterInfo& i) noexcept { return i.line > 0 && std::string_view(i.name).starts_with("from"); }
bool isContinuous(const ParameterInfo& i) noexcept { return std::string_view(i.unit) != "switch" && std::string_view(i.unit) != "choice"; }
} // namespace

EvolutionRanges defaultEvolutionRanges() noexcept {
    EvolutionRanges r{};
    for (std::size_t i = 0; i < kNumSoundParams; ++i) {
        if (const Rule* rule = ruleFor(kParameterInfo[i])) r[i] = {true, rule->lowest, rule->highest};
        else if (isSend(kParameterInfo[i])) r[i] = {true, -40.0f, 40.0f};
    }
    return r;
}

void EvolutionEngine::setRanges(const EvolutionRanges& ranges) noexcept {
    count_ = 0;
    for (std::size_t i = 0; i < kNumSoundParams; ++i) {
        const auto& r = ranges[i];
        const auto& info = kParameterInfo[i];
        if (!r.allowed || !isContinuous(info)) continue;
        const double a = toNormal(info, static_cast<double>(std::clamp(r.lowest, info.min, info.max)));
        const double b = toNormal(info, static_cast<double>(std::clamp(r.highest, info.min, info.max)));
        const Rule* rule = ruleFor(info);
        targets_[count_] = {i, info.id, std::min(a, b), std::max(a, b), rule ? rule->energy : 0.0};
        offsets_[count_] = 0.0;
        ++count_;
    }
}

bool EvolutionEngine::active(const ParameterValues& base) noexcept {
    return (value(base, ControlParam::Evolution) >= 0.5 && value(base, ControlParam::EvolutionAmount) > 0.0)
           || (value(base, ControlParam::SculptorMode) >= 0.5 && value(base, ControlParam::SculptorIntensity) > 0.0);
}

void EvolutionEngine::restart(const ParameterValues& base, const ControlTime& t) noexcept {
    phase_ = t.seconds * 0.002 * std::pow(500.0, share(base, ControlParam::EvolutionSpeed));
    drift_ = 0.0;
}

void EvolutionEngine::step(const ParameterValues& base, const ControlTime& t, const SoundSculptor& sculptor) noexcept {
    const bool on = value(base, ControlParam::Evolution) >= 0.5;
    const auto seed = static_cast<std::uint32_t>(std::lround(value(base, ControlParam::Seed)));
    const double amount = on ? share(base, ControlParam::EvolutionAmount) : 0.0, depth = share(base, ControlParam::MutationDepth);
    const double complexity = share(base, ControlParam::Complexity), randomness = share(base, ControlParam::Randomness);
    const double rest = 0.85 * share(base, ControlParam::Stability);
    const double cyclesPerSecond = 0.002 * std::pow(500.0, share(base, ControlParam::EvolutionSpeed)); // 0.002-1 Hz
    phase_ += cyclesPerSecond * t.step;
    const double pull = share(base, ControlParam::Growth) - share(base, ControlParam::Decay);
    drift_ += (pull - drift_) * std::min(1.0, 0.25 * cyclesPerSecond * t.step); // takes about four cycles

    for (std::size_t k = 0; k < count_; ++k) {
        const Target& p = targets_[k];
        const double rank = hashed(seed, p.id, -1), own = hashed(seed, p.id, -2), tempo = std::exp2(2.0 * hashed(seed, p.id, -3) - 1.0);
        double move = 0.0;
        const double joins = std::clamp((1.1 * complexity - rank) * 10.0, 0.0, 1.0);
        if (amount > 0.0 && joins > 0.0) {
            const double x = phase_ * tempo + own;
            const double wave = randomness < 1.0 ? std::sin(2.0 * std::numbers::pi * x) : 0.0;
            const double wander = randomness > 0.0 ? smoothNoise(seed, p.id, 2.0 * x + 16.0) : 0.0;
            move = wave + randomness * (wander - wave);
            // Small movements are swallowed, so the parameter rests and leaves only now and then.
            move = std::copysign(std::max(0.0, std::abs(move) - rest) / (1.0 - rest), move) * joins * depth;
        }
        if (sculptor.chaos() > 0.0) {
            const auto axis = static_cast<std::size_t>(3.0 * own);
            const double sign = rank < 0.5 ? -1.0 : 1.0;
            move += sculptor.chaos() * sign * sculptor.chaotic(axis) * (0.4 + 0.6 * (tempo - 0.5) / 1.5);
        }
        const double energy = p.energy * (sculptor.energy() + amount * drift_);
        offsets_[k] = 0.5 * (p.high - p.low) * (amount > 0.0 ? amount * move + (1.0 - amount) * (sculptor.chaos() > 0.0 ? move : 0.0) : move)
                      + (p.high - p.low) * energy;
    }
}

} // namespace feedarch
