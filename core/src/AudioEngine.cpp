#include "feedarch/AudioEngine.h"

namespace feedarch {

namespace {
double fromDb(double db) noexcept { return db <= -60.0 ? 0.0 : std::pow(10.0, db / 20.0); }
double clean(float x) noexcept { return std::isfinite(x) ? static_cast<double>(x) : 0.0; }
float toFloat(double x) noexcept {
    // Rounding to float may land just above the ceiling.
    constexpr auto c = static_cast<float>(AudioEngine::kOutputCeiling);
    return std::clamp(static_cast<float>(x), -c, c);
}

// Longer chunks would silently stretch the shortest delay the parameter promises.
static_assert(kParameterInfo[static_cast<std::size_t>(lineParam(0, LineParam::Delay))].min * 0.001 * 44100.0 >= kChunk + 2);
} // namespace

bool AudioEngine::prepare(double sampleRate) {
    ready_ = false;
    if (!(sampleRate >= 44100.0 && sampleRate <= 192000.0)) return false;
    for (auto& line : lines_) line.prepare(sampleRate);
    limiter_.prepare(sampleRate, 0.002, 0.15, kOutputCeiling);
    for (auto* s : {&inputGain_, &dryGain_, &wetGain_, &outputGain_}) s->prepare(sampleRate, 0.02);
    inputDcK_ = OnePole::coefficient(5.0, sampleRate);
    ready_ = true;
    reset();
    return true;
}

void AudioEngine::reset() noexcept {
    for (auto& line : lines_) line.reset();
    limiter_.reset();
    inputDcL_.reset();
    inputDcR_.reset();
    snapNext_ = true;
}

void AudioEngine::readParameters(bool snap) noexcept {
    const double mix = params_.get(Param::Mix) * 0.01;
    const auto apply = [snap](Smoother& s, double v) { snap ? s.snap(v) : s.setTarget(v); };
    apply(inputGain_, fromDb(params_.get(Param::InputLevel)));
    apply(dryGain_, std::sqrt(1.0 - mix));
    apply(wetGain_, std::sqrt(mix));
    apply(outputGain_, fromDb(params_.get(Param::OutputLevel)));

    const auto on = [this](int line, LineParam p) { return params_.get(line, p) >= 0.5f; };
    bool anySolo = false;
    for (int i = 0; i < kNumLines; ++i) anySolo |= on(i, LineParam::Solo) && on(i, LineParam::Enabled);
    for (int i = 0; i < kNumLines; ++i) {
        const auto get = [this, i](LineParam p) { return static_cast<double>(params_.get(i, p)); };
        const bool audible = !on(i, LineParam::Mute) && (!anySolo || on(i, LineParam::Solo));
        LineSettings s;
        s.enabled = on(i, LineParam::Enabled);
        s.freeze = on(i, LineParam::Freeze);
        s.inputGain = fromDb(get(LineParam::InputLevel));
        s.delayMs = get(LineParam::Delay);
        s.feedback = get(LineParam::Feedback) * 0.01;
        s.semitones = get(LineParam::Pitch) + get(LineParam::FinePitch) * 0.01;
        s.filterHz = get(LineParam::FilterFreq);
        s.resonance = get(LineParam::Resonance) * 0.01;
        s.saturation = get(LineParam::Saturation) * 0.01;
        s.modDepth = get(LineParam::ModDepth) * 0.01;
        s.modHz = get(LineParam::ModRate);
        s.width = get(LineParam::Width) * 0.01;
        s.pan = get(LineParam::Pan) * 0.01;
        s.mix = get(LineParam::Mix) * 0.01;
        s.outputGain = audible ? fromDb(get(LineParam::OutputLevel)) : 0.0;
        lines_[static_cast<std::size_t>(i)].apply(s, snap);
    }
}

void AudioEngine::process(const float* const* in, int numIn, float* const* out, int numOut, int numSamples) noexcept {
    if (!ready_) {
        for (int c = 0; c < numOut; ++c) std::fill_n(out[c], numSamples, 0.0f);
        return;
    }
    const DenormalGuard denormals;
    readParameters(snapNext_);
    snapNext_ = false;

    Stereo dry[kChunk], send[kChunk], wet[kChunk], loop[kNumLines][kChunk], back[kChunk];
    double gain[kChunk];

    for (int start = 0; start < numSamples; start += kChunk) {
        const int n = std::min(kChunk, numSamples - start);
        for (int i = 0; i < n; ++i) {
            const double l = numIn > 0 ? clean(in[0][start + i]) : 0.0;
            dry[i] = {l, numIn > 1 ? clean(in[1][start + i]) : l};
            const double g = inputGain_.next();
            send[i] = {inputDcL_.highpass(dry[i].l * g, inputDcK_), inputDcR_.highpass(dry[i].r * g, inputDcK_)};
        }

        // All lines are read before any is written. Phase 3 puts the matrix between the two steps;
        // until then every line feeds back only into itself.
        for (int k = 0; k < kNumLines; ++k) {
            auto& line = lines_[static_cast<std::size_t>(k)];
            if (line.active()) line.read(loop[k], n);
        }
        std::fill_n(wet, n, Stereo{});
        for (int k = 0; k < kNumLines; ++k) {
            auto& line = lines_[static_cast<std::size_t>(k)];
            if (!line.active()) {
                line.idle(n);
                continue;
            }
            line.feedbackGains(gain, n);
            for (int i = 0; i < n; ++i) back[i] = {loop[k][i].l * gain[i], loop[k][i].r * gain[i]};
            line.write(send, back, gain, n);
            line.addOutput(send, loop[k], wet, n);
        }

        for (int i = 0; i < n; ++i) {
            const double d = dryGain_.next(), w = wetGain_.next(), o = outputGain_.next();
            const Stereo y = limiter_.process({o * (d * dry[i].l + w * wet[i].l), o * (d * dry[i].r + w * wet[i].r)});
            if (numOut == 1) {
                out[0][start + i] = toFloat(0.5 * (y.l + y.r));
            } else if (numOut > 1) {
                out[0][start + i] = toFloat(y.l);
                out[1][start + i] = toFloat(y.r);
            }
        }
    }
}

} // namespace feedarch
