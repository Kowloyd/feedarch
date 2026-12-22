#pragma once
// Small building blocks shared by the feedback lines. Everything here is allocation-free
// except the prepare() functions.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64)
#include <immintrin.h>
#define FEEDARCH_SSE 1
#elif defined(__aarch64__) && !defined(_MSC_VER)
#define FEEDARCH_ARM64 1
#endif

namespace feedarch {

// Lines are processed in chunks no longer than the shortest possible loop, so a chunk only ever
// reads samples written by earlier chunks. Feedback is therefore exact and adds no extra delay.
inline constexpr int kChunk = 32;

struct Stereo {
    double l = 0.0, r = 0.0;
};

// Turns on flush-to-zero for the lifetime of the object and restores the host's setting.
class DenormalGuard {
public:
#if FEEDARCH_SSE
    DenormalGuard() noexcept : saved_(_mm_getcsr()) { _mm_setcsr(saved_ | 0x8040u); }
    ~DenormalGuard() { _mm_setcsr(saved_); }
#elif FEEDARCH_ARM64
    DenormalGuard() noexcept {
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(saved_));
        const std::uint64_t v = saved_ | (std::uint64_t{1} << 24);
        __asm__ __volatile__("msr fpcr, %0" : : "r"(v));
    }
    ~DenormalGuard() { __asm__ __volatile__("msr fpcr, %0" : : "r"(saved_)); }
#else
    DenormalGuard() noexcept {}
    ~DenormalGuard() {}
#endif
    DenormalGuard(const DenormalGuard&) = delete;
    DenormalGuard& operator=(const DenormalGuard&) = delete;

private:
#if FEEDARCH_SSE
    unsigned saved_;
#elif FEEDARCH_ARM64
    std::uint64_t saved_;
#endif
};

// Linear ramp that lands exactly on its target.
class Smoother {
public:
    void prepare(double sampleRate, double seconds) noexcept {
        steps_ = std::max(1, static_cast<int>(std::lround(sampleRate * seconds)));
    }
    void snap(double v) noexcept {
        value_ = target_ = v;
        left_ = 0;
    }
    void setTarget(double v) noexcept {
        if (v == target_) return;
        target_ = v;
        left_ = steps_;
        inc_ = (target_ - value_) / steps_;
    }
    double value() const noexcept { return value_; }
    bool settledAt(double v) const noexcept { return left_ == 0 && value_ == v; }
    double next() noexcept {
        if (left_ > 0) value_ = (--left_ == 0) ? target_ : value_ + inc_;
        return value_;
    }

private:
    double value_ = 0.0, target_ = 0.0, inc_ = 0.0;
    int steps_ = 1, left_ = 0;
};

// One-pole low-pass (bilinear). Gain is never above 1 at any frequency, so it cannot
// destabilise a loop.
class OnePole {
public:
    static double coefficient(double hz, double sampleRate) noexcept {
        const double g = std::tan(std::numbers::pi * std::min(hz, 0.49 * sampleRate) / sampleRate);
        return g / (1.0 + g);
    }
    double lowpass(double x, double k) noexcept {
        const double v = (x - z_) * k;
        const double y = v + z_;
        z_ = y + v;
        return y;
    }
    double highpass(double x, double k) noexcept { return x - lowpass(x, k); }
    void reset() noexcept { z_ = 0.0; }

private:
    double z_ = 0.0;
};

// Two-pole resonant low-pass (state-variable, bilinear), scaled so that its highest gain at any
// frequency is 1. Inside a loop, resonance then selects which frequency survives longest instead
// of making the loop run away.
class ResonantLowpass {
public:
    struct Coefficients {
        double g = 0.0, k = 0.0, a = 0.0, scale = 1.0;
    };
    // resonance 0-1 maps to Q 0.707-12.
    static Coefficients design(double hz, double resonance, double sampleRate) noexcept {
        constexpr double flatQ = 0.5 * std::numbers::sqrt2;
        const double q = flatQ * std::pow(12.0 / flatQ, resonance);
        const double g = std::tan(std::numbers::pi * std::min(hz, 0.49 * sampleRate) / sampleRate);
        const double k = 1.0 / q;
        const double peak = resonance > 0.0 ? q / std::sqrt(1.0 - 0.25 / (q * q)) : 1.0;
        return {g, k, 1.0 / (1.0 + g * (g + k)), 1.0 / peak};
    }
    double process(double x, const Coefficients& c) noexcept {
        const double v = c.a * (s1_ + c.g * (x - s2_));
        const double low = s2_ + c.g * v;
        s1_ = 2.0 * v - s1_;
        s2_ = 2.0 * low - s2_;
        return c.scale * low;
    }
    void reset() noexcept { s1_ = s2_ = 0.0; }

private:
    double s1_ = 0.0, s2_ = 0.0;
};

// tanh with a small-signal gain of 1. It never raises a level, so it is safe in a loop.
inline double saturate(double x, double drive) noexcept { return drive > 1e-6 ? std::tanh(drive * x) / drive : x; }

// Straight line up to kKnee, then bends smoothly and never exceeds kCeiling.
// Material below the knee passes bit-exact, so a held sound is not worn down.
struct SafetyCurve {
    static constexpr double kKnee = 1.0, kCeiling = 2.0;
    static double apply(double x) noexcept {
        const double a = std::abs(x);
        if (a <= kKnee) return x;
        constexpr double span = kCeiling - kKnee;
        return std::copysign(kKnee + span * std::tanh((a - kKnee) / span), x);
    }
};

