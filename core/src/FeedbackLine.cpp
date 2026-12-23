#include "feedarch/FeedbackLine.h"

namespace feedarch {

namespace {
constexpr double kFadeSeconds = 0.05;
constexpr double kEnergyScale = 274877906944.0; // 2^38: a full 5 s loop at 192 kHz fits in 63 bits
constexpr int kWindowStepsPerSample = 128;
constexpr std::size_t kClearPerSample = 64;

// A usual 5 Hz DC blocker would erase low notes from a long hold: it runs once per pass, and an
// hour is tens of thousands of passes. At 0.1 Hz a 100 Hz tone loses about 4e-6 dB per pass.
constexpr double kLoopDcHz = 0.1;
// With pitch shifting, a loop that steps downwards would otherwise pile up inaudible rumble.
constexpr double kShiftedDcHz = 20.0;

// Above this time the delay is rounded to whole samples, because interpolation would dull the
// sound a little on every pass. Below it, tuning accuracy matters more.
constexpr double kWholeSampleMs = 20.0;

// Closest a read position may come to the write position. See kChunk.
constexpr double kNearest = kChunk + 2;
} // namespace

void FeedbackLine::prepare(double sampleRate, int index) {
    sampleRate_ = sampleRate;
    const auto longest = static_cast<std::size_t>(std::ceil((kMaxDelaySeconds + kModSeconds + kPitchSeconds + 2.0 * kAlignSeconds + TimeProcessor::kMaxLagSeconds) * sampleRate));
    farthest_ = static_cast<double>(longest) - 4.0;
    bufferL_.prepare(longest);
    bufferR_.prepare(longest);
    fadeLength_ = std::max(1, static_cast<int>(std::lround(kFadeSeconds * sampleRate)));
    pitchWindow_ = std::round(kPitchSeconds * sampleRate);
    alignRange_ = static_cast<int>(kAlignSeconds * sampleRate);
    alignStep_ = std::max(1, static_cast<int>(sampleRate / 12000.0));
    for (auto* s : {&power_, &input_, &pitchBlend_, &width_, &pan_, &wet_, &dry_, &output_, &freeze_})
        s->prepare(sampleRate, 0.02);
    for (auto* s : {&semitones_, &filterHz_, &resonance_, &drive_, &modDepth_, &modHz_}) s->prepare(sampleRate, 0.03);
    dcForBlend_ = -1.0;
    shiftFor_ = shiftStep_ = 0.0; // was calculated for the old sample rate
    shiftRatio_ = 1.0;
    belowK_ = OnePole::coefficient(8.0, sampleRate);
    groundK_ = 1.0 - std::exp(-1.0 / (0.3 * sampleRate));
    filter_.prepare(sampleRate);
    saturation_.prepare(sampleRate);
    resonator_.prepare(sampleRate);
    time_.prepare(sampleRate, index / 8.0);
    grains_.prepare(sampleRate, static_cast<std::uint32_t>(100 + index));
    spectral_.prepare(sampleRate, static_cast<std::uint32_t>(200 + index), index / 8.0);
    space_.prepare(sampleRate);
    for (int k = 0; k < 2; ++k) { // four-pole Butterworth low-pass at 14 kHz: nothing below 7 kHz changes
        const double g = std::tan(std::numbers::pi * 14000.0 / sampleRate), damping = k == 0 ? 1.847759 : 0.765367;
        airC_[k] = {g, damping, 1.0 / (1.0 + g * (g + damping)), 1.0};
        const double low = std::tan(std::numbers::pi * 15.0 / sampleRate);
        groundC_[k] = {low, damping, 1.0 / (1.0 + low * (low + damping)), 1.0};
    }
    reset();
}

void FeedbackLine::reset() noexcept {
    bufferL_.reset();
    bufferR_.reset();
    filter_.reset();
    saturation_.reset();
    resonator_.reset();
    time_.reset();
    grains_.reset();
    spectral_.reset();
    space_.reset();
    for (auto* f : {airL_, airR_, groundL_, groundR_}) f[0].reset(), f[1].reset();
    groundPower_ = fullPower_ = 0.0;
    belowL_.reset();
    belowR_.reset();
    dcL_.reset();
    dcR_.reset();
    energy_ = 0;
    window_ = 1;
    delay_ = nextDelay_ = wantedDelay_;
    latency_ = nextLatency_ = wantedLatency_;
    spectralLatency_ = nextSpectral_ = wantedSpectral_;
    fadeLeft_ = spectralFill_ = 0;
    homeCount_ = 0.0;
    pitchSign_ = 1.0;
    modPhase_ = shiftPhase_ = headOffset_[0] = headOffset_[1] = 0.0;
    cleared_ = bufferL_.size();
}

double FeedbackLine::delaySamplesFor(double ms) const noexcept {
    double d = std::min(ms * 0.001, kMaxDelaySeconds) * sampleRate_;
    if (ms >= kWholeSampleMs) d = std::round(d);
    return std::max(d, kNearest);
}

double FeedbackLine::shortened(double delay, int latency) noexcept {
    return latency == 0 ? delay : std::max(kNearest, delay - latency);
}

void FeedbackLine::chooseOversampling(const LineSettings& s, bool jump) noexcept {
    // Bit reduction is meant to alias. A loop too short to absorb the latency keeps its tuning
    // instead of its oversampling.
    const bool useful = s.saturation > 0.0 && s.saturationType != SaturationType::Bits
                        && wantedDelay_ - SaturationProcessor::kLatency >= kNearest;
    // High sample rates already leave room for harmonics: 8x at 48 kHz, at most 2x at 192 kHz.
    int factor = useful ? s.oversampling : 1;
    while (factor > 1 && factor * sampleRate_ > 400000.0) factor /= 2;
    const int latency = factor > 1 ? SaturationProcessor::kLatency : 0;
    if (jump) {
        saturation_.setFactor(factor);
        latency_ = nextLatency_ = wantedLatency_ = latency;
    } else if (factor == saturation_.factor()) {
        wantedLatency_ = latency;
    } else if (latency_ == 0 && nextLatency_ == 0 && fadeLeft_ == 0) {
        saturation_.setFactor(factor); // the oversampled path is silent now
        wantedLatency_ = latency;
    } else {
        wantedLatency_ = 0; // fade it out first; a later block switches the factor
    }
}

void FeedbackLine::apply(const LineSettings& s, bool snap) noexcept {
    wantRunning_ = s.enabled;
    // A line that was off starts from its current settings, not from a ramp.
    const bool starting = !running_ && s.enabled && cleared_ == bufferL_.size();
    if (snap) running_ = s.enabled;
    if (starting) running_ = true;
    const bool jump = snap || !running_ || starting;
    const auto to = [jump](Smoother& m, double v) { jump ? m.snap(v) : m.setTarget(v); };

    if (snap || !running_) power_.snap(s.enabled ? 1.0 : 0.0);
    else { if (starting) power_.snap(0.0); power_.setTarget(s.enabled ? 1.0 : 0.0); }
    to(input_, s.inputGain);
    if (starting && !snap) { // fade the input in, or the first thing in the loop is a click
        input_.snap(0.0);
        input_.setTarget(s.inputGain);
    }
    if (s.homing != homing_) {
        homing_ = s.homing;
        pitchSign_ = 1.0;
        homeCount_ = 0.0;
    }
    pitchSet_ = s.semitones;
    to(semitones_, pitchSign_ * pitchSet_);
    to(pitchBlend_, s.semitones != 0.0 ? 1.0 : 0.0);
    to(filterHz_, s.filterHz);
    to(resonance_, s.resonance);
    to(drive_, 8.0 * s.saturation * s.saturation);
    to(modDepth_, s.modDepth);
    to(modHz_, s.modHz);
    to(width_, s.width - 1.0);
    to(pan_, s.pan);
    to(wet_, std::sqrt(s.mix));
    to(dry_, std::sqrt(1.0 - s.mix));
    to(output_, s.outputGain);
    to(freeze_, s.freeze ? 1.0 : 0.0);
    wantedDelay_ = delaySamplesFor(s.delayMs);
    if (jump) {
        delay_ = nextDelay_ = wantedDelay_;
        fadeLeft_ = 0;
    }
    chooseOversampling(s, jump);
    filter_.setType(s.filterType, jump);
    saturation_.setType(s.saturationType, jump);
    resonator_.apply(s.resonator, jump);
    time_.apply(s.time, jump);
    grains_.apply(s.grain, jump);
    grains_.setPitch(pitchSign_ * pitchSet_);
    space_.apply(s.space, jump);
    // Keep the old settings while the spectral path fades out.
    if (s.spectral.amount > 0.0 || jump) spectral_.apply(s.spectral, jump || spectralLatency_ == 0);
    wantedSpectral_ = s.spectral.amount > 0.0 ? spectral_.latency() : 0;
    if (starting) spectral_.reset(); // nothing from before the line was switched off
    if (jump) spectralLatency_ = nextSpectral_ = wantedSpectral_;
    if (spectralLatency_ == 0 && nextSpectral_ == 0 && wantedSpectral_ == 0) spectralFill_ = 0;
}

bool FeedbackLine::restartMovement() noexcept {
    const LoopEnergy e = loopEnergy();
    if (e.energy > 1e-9 * e.length) return false; // about -90 dBFS
    modPhase_ = shiftPhase_ = headOffset_[0] = headOffset_[1] = 0.0;
    time_.reset();
    grains_.reset();
    spectral_.reset();
    space_.reset();
    return true;
}

std::vector<float> FeedbackLine::exportLoop() const {
    std::vector<float> out;
    if (!running_) return out;
    // Loops shorter than a few cycles are saved several times over, so that resampling has context.
    const auto frames = static_cast<std::ptrdiff_t>(std::max(delay_, 0.1 * sampleRate_));
    for (std::ptrdiff_t back = frames; back >= 1; --back) {
        out.push_back(static_cast<float>(bufferL_.at(back)));
        out.push_back(static_cast<float>(bufferR_.at(back)));
    }
    return out;
}

void FeedbackLine::importLoop(const std::vector<float>& interleaved, double fromSampleRate) {
    const auto frames = static_cast<std::ptrdiff_t>(interleaved.size() / 2);
    if (frames < 4 || !(fromSampleRate > 0.0)) return;
    const double step = fromSampleRate / sampleRate_;
    const auto count = std::min(static_cast<std::ptrdiff_t>(static_cast<double>(frames) / step), static_cast<std::ptrdiff_t>(farthest_));
    const auto at = [&](std::ptrdiff_t k, std::size_t side) {
        const float v = interleaved[2 * static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(k, 0, frames - 1)) + side];
        return std::isfinite(v) ? SafetyCurve::apply(static_cast<double>(v)) : 0.0;
    };
    bufferL_.reset();
    bufferR_.reset();
    for (std::ptrdiff_t i = 0; i < count; ++i) {
        const double p = static_cast<double>(i) * step;
        const auto k = static_cast<std::ptrdiff_t>(p);
        const double t = p - static_cast<double>(k);
        bufferL_.push(SafetyCurve::apply(catmullRom(at(k - 1, 0), at(k, 0), at(k + 1, 0), at(k + 2, 0), t)));
        bufferR_.push(SafetyCurve::apply(catmullRom(at(k - 1, 1), at(k, 1), at(k + 1, 1), at(k + 2, 1), t)));
    }
    energy_ = energyOf(bufferL_.at(1), bufferR_.at(1)); // the window grows to the loop length by itself
    window_ = 1;
}

