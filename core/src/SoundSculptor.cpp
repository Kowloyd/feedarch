#include "feedarch/SoundSculptor.h"

#include <numbers>

namespace feedarch {

namespace {
double value(const ParameterValues& v, ControlParam p) noexcept { return static_cast<double>(v[static_cast<std::size_t>(controlParam(p))]); }

double shaped(CurveShape shape, double tension, double u) noexcept {
    if (shape == CurveShape::Hold) return u >= 1.0 ? 1.0 : 0.0;
    if (std::abs(tension) > 1e-3) {
        const double k = 6.0 * tension;
        u = (1.0 - std::exp(-k * u)) / (1.0 - std::exp(-k));
    }
    return shape == CurveShape::Smooth ? u * u * (3.0 - 2.0 * u) : u;
}
} // namespace

void SoundSculptor::restart(const ControlTime&, std::uint32_t seed) noexcept {
    // Slightly different starts lead to completely different paths.
    state_ = {1.0 + hashed(seed, 0x53430000u, 0), 1.0 + hashed(seed, 0x53430000u, 1), 20.0 + 5.0 * hashed(seed, 0x53430000u, 2)};
    axis_.fill(0.0);
    energy_ = chaos_ = 0.0;
}

void SoundSculptor::step(const ParameterValues& base, const ControlTime& t) noexcept {
    const double seconds = value(base, ControlParam::SculptorTime), intensity = 0.01 * value(base, ControlParam::SculptorIntensity);
    const double u = std::clamp(t.seconds / seconds, 0.0, 1.0), rise = u * u * (3.0 - 2.0 * u);
    energy_ = chaos_ = 0.0;
    switch (static_cast<SculptorMode>(std::lround(value(base, ControlParam::SculptorMode)))) {
        case SculptorMode::Growth: energy_ = intensity * rise; break;
        case SculptorMode::Decay: energy_ = -intensity * rise; break;
        case SculptorMode::Oscillation: energy_ = intensity * std::sin(2.0 * std::numbers::pi * t.seconds / seconds); break;
        case SculptorMode::Chaotic: chaos_ = intensity; break;
        case SculptorMode::Off:
        case SculptorMode::Count: return;
    }
    if (chaos_ > 0.0) {
        // Lorenz system. One orbit takes about 0.75 units; let `seconds` hold about ten of them.
        double left = 7.5 * t.step / seconds;
        while (left > 0.0) {
            const double h = std::min(left, 0.005);
            auto& [x, y, z] = state_;
            const double dx = 10.0 * (y - x), dy = x * (28.0 - z) - y, dz = x * y - 8.0 / 3.0 * z;
            x += h * dx;
            y += h * dy;
            z += h * dz;
            left -= h;
        }
        axis_ = {std::clamp(state_[0] / 20.0, -1.0, 1.0), std::clamp(state_[1] / 27.0, -1.0, 1.0), std::clamp((state_[2] - 25.0) / 23.0, -1.0, 1.0)};
    }
}

bool TimelineTracks::build(std::span<const TimelineStage> stages, double songPosition) {
    *this = {};
    if (stages.size() > kMaxStages) return false;
    TimelineTracks made;
    made.startsAt = songPosition;
    for (const auto& stage : stages) {
        if (!(stage.seconds > 0.0)) return false;
        const double start = made.length, end = start + stage.seconds;
        for (const auto& target : stage.targets) {
            const auto index = static_cast<std::size_t>(target.param);
            if (index >= kNumSoundParams || !std::isfinite(target.value)) return false;
            std::size_t k = 0;
            while (k < made.count && made.tracks[k].param != index) ++k;
            if (k == made.count) {
                if (made.count == kMaxTracks) return false;
                made.tracks[made.count++].param = index;
            }
            const auto& info = kParameterInfo[index];
            Track& t = made.tracks[k];
            if (t.count > 0 && t.segments[t.count - 1].start == start) return false; // twice in one stage
            t.segments[t.count++] = {start, end, toNormal(info, static_cast<double>(std::clamp(target.value, info.min, info.max))), std::clamp(stage.tension, -1.0, 1.0), stage.shape};
        }
        made.length = end;
    }
    *this = made;
    return true;
}

double TimelineTracks::evaluate(const Track& t, double seconds, double base) noexcept {
    double from = base;
    for (std::size_t i = 0; i < t.count; ++i) {
        const Segment& s = t.segments[i];
        if (seconds < s.start) break;
        if (seconds < s.end) return from + (s.value - from) * shaped(s.shape, s.tension, (seconds - s.start) / (s.end - s.start));
        from = s.value;
    }
    return from;
}

} // namespace feedarch
