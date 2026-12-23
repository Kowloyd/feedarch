#include "feedarch/AudioEngine.h"

#include <cstring>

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
    infinite_.prepare(sampleRate);
    memory_.prepare(sampleRate);
    control_.prepare(sampleRate);
    scenePlayer_.prepare(control_.stepSamples() / sampleRate);
    capture_.prepare(sampleRate);
    sampleRate_ = sampleRate;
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
    infinite_.reset();
    memory_.reset();
    limiter_.reset();
    inputDcL_.reset();
    inputDcR_.reset();
    snapNext_ = true;
    scenePlayer_.snap();
    moving_ = false;
    untilStep_ = 0;
}

void AudioEngine::applyParameters(bool snap) noexcept {
    for (int i = 0; i < kNumLines; ++i) applyLine(i, snap);
    applyMatrix(snap);
    applyMaster(snap);
}

void AudioEngine::applyLine(int i, bool snap) noexcept {
    const auto on = [this](int line, LineParam p) { return value(line, p) >= 0.5; };
    const auto get = [this, i](LineParam p) { return value(i, p); };
    const auto choice = [](double v) { return static_cast<int>(std::lround(v)); };
    const int oversampling = 1 << choice(value(Param::Oversampling));
    bool anySolo = false;
    for (int k = 0; k < kNumLines; ++k) anySolo |= on(k, LineParam::Solo) && on(k, LineParam::Enabled);
    const bool audible = !on(i, LineParam::Mute) && (!anySolo || on(i, LineParam::Solo));
    LineSettings s;
    s.enabled = on(i, LineParam::Enabled);
    s.freeze = on(i, LineParam::Freeze) || value(Param::InfiniteFreeze) >= 0.5;
    s.inputGain = fromDb(get(LineParam::InputLevel));
    s.delayMs = get(LineParam::Delay);
    s.semitones = get(LineParam::Pitch) + get(LineParam::FinePitch) * 0.01;
    s.homing = value(Param::Infinite) >= 0.5;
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
}

void AudioEngine::applyMatrix(bool snap) noexcept {
    MatrixGains gains;
    unsigned recirculating = 0;
    for (int to = 0; to < kNumLines; ++to) {
        if (value(to, LineParam::Enabled) >= 0.5 && value(to, LineParam::Freeze) < 0.5 && value(Param::InfiniteFreeze) < 0.5) recirculating |= 1u << to;
        for (int from = 0; from < kNumLines; ++from)
            gains[static_cast<std::size_t>(to)][static_cast<std::size_t>(from)] = value(sendParam(from, to)) * 0.01;
    }
    matrix_.setRegeneration(value(Param::Regeneration) * 0.01, snap);
    matrix_.apply(gains, recirculating, snap, value(Param::Infinite) >= 0.5);
    loopGain_.store(static_cast<float>(matrix_.loopGain()), std::memory_order_relaxed);
}

void AudioEngine::applyMaster(bool snap) noexcept {
    const auto choice = [](double v) { return static_cast<int>(std::lround(v)); };
    const double mix = value(Param::Mix) * 0.01;
    const auto apply = [snap](Smoother& s, double v) { snap ? s.snap(v) : s.setTarget(v); };
    apply(inputGain_, fromDb(value(Param::InputLevel)));
    apply(dryGain_, std::sqrt(1.0 - mix));
    apply(wetGain_, std::sqrt(mix));
    apply(outputGain_, fromDb(value(Param::OutputLevel)));
    MasterProcessor::Settings m;
    m.filterType = static_cast<FilterType>(choice(value(Param::MasterFilterType)));
    m.filterHz = value(Param::MasterFilter);
    m.resonance = value(Param::MasterResonance) * 0.01;
    m.saturation = value(Param::MasterSaturation) * 0.01;
    m.compressor = value(Param::MasterCompressor) * 0.01;
    m.width = value(Param::MasterWidth) * 0.01;
    m.movement = value(Param::MasterMovement) * 0.01;
    m.moveHz = value(Param::MasterMoveRate);
    m.reverb = value(Param::Reverb) * 0.01;
    m.reverbSize = value(Param::ReverbSize) * 0.01;
    m.reverbSeconds = value(Param::ReverbDecay);
    m.reverbDampingHz = value(Param::ReverbDamping);
    master_.apply(m, snap);
    infinite_.apply(value(Param::Infinite) >= 0.5, value(Param::InfiniteRelease), value(Param::InfiniteInput) * 0.01, snap);
    MemoryEngine::Settings k;
    k.source = static_cast<MemorySource>(choice(value(Param::MemorySource)));
    k.mode = static_cast<MemoryMode>(choice(value(Param::MemoryMode)));
    k.hold = value(Param::MemoryHold) >= 0.5;
    k.positionSeconds = value(Param::MemoryPosition);
    k.lengthSeconds = value(Param::MemoryLength);
    k.speed = value(Param::MemorySpeed) * 0.01;
    k.toLines = value(Param::MemoryToLines) * 0.01;
    k.toOutput = value(Param::MemoryToOutput) * 0.01;
    k.regeneration = value(Param::MemoryRegeneration) * 0.01;
    k.propagation = value(Param::Infinite) >= 0.5 ? value(Param::Propagation) * 0.01 : 0.0;
    k.lines = 0;
    for (int i = 0; i < kNumLines; ++i) if (value(i, LineParam::Enabled) >= 0.5) k.lines |= 1u << i;
    memory_.apply(k, snap);
}

