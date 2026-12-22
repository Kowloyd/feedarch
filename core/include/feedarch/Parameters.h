#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace feedarch {

inline constexpr int kNumLines = 8;

// Parameters of the whole plugin. The line parameters follow them in the same index space.
enum class Param : std::size_t { InputLevel, OutputLevel, Mix, Oversampling,
    MasterFilterType, MasterFilter, MasterResonance, MasterSaturation, MasterCompressor, MasterWidth,
    MasterMovement, MasterMoveRate, Reverb, ReverbSize, ReverbDecay, ReverbDamping, Regeneration,
    Infinite, InfiniteRelease, InfiniteInput, InfiniteFreeze, Propagation,
    MemorySource, MemoryHold, MemoryMode, MemoryPosition, MemoryLength, MemorySpeed, MemoryToLines, MemoryToOutput,
    MemoryRegeneration, FirstLine };

// Parameters that each of the eight lines has.
enum class LineParam : std::size_t {
    Enabled, InputLevel, Delay, Feedback, Pitch, FinePitch, FilterFreq, Resonance, Saturation,
    ModDepth, ModRate, Width, Pan, Mix, OutputLevel, Mute, Solo, Freeze,
    FilterType, SaturationType, Resonator, ResonatorModel, ResonatorTune, ResonatorDecay,
    Grain, GrainSize, GrainDensity, GrainSpray, GrainReverse, GrainScatter, Time, TimeSpeed, TimeSegment,
    Spectral, SpectralSmear, SpectralShift, SpectralWarp, SpectralFreeze,
    Diffusion, SpaceSize, Swirl, Distance, Movement, MoveRate, Count
};

inline constexpr std::size_t kNumLineParams = static_cast<std::size_t>(LineParam::Count);
inline constexpr std::size_t kNumGlobalParams = static_cast<std::size_t>(Param::FirstLine);
inline constexpr std::size_t kNumSends = kNumLines * (kNumLines - 1);
// Everything that shapes sound. The parameters behind these control movement and cannot
// themselves be modulated or evolved.
inline constexpr std::size_t kNumSoundParams = kNumGlobalParams + kNumLines * kNumLineParams + kNumSends;

enum class ControlParam : std::size_t {
    Seed, Evolution, EvolutionSpeed, Complexity, Randomness, MutationDepth, Stability, Growth, Decay, EvolutionAmount,
    SculptorMode, SculptorTime, SculptorIntensity, Timeline, TimelineLoop,
    SceneSelect, SceneTime, SceneMorph, SceneMorphTo, Count
};
enum class LfoParam : std::size_t { Shape, Rate, Sync, Division, Count };
enum class FollowerParam : std::size_t { Source, Attack, Release, Gain, Count };
enum class SlotParam : std::size_t { Source, Target, Amount, Count };
inline constexpr int kNumLfos = 4, kNumFollowers = 2, kNumSlots = 16;

namespace detail {
template <typename E> constexpr std::size_t count() noexcept { return static_cast<std::size_t>(E::Count); }
inline constexpr std::size_t kLfoStart = kNumSoundParams + count<ControlParam>();
inline constexpr std::size_t kFollowerStart = kLfoStart + kNumLfos * count<LfoParam>();
inline constexpr std::size_t kSlotStart = kFollowerStart + kNumFollowers * count<FollowerParam>();
template <typename E> constexpr auto numbered(std::size_t start, int i, E p) noexcept {
    return start + static_cast<std::size_t>(i) * count<E>() + static_cast<std::size_t>(p);
}
} // namespace detail
inline constexpr std::size_t kNumParams = detail::kSlotStart + kNumSlots * detail::count<SlotParam>();

// `line` counts from 0.
constexpr Param lineParam(int line, LineParam p) noexcept {
    return static_cast<Param>(kNumGlobalParams + static_cast<std::size_t>(line) * kNumLineParams + static_cast<std::size_t>(p));
}

