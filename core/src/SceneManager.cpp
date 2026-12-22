#include "feedarch/SceneManager.h"

#include <string_view>
#include <utility>

namespace feedarch {

namespace {
using L = LineParam;
constexpr std::size_t index(Param p) noexcept { return static_cast<std::size_t>(p); }
bool isStepped(const ParameterInfo& i) noexcept { return std::string_view(i.unit) == "switch" || std::string_view(i.unit) == "choice" || std::string_view(i.unit) == "id"; }

// Settings that mean nothing while the first parameter is 0.
struct Module {
    L amount;
    std::array<L, 6> settings;
    std::size_t count;
};
constexpr Module kModules[] = {
    {L::Saturation, {L::SaturationType}, 1},
    {L::ModDepth, {L::ModRate}, 1},
    {L::Resonator, {L::ResonatorModel, L::ResonatorTune, L::ResonatorDecay}, 3},
    {L::Grain, {L::GrainSize, L::GrainDensity, L::GrainSpray, L::GrainReverse, L::GrainScatter}, 5},
    {L::Time, {L::TimeSpeed, L::TimeSegment}, 2},
    {L::Spectral, {L::SpectralSmear, L::SpectralShift, L::SpectralWarp}, 3},
    {L::Diffusion, {L::SpaceSize}, 1},
    {L::Movement, {L::MoveRate}, 1},
};

// Where one side has no use for its value, it takes the other side's.
void share(ParameterValues& a, ParameterValues& b, std::size_t amount, std::size_t setting) noexcept {
    if (a[amount] == 0.0f && b[amount] != 0.0f) a[setting] = b[setting];
    else if (b[amount] == 0.0f && a[amount] != 0.0f) b[setting] = a[setting];
}
} // namespace

bool belongsToScene(std::size_t i) noexcept {
    if (i >= kNumSoundParams) {
        for (const ControlParam p : {ControlParam::Seed, ControlParam::Timeline, ControlParam::TimelineLoop, ControlParam::SceneSelect, ControlParam::SceneTime, ControlParam::SceneMorph, ControlParam::SceneMorphTo})
            if (i == index(controlParam(p))) return false;
        return true;
    }
    if (i >= kNumGlobalParams) return true;
    return i >= index(Param::MasterFilterType) && i <= index(Param::Regeneration);
}

ParameterValues blendScenes(const ParameterValues& first, const ParameterValues& second, double t) noexcept {
    if (t <= 0.0) return first;
    if (t >= 1.0) return second;
    ParameterValues a = first, b = second;
    for (int line = 0; line < kNumLines; ++line) {
        const auto at = [line](L p) { return index(lineParam(line, p)); };
        const bool aOn = a[at(L::Enabled)] >= 0.5f, bOn = b[at(L::Enabled)] >= 0.5f;
        if (aOn != bOn) {
            ParameterValues& off = aOn ? b : a;
            const ParameterValues& on = aOn ? a : b;
            for (std::size_t k = 0; k < kNumLineParams; ++k) off[at(static_cast<L>(k))] = on[at(static_cast<L>(k))];
            off[at(L::OutputLevel)] = kParameterInfo[at(L::OutputLevel)].min;
            for (int other = 0; other < kNumLines; ++other)
                if (other != line) off[index(sendParam(other, line))] = off[index(sendParam(line, other))] = 0.0f;
        }
        for (const Module& m : kModules)
            for (std::size_t k = 0; k < m.count; ++k) share(a, b, at(m.amount), at(m.settings[k]));
    }
    for (const Param p : {Param::ReverbSize, Param::ReverbDecay, Param::ReverbDamping}) share(a, b, index(Param::Reverb), index(p));
    for (int s = 0; s < kNumSlots; ++s)
        for (const SlotParam p : {SlotParam::Source, SlotParam::Target}) share(a, b, index(slotParam(s, SlotParam::Amount)), index(slotParam(s, p)));

    ParameterValues out = first;
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (a[i] == b[i]) {
            out[i] = a[i];
            continue;
        }
        const auto& info = kParameterInfo[i];
        if (isStepped(info)) out[i] = t < 0.5 ? a[i] : b[i];
        else {
            const double x = toNormal(info, static_cast<double>(a[i])), y = toNormal(info, static_cast<double>(b[i]));
            out[i] = std::clamp(static_cast<float>(fromNormal(info, x + t * (y - x))), info.min, info.max);
        }
    }
    return out;
}

