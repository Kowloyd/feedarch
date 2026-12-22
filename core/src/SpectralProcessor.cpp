#include "feedarch/SpectralProcessor.h"

namespace feedarch {

namespace {
constexpr std::size_t kScatterSize = 1024;
constexpr auto z(int i) noexcept { return static_cast<std::size_t>(i); }
} // namespace

void SpectralProcessor::prepare(double sampleRate, std::uint32_t seed, double phase) {
    sampleRate_ = sampleRate;
    seed_ = seed;
    size_ = sampleRate > 120000.0 ? 8192 : (sampleRate > 60000.0 ? 4096 : 2048);
    hop_ = size_ / 4;
    firstFrame_ = 1 + static_cast<int>(phase * (hop_ - 1));
    amount_.prepare(sampleRate, 0.03);

    const std::size_t n = z(size_), bins = n / 2 + 1;
    window_.resize(n);
    twiddle_.resize(n / 2);
    reversed_.resize(n);
    scatter_.resize(kScatterSize);
    for (std::size_t i = 0; i < n; ++i) {
        // Root-Hann, scaled so that the squares of the four overlapping windows add up to 1.
        const double hann = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / size_);
        window_[i] = std::sqrt(0.5 * hann);
    }
    for (std::size_t i = 0; i < n / 2; ++i) twiddle_[i] = std::polar(1.0, -2.0 * std::numbers::pi * static_cast<double>(i) / size_);
    for (std::size_t i = 0, r = 0; i < n; ++i) {
        reversed_[i] = r;
        std::size_t bit = n >> 1;
        while (bit != 0 && (r & bit) != 0) {
            r ^= bit;
            bit >>= 1;
        }
        r |= bit;
    }
    for (std::size_t i = 0; i < kScatterSize; ++i) scatter_[i] = std::polar(1.0, std::numbers::pi * (2.0 * static_cast<double>(i) / kScatterSize - 1.0));
    input_.resize(n);
    output_.resize(n);
    work_.resize(n);
    for (auto* c : {&l_, &r_}) {
        for (auto* v : {&c->now, &c->last, &c->pointer, &c->advance, &c->moved}) v->resize(bins);
        c->level.resize(bins);
        c->power.resize(bins);
    }
    reset();
}

void SpectralProcessor::reset() noexcept {
    std::fill(input_.begin(), input_.end(), Stereo{});
    std::fill(output_.begin(), output_.end(), Stereo{});
    for (auto* c : {&l_, &r_}) {
        std::fill(c->last.begin(), c->last.end(), Complex{});
        std::fill(c->level.begin(), c->level.end(), 0.0);
    }
    position_ = count_ = 0;
    untilFrame_ = firstFrame_;
    frozen_ = false;
    random_.reseed(seed_);
}

void SpectralProcessor::apply(const Settings& s, bool snap) noexcept {
    s_ = s;
    snap ? amount_.snap(s.amount) : amount_.setTarget(s.amount);
}

void SpectralProcessor::transform(bool inverse) noexcept {
    const std::size_t n = work_.size();
    for (std::size_t i = 0; i < n; ++i)
        if (i < reversed_[i]) std::swap(work_[i], work_[reversed_[i]]);
    for (std::size_t half = 1; half < n; half *= 2) {
        const std::size_t stride = n / (2 * half);
        for (std::size_t k = 0; k < half; ++k) {
            const double wr = twiddle_[k * stride].real();
            const double wi = inverse ? -twiddle_[k * stride].imag() : twiddle_[k * stride].imag();
            for (std::size_t i = k; i < n; i += 2 * half) {
                const Complex a = work_[i], b = work_[i + half];
                const double br = b.real() * wr - b.imag() * wi, bi = b.real() * wi + b.imag() * wr;
                work_[i] = {a.real() + br, a.imag() + bi};
                work_[i + half] = {a.real() - br, a.imag() - bi};
            }
        }
    }
}