void AudioEngine::applyChanges(const ParameterValues& before) noexcept {
    const auto differs = [&](std::size_t from, std::size_t to) { return !std::equal(before.begin() + static_cast<std::ptrdiff_t>(from), before.begin() + static_cast<std::ptrdiff_t>(to), value_.begin() + static_cast<std::ptrdiff_t>(from)); };
    bool all = before[static_cast<std::size_t>(Param::Oversampling)] != value_[static_cast<std::size_t>(Param::Oversampling)];
    for (int i = 0; i < kNumLines; ++i)
        for (const LineParam p : {LineParam::Solo, LineParam::Enabled}) all |= before[static_cast<std::size_t>(lineParam(i, p))] != value_[static_cast<std::size_t>(lineParam(i, p))];
    if (all || differs(0, kNumGlobalParams)) applyMaster(false);
    for (const Param p : {Param::InfiniteFreeze, Param::Infinite}) all |= before[static_cast<std::size_t>(p)] != value_[static_cast<std::size_t>(p)];
    for (int i = 0; i < kNumLines; ++i) {
        const auto start = static_cast<std::size_t>(lineParam(i, LineParam::Enabled));
        if (all || differs(start, start + kNumLineParams)) applyLine(i, false);
    }
    applyMatrix(false); // compares for itself
    // Lines finish some changes in stages (switching on, oversampling) and need a regular call.
    applyLine(refresh_, false);
    refresh_ = (refresh_ + 1) % kNumLines;
}

void AudioEngine::followTransport(int numSamples) noexcept {
    const bool jumped = transport_.playing && (!wasPlaying_ || std::abs(transport_.seconds - songPosition_) > 0.02);
    if (jumped || snapNext_) {
        scenePlayer_.snap(); // a jump in the song does not glide
        control_.restart(scenePlayer_.active(base_) ? scenePlayer_.step(base_) : base_, transport_);
        bool silent = quietFor_ > 0.1 * sampleRate_ && !keepSound_;
        for (auto& line : lines_) silent &= line.restartMovement();
        // Nothing sounds, so every control may jump to its starting value instead of gliding there
        // from wherever it happened to stand. Otherwise playback would depend on what came before.
        if (silent) {
            snapNext_ = true;
            memory_.restart();
        }
        untilStep_ = refresh_ = 0;
        inputPeak_ = outputPeak_ = 0.0;
    }
    control_.setTempo(transport_.bpm);
    wasPlaying_ = transport_.playing;
    songPosition_ = transport_.seconds + numSamples / sampleRate_;
}

void AudioEngine::controlStep() noexcept {
    previous_ = value_;
    control_.step(scenePlayer_.active(base_) ? scenePlayer_.step(base_) : base_, inputPeak_, outputPeak_, value_);
    inputPeak_ = outputPeak_ = 0.0;
    untilStep_ = control_.stepSamples();
    if (snapNext_ || !moving_) applyParameters(snapNext_);
    else applyChanges(previous_);
    for (std::size_t i = 0; i < kNumParams; ++i)
        if (value_[i] != previous_[i] || !moving_) sounding_[i].store(value_[i], std::memory_order_relaxed);
}