// Matrix connection between two lines, counted from 0. A line's connection to itself is its
// Feedback control (negative values invert the polarity there too), so all 64 connections are covered without a duplicate.
constexpr Param sendParam(int from, int to) noexcept {
    if (from == to) return lineParam(from, LineParam::Feedback);
    const int column = from < to ? from : from - 1;
    return static_cast<Param>(kNumGlobalParams + kNumLines * kNumLineParams + static_cast<std::size_t>(to * (kNumLines - 1) + column));
}

constexpr Param controlParam(ControlParam p) noexcept { return static_cast<Param>(kNumSoundParams + static_cast<std::size_t>(p)); }
constexpr Param lfoParam(int i, LfoParam p) noexcept { return static_cast<Param>(detail::numbered(detail::kLfoStart, i, p)); }
constexpr Param followerParam(int i, FollowerParam p) noexcept { return static_cast<Param>(detail::numbered(detail::kFollowerStart, i, p)); }
constexpr Param slotParam(int i, SlotParam p) noexcept { return static_cast<Param>(detail::numbered(detail::kSlotStart, i, p)); }

struct ParameterInfo {
    std::uint32_t id;  // Permanent: used by presets and host automation. Never reuse.
    int line;          // 0 = whole plugin, 1-8 = feedback line
    const char* name;  // Permanent: see parameterKey().
    const char* unit;  // "switch" = off below 0.5, on from 0.5; "choice" = whole numbers
    float min, max, def;
    int number = 0;    // replaces the # in the name
};

