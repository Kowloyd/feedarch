#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace feedarch {

inline constexpr int kNumLines = 8;

// Parameters of the whole plugin. The line parameters follow them in the same index space.
enum class Param : std::size_t { InputLevel, OutputLevel, Mix, Oversampling, FirstLine };

// Parameters that each of the eight lines has.
enum class LineParam : std::size_t {
    Enabled, InputLevel, Delay, Feedback, Pitch, FinePitch, FilterFreq, Resonance, Saturation,
    ModDepth, ModRate, Width, Pan, Mix, OutputLevel, Mute, Solo, Freeze,
    FilterType, SaturationType, Resonator, ResonatorModel, ResonatorTune, ResonatorDecay, Count
};

inline constexpr std::size_t kNumLineParams = static_cast<std::size_t>(LineParam::Count);
inline constexpr std::size_t kNumGlobalParams = static_cast<std::size_t>(Param::FirstLine);
inline constexpr std::size_t kNumSends = kNumLines * (kNumLines - 1);
inline constexpr std::size_t kNumParams = kNumGlobalParams + kNumLines * kNumLineParams + kNumSends;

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

struct ParameterInfo {
    std::uint32_t id;  // Permanent: used by presets and host automation. Never reuse.
    int line;          // 0 = whole plugin, 1-8 = feedback line
    const char* name;  // Permanent: see parameterKey().
    const char* unit;  // "switch" = off below 0.5, on from 0.5; "choice" = whole numbers
    float min, max, def;
};

namespace detail {
constexpr std::array<ParameterInfo, kNumParams> makeParameterInfo() {
    std::array<ParameterInfo, kNumParams> a{};
    a[0] = {0x0001, 0, "input.level", "dB", -60.0f, 12.0f, 0.0f};
    a[1] = {0x0002, 0, "output.level", "dB", -60.0f, 12.0f, 0.0f};
    a[2] = {0x0003, 0, "output.mix", "%", 0.0f, 100.0f, 50.0f};
    a[3] = {0x0004, 0, "oversampling", "choice", 0, 3, 2}; // for distortion: off, 2x, 4x, 8x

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
    }
    // Key "line2.from5": what line 2 receives from line 5. Negative values invert the polarity.
    constexpr const char* from[kNumLines] = {"from1", "from2", "from3", "from4", "from5", "from6", "from7", "from8"};
    for (int to = 1; to <= kNumLines; ++to)
        for (int f = 1; f <= kNumLines; ++f)
            if (to != f) a[i++] = {(static_cast<std::uint32_t>(to) << 8) + 0x40 + static_cast<std::uint32_t>(f), to, from[f - 1], "%", -120, 120, 0};
    return a;
}
} // namespace detail

inline constexpr std::array<ParameterInfo, kNumParams> kParameterInfo = detail::makeParameterInfo();

// Text key for presets, such as "line3.delay". Allocates: not for the audio thread.
inline std::string parameterKey(const ParameterInfo& i) {
    return i.line == 0 ? std::string(i.name) : "line" + std::to_string(i.line) + "." + i.name;
}

// Any thread may write, the audio thread reads. Each value is independent; applying a whole
// preset atomically needs the snapshot mailbox planned for Phase 7.
class ParameterStore {
public:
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
};

} // namespace feedarch
