#pragma once
// MUTATE. Runs on the message thread, never on the audio thread.
#include "feedarch/RandomizeEngine.h"

namespace feedarch {

// What a mutation may touch.
struct MutationScope {
    bool routing = true, pitch = true, resonance = true, modulation = true, evolution = true, rest = true;
    bool contains(std::size_t index) const noexcept;
};

struct MutationOptions {
    double amount = 0.3;            // 0-1: share of the parameters that change
    double depth = 0.3;             // 0-1: how far they go
    MutationScope scope;
    bool preserveCharacter = true;  // keep connections, types, switches and proportions
};

// Changes a configuration a little. `origin` is the sound whose identity is to be kept: with
// preserveCharacter no parameter ever gets further from it than the depth allows, however often
// this is repeated.
ParameterValues mutate(const ParameterValues& current, const ParameterValues& origin, const MutationOptions& options, const ParameterLocks& locks, std::uint32_t seed);

// Moves from one configuration to another over a while. Used by Mutate; Scene Morph will use it too.
ParameterValues between(const ParameterValues& a, const ParameterValues& b, double t) noexcept;

// Continuous mutation: a new variation every 60 / rate seconds, reached by a glide.
class MutateEngine {
public:
    void start(const ParameterValues& origin, std::uint32_t seed) noexcept;
    void setOptions(const MutationOptions& o, double perMinute) noexcept { options_ = o; perMinute_ = perMinute; }

    // Call regularly, about 30 times a second. Returns the configuration for this moment.
    ParameterValues advance(double seconds, const ParameterLocks& locks);
    int mutations() const noexcept { return count_; }

private:
    MutationOptions options_;
    double perMinute_ = 12.0, position_ = 1.0;
    ParameterValues origin_ = defaultValues(), from_ = defaultValues(), to_ = defaultValues();
    std::uint32_t seed_ = 1;
    int count_ = 0;
};

} // namespace feedarch
