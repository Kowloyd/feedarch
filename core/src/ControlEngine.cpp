#include "feedarch/ControlEngine.h"

namespace feedarch {

namespace {
double value(const ParameterValues& v, ControlParam p) noexcept { return static_cast<double>(v[static_cast<std::size_t>(controlParam(p))]); }
} // namespace

void ControlEngine::prepare(double sampleRate) noexcept {
    stepSamples_ = sampleRate > 120000.0 ? 256 : (sampleRate > 60000.0 ? 128 : 64);
    stepSeconds_ = stepSamples_ / sampleRate;
}

bool ControlEngine::active(const ParameterValues& base) noexcept {
    return value(base, ControlParam::Timeline) >= 0.5 || EvolutionEngine::active(base) || ModulationEngine::active(base);
}

void ControlEngine::setProgram(const ControlProgram& p) noexcept {
    evolution_.setRanges(p.ranges);
    timeline_ = p.timeline;
}

void ControlEngine::restart(const ParameterValues& base, const Transport& t) noexcept {
    start_ = t.playing ? t.seconds : 0.0;
    startBeats_ = t.playing ? t.beats : 0.0;
    bpm_ = t.bpm;
    steps_ = 0;
    const ControlTime now{start_, stepSeconds_, startBeats_, bpm_};
    modulation_.restart(base, now);
    evolution_.restart(base, now);
    sculptor_.restart(now, static_cast<std::uint32_t>(std::lround(value(base, ControlParam::Seed))));
}

void ControlEngine::step(const ParameterValues& base, double inputPeak, double outputPeak, ParameterValues& out) noexcept {
    const ControlTime now{seconds(), stepSeconds_, startBeats_, bpm_};
    ++steps_;
    out = base;
    moved_.fill(false);
    // Converts a parameter to the 0-1 scale when it is first touched.
    const auto normal = [&](std::size_t i) {
        if (!moved_[i]) {
            moved_[i] = true;
            normal_[i] = toNormal(kParameterInfo[i], static_cast<double>(base[i]));
        }
        return normal_[i];
    };
    if (value(base, ControlParam::Timeline) >= 0.5 && timeline_.count > 0) {
        double at = now.seconds - timeline_.startsAt;
        if (at > timeline_.length && value(base, ControlParam::TimelineLoop) >= 0.5) at = std::fmod(at, timeline_.length);
        for (std::size_t k = 0; k < timeline_.count; ++k) {
            const auto& track = timeline_.tracks[k];
            normal_[track.param] = TimelineTracks::evaluate(track, at, normal(track.param));
        }
    }
    if (EvolutionEngine::active(base)) {
        sculptor_.step(base, now);
        evolution_.step(base, now, sculptor_);
        evolution_.apply(normal, [&](std::size_t i, double v) { normal_[i] = v; });
    }
    modulation_.step(base, now, inputPeak, outputPeak);
    // Full amount moves a parameter by half its range each way.
    modulation_.contribute(base, [&](std::size_t i, double v) { normal_[i] = normal(i) + 0.5 * v; });
    for (std::size_t i = 0; i < kNumSoundParams; ++i)
        if (moved_[i]) out[i] = static_cast<float>(fromNormal(kParameterInfo[i], normal_[i]));
}

} // namespace feedarch
