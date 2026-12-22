#pragma once
#include "feedarch/EvolutionEngine.h"
#include "feedarch/Mailbox.h"
#include "feedarch/ModulationEngine.h"

namespace feedarch {

// Everything about movement that is not a plain parameter. Sent to the audio thread as a whole.
struct ControlProgram {
    EvolutionRanges ranges = defaultEvolutionRanges();
    TimelineTracks timeline;
};

// Turns the values the user has set into the values that sound right now:
// user or host -> timeline -> evolution and sculptor -> modulation -> parameter limits.
class ControlEngine {
public:
    void prepare(double sampleRate) noexcept;
    int stepSamples() const noexcept { return stepSamples_; } // about 1.3 ms at any sample rate

    static bool active(const ParameterValues& base) noexcept;
    void setProgram(const ControlProgram& p) noexcept;
    void restart(const ParameterValues& base, const Transport& t) noexcept;
    void setTempo(double bpm) noexcept { bpm_ = bpm; }
    double seconds() const noexcept { return start_ + static_cast<double>(steps_) * stepSeconds_; } // of the next step

    // Calculates one step. `out` receives the sounding values.
    void step(const ParameterValues& base, double inputPeak, double outputPeak, ParameterValues& out) noexcept;

private:
    ModulationEngine modulation_;
    EvolutionEngine evolution_;
    SoundSculptor sculptor_;
    TimelineTracks timeline_;
    int stepSamples_ = 64;
    double stepSeconds_ = 64.0 / 48000.0, start_ = 0.0, startBeats_ = 0.0, bpm_ = 120.0;
    std::int64_t steps_ = 0;
    std::array<double, kNumSoundParams> normal_{};
    std::array<bool, kNumSoundParams> moved_{};
};

} // namespace feedarch