void FeedbackLine::idle(int n) noexcept {
    if (cleared_ == bufferL_.size()) return;
    const std::size_t count = kClearPerSample * static_cast<std::size_t>(n);
    bufferL_.clearSome(cleared_, count);
    cleared_ = bufferR_.clearSome(cleared_, count);
}

// Called when a head of the pitch shifter restarts and is silent.
void FeedbackLine::alignHead(int head, double phase, double otherPhase, int ahead) noexcept {
    const double start = std::max(readDelay() - 0.5 * pitchWindow_, kNearest);
    const auto mine = static_cast<std::ptrdiff_t>(start + pitchWindow_ * phase) - ahead;
    const auto other = static_cast<std::ptrdiff_t>(start + pitchWindow_ * otherPhase + headOffset_[1 - head]) - ahead;
    headOffset_[head] = alignHeads({bufferL_, bufferR_, kNearest, farthest_}, mine, other, alignRange_, alignStep_);
}

double FeedbackLine::tap(const DelayBuffer& b, double delay, double lfo, int ahead) const noexcept {
    double d = delay;
    if (modAmount_ > 0.0) d += lfo * std::min(modAmount_, delay - kNearest);
    double y = b.read(d, ahead);
    if (shiftBlend_ > 0.0) {
        // Two read heads drift through a window around the delay time. Each is silent when it
        // jumps back to the start of the window, and their gains always add up to 1.
        const double start = std::max(d - 0.5 * pitchWindow_, kNearest);
        const double p2 = shiftPhase_ < 0.5 ? shiftPhase_ + 0.5 : shiftPhase_ - 0.5;
        const double s = std::sin(std::numbers::pi * shiftPhase_);
        const double w = s * s;
        const double shifted = w * b.read(start + pitchWindow_ * shiftPhase_ + headOffset_[0], ahead)
                               + (1.0 - w) * b.read(start + pitchWindow_ * p2 + headOffset_[1], ahead);
        y += shiftBlend_ * (shifted - y);
    }
    return y;
}

