#include "feedarch/MemoryEngine.h"

#include <bit>

namespace feedarch {

namespace {
constexpr std::int64_t kNewest = 64; // recorded samples closer than this may not exist yet
constexpr std::uint32_t kSeed = 300;
}

void MemoryEngine::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    size_ = static_cast<std::int64_t>(kSeconds * sampleRate) + 256;
    data_.assign(2 * static_cast<std::size_t>(size_), 0.0f);
    powerK_ = 1.0 - std::exp(-1.0 / (0.2 * sampleRate));
    toLines_.prepare(sampleRate, 0.05);
    toOutput_.prepare(sampleRate, 0.05);
    playHead_ = recordHead_ = 0;
    reset();
}

void MemoryEngine::reset() noexcept {
    validFrom_ = playHead_ = recordHead_;
    for (auto& v : voices_) v.length = 0;
    for (auto& r : rewrite_) r.to = -1;
    untilNext_ = untilSeed_ = 0;
    replayPower_ = 0.0;
    random_.reseed(kSeed);
}

void MemoryEngine::restart() noexcept {
    const std::int64_t keep = validFrom_;
    reset();
    if (s_.hold) validFrom_ = keep;
}

void MemoryEngine::apply(const Settings& s, bool snap) noexcept {
    if (s.mode != s_.mode) untilNext_ = 0;
    s_ = s;
    const auto to = [snap](Smoother& m, double v) { snap ? m.snap(v) : m.setTarget(v); };
    to(toLines_, s.toLines);
    to(toOutput_, s.toOutput);
}

Stereo MemoryEngine::read(double at) const noexcept {
    const auto whole = static_cast<std::int64_t>(std::floor(at));
    const double t = at - static_cast<double>(whole);
    const auto frame = [this](std::int64_t i) { return static_cast<std::size_t>(2 * (((i % size_) + size_) % size_)); };
    const std::size_t b = frame(whole);
    if (t == 0.0) return {static_cast<double>(data_[b]), static_cast<double>(data_[b + 1])};
    const std::size_t a = frame(whole - 1), c = frame(whole + 1), d = frame(whole + 2);
    const auto mix = [&](std::size_t side) {
        return catmullRom(static_cast<double>(data_[a + side]), static_cast<double>(data_[b + side]), static_cast<double>(data_[c + side]), static_cast<double>(data_[d + side]), t);
    };
    return {mix(0), mix(1)};
}

bool MemoryEngine::launch(double secondsAgo, double lengthSamples, double fadeShare, double speed, int line, double gain) noexcept {
    const auto free = std::find_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.length == 0; });
    if (free == voices_.end() || std::abs(speed) < 0.01) return false;
    // While recording goes on, the oldest audio disappears during playback.
    const double newest = static_cast<double>(playHead_ - kNewest);
    const double first = static_cast<double>(oldest()) + (s_.hold ? 0.0 : lengthSamples);
    const double travel = std::min(std::abs(speed) * lengthSamples, newest - first);
    const double length = travel / std::abs(speed);
    if (length < 256.0) return false; // nothing remembered yet
    const double low = std::round(std::clamp(static_cast<double>(playHead_) - secondsAgo * sampleRate_, first, newest - travel));
    Voice v;
    v.at = speed > 0.0 ? low : low + std::floor(travel);
    v.step = speed;
    v.length = static_cast<int>(length);
    v.fade = std::max(1, static_cast<int>(fadeShare * length));
    v.line = line;
    v.gain = gain;
    *free = v;
    return true;
}

