#pragma once
#include "feedarch/FeedbackMatrix.h"
#include "feedarch/FilterProcessor.h"
#include "feedarch/ReadHeads.h"
#include "feedarch/ResonanceProcessor.h"
#include "feedarch/SaturationProcessor.h"
#include "feedarch/SpaceProcessor.h"
#include "feedarch/SpectralProcessor.h"

namespace feedarch {

// One line's controls in engineering units.
struct LineSettings {
    bool enabled = true, freeze = false;
    double inputGain = 1.0, delayMs = 400.0;
    double semitones = 0.0;                           // pitch and fine pitch combined
    bool homing = false; // two passes up, two passes back, so an endless loop stays in range
    double filterHz = 20000.0, resonance = 0.0;       // resonance 0-1
    FilterType filterType = FilterType::Lowpass;
    double saturation = 0.0;                          // 0-1
    SaturationType saturationType = SaturationType::Soft;
    int oversampling = 1;                             // 1, 2, 4 or 8
    ResonanceProcessor::Settings resonator;
    GranularProcessor::Settings grain;
    TimeProcessor::Settings time;
    SpectralProcessor::Settings spectral;
    SpaceProcessor::Settings space;
    double modDepth = 0.0, modHz = 0.3;               // depth 0-1
    double width = 1.0, pan = 0.0, mix = 1.0;         // width 0-2, pan -1 to 1, mix 0-1
    double outputGain = 1.0;                          // already 0 when muted or not soloed
};

// One stereo feedback line. The caller owns the routing. For every chunk it calls read() on all
// lines, mixes the loop signals through the matrix, calls store() for each sample, then addOutput().
//
//   delay (modulated) -> pitch -> time -> grains -> filter = loop signal -> [matrix] -> governor
//   -> resonator -> diffusion, swirl -> saturation -> spectral -> DC block -> safety curve -> delay
//
// Time and grains read the stored audio directly, so at 100 % they replace the pitch shifter;
// grains follow the pitch controls themselves.
class FeedbackLine {
public:
    static constexpr double kMaxDelaySeconds = 5.0;
    static constexpr double kModSeconds = 0.008;   // largest delay modulation, each way
    static constexpr double kPitchSeconds = 0.06;  // window of the pitch shifter
    static constexpr double kAlignSeconds = 0.015; // search range that keeps the shifter in phase

    // `index` 0-7 gives each line its own random sequence and its own turn for heavy work.
    void prepare(double sampleRate, int index);
    void reset() noexcept;
    void apply(const LineSettings& s, bool snap) noexcept;

    // Starts all waves and random sequences from the beginning, if the line is silent. In a
    // sounding line that would click, and the result could not repeat anyway. Returns whether it did.
    bool restartMovement() noexcept;

    // The audio now in the loop, newest last, for "Save sound with project". Not while audio runs.
    std::vector<float> exportLoop() const;
    void importLoop(const std::vector<float>& interleaved, double fromSampleRate);

    // False while the line is switched off and silent. Call idle() instead of the others.
    bool active() const noexcept { return running_; }
    void idle(int n) noexcept;

    // Produces n <= kChunk samples of loop signal from audio written earlier.
    void read(Stereo* loop, int n) noexcept;

    LoopEnergy loopEnergy() const noexcept;
    // Measures the whole loop at once instead of a few samples at a time. Not for the audio thread.
    void measureLoop() noexcept {
        while (window_ != static_cast<std::ptrdiff_t>(nextDelay_)) updateWindow();
    }

    // Stores sample i of the chunk: input plus feedback, both ready-mixed. `held` is the governor's
    // gain. A loop it has to hold back has gain to spare, and in time the tone that loses least takes
    // over. So that this is never a whistle at the edge of hearing, such a loop also loses its
    // highest octave a little with every pass, as sound does in air. At the other end, a loop that is
    // held or lifted also loses what lies below 15 Hz, or inaudible swaying would take its place. That
    // filter shifts phases, so it works only while there is something down there to remove.
    void store(Stereo input, Stereo feedback, int i, double held) noexcept;

    // Adds the line's audible output to `mix`.
    void addOutput(const Stereo* input, const Stereo* loop, Stereo* mix, int n) noexcept;

private:
    double delaySamplesFor(double ms) const noexcept;
    void alignHead(int head, double phase, double otherPhase, int ahead) noexcept;
    static double shortened(double delay, int latency) noexcept;
    double readDelay() const noexcept { return shortened(delay_, latency_ + spectralLatency_); }
    void chooseOversampling(const LineSettings& s, bool jump) noexcept;
    double tap(const DelayBuffer& b, double delay, double lfo, int ahead) const noexcept;
    static std::int64_t energyOf(double l, double r) noexcept;
    void updateWindow() noexcept;

    double sampleRate_ = 48000.0;
    DelayBuffer bufferL_, bufferR_;
    double delay_ = 64.0, nextDelay_ = 64.0, wantedDelay_ = 64.0;
    int fadeLength_ = 1, fadeLeft_ = 0;
    // Oversampling and spectral processing delay the signal. The read position moves forward by the same amount, in the
    // same crossfade as a delay change, so the loop keeps its length.
    int latency_ = 0, nextLatency_ = 0, wantedLatency_ = 0;
    int spectralLatency_ = 0, nextSpectral_ = 0, wantedSpectral_ = 0;
    int spectralFill_ = 0; // samples fed to the spectral path before it is faded in
    double oversampled_[kChunk] = {}, spectralIn_[kChunk] = {};

    Smoother power_, input_, semitones_, pitchBlend_, filterHz_, resonance_, drive_;
    Smoother modDepth_, modHz_, width_, pan_, wet_, dry_, output_, freeze_;

    double modAmount_ = 0.0, modPhase_ = 0.0;
    double shiftBlend_ = 0.0, shiftPhase_ = 0.0, shiftStep_ = 0.0, shiftFor_ = 0.0, shiftRatio_ = 1.0;
    double pitchWindow_ = 1.0, headOffset_[2] = {};
    int alignRange_ = 1, alignStep_ = 1;
    bool homing_ = false;
    double pitchSet_ = 0.0, pitchSign_ = 1.0, homeCount_ = 0.0;
    FilterProcessor filter_;
    SaturationProcessor saturation_;
    ResonanceProcessor resonator_;
    TimeProcessor time_;
    GranularProcessor grains_;
    SpectralProcessor spectral_;
    SpaceProcessor space_;
    double farthest_ = 64.0;
    StateVariableFilter::Coefficients airC_[2];
    StateVariableFilter airL_[2], airR_[2];
    StateVariableFilter::Coefficients groundC_[2];
    StateVariableFilter groundL_[2], groundR_[2];
    OnePole belowL_, belowR_;
    double belowK_ = 0.0;
    double groundPower_ = 0.0, fullPower_ = 0.0, groundK_ = 0.0;
    OnePole dcL_, dcR_;
    double dcK_[kChunk] = {}, loopDcK_ = 0.0, dcForBlend_ = -1.0;
    Stereo frozen_[kChunk]; // untouched loop content, recirculated while frozen

    std::int64_t energy_ = 0; // of the audio now in the loop, exact; see loopEnergy()
    std::ptrdiff_t window_ = 1;
    bool running_ = true, wantRunning_ = true;
    std::size_t cleared_ = 0;
};

} // namespace feedarch
