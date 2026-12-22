#include "feedarch/MasterProcessor.h"

namespace feedarch {

namespace {
constexpr double kTankMs[8] = {29.7, 37.1, 41.1, 43.7, 53.3, 61.7, 71.3, 83.9};
}

void MasterProcessor::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    filter_.prepare(sampleRate);
    saturation_.prepare(sampleRate);
    mover_.prepare(sampleRate);
    for (auto* s : {&hz_, &resonance_, &drive_, &compressor_, &width_, &reverb_}) s->prepare(sampleRate, 0.03);
    attack_ = 1.0 - std::exp(-1.0 / (0.01 * sampleRate));
    release_ = 1.0 - std::exp(-1.0 / (0.2 * sampleRate));
    for (std::size_t i = 0; i < kTanks; ++i) tanks_[i].prepare(2.0 * 0.001 * kTankMs[i] * sampleRate + 4.0);
    reset();
}

void MasterProcessor::reset() noexcept {
    filter_.reset();
    saturation_.reset();
    mover_.reset();
    envelopeDb_ = -120.0;
    for (auto& t : tanks_) t.clear();
    for (auto& d : damping_) d.reset();
}

void MasterProcessor::apply(const Settings& s, bool snap) noexcept {
    const bool idle = snap || reverb_.settledAt(0.0);
    for (std::size_t i = 0; i < kTanks; ++i) {
        const double samples = std::round(0.001 * kTankMs[i] * s.reverbSize * sampleRate_);
        if (idle) {
            tanks_[i].clear();
            damping_[i].reset();
        }
        tanks_[i].setLength(samples, idle);
        decay_[i] = std::pow(10.0, -3.0 * samples / (s.reverbSeconds * sampleRate_));
    }
    dampingK_ = OnePole::coefficient(s.reverbDampingHz, sampleRate_);
    filter_.setType(s.filterType, snap);
    SpaceProcessor::Settings move;
    move.movement = s.movement;
    move.moveHz = s.moveHz;
    mover_.apply(move, snap);
    const auto to = [snap](Smoother& m, double v) { snap ? m.snap(v) : m.setTarget(v); };
    to(hz_, s.filterHz);
    to(resonance_, s.resonance);
    to(drive_, 8.0 * s.saturation * s.saturation);
    to(compressor_, s.compressor);
    to(width_, s.width - 1.0);
    to(reverb_, s.reverb);
}

Stereo MasterProcessor::compress(Stereo x, double amount) noexcept {
    // One knob: threshold -6 to -30 dB, ratio 1:1 to 5:1, half of the reduction given back.
    const double peak = std::max({std::abs(x.l), std::abs(x.r), 1e-6});
    const double level = 20.0 * std::log10(peak);
    envelopeDb_ += (level - envelopeDb_) * (level > envelopeDb_ ? attack_ : release_);
    const double threshold = -6.0 - 24.0 * amount, slope = 1.0 - 1.0 / (1.0 + 4.0 * amount);
    const double over = std::max(0.0, envelopeDb_ - threshold);
    const double gain = std::pow(10.0, (-slope * over - 0.5 * slope * threshold) / 20.0);
    return {gain * x.l, gain * x.r};
}

Stereo MasterProcessor::reverberate(Stereo x) noexcept {
    std::array<double, kTanks> v;
    double sum = 0.0;
    Stereo y{};
    for (std::size_t i = 0; i < kTanks; ++i) {
        v[i] = damping_[i].lowpass(decay_[i] * tanks_[i].read(), dampingK_);
        sum += v[i];
        const double sign = (i & 2) != 0 ? -1.0 : 1.0;
        ((i & 1) != 0 ? y.r : y.l) += sign * v[i];
    }
    sum *= 2.0 / kTanks; // lossless mixing: every tank feeds every other one
    for (std::size_t i = 0; i < kTanks; ++i) tanks_[i].push(((i & 1) != 0 ? x.r : x.l) + v[i] - sum);
    return {0.5 * y.l, 0.5 * y.r};
}

Stereo MasterProcessor::process(Stereo x) noexcept {
    x = filter_.process(x, hz_.next(), resonance_.next(), sampleRate_);
    x = saturation_.process(x, drive_.next(), 0.0);
    const double compressor = compressor_.next(), widen = width_.next(), reverb = reverb_.next();
    if (compressor > 0.0) x = compress(x, compressor);
    const double side = 0.5 * (x.l - x.r) * widen;
    x = mover_.atOutput({x.l + side, x.r - side});
    if (reverb > 0.0) {
        const Stereo r = reverberate(x);
        x = {(1.0 - 0.5 * reverb) * x.l + reverb * r.l, (1.0 - 0.5 * reverb) * x.r + reverb * r.r};
    }
    return x;
}

} // namespace feedarch
