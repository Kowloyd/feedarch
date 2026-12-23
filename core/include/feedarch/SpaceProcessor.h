#pragma once
#include <array>
#include <vector>

#include "feedarch/Dsp.h"

namespace feedarch {

// Delay whose length may change while it runs. It glides to the new length and then sits on a
// whole number of samples, where it is lossless.
class GlidingDelay {
public:
    void prepare(double maxSamples) { data_.assign(static_cast<std::size_t>(maxSamples) + 4, 0.0); write_ = 0; clear(); }
    void clear() noexcept { filled_ = 0; }  // forgets the audio without touching the memory
    void setLength(double samples, bool snap) noexcept {
        target_ = std::clamp(std::round(samples), 1.0, static_cast<double>(data_.size() - 3));
        if (snap) length_ = target_;
    }
    double read() noexcept {
        if (length_ != target_) length_ += std::clamp(target_ - length_, -0.1, 0.1);
        const auto whole = static_cast<std::size_t>(length_);
        const double t = length_ - static_cast<double>(whole), a = at(whole);
        return t == 0.0 ? a : a + t * (at(whole + 1) - a);
    }
    void push(double x) noexcept {
        data_[write_] = x;
        if (++write_ == data_.size()) write_ = 0;
        if (filled_ + 2 < data_.size()) ++filled_;
    }

private:
    double at(std::size_t back) const noexcept {
        return back > filled_ ? 0.0 : data_[write_ >= back ? write_ - back : write_ + data_.size() - back];
    }
    std::vector<double> data_ = std::vector<double>(8, 0.0);
    std::size_t write_ = 0, filled_ = 0;
    double length_ = 1.0, target_ = 1.0;
};

// SPACE inside a line. Diffusion and swirl act in the loop and lose no energy, so echoes turn into
// a room that can still ring forever. Distance and movement act on the line's output only.
class SpaceProcessor {
public:
    struct Settings {
        double diffusion = 0.0;            // 0-1
        double size = 1.0;                 // 0.1-2
        double swirl = 0.0;                // -1 to 1: quarter turn of the stereo field per pass
        double distance = 0.0;             // 0-1
        double movement = 0.0, moveHz = 0.2; // depth 0-1
    };
    void prepare(double sampleRate);
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;

    Stereo inLoop(Stereo x) noexcept;
    Stereo atOutput(Stereo x) noexcept;

private:
    static constexpr std::size_t kStages = 4;
    double sampleRate_ = 48000.0, phase_ = 0.0;
    Smoother diffusion_, swirl_, distance_, movement_, moveHz_;
    Smoother entry_; // fades sound into the empty diffuser when it is switched on
    std::array<std::array<GlidingDelay, kStages>, 2> stages_;
    double turnFor_ = 0.0, turnC_ = 1.0, turnS_ = 0.0, airFor_ = 0.0, airK_ = 1.0;
    OnePole airL_, airR_;
};

} // namespace feedarch