void AudioEngine::process(const float* const* in, int numIn, float* const* out, int numOut, int numSamples) noexcept {
    if (!ready_) {
        for (int c = 0; c < numOut; ++c) std::fill_n(out[c], numSamples, 0.0f);
        return;
    }
    const DenormalGuard denormals;
    params_.readAll(base_);
    if (const ControlProgram* program = programs_.take()) control_.setProgram(*program);
    if (const SceneBank* bank = scenes_.take()) scenePlayer_.setBank(*bank);
    followTransport(numSamples);
    if (!scenePlayer_.active(base_)) scenePlayer_.rest();
    const bool moving = ControlEngine::active(base_) || scenePlayer_.active(base_);
    if (!moving) {
        value_ = base_;
        applyParameters(snapNext_);
        for (std::size_t i = 0; i < kNumParams; ++i) sounding_[i].store(value_[i], std::memory_order_relaxed);
        snapNext_ = false;
        untilStep_ = 0;
    } else if (!moving_ && !snapNext_) {
        control_.restart(base_, transport_); // switched on while running
        untilStep_ = refresh_ = 0;
    }

    Stereo dry[kChunk], send[kChunk], wet[kChunk], loop[kNumLines][kChunk], back[kNumLines][kChunk];
    std::array<LoopEnergy, kNumLines> energy;
    std::array<double, kNumLines> hold;
    double lowestHold = 1.0;
    const bool capturing = capture_.wants(CaptureSource::LinesOnly), capturingOutput = capture_.wants(CaptureSource::Output) && numOut > 0;
    float takenL[kChunk], takenR[kChunk];

    for (int start = 0, n = 0; start < numSamples; start += n) {
        n = std::min(kChunk, numSamples - start);
        if (moving) {
            if (untilStep_ == 0) {
                controlStep();
                snapNext_ = false;
                moving_ = true;
            }
            n = std::min(n, untilStep_);
            untilStep_ -= n;
        }
        for (int i = 0; i < n; ++i) {
            const double l = numIn > 0 ? clean(in[0][start + i]) : 0.0;
            dry[i] = {l, numIn > 1 ? clean(in[1][start + i]) : l};
            inputPeak_ = std::max({inputPeak_, std::abs(dry[i].l), std::abs(dry[i].r)});
            const double g = inputGain_.next();
            send[i] = {inputDcL_.highpass(dry[i].l * g, inputDcK_), inputDcR_.highpass(dry[i].r * g, inputDcK_)};
        }

        // Read every line, mix through the matrix, then write every line. A chunk is shorter than
        // the shortest loop, so no path through the matrix gains extra delay.
        infinite_.advance(n);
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
        matrix_.mix(loop, running, back, n, infinite_);
        std::array<Stereo, kNumLines> replayed;
        Stereo replayOut[kChunk];
        for (int i = 0; i < n; ++i) {
            for (std::size_t k = 0; k < energy.size(); ++k) energy[k] = lines_[k].loopEnergy();
            matrix_.govern(energy, i, hold, infinite_);
            double stored = 0.0, room = 0.0;
            for (std::size_t k = 0; k < energy.size(); ++k)
                if (running & 1u << k) {
                    stored += energy[k].energy;
                    room += energy[k].length;
                }
            replayed.fill({});
            replayOut[i] = memory_.play(i, room > 0.0 ? 0.5 * stored / room : 0.0, replayed);
            const double gate = infinite_.inputGate(i);
            for (int k = 0; k < kNumLines; ++k) {
                if (!(running & 1u << k)) continue;
                const auto u = static_cast<std::size_t>(k);
                lines_[u].store({gate * send[i].l + replayed[u].l, gate * send[i].r + replayed[u].r}, {hold[u] * back[k][i].l, hold[u] * back[k][i].r}, i, hold[u]);
                lowestHold = std::min(lowestHold, hold[u]);
            }
        }
        std::fill_n(wet, n, Stereo{});
        for (int k = 0; k < kNumLines; ++k)
            if (running & 1u << k) lines_[static_cast<std::size_t>(k)].addOutput(send, loop[k], wet, n);
        for (int i = 0; i < n; ++i) {
            memory_.record(i, send[i], wet[i]);
            wet[i] = {wet[i].l + replayOut[i].l, wet[i].r + replayOut[i].r};
        }

        for (int i = 0; i < n; ++i) {
            wet[i] = master_.process(wet[i]);
            const double wetPeak = std::max(std::abs(wet[i].l), std::abs(wet[i].r));
            outputPeak_ = std::max(outputPeak_, wetPeak);
            if (wetPeak > 3e-5) keepSound_ = false;
            quietFor_ = wetPeak > 3e-5 ? 0 : std::min(quietFor_ + 1, 1 << 30);
            if (capturing) {
                takenL[i] = static_cast<float>(wet[i].l);
                takenR[i] = static_cast<float>(wet[i].r);
            }
            const double d = dryGain_.next(), w = wetGain_.next(), o = outputGain_.next();
            const Stereo y = limiter_.process({o * (d * dry[i].l + w * wet[i].l), o * (d * dry[i].r + w * wet[i].r)});
            if (numOut == 1) {
                out[0][start + i] = toFloat(0.5 * (y.l + y.r));
            } else if (numOut > 1) {
                out[0][start + i] = toFloat(y.l);
                out[1][start + i] = toFloat(y.r);
            }
        }
        if (capturing) capture_.push(takenL, takenR, n);
        if (capturingOutput) capture_.push(out[0] + start, out[numOut > 1 ? 1 : 0] + start, n);
    }
    moving_ = moving;
    governorGain_.store(static_cast<float>(lowestHold), std::memory_order_relaxed);
}

