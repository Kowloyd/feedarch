#pragma once
// RANDOMIZE. Runs on the message thread or in the background, never on the audio thread.
#include <bitset>
#include <deque>
#include <functional>
#include <string>
#include <string_view>

#include "feedarch/ControlMath.h"

namespace feedarch {

// Locked parameters are never changed by Randomize or Mutate.
class ParameterLocks {
public:
    void set(Param p, bool locked) noexcept { bits_.set(static_cast<std::size_t>(p), locked); }
    bool locked(std::size_t index) const noexcept { return bits_.test(index); }
    void setLine(int line, bool locked) noexcept;             // everything in one line, with what it receives
    void setMatrix(bool locked) noexcept;                     // all 64 connections
    void setModule(std::string_view name, bool locked) noexcept; // "resonator", "grain", "reverb", "evolution" ...
    void clear() noexcept { bits_.reset(); }

private:
    std::bitset<kNumParams> bits_;
};

enum class RandomScope { All, Routing, Character, Evolution };

struct RandomOptions {
    RandomScope scope = RandomScope::All;
    double intensity = 1.0; // 0-1: 0 changes nothing, 1 leaves nothing of the old configuration
};

// Can a scope change this parameter at all? Levels, mix, mute, solo, freeze, INFINITE, memory and
// the seed belong to the player and are never randomized.
bool inScope(std::size_t index, RandomScope scope) noexcept;

// A new configuration: first a topology and a role for every line, then values that suit them.
// Depends only on its arguments, so the same seed always gives the same result.
ParameterValues randomize(const ParameterValues& current, const RandomOptions& options, const ParameterLocks& locks, std::uint32_t seed);

// Average distance of two configurations on the 0-1 scale of each parameter.
double distance(const ParameterValues& a, const ParameterValues& b) noexcept;

// What a configuration sounds like, in a few numbers.
struct Impression {
    double level = -200.0;    // dB RMS while the test phrase plays and shortly after
    double tail = -200.0;     // dB RMS some seconds later
    double brightness = 0.0;  // spectral centroid, octaves above 100 Hz
    double noisiness = 0.0;   // 0 tone, 1 noise
    double width = 0.0;       // 0 mono, 1 unrelated channels
    double movement = 0.0;    // dB, how much the level varies
};
double difference(const Impression& a, const Impression& b) noexcept;

// Plays a configuration without anyone hearing it. See Audition.h for the real one; tests and
// slow machines can pass something else, or nothing.
using Listener = std::function<Impression(const ParameterValues&)>;

struct HistoryEntry {
    ParameterValues values{};
    std::string origin;       // "RANDOM ALL", "MUTATE" ...
    std::uint32_t seed = 0;   // together with the configuration before it, this reproduces the result
    double intensity = 0.0;
    Impression impression;
};

// The last configurations, newest first.
class RandomHistory {
public:
    static constexpr std::size_t kSize = 32;
    void add(HistoryEntry e);
    std::size_t size() const noexcept { return entries_.size(); }
    const HistoryEntry& at(std::size_t back) const { return entries_.at(back); }
    void clear() noexcept { entries_.clear(); }

private:
    std::deque<HistoryEntry> entries_;
};

// SMART RANDOM: makes candidates and listens to them. Silent ones, whistles, rumble and near
// copies of recent results are dropped; the loudness of the rest is matched.
class RandomizeEngine {
public:
    explicit RandomizeEngine(Listener listener = {}) : listener_(std::move(listener)) {}

    // Returns the chosen configuration and adds it to the history.
    const HistoryEntry& generate(const ParameterValues& current, const RandomOptions& options, const ParameterLocks& locks, std::uint32_t seed);

    RandomHistory& history() noexcept { return history_; }
    int candidatesHeard() const noexcept { return heard_; } // by the last call

private:
    Listener listener_;
    RandomHistory history_;
    int heard_ = 0;
};

} // namespace feedarch
