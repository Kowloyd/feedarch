#pragma once
#include <array>

#include "feedarch/Dsp.h"

namespace feedarch {

// Order is stored in presets. Add new models at the end.
enum class ResonatorModel : int { String, Bell, Metal, Glass, Count };

// A bank of twelve tuned resonances that turns whatever enters a line into a vibrating object.
//
// Sound going round the loop passes with a gain of at most 1 at every resonance, so a 100 % loop
// keeps exactly the tones of the object. New input is boosted instead, because a narrow resonance
// catches only a small part of it.
class ResonanceProcessor {
public:
    struct Settings {
        ResonatorModel model = ResonatorModel::String;
        double amount = 0.0;  // 0-1
        double hz = 220.0;    // reference pitch; the bell also has a hum an octave below
        double decay = 2.0;   // seconds to fade by 60 dB
    };
    void prepare(double sampleRate) noexcept;
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;
    bool active() const noexcept { return !amount_.settledAt(0.0); }

    // `input` and `feedback` are the two parts of the signal about to enter the loop.
    Stereo process(Stereo input, Stereo feedback) noexcept;

private:
    static constexpr std::size_t kModes = 12;
    static constexpr int kUpdateInterval = 32; // samples between retunings, counted from reset()
    void retune() noexcept;

    struct Mode {
        double g = 0.0, k = 0.0, a = 0.0;
        double l1 = 0.0, l2 = 0.0, r1 = 0.0, r2 = 0.0;
        bool on = false;
    };
    std::array<Mode, kModes> modes_{};
    double sampleRate_ = 48000.0, scale_ = 1.0, boost_ = 1.0;
    Smoother amount_, hz_, decay_, gate_; // gate_ closes while the model is exchanged
    ResonatorModel model_ = ResonatorModel::String, wantedModel_ = ResonatorModel::String;
    double tunedHz_ = -1.0, tunedDecay_ = -1.0;
    int countdown_ = 0;
};

} // namespace feedarch
