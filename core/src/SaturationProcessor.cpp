#include "feedarch/SaturationProcessor.h"

namespace feedarch {

namespace {
constexpr double kClean = 1e-6;

// Modified Bessel function I0, for the Kaiser window.
double bessel0(double x) noexcept {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 40; ++k) {
        term *= (0.5 * x / k) * (0.5 * x / k);
        sum += term;
    }
    return sum;
}
} // namespace

void SaturationProcessor::prepare(double sampleRate) noexcept {
    fadeLength_ = std::max(1, static_cast<int>(std::lround(0.02 * sampleRate)));
    for (std::size_t n = 0; n < kernels_.size(); ++n) {
        const int factor = 2 << n;
        const int half = kHalf * factor;
        // Low-pass at 90 % of the original bandwidth, Kaiser window, unity gain at DC.
        for (int k = -half; k < half; ++k) {
            const double t = static_cast<double>(k) / factor;
            const double phase = std::numbers::pi * 0.9 * t;
            const double sinc = k == 0 ? 1.0 : std::sin(phase) / phase;
            const double edge = static_cast<double>(k) / half;
            kernels_[n][static_cast<std::size_t>(k + half)] = 0.9 * sinc * bessel0(8.0 * std::sqrt(1.0 - edge * edge)) / bessel0(8.0);
        }
    }
    reset();
}

void SaturationProcessor::reset() noexcept {
    input_.fill({});
    fine_.fill({});
    inputWrite_ = fineWrite_ = 0;
    type_ = nextType_ = wantedType_;
    fadeLeft_ = 0;
    typeBlend_ = 0.0;
}

void SaturationProcessor::setType(SaturationType type, bool snap) noexcept {
    wantedType_ = type;
    if (snap) {
        type_ = nextType_ = type;
        fadeLeft_ = 0;
        typeBlend_ = 0.0;
    }
}

void SaturationProcessor::setFactor(int factor) noexcept {
    if (factor == factor_) return;
    factor_ = factor;
    input_.fill({});
    fine_.fill({});
    inputWrite_ = fineWrite_ = 0;
}

double SaturationProcessor::shape(SaturationType type, double x, double drive) noexcept {
    if (drive <= kClean) return x;
    switch (type) {
        case SaturationType::Hard: return std::clamp(drive * x, -1.0, 1.0) / drive;
        case SaturationType::Asymmetric: {
            const double d = x >= 0.0 ? drive : 0.35 * drive; // the DC this makes is blocked in the loop
            return std::tanh(d * x) / d;
        }
        case SaturationType::Fold: return std::sin(drive * x) / drive;
        case SaturationType::Bits: {
            // Drive 0-8 comes from amount^2, so this runs from 16 bits down to 2. Rounding towards
            // zero keeps |f(x)| <= |x| and lets quiet tails break up and stop.
            const double step = std::exp2(14.0 * std::sqrt(drive / 8.0) - 16.0);
            return std::trunc(x / step) * step;
        }
        case SaturationType::Shred: return x * std::cos(drive * x);
        case SaturationType::Soft:
        case SaturationType::Count: break;
    }
    return std::tanh(drive * x) / drive;
}

double SaturationProcessor::curve(double x, double drive) const noexcept {
    const double y = shape(type_, x, drive);
    return typeBlend_ > 0.0 ? y + typeBlend_ * (shape(nextType_, x, drive) - y) : y;
}

Stereo SaturationProcessor::oversample(Stereo x, double drive) noexcept {
    const std::size_t which = factor_ == 2 ? 0u : (factor_ == 4 ? 1u : 2u);
    const auto& h = kernels_[which];
    const auto factor = static_cast<std::size_t>(factor_);
    constexpr auto taps = static_cast<std::size_t>(2 * kHalf);

    input_[inputWrite_] = input_[inputWrite_ + kInputSize] = x;
    const Stereo* newest = &input_[inputWrite_ + kInputSize];
    for (std::size_t p = 0; p < factor; ++p) {
        Stereo u{};
        for (std::size_t j = 0; j < taps; ++j) {
            const Stereo& v = *(newest - j);
            const double c = h[j * factor + p];
            u.l += c * v.l;
            u.r += c * v.r;
        }
        const Stereo added{curve(u.l, drive) - u.l, curve(u.r, drive) - u.r};
        fine_[fineWrite_] = fine_[fineWrite_ + kFineSize] = added;
        if (++fineWrite_ == kFineSize) fineWrite_ = 0;
    }
    // Filter and decimate the difference, centred exactly kLatency input samples back. The newest
    // `factor` values belong to later output samples.
    const std::size_t count = taps * factor;
    const Stereo* oldest = &fine_[fineWrite_ + kFineSize - count - factor];
    Stereo a{}, b{};
    for (std::size_t k = 0; k < count; k += 2) {
        a.l += h[k] * oldest[k].l;
        a.r += h[k] * oldest[k].r;
        b.l += h[k + 1] * oldest[k + 1].l;
        b.r += h[k + 1] * oldest[k + 1].r;
    }
    const Stereo clean = *(newest - kLatency);
    if (++inputWrite_ == kInputSize) inputWrite_ = 0;
    const double scale = 1.0 / factor_;
    return {clean.l + scale * (a.l + b.l), clean.r + scale * (a.r + b.r)};
}

Stereo SaturationProcessor::process(Stereo x, double drive, double oversampled) noexcept {
    if (fadeLeft_ == 0 && wantedType_ != type_) {
        nextType_ = wantedType_;
        fadeLeft_ = fadeLength_;
    }
    if (fadeLeft_ > 0) typeBlend_ = 1.0 - static_cast<double>(--fadeLeft_) / fadeLength_;

    Stereo y{};
    if (oversampled < 1.0 || factor_ == 1) y = {curve(x.l, drive), curve(x.r, drive)};
    if (oversampled > 0.0 && factor_ > 1) {
        const Stereo o = oversample(x, drive);
        y = oversampled >= 1.0 ? o : Stereo{y.l + oversampled * (o.l - y.l), y.r + oversampled * (o.r - y.r)};
    }

    if (fadeLeft_ == 0 && typeBlend_ > 0.0) {
        type_ = nextType_;
        typeBlend_ = 0.0;
    }
    return y;
}

} // namespace feedarch
