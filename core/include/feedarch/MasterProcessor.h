#pragma once
#include <array>

#include "feedarch/FilterProcessor.h"
#include "feedarch/SaturationProcessor.h"
#include "feedarch/SpaceProcessor.h"

namespace feedarch {

// Finishes the sum of all lines, before the dry signal is mixed in:
// filter -> saturation -> compressor -> width -> movement -> reverb.
// At neutral settings it passes the signal bit-exact.
class MasterProcessor {
public:
    struct Settings {
        FilterType filterType = FilterType::Lowpass;
        double filterHz = 20000.0, resonance = 0.0, saturation = 0.0, compressor = 0.0; // 0-1
        double width = 1.0, movement = 0.0, moveHz = 0.1;
        double reverb = 0.0, reverbSize = 1.0, reverbSeconds = 3.0, reverbDampingHz = 7000.0;
    };
    void prepare(double sampleRate);
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;
    Stereo process(Stereo x) noexcept;

private:
    static constexpr std::size_t kTanks = 8;
    Stereo compress(Stereo x, double amount) noexcept;
    Stereo reverberate(Stereo x) noexcept;

    double sampleRate_ = 48000.0;
    FilterProcessor filter_;
    SaturationProcessor saturation_;
    SpaceProcessor mover_; // used for its movement only
    Smoother hz_, resonance_, drive_, compressor_, width_, reverb_;
    double envelopeDb_ = -120.0, attack_ = 0.0, release_ = 0.0;
    std::array<GlidingDelay, kTanks> tanks_;
    std::array<double, kTanks> decay_{};
    std::array<OnePole, kTanks> damping_{};
    double dampingK_ = 0.0;
};

} // namespace feedarch
