#pragma once
#include <array>
#include <vector>

#include "feedarch/Parameters.h"
#include "feedarch/ReadHeads.h"

namespace feedarch {

// Orders are stored in presets. Add new entries at the end.
enum class MemorySource : int { Input, Lines, Both, Count };
enum class MemoryMode : int { Loop, Freeze, Scatter, Count };

// Remembers the last 60 seconds and plays them back into the lines, to the output, or both.
//
//   hold          stops recording and keeps what is there
//   Loop          repeats one fragment: position (seconds ago), length, speed (negative = reverse)
//   Freeze        stands still at one moment
//   Scatter       fragments from anywhere in the memory
//   regeneration  while held, the fragment being played slowly turns into what the lines play now
//
// The path memory -> lines -> memory is a feedback loop of its own. It cannot run away, because
// playback into the lines is held to the usual level and makes room: the fuller the lines are, the
// less it adds.
class MemoryEngine {
public:
    static constexpr double kSeconds = 60.0;
    static constexpr double kFullRms = 0.16; // lines filled to -16 dBFS get no more than they lose

    struct Settings {
        MemorySource source = MemorySource::Both;
        MemoryMode mode = MemoryMode::Loop;
        bool hold = false;
        double positionSeconds = 4.0, lengthSeconds = 2.0, speed = 1.0;
        double toLines = 0.0, toOutput = 0.0, regeneration = 0.0; // 0-1
        double propagation = 0.0; // 0-1: INFINITE replants fragments of the sound in single lines
        unsigned lines = 1;       // bit mask of the lines that are on
    };
    void prepare(double sampleRate); // allocates
    void reset() noexcept;           // forgets everything, without touching the memory
    void restart() noexcept;         // same, but keeps a held memory
    void apply(const Settings& s, bool snap) noexcept;

    // One sample of playback, i counted within the chunk. `fill` is the mean power in the lines.
    // Adds to the inputs of the lines and returns what goes to the output.
    Stereo play(int i, double fill, std::array<Stereo, kNumLines>& lines) noexcept;
    // Afterwards, for the same samples: what came in and what the lines gave out.
    void record(int i, Stereo input, Stereo wet) noexcept;

    // Held audio for "Save sound with project". Not while audio is running.
    std::vector<float> exportHeld() const;
    void importHeld(const std::vector<float>& interleaved, double fromSampleRate);

private:
    struct Voice {
        double at = 0.0, step = 0.0; // position in recorded samples
        int age = 0, length = 0, fade = 1;
        int line = -1; // -1: all lines and the output, otherwise only this line
        double gain = 1.0;
    };
    bool launch(double secondsAgo, double lengthSamples, double fadeShare, double speed, int line, double gain) noexcept;
    Stereo read(double at) const noexcept;
    std::int64_t oldest() const noexcept { return std::max(validFrom_, playHead_ - size_ + 64); }

    std::vector<float> data_;
    std::int64_t size_ = 1, playHead_ = 0, recordHead_ = 0, validFrom_ = 0; // in recorded samples
    Settings s_;
    Smoother toLines_, toOutput_;
    double replayPower_ = 0.0, powerK_ = 0.0;
    std::array<Voice, 12> voices_{};
    double sampleRate_ = 48000.0;
    std::int64_t untilNext_ = 0, untilSeed_ = 0;
    Random random_;
    struct Rewrite {
        std::int64_t from = 0, to = -1;
        double amount = 0.0;
    };
    std::array<Rewrite, kChunk> rewrite_{};
};

} // namespace feedarch