namespace {
constexpr char kSoundMagic[8] = {'F', 'E', 'E', 'D', 'S', 'N', 'D', '1'};
template <typename T> void put(std::vector<std::uint8_t>& out, const T& v) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(&v);
    out.insert(out.end(), p, p + sizeof(T));
}
void putBlock(std::vector<std::uint8_t>& out, const std::vector<float>& v) {
    put(out, static_cast<std::uint64_t>(v.size()));
    const auto* p = reinterpret_cast<const std::uint8_t*>(v.data());
    out.insert(out.end(), p, p + v.size() * sizeof(float));
}
} // namespace

// All supported platforms are little-endian with IEEE floats, so values are stored as they are.
std::vector<std::uint8_t> AudioEngine::saveSound() const {
    std::vector<std::uint8_t> out;
    if (!ready_) return out;
    out.insert(out.end(), kSoundMagic, kSoundMagic + 8);
    put(out, sampleRate_);
    for (const auto& line : lines_) putBlock(out, line.exportLoop());
    putBlock(out, memory_.exportHeld());
    return out;
}

bool AudioEngine::restoreSound(const std::vector<std::uint8_t>& data) {
    if (!ready_ || data.size() < 16 || std::memcmp(data.data(), kSoundMagic, 8) != 0) return false;
    double rate = 0.0;
    std::memcpy(&rate, data.data() + 8, 8);
    if (!(rate >= 44100.0 && rate <= 192000.0)) return false;
    std::array<std::vector<float>, kNumLines + 1> blocks;
    std::size_t at = 16;
    for (auto& b : blocks) {
        std::uint64_t count = 0;
        if (data.size() - at < 8) return false;
        std::memcpy(&count, data.data() + at, 8);
        at += 8;
        if (count > (data.size() - at) / sizeof(float) || count % 2 != 0) return false;
        b.resize(static_cast<std::size_t>(count));
        if (count > 0) std::memcpy(b.data(), data.data() + at, b.size() * sizeof(float));
        at += b.size() * sizeof(float);
    }
    if (at != data.size()) return false;
    reset();
    for (std::size_t k = 0; k < lines_.size(); ++k) lines_[k].importLoop(blocks[k], rate);
    memory_.importHeld(blocks[kNumLines], rate);
    keepSound_ = true;
    // Know the energy of every loop before the first sample, or INFINITE would hold a wrong level.
    params_.readAll(base_);
    if (const SceneBank* bank = scenes_.take()) scenePlayer_.setBank(*bank);
    value_ = scenePlayer_.active(base_) ? scenePlayer_.step(base_) : base_;
    scenePlayer_.snap();
    applyParameters(true);
    for (auto& line : lines_) line.measureLoop();
    return true;
}

} // namespace feedarch
