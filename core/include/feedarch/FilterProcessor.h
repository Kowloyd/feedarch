#pragma once
#include <vector>

#include "feedarch/Dsp.h"

namespace feedarch {

// Order is stored in presets. Add new types at the end.
enum class FilterType : int { Lowpass, Highpass, Bandpass, Notch, Comb, Twin, Count };

// Two-pole state-variable filter (bilinear).
class StateVariableFilter {
public:
    struct Coefficients {
        double g = 0.0, k = 0.0, a = 0.0;
        double peak = 1.0; // 1 / highest gain of the low-pass and high-pass outputs
    };
    struct Outputs {
        double low, band, high;
    };
    // resonance 0-1 maps to Q 0.707-12.
    static Coefficients design(double hz, double resonance, double sampleRate) noexcept;

    Outputs process(double x, const Coefficients& c) noexcept {
        const double v = c.a * (s1_ + c.g * (x - s2_));
        const double low = s2_ + c.g * v;
        s1_ = 2.0 * v - s1_;
        s2_ = 2.0 * low - s2_;
        return {low, v, x - c.k * v - low};
    }
    void reset() noexcept { s1_ = s2_ = 0.0; }

private:
    double s1_ = 0.0, s2_ = 0.0;
};

// The filter inside a feedback line. Every type is scaled so that its gain never exceeds 1 at any
// frequency. In a loop, resonance then selects what survives longest instead of causing a runaway.
//
//   Comb  keeps the filter frequency and its harmonics; resonance sets how strongly.
//   Twin  is two band-passes, at the filter frequency and 2.7 times above it.
class FilterProcessor {
public:
    void prepare(double sampleRate);
    void reset() noexcept;
    void setType(FilterType type, bool snap) noexcept;

    // lowpassLimit lowers the low-pass frequency only; the line uses it against aliasing.
    Stereo process(Stereo x, double hz, double resonance, double lowpassLimit) noexcept;

private:
    struct Slot {
        FilterType type = FilterType::Lowpass;
        StateVariableFilter l, r, l2, r2;
        StateVariableFilter::Coefficients c, c2;
        double forHz = -1.0, forResonance = -1.0;
        double open = 1.0;                       // low-pass: 1 = bypassed
        double combGain = 0.0, combDelay = 2.0;
    };
    void start(Slot& s, FilterType type) noexcept;
    void design(Slot& s, double hz, double resonance) const noexcept;
    Stereo run(Slot& s, Stereo x, double hz, double resonance, double lowpassLimit) noexcept;
    Stereo comb(const Slot& s, Stereo x) noexcept;
    Stereo combAt(std::size_t back) const noexcept;

    double sampleRate_ = 48000.0;
    Slot now_, next_;
    FilterType wanted_ = FilterType::Lowpass;
    int fadeLength_ = 1, fadeLeft_ = 0;

    // One comb memory is enough: the two slots never have the same type.
    std::vector<Stereo> comb_;
    std::size_t combWrite_ = 0, combFilled_ = 0;
};

} // namespace feedarch
