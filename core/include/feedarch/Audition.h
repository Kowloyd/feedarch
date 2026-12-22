#pragma once
#include <memory>

#include "feedarch/AudioEngine.h"
#include "feedarch/RandomizeEngine.h"

namespace feedarch {

// Plays a short test phrase through a private engine and describes the result. Takes about a
// second per configuration and as much memory as the plugin itself: run it in the background.
class Audition {
public:
    Audition();
    Impression listen(const ParameterValues& values);
    Listener listener() { return [this](const ParameterValues& v) { return listen(v); }; }

private:
    std::unique_ptr<AudioEngine> engine_;
    std::vector<float> phrase_;
};

} // namespace feedarch