namespace detail {
constexpr std::array<ParameterInfo, kNumParams> makeParameterInfo() {
    std::array<ParameterInfo, kNumParams> a{};
    a[0] = {0x0001, 0, "input.level", "dB", -60.0f, 12.0f, 0.0f};
    a[1] = {0x0002, 0, "output.level", "dB", -60.0f, 12.0f, 0.0f};
    a[2] = {0x0003, 0, "output.mix", "%", 0.0f, 100.0f, 50.0f};
    a[3] = {0x0004, 0, "oversampling", "choice", 0, 3, 2}; // for distortion: off, 2x, 4x, 8x
    a[4] = {0x0010, 0, "master.filter.type", "choice", 0, 5, 0}; // see FilterType
    a[5] = {0x0011, 0, "master.filter", "Hz", 20, 20000, 20000};
    a[6] = {0x0012, 0, "master.resonance", "%", 0, 100, 0};
    a[7] = {0x0013, 0, "master.saturation", "%", 0, 100, 0};
    a[8] = {0x0014, 0, "master.compressor", "%", 0, 100, 0};
    a[9] = {0x0015, 0, "master.width", "%", 0, 200, 100};
    a[10] = {0x0016, 0, "master.movement", "%", 0, 100, 0};
    a[11] = {0x0017, 0, "master.movement.rate", "Hz", 0.01f, 10, 0.1f};
    a[12] = {0x0018, 0, "reverb", "%", 0, 100, 0};
    a[13] = {0x0019, 0, "reverb.size", "%", 30, 200, 100};
    a[14] = {0x001A, 0, "reverb.decay", "s", 0.2f, 60, 3};
    a[15] = {0x001B, 0, "reverb.damping", "Hz", 500, 20000, 7000};
    a[16] = {0x001C, 0, "regeneration", "%", 0, 100, 0}; // makes up for what the loops lose
    a[17] = {0x001D, 0, "infinite", "switch", 0, 1, 0};
    a[18] = {0x001E, 0, "infinite.release", "s", 0.05f, 60, 3};
    a[19] = {0x001F, 0, "infinite.input", "%", 0, 100, 0}; // new input let in while INFINITE is on
    a[20] = {0x0020, 0, "infinite.freeze", "switch", 0, 1, 0}; // freezes all lines
    a[21] = {0x0021, 0, "infinite.propagation", "%", 0, 100, 0};
    a[22] = {0x0022, 0, "memory.source", "choice", 0, 2, 2}; // see MemorySource
    a[23] = {0x0023, 0, "memory.hold", "switch", 0, 1, 0};
    a[24] = {0x0024, 0, "memory.mode", "choice", 0, 2, 0}; // see MemoryMode
    a[25] = {0x0025, 0, "memory.position", "s", 0.05f, 59, 4}; // seconds ago
    a[26] = {0x0026, 0, "memory.length", "s", 0.05f, 20, 2};
    a[27] = {0x0027, 0, "memory.speed", "%", -200, 200, 100};
    a[28] = {0x0028, 0, "memory.to.lines", "%", 0, 100, 0};
    a[29] = {0x0029, 0, "memory.to.output", "%", 0, 100, 0};
    a[30] = {0x002A, 0, "memory.regeneration", "%", 0, 100, 0};

    // Starting points that already differ in time, colour and position. The full identities
    // (resonator, spectral, granular ...) need the modules of Phase 4.
    struct Start { float delay, feedback, filter, pan; };
    constexpr Start start[kNumLines] = {{400, 60, 20000, 0},  {533, 50, 9000, -40}, {11, 85, 12000, 30}, {810, 55, 5000, 60},
                                        {187, 45, 14000, -70}, {1250, 60, 3500, 20}, {271, 50, 8000, 80}, {67, 70, 2500, -20}};
    std::size_t i = kNumGlobalParams;
    for (int line = 1; line <= kNumLines; ++line) {
        const Start s = start[line - 1];
        const auto base = static_cast<std::uint32_t>(line) << 8;
        const auto add = [&](std::uint32_t id, const char* name, const char* unit, float lo, float hi, float def) {
            a[i++] = {base + id, line, name, unit, lo, hi, def};
        };
        // Same order as LineParam.
        add(0x04, "enabled", "switch", 0, 1, line == 1 ? 1.0f : 0.0f);
        add(0x05, "input", "dB", -60, 12, 0);
        add(0x01, "delay", "ms", 1, 5000, s.delay);
        add(0x02, "feedback", "%", -120, 120, s.feedback);
        add(0x06, "pitch", "semitones", -24, 24, 0);
        add(0x07, "fine", "cents", -100, 100, 0);
        add(0x03, "filter", "Hz", 20, 20000, s.filter);
        add(0x08, "resonance", "%", 0, 100, 0);
        add(0x09, "saturation", "%", 0, 100, 0);
        add(0x0A, "mod.depth", "%", 0, 100, 0);
        add(0x0B, "mod.rate", "Hz", 0.01f, 20, 0.3f);
        add(0x0C, "width", "%", 0, 200, 100);
        add(0x0D, "pan", "%", -100, 100, s.pan);
        add(0x0E, "mix", "%", 0, 100, 100);
        add(0x0F, "output", "dB", -60, 12, 0);
        add(0x10, "mute", "switch", 0, 1, 0);
        add(0x11, "solo", "switch", 0, 1, 0);
        add(0x12, "freeze", "switch", 0, 1, 0);
        add(0x13, "filter.type", "choice", 0, 5, 0);     // see FilterType
        add(0x14, "saturation.type", "choice", 0, 5, 0); // see SaturationType
        add(0x15, "resonator", "%", 0, 100, 0);
        add(0x16, "resonator.model", "choice", 0, 3, 0); // see ResonatorModel
        add(0x17, "resonator.tune", "Hz", 30, 4000, 220);
        add(0x18, "resonator.decay", "s", 0.05f, 30, 2);
        add(0x19, "grain", "%", 0, 100, 0);
        add(0x1A, "grain.size", "ms", 10, 500, 90);
        add(0x1B, "grain.density", "per s", 1, 100, 20);
        add(0x1C, "grain.spray", "ms", 0, 1000, 100);
        add(0x1D, "grain.reverse", "%", 0, 100, 0);
        add(0x1E, "grain.scatter", "semitones", 0, 12, 0);
        add(0x1F, "time", "%", 0, 100, 0);
        add(0x20, "time.speed", "%", -100, 100, 50); // 100 = normal, 0 = stand still, -100 = backwards
        add(0x21, "time.segment", "ms", 40, 1000, 200);
        add(0x22, "spectral", "%", 0, 100, 0);
        add(0x23, "spectral.smear", "%", 0, 100, 0);
        add(0x24, "spectral.shift", "Hz", -2000, 2000, 0);
        add(0x25, "spectral.warp", "%", -100, 100, 0);
        add(0x26, "spectral.freeze", "switch", 0, 1, 0);
        add(0x27, "space.diffusion", "%", 0, 100, 0);
        add(0x28, "space.size", "%", 10, 200, 100);
        add(0x29, "space.swirl", "%", -100, 100, 0);
        add(0x2A, "space.distance", "%", 0, 100, 0);
        add(0x2B, "space.movement", "%", 0, 100, 0);
        add(0x2C, "space.movement.rate", "Hz", 0.01f, 10, 0.2f);
    }
    // Key "line2.from5": what line 2 receives from line 5. Negative values invert the polarity.
    constexpr const char* from[kNumLines] = {"from1", "from2", "from3", "from4", "from5", "from6", "from7", "from8"};
    for (int to = 1; to <= kNumLines; ++to)
        for (int f = 1; f <= kNumLines; ++f)
            if (to != f) a[i++] = {(static_cast<std::uint32_t>(to) << 8) + 0x40 + static_cast<std::uint32_t>(f), to, from[f - 1], "%", -120, 120, 0};

    const auto add = [&](std::uint32_t id, const char* name, const char* unit, float lo, float hi, float def, int number = 0) {
        a[i++] = {id, 0, name, unit, lo, hi, def, number};
    };
    // Same order as ControlParam.
    add(0x40, "seed", "choice", 0, 9999, 1);
    add(0x41, "evolution", "switch", 0, 1, 0); // off = manual, on = autonomous
    add(0x42, "evolution.speed", "%", 0, 100, 40);
    add(0x43, "evolution.complexity", "%", 0, 100, 50);
    add(0x44, "evolution.randomness", "%", 0, 100, 60);
    add(0x45, "evolution.depth", "%", 0, 100, 50);
    add(0x46, "evolution.stability", "%", 0, 100, 20);
    add(0x47, "evolution.growth", "%", 0, 100, 0);
    add(0x48, "evolution.decay", "%", 0, 100, 0);
    add(0x49, "evolution.amount", "%", 0, 100, 100);
    add(0x4A, "sculptor.mode", "choice", 0, 4, 0); // see SculptorMode
    add(0x4B, "sculptor.time", "s", 1, 600, 60);
    add(0x4C, "sculptor.intensity", "%", 0, 100, 70);
    add(0x4D, "timeline", "switch", 0, 1, 0);
    add(0x4E, "timeline.loop", "switch", 0, 1, 0);
    add(0x4F, "scene.select", "choice", 0, 4, 0); // off, A, B, C, D
    add(0x50, "scene.time", "s", 0.02f, 60, 2);
    add(0x51, "scene.morph", "%", 0, 100, 0);
    add(0x52, "scene.morph.to", "choice", 0, 3, 1); // A, B, C, D
    for (int n = 1; n <= kNumLfos; ++n) {
        const auto base = 0x58u + 8u * static_cast<std::uint32_t>(n);
        add(base + 0, "lfo#.shape", "choice", 0, 5, 0, n); // see LfoShape
        add(base + 1, "lfo#.rate", "Hz", 0.005f, 30, 0.5f, n);
        add(base + 2, "lfo#.sync", "switch", 0, 1, 0, n);
        add(base + 3, "lfo#.division", "choice", 0, 9, 4, n); // see kDivisionBeats
    }
    for (int n = 1; n <= kNumFollowers; ++n) {
        const auto base = 0x8Cu + 4u * static_cast<std::uint32_t>(n);
        add(base + 0, "follower#.source", "choice", 0, 1, static_cast<float>(n - 1), n); // 0 input, 1 output
        add(base + 1, "follower#.attack", "ms", 1, 1000, 10, n);
        add(base + 2, "follower#.release", "ms", 5, 5000, 300, n);
        add(base + 3, "follower#.gain", "dB", -24, 36, 6, n);
    }
    for (int n = 1; n <= kNumSlots; ++n) {
        const auto base = 0x9Cu + 4u * static_cast<std::uint32_t>(n);
        add(base + 0, "mod#.source", "choice", 0, 6, 0, n); // see ModSource
        add(base + 1, "mod#.target", "id", 0, 4095, 0, n);  // ParameterInfo::id of a sound parameter
        add(base + 2, "mod#.amount", "%", -100, 100, 0, n);
    }
    return a;
}
} // namespace detail

