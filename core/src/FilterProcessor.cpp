#include "feedarch/FilterProcessor.h"

namespace feedarch {

StateVariableFilter::Coefficients StateVariableFilter::design(double hz, double resonance, double sampleRate) noexcept {
    constexpr double flatQ = 0.5 * std::numbers::sqrt2;
    const double q = flatQ * std::pow(12.0 / flatQ, resonance);
    const double g = std::tan(std::numbers::pi * std::min(hz, 0.49 * sampleRate) / sampleRate);
    const double k = 1.0 / q;
    const double highest = resonance > 0.0 ? q / std::sqrt(1.0 - 0.25 / (q * q)) : 1.0;
    return {g, k, 1.0 / (1.0 + g * (g + k)), 1.0 / highest};
}

void FilterProcessor::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    fadeLength_ = std::max(1, static_cast<int>(std::lround(0.03 * sampleRate)));
    comb_.assign(static_cast<std::size_t>(std::ceil(sampleRate / 20.0)) + 4, Stereo{});
    combWrite_ = 0; // the old position may lie beyond a shorter buffer
    reset();
}

void FilterProcessor::reset() noexcept {
    start(now_, wanted_);
    fadeLeft_ = 0;
    combFilled_ = 0;
}

void FilterProcessor::start(Slot& s, FilterType type) noexcept {
    s.type = type;
    for (auto* f : {&s.l, &s.r, &s.l2, &s.r2}) f->reset();
    s.forHz = -1.0;
    if (type == FilterType::Comb) combFilled_ = 0; // forget old audio without clearing the memory
}

void FilterProcessor::setType(FilterType type, bool snap) noexcept {
    wanted_ = type;
    if (snap && (now_.type != type || fadeLeft_ > 0)) {
        start(now_, type);
        fadeLeft_ = 0;
    }
}

void FilterProcessor::design(Slot& s, double hz, double resonance) const noexcept {
    s.forHz = hz;
    s.forResonance = resonance;
    s.c = StateVariableFilter::design(hz, resonance, sampleRate_);
    s.open = std::clamp((hz - 18000.0) / 2000.0, 0.0, 1.0); // 20 kHz = off
    if (s.type == FilterType::Twin) s.c2 = StateVariableFilter::design(2.7 * hz, resonance, sampleRate_);
    if (s.type == FilterType::Comb) {
        s.combGain = 0.97 * resonance;
        s.combDelay = std::clamp(sampleRate_ / hz, 1.0, static_cast<double>(comb_.size() - 3));
    }
}

Stereo FilterProcessor::combAt(std::size_t back) const noexcept {
    if (back > combFilled_) return {};
    return comb_[combWrite_ >= back ? combWrite_ - back : combWrite_ + comb_.size() - back];
}

Stereo FilterProcessor::comb(const Slot& s, Stereo x) noexcept {
    const auto whole = static_cast<std::size_t>(s.combDelay);
    const double t = s.combDelay - static_cast<double>(whole);
    const Stereo a = combAt(whole), b = combAt(whole + 1);
    const double gain = s.combGain;
    // (1 - g) x + g y[n - d] has a gain of exactly 1 at its peaks.
    const Stereo y{(1.0 - gain) * x.l + gain * (a.l + t * (b.l - a.l)), (1.0 - gain) * x.r + gain * (a.r + t * (b.r - a.r))};
    comb_[combWrite_] = y;
    if (++combWrite_ == comb_.size()) combWrite_ = 0;
    if (combFilled_ + 2 < comb_.size()) ++combFilled_;
    return y;
}

Stereo FilterProcessor::run(Slot& s, Stereo x, double hz, double resonance, double lowpassLimit) noexcept {
    if (s.type == FilterType::Lowpass) hz = std::min(hz, lowpassLimit);
    if (hz != s.forHz || resonance != s.forResonance) design(s, hz, resonance);
    if (s.type == FilterType::Comb) return comb(s, x);

    const auto l = s.l.process(x.l, s.c), r = s.r.process(x.r, s.c);
    const double k = s.c.k, peak = s.c.peak;
    switch (s.type) {
        case FilterType::Highpass: return {peak * l.high, peak * r.high};
        case FilterType::Bandpass: return {k * l.band, k * r.band};
        case FilterType::Notch: return {x.l - k * l.band, x.r - k * r.band};
        case FilterType::Twin: {
            const auto l2 = s.l2.process(x.l, s.c2), r2 = s.r2.process(x.r, s.c2);
            return {0.5 * (k * l.band + s.c2.k * l2.band), 0.5 * (k * r.band + s.c2.k * r2.band)};
        }
        case FilterType::Lowpass:
        case FilterType::Comb:
        case FilterType::Count: break;
    }
    if (s.open >= 1.0) return x;
    const double lowL = peak * l.low, lowR = peak * r.low;
    return {lowL + s.open * (x.l - lowL), lowR + s.open * (x.r - lowR)};
}

Stereo FilterProcessor::process(Stereo x, double hz, double resonance, double lowpassLimit) noexcept {
    if (fadeLeft_ == 0 && wanted_ != now_.type) {
        start(next_, wanted_);
        fadeLeft_ = fadeLength_;
    }
    Stereo y = run(now_, x, hz, resonance, lowpassLimit);
    if (fadeLeft_ > 0) {
        const Stereo z = run(next_, x, hz, resonance, lowpassLimit);
        const double t = 1.0 - static_cast<double>(--fadeLeft_) / fadeLength_;
        y.l += t * (z.l - y.l);
        y.r += t * (z.r - y.r);
        if (fadeLeft_ == 0) now_ = next_;
    }
    return y;
}

} // namespace feedarch
