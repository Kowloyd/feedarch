#include "feedarch/FeedbackMatrix.h"

#include <bit>

namespace feedarch {

namespace {
constexpr unsigned bit(int i) noexcept { return 1u << i; }
constexpr auto at(int i) noexcept { return static_cast<std::size_t>(i); }
} // namespace

void FeedbackMatrix::prepare(double sampleRate) noexcept {
    for (auto& row : send_) for (auto& s : row) s.prepare(sampleRate, 0.02);
    for (auto* g : {&now_, &before_}) for (auto& s : g->gain) s.prepare(sampleRate, 0.02);
    regeneration_.prepare(sampleRate, 0.05);
    fadeLength_ = std::max(1, static_cast<int>(std::lround(0.05 * sampleRate)));
    fadeLeft_ = 0;
    regroup_ = true;
}

std::array<unsigned, kNumLines> FeedbackMatrix::findGroups(const MatrixGains& gains, unsigned recirculating) noexcept {
    std::array<unsigned, kNumLines> reach{}; // reach[a] = lines that a's sound can get to
    for (int from = 0; from < kNumLines; ++from)
        for (int to = 0; to < kNumLines; ++to)
            if ((recirculating & bit(from)) && (recirculating & bit(to)) && gains[at(to)][at(from)] != 0.0) reach[at(from)] |= bit(to);
    for (int via = 0; via < kNumLines; ++via)
        for (auto& r : reach)
            if (r & bit(via)) r |= reach[at(via)];
    std::array<unsigned, kNumLines> groups{};
    for (int a = 0; a < kNumLines; ++a) {
        groups[at(a)] = bit(a);
        for (int b = 0; b < kNumLines; ++b)
            if ((reach[at(a)] & bit(b)) && (reach[at(b)] & bit(a))) groups[at(a)] |= bit(b);
    }
    return groups;
}

double FeedbackMatrix::gainBound(const MatrixGains& gains, unsigned members) noexcept {
    // Power iteration on |gains| + identity, which always converges for a connected group.
    std::array<double, kNumLines> v{};
    v.fill(1.0);
    double bound = 0.0;
    for (int round = 0; round < 64; ++round) {
        std::array<double, kNumLines> w{};
        double top = 0.0, low = 1e300;
        for (int to = 0; to < kNumLines; ++to) {
            if (!(members & bit(to))) continue;
            double sum = v[at(to)];
            for (int from = 0; from < kNumLines; ++from)
                if (members & bit(from)) sum += std::abs(gains[at(to)][at(from)]) * v[at(from)];
            w[at(to)] = sum;
            top = std::max(top, sum / v[at(to)]); // Collatz-Wielandt: the root lies between low and top
            low = std::min(low, sum / v[at(to)]);
        }
        bound = top - 1.0;
        if (top - low < 1e-6) break;
        const double scale = 1.0 / *std::max_element(w.begin(), w.end());
        for (std::size_t k = 0; k < w.size(); ++k) v[k] = std::max(w[k] * scale, 1e-12);
    }
    return bound;
}

void FeedbackMatrix::apply(const MatrixGains& gains, unsigned recirculating, bool snap) noexcept {
    const bool changed = snap || gains != target_ || recirculating != recirculating_;
    if (changed) {
        target_ = gains;
        recirculating_ = recirculating;
        regroup_ = true;
        for (int to = 0; to < kNumLines; ++to)
            for (int from = 0; from < kNumLines; ++from) {
                auto& s = send_[at(to)][at(from)];
                snap ? s.snap(gains[at(to)][at(from)]) : s.setTarget(gains[at(to)][at(from)]);
            }
    }
    for (int to = 0; to < kNumLines; ++to)
        for (int from = 0; from < kNumLines; ++from) connected_[at(to)][at(from)] = !send_[at(to)][at(from)].settledAt(0.0);
    if (!regroup_) return;

    const auto groups = findGroups(target_, recirculating_);
    if (groups != now_.members) {
        if (!snap && fadeLeft_ > 0) return; // finish the running crossfade first, then try again
        before_ = now_;
        now_.members = groups;
        fadeLeft_ = snap ? 0 : fadeLength_;
        snap = true; // the gains of a new group have no history to ramp from
    }
    regroup_ = false;
    worstGain_ = 0.0;
    for (int k = 0; k < kNumLines; ++k) {
        const unsigned m = now_.members[at(k)];
        if (!(recirculating_ & bit(k)) || std::countr_zero(m) != k) continue;
        const double bound = std::has_single_bit(m) ? std::abs(target_[at(k)][at(k)]) : gainBound(target_, m);
        snap ? now_.gain[at(k)].snap(bound) : now_.gain[at(k)].setTarget(bound);
        worstGain_ = std::max(worstGain_, bound);
    }
}

void FeedbackMatrix::mix(const Stereo (*loop)[kChunk], unsigned running, Stereo (*back)[kChunk], int n) noexcept {
    for (int to = 0; to < kNumLines; ++to) {
        std::fill_n(back[to], n, Stereo{});
        for (int from = 0; from < kNumLines; ++from) {
            if (from != to && !connected_[at(to)][at(from)]) continue;
            auto& s = send_[at(to)][at(from)];
            const bool audible = (running & bit(from)) && (running & bit(to));
            for (int i = 0; i < n; ++i) {
                const double g = s.next();
                if (from == to) self_[to][i] = g;
                if (!audible) continue;
                back[to][i].l += loop[from][i].l * g;
                back[to][i].r += loop[from][i].r * g;
            }
        }
    }
}

double FeedbackMatrix::Law::exponentFor(double loopGain) noexcept {
    if (loopGain == gain) return exponent;
    gain = loopGain;
    // Inactive below 90 % loop gain, fully active from 100 %. There a loop settles at
    // gain x target. Dense matrices reach loop gains of 8 and more, so above 120 % the law gets
    // steeper and the level stays where 120 % would put it.
    const double s = std::clamp((loopGain - 0.9) * 10.0, 0.0, 1.0);
    const double steep = loopGain > kFullGain + 1e-9 ? std::log(loopGain) / std::log(kFullGain) : 1.0;
    return exponent = -0.5 * s * s * (3.0 - 2.0 * s) * steep;
}

void FeedbackMatrix::evaluate(Grouping& g, const std::array<LoopEnergy, kNumLines>& e, int i, std::array<double, kNumLines>& hold) noexcept {
    constexpr double limit = kTargetRms * kTargetRms;
    for (int k = 0; k < kNumLines; ++k) {
        const unsigned m = g.members[at(k)];
        if (m == 0) {
            hold[at(k)] = 1.0;
            continue;
        }
        const int first = std::countr_zero(m);
        if (first != k) {
            hold[at(k)] = hold[at(first)];
            continue;
        }
        const double smoothed = g.gain[at(k)].next();
        const double exponent = g.law[at(k)].exponentFor(std::has_single_bit(m) ? std::abs(self_[k][i]) : smoothed);
        hold[at(k)] = 1.0;
        if (exponent == 0.0 && regenerate_ <= 0.0) continue;
        double energy = 0.0, length = 0.0;
        for (int j = k; j < kNumLines; ++j)
            if (m & bit(j)) {
                energy += e[at(j)].energy;
                length += e[at(j)].length;
            }
        const double power = 0.5 * energy / length;
        if (power > limit) hold[at(k)] = std::pow(power / limit, exponent);
        constexpr double wanted = kRegenerationRms * kRegenerationRms, silence = kSilenceRms * kSilenceRms;
        if (regenerate_ > 0.0 && power < wanted && power > silence) {
            // Eases out towards silence, so that noise is never pulled up from nothing.
            const double present = std::min(1.0, 0.1 * (power / silence - 1.0));
            const double boost = std::min(kMostBoost, std::pow(wanted / power, 0.5 * regenerate_));
            hold[at(k)] = 1.0 + present * (boost - 1.0);
        }
    }
}

void FeedbackMatrix::govern(const std::array<LoopEnergy, kNumLines>& e, int i, std::array<double, kNumLines>& hold) noexcept {
    regenerate_ = regeneration_.next();
    evaluate(now_, e, i, hold);
    if (fadeLeft_ == 0) return;
    std::array<double, kNumLines> old;
    evaluate(before_, e, i, old);
    const double t = static_cast<double>(fadeLeft_--) / fadeLength_;
    for (std::size_t k = 0; k < hold.size(); ++k) hold[k] += t * (old[k] - hold[k]);
}

} // namespace feedarch