// Four-point Catmull-Rom interpolation. t = 0 returns b exactly.
inline double catmullRom(double a, double b, double c, double d, double t) noexcept {
    return b + 0.5 * t * (c - a + t * (2.0 * a - 5.0 * b + 4.0 * c - d + t * (3.0 * (b - c) + d - a)));
}

class DelayBuffer {
public:
    void prepare(std::size_t maxDelaySamples) {
        data_.assign(maxDelaySamples + kChunk + 4, 0.0);
        write_ = 0;
    }
    void reset() noexcept {
        std::fill(data_.begin(), data_.end(), 0.0);
        write_ = 0;
    }
    // Silences the buffer in steps, so the audio thread never clears megabytes at once.
    // Start with done = 0; finished when it returns size().
    std::size_t clearSome(std::size_t done, std::size_t count) noexcept {
        const std::size_t end = std::min(data_.size(), done + count);
        std::fill(data_.begin() + static_cast<std::ptrdiff_t>(done), data_.begin() + static_cast<std::ptrdiff_t>(end), 0.0);
        return end;
    }
    std::size_t size() const noexcept { return data_.size(); }
    // Value `delay` samples before position `ahead` of the chunk about to be written.
    double read(double delay, int ahead) const noexcept {
        const auto whole = static_cast<std::ptrdiff_t>(delay);
        const double t = delay - static_cast<double>(whole);
        const std::ptrdiff_t back = whole - ahead;
        if (t == 0.0) return at(back);
        return catmullRom(at(back - 1), at(back), at(back + 1), at(back + 2), t);
    }
    void push(double x) noexcept {
        data_[static_cast<std::size_t>(write_)] = x;
        if (++write_ == static_cast<std::ptrdiff_t>(data_.size())) write_ = 0;
    }
    // Sample written `back` pushes ago; 1 is the newest.
    double at(std::ptrdiff_t back) const noexcept {
        std::ptrdiff_t i = write_ - back;
        if (i < 0) i += static_cast<std::ptrdiff_t>(data_.size());
        return data_[static_cast<std::size_t>(i)];
    }

private:
    std::vector<double> data_;
    std::ptrdiff_t write_ = 0;
};

// Lookahead peak limiter. The output never exceeds the ceiling, and material below it passes
// bit-exact. Gains are summed as integers, so the running sum cannot drift in a long session.
class LookaheadLimiter {
public:
    void prepare(double sampleRate, double lookaheadSeconds, double releaseSeconds, double ceiling) {
        length_ = std::max(1, static_cast<int>(std::lround(sampleRate * lookaheadSeconds)));
        const auto n = static_cast<std::size_t>(length_);
        audio_.assign(n, Stereo{});
        gains_.assign(n, 0);
        minValue_.assign(n, 0.0);
        minTime_.assign(n, 0);
        release_ = 1.0 - std::exp(-1.0 / (sampleRate * releaseSeconds));
        ceiling_ = ceiling;
        reset();
    }
    void reset() noexcept {
        std::fill(audio_.begin(), audio_.end(), Stereo{});
        std::fill(gains_.begin(), gains_.end(), kOne);
        sum_ = kOne * length_;
        pos_ = 0;
        head_ = count_ = 0;
        time_ = 0;
        envelope_ = 1.0;
    }
    int latency() const noexcept { return length_ - 1; }

    Stereo process(Stereo x) noexcept {
        const double peak = std::max(std::abs(x.l), std::abs(x.r));
        const double held = holdMinimum(peak > ceiling_ ? ceiling_ / peak : 1.0);
        envelope_ += (1.0 - envelope_) * release_;
        if (1.0 - envelope_ < 1e-9) envelope_ = 1.0;
        envelope_ = std::min(envelope_, held);

        const auto p = static_cast<std::size_t>(pos_);
        const auto g = static_cast<std::int64_t>(envelope_ * static_cast<double>(kOne));
        sum_ += g - gains_[p];
        gains_[p] = g;
        audio_[p] = x;
        if (++pos_ == length_) pos_ = 0;
        const Stereo delayed = audio_[static_cast<std::size_t>(pos_)];
        const double gain = static_cast<double>(sum_) / static_cast<double>(kOne * length_);
        return {delayed.l * gain, delayed.r * gain};
    }

private:
    // Smallest gain requested during the last length_ samples (monotonic queue).
    double holdMinimum(double g) noexcept {
        if (count_ > 0 && time_ - minTime_[static_cast<std::size_t>(head_)] >= length_) {
            head_ = wrap(head_ + 1);
            --count_;
        }
        while (count_ > 0 && minValue_[static_cast<std::size_t>(wrap(head_ + count_ - 1))] >= g) --count_;
        const auto tail = static_cast<std::size_t>(wrap(head_ + count_));
        minValue_[tail] = g;
        minTime_[tail] = time_;
        ++count_;
        ++time_;
        return minValue_[static_cast<std::size_t>(head_)];
    }
    int wrap(int i) const noexcept { return i >= length_ ? i - length_ : i; }

    static constexpr std::int64_t kOne = std::int64_t{1} << 40;
    std::vector<Stereo> audio_;
    std::vector<std::int64_t> gains_;
    std::vector<double> minValue_;
    std::vector<std::int64_t> minTime_;
    std::int64_t sum_ = 0, time_ = 0;
    int length_ = 1, pos_ = 0, head_ = 0, count_ = 0;
    double release_ = 0.0, ceiling_ = 1.0, envelope_ = 1.0;
};

} // namespace feedarch
