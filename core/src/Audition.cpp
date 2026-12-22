#include "feedarch/Audition.h"

#include <complex>

namespace feedarch {

namespace {
constexpr int kRate = 48000, kSeconds = 7;
constexpr double kPi = std::numbers::pi;

// Centroid (octaves above 100 Hz) and flatness of 4,096 samples.
std::pair<double, double> spectrum(const float* x) {
    constexpr std::size_t n = 4096;
    std::vector<std::complex<double>> a(n);
    for (std::size_t i = 0, r = 0; i < n; ++i) {
        a[r] = static_cast<double>(x[i]) * (0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / n));
        std::size_t bit = n >> 1;
        while (bit != 0 && (r & bit) != 0) {
            r ^= bit;
            bit >>= 1;
        }
        r |= bit;
    }
    for (std::size_t half = 1; half < n; half *= 2)
        for (std::size_t k = 0; k < half; ++k) {
            const auto w = std::polar(1.0, -kPi * static_cast<double>(k) / static_cast<double>(half));
            for (std::size_t i = k; i < n; i += 2 * half) {
                const auto b = w * a[i + half];
                a[i + half] = a[i] - b;
                a[i] += b;
            }
        }
    double sum = 0.0, weighted = 0.0, logs = 0.0;
    std::size_t count = 0;
    for (std::size_t k = 2; k < 1366; ++k) { // 23 Hz to 16 kHz
        const double p = std::norm(a[k]) + 1e-18;
        sum += p;
        weighted += p * static_cast<double>(k) * kRate / n;
        logs += std::log(p);
        ++count;
    }
    if (sum < 1e-12) return {0.0, 0.0};
    return {std::log2(weighted / sum / 100.0), std::pow(std::exp(logs / static_cast<double>(count)) / (sum / static_cast<double>(count)), 0.25)};
}
} // namespace

Audition::Audition() : engine_(std::make_unique<AudioEngine>()), phrase_(static_cast<std::size_t>(kRate * kSeconds)) {
    engine_->prepare(kRate);
    // Three struck notes and a soft noise burst: something for pitch, time and colour alike.
    const struct { double at, hz; } notes[] = {{0.0, 146.83}, {0.5, 220.0}, {1.0, 329.63}};
    for (const auto& note : notes)
        for (std::size_t i = static_cast<std::size_t>(note.at * kRate); i < static_cast<std::size_t>(2 * kRate); ++i) {
            const double t = static_cast<double>(i) / kRate - note.at;
            for (int k = 1; k <= 8; ++k) phrase_[i] += static_cast<float>(0.12 / k * std::sin(2 * kPi * note.hz * k * t) * std::exp(-t * (1.5 + k)) * std::min(1.0, t / 0.003));
        }
    Random noise(5);
    for (std::size_t i = 72000; i < 76800; ++i) phrase_[i] += static_cast<float>(0.08 * noise.bipolar() * std::sin(kPi * static_cast<double>(i - 72000) / 4800));
}

Impression Audition::listen(const ParameterValues& values) {
    ParameterValues v = values;
    // Hear the lines alone, whatever the player has done with levels and switches.
    v[static_cast<std::size_t>(Param::Mix)] = 100.0f;
    v[static_cast<std::size_t>(Param::InputLevel)] = v[static_cast<std::size_t>(Param::OutputLevel)] = 0.0f;
    for (const Param p : {Param::Infinite, Param::InfiniteFreeze, Param::MemoryHold, Param::MemoryToLines, Param::MemoryToOutput}) v[static_cast<std::size_t>(p)] = 0.0f;
    for (int i = 0; i < kNumLines; ++i) v[static_cast<std::size_t>(lineParam(i, LineParam::Freeze))] = 0.0f;
    engine_->parameters().setAll(v);
    engine_->reset();
    std::vector<float> l(phrase_.size()), r(phrase_.size());
    for (std::size_t s = 0; s < phrase_.size(); s += 512) {
        const float* in[] = {&phrase_[s], &phrase_[s]};
        float* out[] = {&l[s], &r[s]};
        engine_->process(in, 2, out, 2, static_cast<int>(std::min<std::size_t>(512, phrase_.size() - s)));
    }
    const auto db = [](double p) { return 10.0 * std::log10(p + 1e-20); };
    const auto power = [&](std::size_t from, std::size_t to) {
        double p = 0.0;
        for (std::size_t i = from; i < to; ++i) p += static_cast<double>(l[i]) * l[i] + static_cast<double>(r[i]) * r[i];
        return p / (2.0 * static_cast<double>(to - from));
    };
    Impression m;
    m.level = db(power(kRate / 2, 4 * kRate));
    m.tail = db(power(6 * kRate, 7 * kRate));
    double lr = 0.0, ll = 1e-20, rr = 1e-20;
    for (std::size_t i = kRate; i < l.size(); ++i) {
        lr += static_cast<double>(l[i]) * r[i];
        ll += static_cast<double>(l[i]) * l[i];
        rr += static_cast<double>(r[i]) * r[i];
    }
    m.width = 1.0 - std::abs(lr) / std::sqrt(ll * rr);
    double mean = 0.0, square = 0.0;
    int count = 0, heard = 0;
    for (std::size_t at = kRate / 2; at + 4096 <= l.size(); at += 12000) {
        const double level = db(power(at, at + 4096));
        if (level < -70.0) continue;
        const auto [centre, flat] = spectrum(&l[at]);
        m.brightness += centre;
        m.noisiness += flat;
        ++heard;
        mean += level;
        square += level * level;
        ++count;
    }
    if (heard > 0) {
        m.brightness /= heard;
        m.noisiness /= heard;
        m.movement = std::sqrt(std::max(0.0, square / count - mean * mean / (count * static_cast<double>(count))));
    }
    return m;
}

} // namespace feedarch
