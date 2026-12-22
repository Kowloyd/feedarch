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
    for (int i = 0; i < kNumLines; ++i) lines_[static_cast<std::size_t>(i)].prepare(sampleRate, i);
    master_.prepare(sampleRate);
    matrix_.prepare(sampleRate);
    limiter_.prepare(sampleRate, 0.002, 0.15, kOutputCeiling);
    for (auto* s : {&inputGain_, &dryGain_, &wetGain_, &outputGain_}) s->prepare(sampleRate, 0.02);
    inputDcK_ = OnePole::coefficient(5.0, sampleRate);
    ready_ = true;
    reset();
    return true;
}

void AudioEngine::reset() noexcept {
    for (auto& line : lines_) line.reset();
    master_.reset();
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
    const auto choice = [](double v) { return static_cast<int>(std::lround(v)); };
    const int oversampling = 1 << choice(params_.get(Param::Oversampling));
    bool anySolo = false;
    for (int i = 0; i < kNumLines; ++i) anySolo |= on(i, LineParam::Solo) && on(i, LineParam::Enabled);
    MatrixGains gains;
    unsigned recirculating = 0;
    for (int i = 0; i < kNumLines; ++i) {
        const auto get = [this, i](LineParam p) { return static_cast<double>(params_.get(i, p)); };
        const bool audible = !on(i, LineParam::Mute) && (!anySolo || on(i, LineParam::Solo));
        LineSettings s;
        s.enabled = on(i, LineParam::Enabled);
        s.freeze = on(i, LineParam::Freeze);
        s.inputGain = fromDb(get(LineParam::InputLevel));
        s.delayMs = get(LineParam::Delay);
        s.semitones = get(LineParam::Pitch) + get(LineParam::FinePitch) * 0.01;
        s.filterHz = get(LineParam::FilterFreq);
        s.resonance = get(LineParam::Resonance) * 0.01;
        s.saturation = get(LineParam::Saturation) * 0.01;
        s.filterType = static_cast<FilterType>(choice(get(LineParam::FilterType)));
        s.saturationType = static_cast<SaturationType>(choice(get(LineParam::SaturationType)));
        s.oversampling = oversampling;
        s.resonator.model = static_cast<ResonatorModel>(choice(get(LineParam::ResonatorModel)));
        s.resonator.amount = get(LineParam::Resonator) * 0.01;
        s.resonator.hz = get(LineParam::ResonatorTune);
        s.resonator.decay = get(LineParam::ResonatorDecay);
        s.grain = {get(LineParam::Grain) * 0.01, get(LineParam::GrainSize), get(LineParam::GrainDensity), get(LineParam::GrainSpray),
                   get(LineParam::GrainReverse) * 0.01, get(LineParam::GrainScatter), s.semitones};
        s.time = {get(LineParam::Time) * 0.01, get(LineParam::TimeSpeed) * 0.01, get(LineParam::TimeSegment)};
        s.spectral = {get(LineParam::Spectral) * 0.01, get(LineParam::SpectralSmear) * 0.01, get(LineParam::SpectralShift),
                      get(LineParam::SpectralWarp) * 0.01, on(i, LineParam::SpectralFreeze)};
        s.space = {get(LineParam::Diffusion) * 0.01, get(LineParam::SpaceSize) * 0.01, get(LineParam::Swirl) * 0.01,
                   get(LineParam::Distance) * 0.01, get(LineParam::Movement) * 0.01, get(LineParam::MoveRate)};
        s.modDepth = get(LineParam::ModDepth) * 0.01;
        s.modHz = get(LineParam::ModRate);
        s.width = get(LineParam::Width) * 0.01;
        s.pan = get(LineParam::Pan) * 0.01;
        s.mix = get(LineParam::Mix) * 0.01;
        s.outputGain = audible ? fromDb(get(LineParam::OutputLevel)) : 0.0;
        lines_[static_cast<std::size_t>(i)].apply(s, snap);
        if (s.enabled && !s.freeze) recirculating |= 1u << i;
        for (int from = 0; from < kNumLines; ++from)
            gains[static_cast<std::size_t>(i)][static_cast<std::size_t>(from)] = static_cast<double>(params_.get(sendParam(from, i))) * 0.01;
    }
    matrix_.apply(gains, recirculating, snap);
    const auto global = [this](Param p) { return static_cast<double>(params_.get(p)); };
    MasterProcessor::Settings m;
    m.filterType = static_cast<FilterType>(choice(global(Param::MasterFilterType)));
    m.filterHz = global(Param::MasterFilter);
    m.resonance = global(Param::MasterResonance) * 0.01;
    m.saturation = global(Param::MasterSaturation) * 0.01;
    m.compressor = global(Param::MasterCompressor) * 0.01;
    m.width = global(Param::MasterWidth) * 0.01;
    m.movement = global(Param::MasterMovement) * 0.01;
    m.moveHz = global(Param::MasterMoveRate);
    m.reverb = global(Param::Reverb) * 0.01;
    m.reverbSize = global(Param::ReverbSize) * 0.01;
    m.reverbSeconds = global(Param::ReverbDecay);
    m.reverbDampingHz = global(Param::ReverbDamping);
    master_.apply(m, snap);
    loopGain_.store(static_cast<float>(matrix_.loopGain()), std::memory_order_relaxed);
}

