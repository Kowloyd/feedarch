#pragma once
#include <span>
#include <vector>

#include "feedarch/ControlMath.h"

namespace feedarch {

// Order is stored in presets. Add new modes at the end.
enum class SculptorMode : int { Off, Growth, Decay, Oscillation, Chaotic, Count };

// Large-scale shape of the development: how much energy the sound should have, and for the
// chaotic mode three values that never repeat but never leave their bounds.
class SoundSculptor {
public:
    void restart(const ControlTime& t, std::uint32_t seed) noexcept;
    void step(const ParameterValues& base, const ControlTime& t) noexcept;
    double energy() const noexcept { return energy_; } // -1 to 1
    double chaos() const noexcept { return chaos_; }   // 0-1, how strongly chaotic() applies
    double chaotic(std::size_t axis) const noexcept { return axis_[axis]; } // -1 to 1

private:
    double energy_ = 0.0, chaos_ = 0.0;
    std::array<double, 3> state_{1.0, 1.0, 20.0}, axis_{};
};

// ---- timeline ---------------------------------------------------------------------------------

enum class CurveShape : int { Linear, Smooth, Hold };

// One stage of the development. During the stage every listed parameter moves from where it was
// to the value given here and stays there until a later stage moves it again.
struct TimelineTarget {
    Param param;
    float value;
};
struct TimelineStage {
    double seconds = 60.0;
    CurveShape shape = CurveShape::Smooth;
    double tension = 0.0; // -1 slow start, 1 fast start
    std::vector<TimelineTarget> targets;
};

// The timeline in the form the audio thread reads: one track per parameter, no pointers.
struct TimelineTracks {
    static constexpr std::size_t kMaxTracks = 64, kMaxStages = 16;
    struct Segment {
        double start = 0.0, end = 0.0, value = 0.0, tension = 0.0; // value on the 0-1 scale
        CurveShape shape = CurveShape::Linear;
    };
    struct Track {
        std::size_t param = 0, count = 0;
        std::array<Segment, kMaxStages> segments{};
    };
    std::size_t count = 0;
    double length = 0.0, startsAt = 0.0; // startsAt: song position of 0:00
    std::array<Track, kMaxTracks> tracks{};

    // Returns false and leaves the tracks empty if there are too many stages or parameters, or a
    // stage names something that is not a sound parameter. Not for the audio thread.
    bool build(std::span<const TimelineStage> stages, double songPosition = 0.0);

    // Position of a track at a time, on the 0-1 scale; `base` is where it starts.
    static double evaluate(const Track& t, double seconds, double base) noexcept;
};

} // namespace feedarch