void SpectralProcessor::shape(Channel& c, bool freezeStarts) noexcept {
    const std::size_t bins = c.now.size();
    if (s_.freeze) {
        // Hold every level and let every phase run on at the speed it had.
        for (std::size_t k = 0; k < bins; ++k) {
            if (freezeStarts) {
                const double level = std::abs(c.now[k]), before = std::abs(c.last[k]);
                c.level[k] = level;
                c.pointer[k] = level > 1e-12 ? c.now[k] / level : Complex{1.0, 0.0};
                c.advance[k] = level > 1e-12 && before > 1e-12 ? c.pointer[k] * std::conj(c.last[k] / before) : Complex{1.0, 0.0};
            } else {
                const Complex p = c.pointer[k] * c.advance[k];
                c.pointer[k] = p / std::abs(p);
            }
            c.now[k] = c.level[k] * c.pointer[k];
        }
    } else {
        std::copy(c.now.begin(), c.now.end(), c.last.begin());
        const double keep = 0.97 * s_.smear;
        for (std::size_t k = 0; k < bins; ++k) {
            const double level = std::abs(c.now[k]);
            c.level[k] = keep * c.level[k] + (1.0 - keep) * level;
            if (s_.smear <= 0.0) continue;
            const double spread = random_.bipolar() * s_.smear; // how far this phase is thrown, in half turns
            const auto index = static_cast<std::size_t>((0.5 + 0.5 * spread) * (kScatterSize - 1));
            const Complex phase = level > 1e-12 ? c.now[k] / level : Complex{1.0, 0.0};
            c.now[k] = c.level[k] * phase * scatter_[index];
        }
    }

    const double ratio = std::exp2(s_.warp), shift = std::round(s_.shiftHz * size_ / sampleRate_);
    if (ratio == 1.0 && shift == 0.0) return;
    std::fill(c.moved.begin(), c.moved.end(), Complex{});
    std::fill(c.power.begin(), c.power.end(), 0.0);
    static constexpr Complex kQuarter[4] = {{1.0, 0.0}, {0.0, 1.0}, {-1.0, 0.0}, {0.0, -1.0}};
    for (std::size_t k = 1; k + 1 < bins; ++k) {
        const long target = std::lround(static_cast<double>(k) * ratio + shift);
        if (target < 1 || target + 1 >= static_cast<long>(bins)) continue;
        const auto t = static_cast<std::size_t>(target);
        const double power = std::norm(c.now[k]);
        // A partial moved by m bins must turn m quarter circles more from frame to frame.
        const long turns = (target - static_cast<long>(k)) * count_;
        if (power > std::norm(c.moved[t])) c.moved[t] = c.now[k] * kQuarter[((turns % 4) + 4) % 4];
        c.power[t] += power;
    }
    for (std::size_t k = 0; k < bins; ++k) {
        const double one = std::norm(c.moved[k]);
        c.now[k] = one > 0.0 ? c.moved[k] * std::sqrt(c.power[k] / one) : Complex{};
    }
}

void SpectralProcessor::frame() noexcept {
    const std::size_t n = work_.size(), half = n / 2, start = z(position_);
    for (std::size_t i = 0; i < n; ++i) {
        const Stereo& v = input_[(start + i) & (n - 1)];
        work_[i] = {window_[i] * v.l, window_[i] * v.r}; // both channels in one transform
    }
    transform(false);
    for (std::size_t k = 0; k <= half; ++k) {
        const Complex a = work_[k], b = std::conj(work_[(n - k) & (n - 1)]);
        l_.now[k] = 0.5 * (a + b);
        r_.now[k] = Complex{0.0, -0.5} * (a - b);
    }
    const bool starts = s_.freeze && !frozen_;
    frozen_ = s_.freeze;
    shape(l_, starts);
    shape(r_, starts);
    count_ = (count_ + 1) & 3;
    const Complex j{0.0, 1.0};
    for (std::size_t k = 0; k <= half; ++k) {
        Complex a = l_.now[k], b = r_.now[k];
        if (k == 0 || k == half) { // these two have no phase in a real signal
            a = a.real();
            b = b.real();
        }
        work_[k] = a + j * b;
        if (k != 0 && k != half) work_[n - k] = std::conj(a) + j * std::conj(b);
    }
    transform(true);
    const double scale = 1.0 / size_;
    for (std::size_t i = 0; i < n; ++i) {
        Stereo& o = output_[(start + i) & (n - 1)];
        o.l += scale * window_[i] * work_[i].real();
        o.r += scale * window_[i] * work_[i].imag();
    }
}

Stereo SpectralProcessor::process(Stereo x) noexcept {
    const std::size_t p = z(position_);
    const Stereo clean = input_[p], wet = output_[p];
    input_[p] = x;
    output_[p] = {};
    position_ = (position_ + 1) & (size_ - 1);
    if (--untilFrame_ == 0) {
        untilFrame_ = hop_;
        frame();
    }
    const double amount = amount_.next();
    return {clean.l + amount * (wet.l - clean.l), clean.r + amount * (wet.r - clean.r)};
}

} // namespace feedarch
