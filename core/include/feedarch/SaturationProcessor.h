#pragma once
#include <array>

#include "feedarch/Dsp.h"

namespace feedarch {

// Order is stored in presets. Add new types at the end.
enum class SaturationType : int { Soft, Hard, Asymmetric, Fold, Bits, Shred, Count };

// Distortion inside a feedback line, with optional 2x, 4x or 8x oversampling.
//
// Every curve satisfies |f(x)| <= |x|, so none can make a loop grow. Only the difference between
// the distorted and the clean signal goes through the oversampling filters. The clean part is
// merely delayed, so a held sound does not lose treble on every pass.
class SaturationProcessor {
public:
    // Delay of the oversampled path, the same for all factors. The line shortens its loop by it.
    static constexpr int kLatency = 16;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void setType(SaturationType type, bool snap) noexcept;

    // 1, 2, 4 or 8. Clears the filters, so change it only while `oversampled` is 0.
    void setFactor(int factor) noexcept;
    int factor() const noexcept { return factor_; }

    // drive 0 = clean. oversampled 0 = direct path, 1 = oversampled path, delayed by kLatency.
    Stereo process(Stereo x, double drive, double oversampled) noexcept;

    static double shape(SaturationType type, double x, double drive) noexcept;

private:
    static constexpr int kHalf = kLatency / 2;             // filter half-length in input samples
    static constexpr int kMaxFactor = 8;
    static constexpr std::size_t kMaxTaps = 2 * kHalf * kMaxFactor;
    static constexpr std::size_t kFineSize = kMaxTaps + kMaxFactor;

    double curve(double x, double drive) const noexcept;
    Stereo oversample(Stereo x, double drive) noexcept;

    std::array<std::array<double, kMaxTaps>, 3> kernels_{}; // for 2x, 4x, 8x
    int factor_ = 1;
    // Every value is stored twice, one buffer length apart, so that a filter always finds its
    // samples in one uninterrupted run.
    static constexpr std::size_t kInputSize = kLatency + 1;
    std::array<Stereo, 2 * kInputSize> input_{};
    std::array<Stereo, 2 * kFineSize> fine_{};
    std::size_t inputWrite_ = 0, fineWrite_ = 0;

    SaturationType type_ = SaturationType::Soft, nextType_ = SaturationType::Soft, wantedType_ = SaturationType::Soft;
    int fadeLength_ = 1, fadeLeft_ = 0;
    double typeBlend_ = 0.0;
};

} // namespace feedarch
