#pragma once
// Processors that read the audio already stored in a line: loop segments and grains.
#include <array>

#include "feedarch/Dsp.h"

namespace feedarch {

// Small, fast, repeatable random numbers.
class Random {
public:
    explicit Random(std::uint32_t seed = 1) noexcept { reseed(seed); }
    void reseed(std::uint32_t seed) noexcept { state_ = seed * 2654435761u + 1u; if (state_ == 0) state_ = 1; }
    double next() noexcept { // 0 <= x < 1
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return static_cast<double>(state_) / 4294967296.0;
    }
    double bipolar() noexcept { return 2.0 * next() - 1.0; }

private:
    std::uint32_t state_ = 1;
};

// The stored audio of one line as the read heads see it.
struct History {
    const DelayBuffer& l;
    const DelayBuffer& r;
    double nearest, farthest; // allowed range of read delays
    Stereo read(double delay, int ahead) const noexcept { return {l.read(delay, ahead), r.read(delay, ahead)}; }
};

// Finds the offset, 0 to range, at which the audio `mine` samples back best matches the audio
// `other` samples back, so that two read heads can crossfade without cancelling each other.
int alignHeads(const History& h, std::ptrdiff_t mine, std::ptrdiff_t other, int range, int step) noexcept;

// TIME: plays the loop in overlapping segments at another speed. Pitch does not change.
//   speed 1 = normal, 0.5 = half as fast, 0 = the same moment again and again, -1 = backwards
// It falls behind the loop while doing so and jumps back to it after two seconds.
class TimeProcessor {
public:
    static constexpr double kMaxLagSeconds = 2.0;
    struct Settings {
        double amount = 0.0, speed = 0.5, segmentMs = 200.0;
    };
    void prepare(double sampleRate, double phase) noexcept; // phase 0-1 staggers the lines
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;
    bool active() const noexcept { return !amount_.settledAt(0.0); }
    Stereo process(Stereo x, const History& h, double loopDelay, int ahead) noexcept;

private:
    struct Head {
        double delay = 0.0, step = 0.0;
    };
    void restart(std::size_t head, const History& h, double loopDelay, int ahead) noexcept;
    Settings s_;
    Smoother amount_;
    double sampleRate_ = 48000.0, lag_ = 0.0, phase_ = 0.0;
    std::array<Head, 2> heads_{};
    int position_ = 0, half_ = 1, alignRange_ = 1, alignStep_ = 1;
    bool fresh_ = true;
};

// GRANULAR: rebuilds the loop from short grains taken around the delay time.
class GranularProcessor {
public:
    struct Settings {
        double amount = 0.0, sizeMs = 90.0, perSecond = 20.0, sprayMs = 100.0;
        double reverse = 0.0;   // 0-1, share of grains played backwards
        double scatter = 0.0;   // semitones, random pitch per grain, each way
        double semitones = 0.0; // the line's own pitch
    };
    void prepare(double sampleRate, std::uint32_t seed) noexcept;
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;
    void setPitch(double semitones) noexcept { s_.semitones = semitones; }
    bool active() const noexcept { return !amount_.settledAt(0.0); }
    Stereo process(Stereo x, const History& h, double loopDelay, int ahead) noexcept;

private:
    struct Grain {
        double delay = 0.0, step = 0.0;
        double c = 1.0, s = 0.0, dc = 1.0, ds = 0.0; // rotating pointer that draws the window
        int left = 0;
    };
    void launch(const History& h, double loopDelay) noexcept;
    Settings s_;
    Smoother amount_, incoherence_;
    std::array<Grain, 16> grains_{};
    Random random_;
    std::uint32_t seed_ = 1;
    double sampleRate_ = 48000.0, untilNext_ = 0.0;
    double grainPower_ = 0.0, cloudPower_ = 0.0, powerK_ = 0.0;
};

} // namespace feedarch
