#pragma once
#include <string>

#include "feedarch/ControlMath.h"

namespace feedarch {

inline constexpr int kNumScenes = 4;

// Does a scene own this parameter? Levels and mix of the whole plugin, quality, INFINITE, memory,
// the seed, the timeline and the scene controls belong to the player and stay as they are.
bool belongsToScene(std::size_t index) noexcept;

// Something between two complete configurations, t = 0 to 1.
//
// Better than moving every value halfway: a line that is on in only one of them fades in or out
// with its own settings, and a module that is off in one of them takes its settings from the other,
// so that nothing passes through values that neither scene has.
ParameterValues blendScenes(const ParameterValues& a, const ParameterValues& b, double t) noexcept;

// The four scenes as the audio thread gets them. An empty scene stands for the knobs.
struct SceneBank {
    std::array<ParameterValues, kNumScenes> values{};
    std::array<bool, kNumScenes> filled{};
};

// For the message thread: holds scenes A to D. After a change send bank() to the engine.
class SceneManager {
public:
    void store(int scene, const ParameterValues& values) noexcept;
    void clear(int scene) noexcept { bank_.filled[static_cast<std::size_t>(scene)] = false; }
    void copy(int from, int to) noexcept;
    void swap(int a, int b) noexcept;
    bool filled(int scene) const noexcept { return bank_.filled[static_cast<std::size_t>(scene)]; }
    // The scene as a complete configuration, to put it on the knobs for editing.
    ParameterValues load(int scene, const ParameterValues& current) const noexcept;
    const SceneBank& bank() const noexcept { return bank_; }

    std::array<std::string, kNumScenes> names{"A", "B", "C", "D"};

private:
    SceneBank bank_;
};

// For the audio thread: decides what the parameters are before timeline, evolution and modulation.
//
//   scene.select    off (the knobs), A, B, C, D; a change glides from what sounds now
//   scene.time      duration of the glide
//   scene.morph     blends the selected scene into scene.morph.to, by hand or automation
class ScenePlayer {
public:
    void setBank(const SceneBank& b) noexcept { bank_ = b; changed_ = true; }
    void prepare(double stepSeconds) noexcept { stepSeconds_ = stepSeconds; }
    bool active(const ParameterValues& knobs) const noexcept;
    // Arrives at once at the selected scene. For starts and jumps of the transport.
    void snap() noexcept { arrived_ = snapNext_ = true; changed_ = true; }
    // Audio runs and no scene is in use: the next selection glides instead of arriving at once.
    void rest() noexcept { snapNext_ = false; changed_ = true; }
    // One control step. The reference stays valid until the next call.
    const ParameterValues& step(const ParameterValues& knobs) noexcept;

private:
    ParameterValues scene(int select, const ParameterValues& knobs) const noexcept;

    SceneBank bank_;
    ParameterValues from_ = defaultValues(), glided_ = defaultValues(), result_ = defaultValues(), lastKnobs_{};
    double stepSeconds_ = 64.0 / 48000.0, position_ = 1.0;
    int selected_ = 0;
    bool arrived_ = true, changed_ = true, snapNext_ = true;
};

} // namespace feedarch
