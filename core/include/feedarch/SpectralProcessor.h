#pragma once
#include <complex>
#include <vector>

#include "feedarch/ReadHeads.h"

namespace feedarch {

// Works on the spectrum of the loop signal in overlapping frames of about 43 ms.
//
// The frames form a tight frame: changing coefficients without raising their energy can never
// raise the energy of the sound. Smearing averages, moving partials only relocates energy, so no
// setting makes a loop grow. Smearing also scrambles phases, which cancels part of the sound;
// restoreEnergy() gives back what was lost, measured, and never more.
class SpectralProcessor {
public:
    struct Settings {
        double amount = 0.0;
        double smear = 0.0;   // 0-1: partials rise and fade slowly and lose their attack
        double shiftHz = 0.0; // moves every partial by the same distance, in steps of one bin
        double warp = 0.0;    // octaves, -1 to 1: stretches or squeezes the distances between partials
        bool freeze = false;
    };
    // Allocates. `phase` 0-1 staggers the transforms of different lines in time.
    void prepare(double sampleRate, std::uint32_t seed, double phase);
    void reset() noexcept;
    void apply(const Settings& s, bool snap) noexcept;
    bool wanted() const noexcept { return s_.amount > 0.0; }
    int latency() const noexcept { return size_; }

    // Output is delayed by latency().
    Stereo process(Stereo x) noexcept;

private:
    using Complex = std::complex<double>;
    struct Channel {
        std::vector<Complex> now, last;
        std::vector<double> level;                // smeared or frozen magnitudes
        std::vector<Complex> pointer, advance;    // running phases while frozen
        std::vector<Complex> moved;
        std::vector<double> power;
    };
    void transform(bool inverse) noexcept;
    void frame() noexcept;
    void shape(Channel& c, bool freezeStarts) noexcept;
    void restoreEnergy(double frameEnergy) noexcept;

    Settings s_;
    Smoother amount_;
    double sampleRate_ = 48000.0;
    int size_ = 2048, hop_ = 512, position_ = 0, untilFrame_ = 1, firstFrame_ = 1, count_ = 0;
    bool frozen_ = false;
    std::vector<double> window_;
    std::vector<Stereo> input_, output_;
    std::vector<double> re_, im_, turnRe_, turnIm_; // transform buffers and its rotations, stage by stage
    std::vector<Complex> scatter_;
    std::vector<std::size_t> reversed_;
    Channel l_, r_;
    Random random_;
    std::uint32_t seed_ = 1;
    double heard_ = 0.0, pending_[4] = {}, intended_ = 0.0, produced_ = 0.0;
    double makeup_ = 1.0, makeupTarget_ = 1.0, makeupK_ = 0.0;
};

} // namespace feedarch