void AudioEngine::process(const float* const* in, int numIn, float* const* out, int numOut, int numSamples) noexcept {
    if (!ready_) {
        for (int c = 0; c < numOut; ++c) std::fill_n(out[c], numSamples, 0.0f);
        return;
    }
    const DenormalGuard denormals;
    readParameters(snapNext_);
    snapNext_ = false;

    Stereo dry[kChunk], send[kChunk], wet[kChunk], loop[kNumLines][kChunk], back[kNumLines][kChunk];
    std::array<LoopEnergy, kNumLines> energy;
    std::array<double, kNumLines> hold;
    double lowestHold = 1.0;

    for (int start = 0; start < numSamples; start += kChunk) {
        const int n = std::min(kChunk, numSamples - start);
        for (int i = 0; i < n; ++i) {
            const double l = numIn > 0 ? clean(in[0][start + i]) : 0.0;
            dry[i] = {l, numIn > 1 ? clean(in[1][start + i]) : l};
            const double g = inputGain_.next();
            send[i] = {inputDcL_.highpass(dry[i].l * g, inputDcK_), inputDcR_.highpass(dry[i].r * g, inputDcK_)};
        }

        // Read every line, mix through the matrix, then write every line. A chunk is shorter than
        // the shortest loop, so no path through the matrix gains extra delay.
        unsigned running = 0;
        for (int k = 0; k < kNumLines; ++k) {
            auto& line = lines_[static_cast<std::size_t>(k)];
            if (line.active()) {
                running |= 1u << k;
                line.read(loop[k], n);
            } else {
                line.idle(n);
            }
        }
        matrix_.mix(loop, running, back, n);
        for (int i = 0; i < n; ++i) {
            for (std::size_t k = 0; k < energy.size(); ++k) energy[k] = lines_[k].loopEnergy();
            matrix_.govern(energy, i, hold);
            for (int k = 0; k < kNumLines; ++k) {
                if (!(running & 1u << k)) continue;
                const auto u = static_cast<std::size_t>(k);
                lines_[u].store(send[i], {hold[u] * back[k][i].l, hold[u] * back[k][i].r}, i);
                lowestHold = std::min(lowestHold, hold[u]);
            }
        }
        std::fill_n(wet, n, Stereo{});
        for (int k = 0; k < kNumLines; ++k)
            if (running & 1u << k) lines_[static_cast<std::size_t>(k)].addOutput(send, loop[k], wet, n);

        for (int i = 0; i < n; ++i) {
            wet[i] = master_.process(wet[i]);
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
    governorGain_.store(static_cast<float>(lowestHold), std::memory_order_relaxed);
}

} // namespace feedarch