Stereo MemoryEngine::play(int i, double fill, std::array<Stereo, kNumLines>& lines) noexcept {
    if (!s_.hold) ++playHead_;
    rewrite_[static_cast<std::size_t>(i)].to = -1;
    const double toLines = toLines_.next(), toOutput = toOutput_.next();

    if (toLines > 0.0 || toOutput > 0.0) {
        if (--untilNext_ <= 0) {
            double seconds = s_.lengthSeconds, ago = s_.positionSeconds, fade = 0.05 / seconds;
            if (s_.mode == MemoryMode::Freeze) {
                seconds = 0.35;
                fade = 0.5;
                ago += 0.03 * random_.bipolar();
            } else if (s_.mode == MemoryMode::Scatter) {
                seconds *= 0.5 + random_.next();
                fade = 0.3;
                ago = random_.next() * static_cast<double>(playHead_ - oldest()) / sampleRate_;
            }
            fade = std::min(fade, s_.mode == MemoryMode::Freeze ? 0.5 : 0.3);
            const double samples = std::floor(seconds * sampleRate_);
            launch(ago, samples, fade, s_.speed, -1, 1.0);
            untilNext_ = std::max<std::int64_t>(256, static_cast<std::int64_t>(samples * (1.0 - fade)));
        }
    } else {
        untilNext_ = 0;
    }
    if (s_.propagation > 0.0 && s_.lines != 0) {
        if (--untilSeed_ <= 0) {
            constexpr double intervals[] = {0.0, 0.0, 12.0, -12.0, 7.0, -5.0};
            const double step = std::exp2(intervals[static_cast<std::size_t>(6.0 * random_.next())] / 12.0);
            auto pick = static_cast<int>(random_.next() * std::popcount(s_.lines));
            int line = 0;
            while (!(s_.lines & 1u << line) || pick-- > 0) ++line;
            launch(random_.next() * std::min(12.0, static_cast<double>(playHead_ - oldest()) / sampleRate_), (0.4 + 2.0 * random_.next()) * sampleRate_, 0.4, step, line, s_.propagation);
            untilSeed_ = static_cast<std::int64_t>(sampleRate_ * (0.6 + 6.0 * (1.0 - s_.propagation)) * (0.5 + random_.next()));
        }
    }

    Stereo out{};
    const double share = std::min(1.0, kFullRms * kFullRms / std::max(fill, 1e-12)), level = std::min(1.0, kFullRms / std::sqrt(std::max(replayPower_, 1e-12))), room = share * share * level;
    Stereo sum{};
    for (auto& v : voices_) {
        if (v.length == 0) continue;
        const int edge = std::min(v.age, v.length - v.age);
        // Neighbouring fragments are unrelated, so they crossfade at constant power.
        const double window = edge >= v.fade ? 1.0 : std::sin(0.5 * std::numbers::pi * edge / v.fade);
        const Stereo x = read(v.at);
        const double g = window * v.gain;
        sum.l += g * x.l;
        sum.r += g * x.r;
        if (v.line >= 0) {
            auto& target = lines[static_cast<std::size_t>(v.line)];
            target.l += g * room * x.l;
            target.r += g * room * x.r;
        } else {
            for (auto& target : lines) {
                target.l += g * room * toLines * x.l;
                target.r += g * room * toLines * x.r;
            }
            out.l += g * toOutput * x.l;
            out.r += g * toOutput * x.r;
            if (s_.hold && s_.regeneration > 0.0) {
                const auto a = static_cast<std::int64_t>(std::floor(v.at)), b = static_cast<std::int64_t>(std::floor(v.at + v.step));
                rewrite_[static_cast<std::size_t>(i)] = {std::min(a, b), std::max(a, b), 0.5 * s_.regeneration * window};
            }
        }
        v.at += v.step;
        if (++v.age >= v.length) v.length = 0;
    }
    replayPower_ += (0.5 * (sum.l * sum.l + sum.r * sum.r) - replayPower_) * powerK_;
    return out;
}

void MemoryEngine::record(int i, Stereo input, Stereo wet) noexcept {
    const auto put = [this](std::int64_t at, Stereo x, double amount) {
        const auto f = static_cast<std::size_t>(2 * (at % size_));
        data_[f] += static_cast<float>(amount * (x.l - static_cast<double>(data_[f])));
        data_[f + 1] += static_cast<float>(amount * (x.r - static_cast<double>(data_[f + 1])));
    };
    if (s_.hold) {
        const Rewrite& r = rewrite_[static_cast<std::size_t>(i)];
        for (std::int64_t at = std::max(r.from, validFrom_); at <= r.to && at < recordHead_; ++at) put(at, {SafetyCurve::apply(wet.l), SafetyCurve::apply(wet.r)}, r.amount);
        return;
    }
    Stereo x{};
    if (s_.source != MemorySource::Lines) x = input;
    if (s_.source != MemorySource::Input) x = {x.l + wet.l, x.r + wet.r};
    const auto f = static_cast<std::size_t>(2 * (recordHead_ % size_));
    data_[f] = static_cast<float>(SafetyCurve::apply(x.l));
    data_[f + 1] = static_cast<float>(SafetyCurve::apply(x.r));
    ++recordHead_;
}

std::vector<float> MemoryEngine::exportHeld() const {
    std::vector<float> out;
    if (!s_.hold) return out;
    const std::int64_t from = std::max(validFrom_, recordHead_ - size_ + 64);
    out.reserve(2 * static_cast<std::size_t>(recordHead_ - from));
    for (std::int64_t i = from; i < recordHead_; ++i) {
        const auto f = static_cast<std::size_t>(2 * (i % size_));
        out.push_back(data_[f]);
        out.push_back(data_[f + 1]);
    }
    return out;
}

void MemoryEngine::importHeld(const std::vector<float>& interleaved, double fromSampleRate) {
    reset();
    const std::size_t frames = interleaved.size() / 2;
    if (frames < 4 || !(fromSampleRate > 0.0)) return;
    const double step = fromSampleRate / sampleRate_;
    const auto count = std::min<std::int64_t>(size_ - 64, static_cast<std::int64_t>(static_cast<double>(frames) / step));
    const auto at = [&](std::int64_t k, std::size_t side) {
        const float v = interleaved[2 * static_cast<std::size_t>(std::clamp<std::int64_t>(k, 0, static_cast<std::int64_t>(frames) - 1)) + side];
        return std::isfinite(v) ? SafetyCurve::apply(static_cast<double>(v)) : 0.0;
    };
    for (std::int64_t i = 0; i < count; ++i) {
        const double p = static_cast<double>(i) * step;
        const auto k = static_cast<std::int64_t>(p);
        const auto f = static_cast<std::size_t>(2 * (recordHead_ % size_));
        for (std::size_t side = 0; side < 2; ++side) data_[f + side] = static_cast<float>(catmullRom(at(k - 1, side), at(k, side), at(k + 1, side), at(k + 2, side), p - static_cast<double>(k)));
        ++recordHead_;
    }
    playHead_ = recordHead_;
}

} // namespace feedarch
