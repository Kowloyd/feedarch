#pragma once
#include "feedarch/Dsp.h"

namespace feedarch {

// One line's controls in engineering units.
struct LineSettings {
    bool enabled = true, freeze = false;
    double inputGain = 1.0, delayMs = 400.0, feedback = 0.0;
    double semitones = 0.0;                           // pitch and fine pitch combined
    double filterHz = 20000.0, resonance = 0.0;       // resonance 0-1
    double saturation = 0.0;                          // 0-1
    double modDepth = 0.0, modHz = 0.3;               // depth 0-1
    double width = 1.0, pan = 0.0, mix = 1.0;         // width 0-2, pan -1 to 1, mix 0-1
    double outputGain = 1.0;                          // already 0 when muted or not soloed
};

// One stereo feedback line. The caller owns the routing. For every chunk it calls read() on all
// lines, mixes the loop signals through its matrix, then calls write() and addOutput().
//
//   delay (modulated) -> pitch -> filter = loop signal -> [matrix] -> governor -> saturation
//   -> DC block -> safety curve -> delay
class FeedbackLine {
public:
    static constexpr double kMaxDelaySeconds = 5.0;
    static constexpr double kModSeconds = 0.008;   // largest delay modulation, each way
    static constexpr double kPitchSeconds = 0.06;  // window of the pitch shifter
    static constexpr double kAlignSeconds = 0.015; // search range that keeps the shifter in phase
    static constexpr double kGovernorRms = 0.25;   // -12 dBFS

    void prepare(double sampleRate);
    void reset() noexcept;
    void apply(const LineSettings& s, bool snap) noexcept;

    // False while the line is switched off and silent. Call idle() instead of the other three.
    bool active() const noexcept { return running_; }
    void idle(int n) noexcept;

    // Produces n <= kChunk samples of loop signal from audio written earlier.
    void read(Stereo* loop, int n) noexcept;

    // Feedback amount for each sample of the chunk; call once per chunk.
    void feedbackGains(double* gains, int n) noexcept;

    // Stores input + feedback. `feedback` is already scaled by the matrix; `loopGain[i]` is the
    // gain it was scaled by and tells the governor when the loop can sustain itself.
    void write(const Stereo* input, const Stereo* feedback, const double* loopGain, int n) noexcept;

    // Adds the line's audible output to `mix`.
    void addOutput(const Stereo* input, const Stereo* loop, Stereo* mix, int n) noexcept;

private:
    double delaySamplesFor(double ms) const noexcept;
    double governorGain(double loopGain) const noexcept;
    void alignHead(int head, double phase, double otherPhase, int ahead) noexcept;
    double tap(const DelayBuffer& b, double delay, double lfo, int ahead) const noexcept;
    static std::int64_t energyOf(double l, double r) noexcept;
    void updateWindow() noexcept;

    double sampleRate_ = 48000.0;
    DelayBuffer bufferL_, bufferR_;
    double delay_ = 64.0, nextDelay_ = 64.0, wantedDelay_ = 64.0;
    int fadeLength_ = 1, fadeLeft_ = 0;

    Smoother power_, input_, feedback_, semitones_, pitchBlend_, filterHz_, resonance_, drive_;
    Smoother modDepth_, modHz_, width_, pan_, wet_, dry_, output_, freeze_;

    double modAmount_ = 0.0, modPhase_ = 0.0;
    double shiftBlend_ = 0.0, shiftPhase_ = 0.0, shiftStep_ = 0.0, shiftFor_ = 0.0, shiftRatio_ = 1.0;
    double pitchWindow_ = 1.0, headOffset_[2] = {};
    int alignRange_ = 1, alignStep_ = 1;
    double filterForHz_ = -1.0, filterForRes_ = -1.0, filterOpen_ = 1.0;
    ResonantLowpass::Coefficients filterC_;
    ResonantLowpass filterL_, filterR_;
    OnePole dcL_, dcR_;
    double dcK_[kChunk] = {}, loopDcK_ = 0.0, dcForBlend_ = -1.0;
    Stereo frozen_[kChunk]; // untouched loop content, recirculated while frozen

    std::int64_t energy_ = 0; // of the audio now in the loop, exact; see governorGain()
    std::ptrdiff_t window_ = 1;
    bool running_ = true, wantRunning_ = true;
    std::size_t cleared_ = 0;
};

} // namespace feedarch
