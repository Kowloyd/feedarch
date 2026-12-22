#include "feedarch/SpaceProcessor.h"

namespace feedarch {

namespace {
constexpr double kStageMs[2][4] = {{13.7, 9.1, 22.3, 31.7}, {14.9, 8.3, 23.9, 29.3}};
constexpr double kStageGain = 0.6;
} // namespace

void SpaceProcessor::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = 0; i < kStages; ++i) stages_[c][i].prepare(2.0 * 0.001 * kStageMs[c][i] * sampleRate + 4.0);
    for (auto* s : {&diffusion_, &swirl_, &distance_, &movement_, &moveHz_}) s->prepare(sampleRate, 0.05);
    entry_.prepare(sampleRate, 0.03);
    airFor_ = -1.0;
    reset();
}

void SpaceProcessor::reset() noexcept {
    for (auto& channel : stages_) for (auto& s : channel) s.clear();
    airL_.reset();
    airR_.reset();
    phase_ = 0.0;
}

void SpaceProcessor::apply(const Settings& s, bool snap) noexcept {
    const bool idle = snap || diffusion_.settledAt(0.0);
    for (std::size_t c = 0; c < 2; ++c)
        for (std::size_t i = 0; i < kStages; ++i) {
            if (idle) stages_[c][i].clear();
            stages_[c][i].setLength(0.001 * kStageMs[c][i] * s.size * sampleRate_, idle);
        }
    if (idle) {
        entry_.snap(snap ? 1.0 : 0.0);
        entry_.setTarget(1.0);
    }
    const auto to = [snap](Smoother& m, double v) { snap ? m.snap(v) : m.setTarget(v); };
    to(diffusion_, s.diffusion);
    to(swirl_, s.swirl);
    to(distance_, s.distance);
    to(movement_, s.movement);
    to(moveHz_, s.moveHz);
}

Stereo SpaceProcessor::inLoop(Stereo x) noexcept {
    const double diffusion = diffusion_.next(), swirl = swirl_.next();
    if (diffusion > 0.0) {
        const double entry = entry_.next();
        double v[2] = {entry * x.l, entry * x.r};
        for (std::size_t c = 0; c < 2; ++c)
            for (auto& stage : stages_[c]) { // all-pass: spreads sound in time, keeps its energy
                const double delayed = stage.read(), stored = v[c] + kStageGain * delayed;
                stage.push(stored);
                v[c] = delayed - kStageGain * stored;
            }
        x.l += diffusion * (v[0] - x.l);
        x.r += diffusion * (v[1] - x.r);
    }
    if (swirl != 0.0) {
        if (swirl != turnFor_) {
            turnFor_ = swirl;
            turnC_ = std::cos(0.5 * std::numbers::pi * swirl);
            turnS_ = std::sin(0.5 * std::numbers::pi * swirl);
        }
        x = {turnC_ * x.l - turnS_ * x.r, turnS_ * x.l + turnC_ * x.r};
    }
    return x;
}

Stereo SpaceProcessor::atOutput(Stereo x) noexcept {
    const double distance = distance_.next(), movement = movement_.next();
    phase_ += moveHz_.next() / sampleRate_;
    if (phase_ >= 1.0) phase_ -= 1.0;
    if (distance > 0.0) {
        if (distance != airFor_) {
            airFor_ = distance;
            airK_ = OnePole::coefficient(20000.0 * std::pow(0.04, distance), sampleRate_);
        }
        // Far sounds are quieter, duller and narrower.
        const double level = 1.0 / (1.0 + 3.0 * distance), side = 0.25 * distance * (x.l - x.r);
        const double l = x.l - side, r = x.r + side;
        const double k = std::min(1.0, 20.0 * distance); // eases the filter in
        x = {level * (l + k * (airL_.lowpass(l, airK_) - l)), level * (r + k * (airR_.lowpass(r, airK_) - r))};
    }
    if (movement > 0.0) {
        const double pan = movement * std::sin(2.0 * std::numbers::pi * phase_);
        // Moves the sound itself, so nothing disappears when it sits on one side only.
        const double toLeft = std::max(0.0, -pan), toRight = std::max(0.0, pan);
        x = {x.l * (1.0 - toRight) + 0.7 * x.r * toLeft, x.r * (1.0 - toLeft) + 0.7 * x.l * toRight};
    }
    return x;
}

} // namespace feedarch
