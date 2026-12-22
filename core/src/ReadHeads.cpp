#include "feedarch/ReadHeads.h"

namespace feedarch {

int alignHeads(const History& h, std::ptrdiff_t mine, std::ptrdiff_t other, int range, int step) noexcept {
    const auto mono = [&h](std::ptrdiff_t back) { return h.l.at(back) + h.r.at(back); };
    const auto match = [&](int offset) {
        double cross = 0.0, power = 1e-12;
        for (int k = 0; k < range; k += step) {
            const double v = mono(mine + offset + k);
            cross += v * mono(other + k);
            power += v * v;
        }
        return cross / std::sqrt(power);
    };
    int best = 0;
    double bestMatch = 1e-9;
    const auto consider = [&](int offset) {
        const double m = match(offset);
        if (m > bestMatch) {
            bestMatch = m;
            best = offset;
        }
    };
    // Coarse search on thinned-out copies, which is several times faster than reading the buffers.
    constexpr std::size_t kMost = 256;
    const auto points = std::min(kMost, static_cast<std::size_t>((range + step - 1) / step));
    std::array<double, 2 * kMost> a;
    std::array<double, kMost> b;
    for (std::size_t i = 0; i < 2 * points; ++i) a[i] = mono(mine + static_cast<std::ptrdiff_t>(i) * step);
    for (std::size_t i = 0; i < points; ++i) b[i] = mono(other + static_cast<std::ptrdiff_t>(i) * step);
    for (std::size_t o = 0; o < points; ++o) {
        double cross = 0.0, power = 1e-12;
        for (std::size_t k = 0; k < points; ++k) {
            cross += a[o + k] * b[k];
            power += a[o + k] * a[o + k];
        }
        const double m = cross / std::sqrt(power);
        if (m > bestMatch) {
            bestMatch = m;
            best = static_cast<int>(o) * step;
        }
    }
    const int coarse = best;
    for (int o = std::max(0, coarse - step + 1); o < std::min(range, coarse + step); ++o) consider(o);
    return best;
}

// ---- time -----------------------------------------------------------------------------------

void TimeProcessor::prepare(double sampleRate, double phase) noexcept {
    phase_ = phase;
    sampleRate_ = sampleRate;
    amount_.prepare(sampleRate, 0.03);
    alignRange_ = static_cast<int>(0.015 * sampleRate);
    alignStep_ = std::max(1, static_cast<int>(sampleRate / 12000.0));
    reset();
}

void TimeProcessor::reset() noexcept {
    position_ = 0;
    lag_ = 0.0;
    fresh_ = true;
}

void TimeProcessor::apply(const Settings& s, bool snap) noexcept {
    if (!active()) reset();
    s_ = s;
    snap ? amount_.snap(s.amount) : amount_.setTarget(s.amount);
}

void TimeProcessor::restart(std::size_t head, const History& h, double loopDelay, int ahead) noexcept {
    const bool backwards = s_.speed < 0.0;
    const double travel = backwards ? 4.0 * half_ : 0.0; // a reversed head moves away by 2 per sample
    const double farthest = h.farthest - travel - 2.0 * alignRange_;
    const double base = std::max(h.nearest, std::min(loopDelay, farthest));
    lag_ = fresh_ ? 0.0 : lag_ + (1.0 - s_.speed) * half_;
    const double room = std::min(kMaxLagSeconds * sampleRate_, farthest - base);
    bool jumped = false;
    if (lag_ > room) {
        lag_ = 0.0;
        jumped = true;
    }
    double delay = std::round(base + lag_);
    if (!backwards && !fresh_ && (s_.speed != 1.0 || jumped)) {
        const auto other = static_cast<std::ptrdiff_t>(heads_[1 - head].delay) - ahead;
        delay += alignHeads(h, static_cast<std::ptrdiff_t>(delay) - ahead, other, alignRange_, alignStep_);
    }
    heads_[head] = {delay, backwards ? 2.0 : 0.0};
}

Stereo TimeProcessor::process(Stereo x, const History& h, double loopDelay, int ahead) noexcept {
    const double amount = amount_.next();
    if (position_ == 0) {
        half_ = std::max(kChunk, static_cast<int>(0.0005 * s_.segmentMs * sampleRate_));
        restart(0, h, loopDelay, ahead);
        if (fresh_) half_ += static_cast<int>(phase_ * half_); // lines take turns with the costly search
        if (fresh_) heads_[1] = heads_[0];
        fresh_ = false;
    } else if (position_ == half_) {
        restart(1, h, loopDelay, ahead);
    }
    // Head 0 is silent at position 0, head 1 at half_. The two gains always add up to 1.
    const double s = std::sin(0.5 * std::numbers::pi * position_ / half_);
    const double w = s * s;
    const Stereo a = h.read(heads_[0].delay, ahead), b = h.read(heads_[1].delay, ahead);
    for (auto& head : heads_) head.delay = std::min(head.delay + head.step, h.farthest);
    if (++position_ >= 2 * half_) position_ = 0;
    const Stereo y{w * a.l + (1.0 - w) * b.l, w * a.r + (1.0 - w) * b.r};
    return {x.l + amount * (y.l - x.l), x.r + amount * (y.r - x.r)};
}

// ---- grains ---------------------------------------------------------------------------------

void GranularProcessor::prepare(double sampleRate, std::uint32_t seed) noexcept {
    sampleRate_ = sampleRate;
    seed_ = seed;
    amount_.prepare(sampleRate, 0.03);
    incoherence_.prepare(sampleRate, 0.1);
    powerK_ = 1.0 - std::exp(-1.0 / (0.05 * sampleRate));
    reset();
}

void GranularProcessor::reset() noexcept {
    for (auto& g : grains_) g.left = 0;
    random_.reseed(seed_);
    untilNext_ = 0.0;
    grainPower_ = cloudPower_ = 0.0;
}

void GranularProcessor::apply(const Settings& s, bool snap) noexcept {
    if (!active()) reset();
    s_ = s;
    snap ? amount_.snap(s.amount) : amount_.setTarget(s.amount);
    const double spread = std::min(1.0, s.sprayMs / 20.0 + s.scatter + s.reverse);
    snap ? incoherence_.snap(spread) : incoherence_.setTarget(spread);
}

void GranularProcessor::launch(const History& h, double loopDelay) noexcept {
    // Draw every number even if no grain is free, so the sequence depends on time alone.
    const double place = random_.bipolar(), pitch = random_.bipolar(), direction = random_.next();
    const auto free = std::find_if(grains_.begin(), grains_.end(), [](const Grain& g) { return g.left == 0; });
    if (free == grains_.end()) return;
    const int length = std::max(16, static_cast<int>(0.001 * s_.sizeMs * sampleRate_));
    double speed = std::exp2((s_.semitones + s_.scatter * pitch) / 12.0);
    if (direction < s_.reverse) speed = -speed;
    const double step = 1.0 - speed, travel = step * length;
    const double low = h.nearest + std::max(0.0, -travel) + 1.0, high = h.farthest - std::max(0.0, travel) - 1.0;
    if (high < low) return;
    const double angle = 2.0 * std::numbers::pi / length;
    Grain g;
    g.delay = std::round(std::clamp(loopDelay + place * 0.001 * s_.sprayMs * sampleRate_, low, high));
    g.step = step;
    g.dc = std::cos(angle);
    g.ds = std::sin(angle);
    g.left = length;
    *free = g;
}

Stereo GranularProcessor::process(Stereo x, const History& h, double loopDelay, int ahead) noexcept {
    const double amount = amount_.next(), incoherence = incoherence_.next();
    if (untilNext_ <= 0.0) {
        launch(h, loopDelay);
        untilNext_ += sampleRate_ / s_.perSecond * (0.5 + random_.next());
    }
    untilNext_ -= 1.0;
    Stereo y{};
    double sum = 0.0, squares = 0.0, power = 0.0;
    for (auto& g : grains_) {
        if (g.left == 0) continue;
        const double w = 0.5 - 0.5 * g.c;
        const Stereo v = h.read(g.delay, ahead);
        y.l += w * v.l;
        y.r += w * v.r;
        sum += w;
        squares += w * w;
        power += w * w * (v.l * v.l + v.r * v.r);
        const double c = g.c * g.dc - g.s * g.ds;
        g.s = g.s * g.dc + g.c * g.ds;
        g.c = c;
        g.delay += g.step;
        --g.left;
    }
    // Unrelated grains add in power, identical ones in amplitude. Scale for the case at hand, so
    // that overlap makes the cloud denser but not louder.
    const double loudness = std::max(1.0, sum + incoherence * (std::sqrt(squares) - sum));
    y = {y.l / loudness, y.r / loudness};
    // Even scattered grains can fall into step, and a loop would find and build up exactly those
    // tones. The cloud may therefore never be stronger than the average grain in it.
    const double cover = std::min(1.0, sum);
    if (squares > 0.0) power *= cover * cover / squares;
    grainPower_ += (power - grainPower_) * powerK_;
    cloudPower_ += (y.l * y.l + y.r * y.r - cloudPower_) * powerK_;
    if (cloudPower_ > grainPower_) {
        const double trim = std::sqrt(grainPower_ / cloudPower_);
        y = {trim * y.l, trim * y.r};
    }
    return {x.l + amount * (y.l - x.l), x.r + amount * (y.r - x.r)};
}

} // namespace feedarch