void FeedbackLine::read(Stereo* loop, int n) noexcept {
    for (int i = 0; i < n; ++i) {
        // Delay changes crossfade between two read positions: no click and no pitch sweep.
        // Switched on while running, the spectral path first fills up unheard. Fading in an empty
        // path would let the sound break in abruptly in the middle of the fade.
        int spectralGoal = wantedSpectral_;
        if (spectralGoal > 0 && spectralLatency_ == 0 && nextSpectral_ == 0) {
            if (spectralFill_ == 0) spectral_.reset();
            if (spectralFill_ <= 2 * spectralGoal) ++spectralFill_;
            if (spectralFill_ <= 2 * wantedSpectral_) spectralGoal = 0;
        }
        if (fadeLeft_ == 0 && (wantedDelay_ != delay_ || wantedLatency_ != latency_ || spectralGoal != spectralLatency_)) {
            nextDelay_ = wantedDelay_;
            nextLatency_ = wantedLatency_;
            nextSpectral_ = spectralGoal;
            fadeLeft_ = fadeLength_;
        }
        modAmount_ = modDepth_.next() * kModSeconds * sampleRate_;
        double lfoL = 0.0, lfoR = 0.0;
        modPhase_ += modHz_.next() / sampleRate_;
        if (modPhase_ >= 1.0) modPhase_ -= 1.0;
        if (modAmount_ > 0.0) {
            lfoL = std::sin(2.0 * std::numbers::pi * modPhase_);
            lfoR = std::cos(2.0 * std::numbers::pi * modPhase_); // a quarter cycle apart, for width
        }
        if (homing_ && pitchSet_ != 0.0 && ++homeCount_ >= 2.0 * delay_) {
            homeCount_ = 0.0;
            pitchSign_ = -pitchSign_;
            semitones_.setTarget(pitchSign_ * pitchSet_);
            grains_.setPitch(pitchSign_ * pitchSet_);
        }
        shiftBlend_ = pitchBlend_.next();
        const double st = semitones_.next();
        if (shiftBlend_ > 0.0) {
            if (st != shiftFor_) {
                shiftFor_ = st;
                shiftRatio_ = std::exp2(st / 12.0);
                shiftStep_ = (1.0 - shiftRatio_) / pitchWindow_;
            }
            const double before = shiftPhase_;
            shiftPhase_ += shiftStep_;
            shiftPhase_ -= std::floor(shiftPhase_);
            // A head restarts where its phase wraps: head 0 at 0, head 1 at one half.
            const bool crossedHalf = (before < 0.5) != (shiftPhase_ < 0.5);
            if (crossedHalf) {
                const double p2 = shiftPhase_ < 0.5 ? shiftPhase_ + 0.5 : shiftPhase_ - 0.5;
                if (std::abs(shiftPhase_ - before) > 0.5) alignHead(0, shiftPhase_, p2, i);
                else alignHead(1, p2, shiftPhase_, i);
            }
        }

        const double freeze = freeze_.value();
        const auto whole = [](double d) { return std::floor(d); };
        Stereo y{tap(bufferL_, readDelay(), lfoL, i), tap(bufferR_, readDelay(), lfoR, i)};
        double oversampled = latency_ > 0 ? 1.0 : 0.0, spectral = spectralLatency_ > 0 ? 1.0 : 0.0;
        Stereo raw{};
        if (freeze > 0.0 || !freeze_.settledAt(0.0)) raw = {bufferL_.read(whole(delay_), i), bufferR_.read(whole(delay_), i)};
        if (fadeLeft_ > 0) {
            const double t = 1.0 - static_cast<double>(--fadeLeft_) / fadeLength_;
            const double next = shortened(nextDelay_, nextLatency_ + nextSpectral_);
            y.l += t * (tap(bufferL_, next, lfoL, i) - y.l);
            y.r += t * (tap(bufferR_, next, lfoR, i) - y.r);
            oversampled += t * ((nextLatency_ > 0 ? 1.0 : 0.0) - oversampled);
            spectral += t * ((nextSpectral_ > 0 ? 1.0 : 0.0) - spectral);
            raw.l += t * (bufferL_.read(whole(nextDelay_), i) - raw.l);
            raw.r += t * (bufferR_.read(whole(nextDelay_), i) - raw.r);
            if (fadeLeft_ == 0) {
                delay_ = nextDelay_;
                latency_ = nextLatency_;
                spectralLatency_ = nextSpectral_;
            }
        }
        frozen_[i] = raw;
        oversampled_[i] = oversampled;
        spectralIn_[i] = spectral;
        if (time_.active() || grains_.active()) {
            const History h{bufferL_, bufferR_, kNearest, farthest_};
            const double loopDelay = fadeLeft_ > 0 ? shortened(nextDelay_, nextLatency_ + nextSpectral_) : readDelay();
            if (time_.active()) y = time_.process(y, h, loopDelay, i);
            if (grains_.active()) y = grains_.process(y, h, loopDelay, i);
        }

        if (shiftBlend_ != dcForBlend_) {
            dcForBlend_ = shiftBlend_;
            loopDcK_ = OnePole::coefficient(kLoopDcHz + shiftBlend_ * (kShiftedDcHz - kLoopDcHz), sampleRate_);
        }
        dcK_[i] = loopDcK_;

        // Shifting up moves the highest frequencies past the limit of the sample rate, where they
        // fold back as noise. Lower the filter so that little is left up there.
        double limit = sampleRate_;
        if (shiftBlend_ > 0.0 && shiftRatio_ > 1.0) limit = 0.45 * sampleRate_ / (1.0 + shiftBlend_ * (shiftRatio_ - 1.0));
        const double hz = filterHz_.next(), res = resonance_.next();
        loop[i] = filter_.process(y, hz, res, limit);
    }
}