inline constexpr std::array<ParameterInfo, kNumParams> kParameterInfo = detail::makeParameterInfo();

// Text key for presets, such as "line3.delay". Allocates: not for the audio thread.
inline std::string parameterKey(const ParameterInfo& i) {
    if (i.number > 0) {
        std::string s = i.name;
        s.replace(s.find('#'), 1, std::to_string(i.number));
        return s;
    }
    return i.line == 0 ? std::string(i.name) : "line" + std::to_string(i.line) + "." + i.name;
}

using ParameterValues = std::array<float, kNumParams>;

inline ParameterValues defaultValues() noexcept {
    ParameterValues v{};
    for (std::size_t i = 0; i < kNumParams; ++i) v[i] = kParameterInfo[i].def;
    return v;
}

// Any thread may write single values. Whole configurations (presets, Randomize, scenes) are
// written by one thread at a time with setAll(); the audio thread never sees half of one.
class ParameterStore {
public:
    void setAll(const ParameterValues& v) noexcept {
        version_.fetch_add(1, std::memory_order_acq_rel); // odd: being written
        for (std::size_t i = 0; i < kNumParams; ++i)
            if (std::isfinite(v[i])) values_[i].store(std::min(std::max(v[i], kParameterInfo[i].min), kParameterInfo[i].max), std::memory_order_release);
        version_.fetch_add(1, std::memory_order_release);
    }
    // Copies everything. Returns false, with `out` unchanged, if a configuration is just being
    // written; the audio thread then simply goes on with what it has.
    bool readAll(ParameterValues& out) const noexcept {
        const unsigned before = version_.load(std::memory_order_acquire);
        if (before % 2 != 0) return false;
        ParameterValues copy;
        for (std::size_t i = 0; i < kNumParams; ++i) copy[i] = values_[i].load(std::memory_order_acquire);
        if (version_.load(std::memory_order_relaxed) != before) return false;
        out = copy;
        return true;
    }
    ParameterStore() noexcept {
        for (std::size_t i = 0; i < kNumParams; ++i) values_[i].store(kParameterInfo[i].def);
    }
    // Clamps to the parameter's range. Returns false, changing nothing, for NaN or infinity.
    bool set(Param p, float v) noexcept {
        if (!std::isfinite(v)) return false;
        const auto i = static_cast<std::size_t>(p);
        const auto& info = kParameterInfo[i];
        values_[i].store(v < info.min ? info.min : (v > info.max ? info.max : v), std::memory_order_relaxed);
        return true;
    }
    bool set(int line, LineParam p, float v) noexcept { return set(lineParam(line, p), v); }
    float get(Param p) const noexcept { return values_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed); }
    float get(int line, LineParam p) const noexcept { return get(lineParam(line, p)); }

private:
    static_assert(std::atomic<float>::is_always_lock_free);
    std::array<std::atomic<float>, kNumParams> values_;
    std::atomic<unsigned> version_{0};
};

} // namespace feedarch