// ---- message thread -----------------------------------------------------------------------------

void SceneManager::store(int scene, const ParameterValues& values) noexcept {
    const auto s = static_cast<std::size_t>(scene);
    bank_.values[s] = values;
    bank_.filled[s] = true;
}
void SceneManager::copy(int from, int to) noexcept {
    bank_.values[static_cast<std::size_t>(to)] = bank_.values[static_cast<std::size_t>(from)];
    bank_.filled[static_cast<std::size_t>(to)] = bank_.filled[static_cast<std::size_t>(from)];
    names[static_cast<std::size_t>(to)] = names[static_cast<std::size_t>(from)];
}
void SceneManager::swap(int a, int b) noexcept {
    const auto x = static_cast<std::size_t>(a), y = static_cast<std::size_t>(b);
    std::swap(bank_.values[x], bank_.values[y]);
    std::swap(bank_.filled[x], bank_.filled[y]);
    std::swap(names[x], names[y]);
}
ParameterValues SceneManager::load(int scene, const ParameterValues& current) const noexcept {
    ParameterValues out = current;
    if (filled(scene))
        for (std::size_t i = 0; i < kNumParams; ++i)
            if (belongsToScene(i)) out[i] = bank_.values[static_cast<std::size_t>(scene)][i];
    return out;
}

// ---- audio thread -------------------------------------------------------------------------------

bool ScenePlayer::active(const ParameterValues& knobs) const noexcept {
    return knobs[index(controlParam(ControlParam::SceneSelect))] >= 0.5f || knobs[index(controlParam(ControlParam::SceneMorph))] > 0.0f || selected_ != 0 || !arrived_;
}

ParameterValues ScenePlayer::scene(int select, const ParameterValues& knobs) const noexcept {
    ParameterValues out = knobs;
    if (select > 0 && bank_.filled[static_cast<std::size_t>(select - 1)])
        for (std::size_t i = 0; i < kNumParams; ++i)
            if (belongsToScene(i)) out[i] = bank_.values[static_cast<std::size_t>(select - 1)][i];
    return out;
}

const ParameterValues& ScenePlayer::step(const ParameterValues& knobs) noexcept {
    const auto knob = [&](ControlParam p) { return static_cast<double>(knobs[index(controlParam(p))]); };
    const int select = static_cast<int>(std::lround(knob(ControlParam::SceneSelect)));
    if (snapNext_) {
        snapNext_ = false;
        selected_ = select;
        position_ = 1.0;
        arrived_ = changed_ = true;
    } else if (select != selected_) {
        // From what sounds now, even in the middle of another glide.
        from_ = selected_ == 0 && arrived_ ? knobs : glided_;
        selected_ = select;
        position_ = 0.0;
        arrived_ = false;
    }
    // Nothing moves and nobody touched anything: keep the result.
    if (arrived_ && !changed_ && knobs == lastKnobs_) return result_;
    lastKnobs_ = knobs;
    changed_ = false;

    if (!arrived_) {
        position_ += stepSeconds_ / knob(ControlParam::SceneTime);
        if (position_ >= 1.0) {
            arrived_ = true;
            changed_ = true; // one more step, exactly on the target
        }
    }
    glided_ = scene(selected_, knobs);
    if (!arrived_) {
        // The player's own controls must not lag behind a glide.
        for (std::size_t i = 0; i < kNumParams; ++i)
            if (!belongsToScene(i)) from_[i] = knobs[i];
        glided_ = blendScenes(from_, glided_, position_ * position_ * (3.0 - 2.0 * position_));
    }
    const double morph = 0.01 * knob(ControlParam::SceneMorph);
    result_ = morph > 0.0 ? blendScenes(glided_, scene(1 + static_cast<int>(std::lround(knob(ControlParam::SceneMorphTo))), knobs), morph) : glided_;
    return result_;
}

} // namespace feedarch