LoopEnergy FeedbackLine::loopEnergy() const noexcept {
    // Measured over exactly one loop length. Whatever a loop sustains repeats once per loop, so
    // this value stays constant and the governor does not modulate the sound. An ordinary envelope
    // follower ripples, and over thousands of passes that ripple reshapes a held sound.
    return {static_cast<double>(energy_) / kEnergyScale, static_cast<double>(window_)};
}

std::int64_t FeedbackLine::energyOf(double l, double r) noexcept {
    return static_cast<std::int64_t>((l * l + r * r) * kEnergyScale);
}

void FeedbackLine::updateWindow() noexcept {
    // Follow a delay change a few samples at a time, so a 5 s jump causes no CPU spike.
    const auto target = static_cast<std::ptrdiff_t>(nextDelay_);
    for (int i = 0; i < kWindowStepsPerSample && window_ != target; ++i) {
        if (window_ < target) {
            ++window_;
            energy_ += energyOf(bufferL_.at(window_), bufferR_.at(window_));
        } else {
            energy_ -= energyOf(bufferL_.at(window_), bufferR_.at(window_));
            --window_;
        }
    }
}

void FeedbackLine::store(Stereo input, Stereo feedback, int i, double held) noexcept {
    const double in = input_.next(), drive = drive_.next(), freeze = freeze_.next();
    Stereo x{input.l * in + feedback.l, input.r * in + feedback.r};
    if (resonator_.active()) x = resonator_.process({input.l * in, input.r * in}, feedback);
    x = space_.inLoop(x);
    x = saturation_.process(x, drive, oversampled_[i]);
    const double air = std::min(1.0, 10.0 * (0.98 - held));
    if (air > 0.0) {
        Stereo y = x;
        for (int k = 0; k < 2; ++k) y = {airL_[k].process(y.l, airC_[k]).low, airR_[k].process(y.r, airC_[k]).low};
        x = {x.l + air * (y.l - x.l), x.r + air * (y.r - x.r)};
    }
    const double lifted = std::min(1.0, 10.0 * (std::abs(held - 1.0) - 0.02));
    if (lifted > 0.0) {
        Stereo y = x;
        for (int k = 0; k < 2; ++k) y = {groundL_[k].process(y.l, groundC_[k]).high, groundR_[k].process(y.r, groundC_[k]).high};
        const Stereo below{x.l - y.l, x.r - y.r};
        // What the filter takes away contains its phase shift too; a steady tone at 60 Hz leaves
        // about 40 % of its power there. Low-pass once more to see only the real sub-audio part.
        const double bl = belowL_.lowpass(below.l, belowK_), br = belowR_.lowpass(below.r, belowK_);
        groundPower_ += (bl * bl + br * br - groundPower_) * groundK_;
        fullPower_ += (x.l * x.l + x.r * x.r - fullPower_) * groundK_;
        const double share = groundPower_ / std::max(fullPower_, 1e-12);
        const double ground = lifted * std::clamp(20.0 * (share - 0.03), 0.0, 1.0);
        x = {x.l + ground * (y.l - x.l), x.r + ground * (y.r - x.r)};
    }
    if (spectralIn_[i] > 0.0 || spectralFill_ > 0) {
        const Stereo s = spectral_.process(x);
        x = {x.l + spectralIn_[i] * (s.l - x.l), x.r + spectralIn_[i] * (s.r - x.r)};
    }
    const double l = dcL_.highpass(x.l, dcK_[i]);
    const double r = dcR_.highpass(x.r, dcK_[i]);
    Stereo out{SafetyCurve::apply(l), SafetyCurve::apply(r)};
    if (freeze >= 1.0) {
        out = frozen_[i]; // bit-exact repetition
    } else if (freeze > 0.0) {
        out.l += freeze * (frozen_[i].l - out.l);
        out.r += freeze * (frozen_[i].r - out.r);
    }
    energy_ += energyOf(out.l, out.r) - energyOf(bufferL_.at(window_), bufferR_.at(window_));
    bufferL_.push(out.l);
    bufferR_.push(out.r);
    updateWindow();
}

void FeedbackLine::addOutput(const Stereo* input, const Stereo* loop, Stereo* mix, int n) noexcept {
    for (int i = 0; i < n; ++i) {
        const double wet = wet_.next(), dry = dry_.next(), widen = width_.next(), pan = pan_.next();
        const double level = output_.next() * power_.next();
        double l = wet * loop[i].l + dry * input[i].l, r = wet * loop[i].r + dry * input[i].r;
        const double side = 0.5 * (l - r) * widen;
        const Stereo placed = space_.atOutput({l + side, r - side});
        l = placed.l * std::min(1.0, 1.0 - pan);
        r = placed.r * std::min(1.0, 1.0 + pan);
        mix[i].l += level * l;
        mix[i].r += level * r;
    }
    if (!wantRunning_ && power_.settledAt(0.0)) {
        running_ = false;
        cleared_ = 0;
        filter_.reset();
        saturation_.reset();
        resonator_.reset();
        time_.reset();
        grains_.reset();
        space_.reset();
        dcL_.reset();
        dcR_.reset();
        energy_ = 0;
        window_ = 1;
    }
}

} // namespace feedarch
