#pragma once
#include <array>
#include <cstdint>

#include "feedarch/Dsp.h"
#include "feedarch/Parameters.h"

namespace feedarch {

// What a line reports about the audio stored in its loop.
struct LoopEnergy {
    double energy = 0.0; // sum of L^2 + R^2 over the loop
    double length = 1.0; // samples
};

using MatrixGains = std::array<std::array<double, kNumLines>, kNumLines>; // [to][from]

// The 8 x 8 routing matrix and the governor that keeps it stable.
//
// Lines that feed each other in a circle form a group (a strongly connected component of the
// routing graph). Only a group can sustain or grow, so each group is governed as one system by its
// total stored energy: in a lossless network that total is constant, while the energy of each
// single line keeps moving. A chain without a way back is not governed at all.
class FeedbackMatrix {
public:
    static constexpr double kTargetRms = 0.25;  // -12 dBFS
    static constexpr double kFullGain = 1.2;    // up to here a loop settles at gain x target
    static constexpr double kRegenerationRms = 0.16; // regeneration lifts a loop towards -16 dBFS
    static constexpr double kMostBoost = 4.0;        // by at most 12 dB per pass
    static constexpr double kSilenceRms = 2e-4;      // below about -74 dBFS a sound may end

    void prepare(double sampleRate) noexcept;

    // `recirculating` has bit i set when line i is on and not frozen. Call once per block.
    void apply(const MatrixGains& gains, unsigned recirculating, bool snap) noexcept;

    // 0-1. Lets the governor also raise the feedback of a group whose stored energy falls too low,
    // so that a sound can go on without end although filters, grains or fades keep taking from it.
    void setRegeneration(double amount, bool snap) noexcept { snap ? regeneration_.snap(amount) : regeneration_.setTarget(amount); }

    // back[to][i] = sum over from of gain x loop[from][i]
    void mix(const Stereo (*loop)[kChunk], unsigned running, Stereo (*back)[kChunk], int n) noexcept;

    // Feedback gain for each line at sample i of the chunk passed to mix(). One call per sample.
    void govern(const std::array<LoopEnergy, kNumLines>& e, int i, std::array<double, kNumLines>& hold) noexcept;

    // Highest loop gain any group could reach if all its paths added up in phase. 1 = 100 %.
    double loopGain() const noexcept { return worstGain_; }

    // Upper bound of the gain around the loops inside `members` (Perron root of |gains|).
    static double gainBound(const MatrixGains& gains, unsigned members) noexcept;
    // For each line, the set of lines in its group as a bit mask.
    static std::array<unsigned, kNumLines> findGroups(const MatrixGains& gains, unsigned recirculating) noexcept;

private:
    // Governor exponent for a loop gain. Cached, because loop gain rarely changes.
    struct Law {
        double gain = -1.0, exponent = 0.0;
        double exponentFor(double loopGain) noexcept;
    };
    struct Grouping {
        std::array<unsigned, kNumLines> members{};
        std::array<Smoother, kNumLines> gain;
        std::array<Law, kNumLines> law;
    };
    void evaluate(Grouping& g, const std::array<LoopEnergy, kNumLines>& e, int i, std::array<double, kNumLines>& hold) noexcept;

    std::array<std::array<Smoother, kNumLines>, kNumLines> send_;
    std::array<std::array<bool, kNumLines>, kNumLines> connected_{};
    double self_[kNumLines][kChunk] = {};
    MatrixGains target_{};
    unsigned recirculating_ = 0;
    bool regroup_ = true;

    // After a routing change the governor crossfades from the old grouping to the new one.
    Grouping now_, before_;
    int fadeLength_ = 1, fadeLeft_ = 0;
    double worstGain_ = 0.0;
    Smoother regeneration_;
    double regenerate_ = 0.0; // at the current sample
};

} // namespace feedarch
