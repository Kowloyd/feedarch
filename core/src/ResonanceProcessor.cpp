#include "feedarch/ResonanceProcessor.h"

#include <complex>

namespace feedarch {

namespace {
constexpr std::size_t kCount = 12;
using Ratios = std::array<double, kCount>;

// Frequencies relative to the first resonance.
constexpr std::array<Ratios, static_cast<std::size_t>(ResonatorModel::Count)> kRatios{{
    // Slightly stiff string: k x sqrt(1 + 0.0003 k^2)
    {1.0, 2.001, 3.004, 4.010, 5.019, 6.032, 7.051, 8.076, 9.109, 10.149, 11.198, 12.257},
    // Bell: hum, prime, minor third, fifth, octave and the partials above
    {0.5, 1.0, 1.19, 1.5, 2.0, 2.51, 2.66, 3.01, 4.17, 5.43, 6.80, 8.21},
    // Thin rectangular plate: m^2 + 0.63 n^2
    {1.0, 2.160, 2.840, 4.000, 4.092, 5.908, 5.933, 6.798, 7.067, 8.638, 9.000, 10.202},
    // Wine glass: six modes, each split in two that beat slowly
    {1.0, 1.003, 2.32, 2.327, 4.25, 4.263, 6.63, 6.65, 9.38, 9.408, 12.6, 12.64},
}};
// How much faster high resonances fade than low ones.
constexpr std::array<double, static_cast<std::size_t>(ResonatorModel::Count)> kDamping{0.35, 0.25, 0.08, 0.15};
} // namespace

void ResonanceProcessor::prepare(double sampleRate) noexcept {
    sampleRate_ = sampleRate;
    amount_.prepare(sampleRate, 0.03);
    hz_.prepare(sampleRate, 0.05);
    decay_.prepare(sampleRate, 0.05);
    gate_.prepare(sampleRate, 0.02);
    gate_.snap(1.0);
    tunedHz_ = -1.0;
    reset();
}

void ResonanceProcessor::reset() noexcept {
    for (auto& m : modes_) m.l1 = m.l2 = m.r1 = m.r2 = 0.0;
    countdown_ = 0;
}

void ResonanceProcessor::apply(const Settings& s, bool snap) noexcept {
    wantedModel_ = s.model;
    if (snap || !active()) {
        // Inaudible until now: take over everything at once and start from silence.
        hz_.snap(s.hz);
        decay_.snap(s.decay);
        gate_.snap(1.0);
        if (model_ != s.model) tunedHz_ = -1.0;
        model_ = s.model;
        reset();
        amount_.snap(snap ? s.amount : 0.0);
        amount_.setTarget(s.amount);
        return;
    }
    amount_.setTarget(s.amount);
    hz_.setTarget(s.hz);
    decay_.setTarget(s.decay);
    gate_.setTarget(model_ == wantedModel_ ? 1.0 : 0.0);
}

void ResonanceProcessor::retune() noexcept {
    const double hz = hz_.value(), decay = decay_.value();
    if (hz == tunedHz_ && decay == tunedDecay_) return;
    tunedHz_ = hz;
    tunedDecay_ = decay;
    const auto index = static_cast<std::size_t>(model_);
    for (std::size_t i = 0; i < kModes; ++i) {
        Mode& m = modes_[i];
        const double ratio = kRatios[index][i], f = hz * ratio;
        m.on = f < 0.45 * sampleRate_;
        if (!m.on) {
            m.l1 = m.l2 = m.r1 = m.r2 = 0.0;
            continue;
        }
        // A resonance of bandwidth b fades by 60 dB in 2.2 / b seconds.
        const double bandwidth = 2.2 * (1.0 + kDamping[index] * std::max(0.0, ratio - 1.0)) / decay;
        m.g = std::tan(std::numbers::pi * f / sampleRate_);
        m.k = bandwidth / f;
        m.a = 1.0 / (1.0 + m.g * (m.g + m.k));
    }
    // Neighbouring resonances add up. Find the highest total gain and scale it back to 1.
    const auto response = [this](double g) {
        std::complex<double> sum{};
        for (const Mode& m : modes_) {
            if (!m.on) continue;
            const double r = g / m.g;
            const std::complex<double> band(0.0, m.k * r);
            sum += band / (1.0 - r * r + band);
        }
        return sum;
    };
    double highest = 1.0;
    for (std::size_t i = 0; i < kModes; ++i) {
        if (!modes_[i].on) continue;
        // Around its peak a resonance traces the circle 0.5 + 0.5 e^(j phi), while the others hardly
        // change. The point of that shifted circle farthest from zero is the local maximum.
        const std::complex<double> others = response(modes_[i].g) - 1.0;
        highest = std::max(highest, 0.5 + std::abs(0.5 + others));
        if (i + 1 == kModes || !modes_[i + 1].on) continue;
        for (const double t : {0.25, 0.5, 0.75})
            highest = std::max(highest, std::abs(response(modes_[i].g + t * (modes_[i + 1].g - modes_[i].g))));
    }
    scale_ = 1.0 / highest;
    boost_ = std::clamp(std::sqrt(60.0 * decay / 2.2), 1.0, 8.0);
}

Stereo ResonanceProcessor::process(Stereo input, Stereo feedback) noexcept {
    const double amount = amount_.next(), gate = gate_.next();
    hz_.next();
    decay_.next();
    if (model_ != wantedModel_ && gate_.settledAt(0.0)) {
        model_ = wantedModel_;
        tunedHz_ = -1.0;
        reset();
        gate_.setTarget(1.0);
    }
    if (countdown_ == 0) {
        retune();
        countdown_ = kUpdateInterval;
    }
    --countdown_;

    const Stereo drive{boost_ * input.l + feedback.l, boost_ * input.r + feedback.r};
    Stereo ring{};
    for (Mode& m : modes_) {
        if (!m.on) continue;
        const double vl = m.a * (m.l1 + m.g * (drive.l - m.l2)), vr = m.a * (m.r1 + m.g * (drive.r - m.r2));
        m.l1 = 2.0 * vl - m.l1;
        m.r1 = 2.0 * vr - m.r1;
        m.l2 += 2.0 * m.g * vl;
        m.r2 += 2.0 * m.g * vr;
        ring.l += m.k * vl;
        ring.r += m.k * vr;
    }
    const double wet = amount * gate * scale_, dry = 1.0 - amount;
    return {dry * (input.l + feedback.l) + wet * ring.l, dry * (input.r + feedback.r) + wet * ring.r};
}

} // namespace feedarch
