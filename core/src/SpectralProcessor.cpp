#include "feedarch/SpectralProcessor.h"

namespace feedarch {

namespace {
constexpr std::size_t kScatterSize = 1024;
constexpr auto z(int i) noexcept { return static_cast<std::size_t>(i); }

using C = std::complex<double>;
// The library versions also handle overflow and NaN, which cannot occur here, and are much slower.
double magnitude(C a) noexcept { return std::sqrt(a.real() * a.real() + a.imag() * a.imag()); }
C times(C a, C b) noexcept { return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()}; }
} // namespace

void SpectralProcessor::prepare(double sampleRate, std::uint32_t seed, double phase) {
    sampleRate_ = sampleRate;
    seed_ = seed;
    size_ = sampleRate > 120000.0 ? 8192 : (sampleRate > 60000.0 ? 4096 : 2048);
    hop_ = size_ / 4;
    firstFrame_ = 1 + static_cast<int>(phase * (hop_ - 1));
    amount_.prepare(sampleRate, 0.03);
    makeupK_ = 1.0 - std::exp(-1.0 / (0.02 * sampleRate));

    const std::size_t n = z(size_), bins = n / 2 + 1;
    window_.resize(n);
    turnRe_.clear();
    turnIm_.clear();
    reversed_.resize(n);
    scatter_.resize(kScatterSize);
    for (std::size_t i = 0; i < n; ++i) {
        // Root-Hann, scaled so that the squares of the four overlapping windows add up to 1.
        const double hann = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / size_);
        window_[i] = std::sqrt(0.5 * hann);
    }
    for (std::size_t half = 1; half < n; half *= 2)
        for (std::size_t k = 0; k < half; ++k) {
            const double angle = -std::numbers::pi * static_cast<double>(k) / static_cast<double>(half);
            turnRe_.push_back(std::cos(angle));
            turnIm_.push_back(std::sin(angle));
        }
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
    re_.resize(n);
    im_.resize(n);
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
    heard_ = intended_ = produced_ = 0.0;
    std::fill(std::begin(pending_), std::end(pending_), 0.0);
    makeup_ = makeupTarget_ = 1.0;
    random_.reseed(seed_);
}

void SpectralProcessor::apply(const Settings& s, bool snap) noexcept {
    s_ = s;
    snap ? amount_.snap(s.amount) : amount_.setTarget(s.amount);
}

void SpectralProcessor::transform(bool inverse) noexcept {
    // Swapping the real and imaginary parts turns the forward transform into the inverse one.
    double* re = inverse ? im_.data() : re_.data();
    double* im = inverse ? re_.data() : im_.data();
    const std::size_t n = re_.size();
    for (std::size_t i = 0; i < n; ++i)
        if (i < reversed_[i]) {
            std::swap(re[i], re[reversed_[i]]);
            std::swap(im[i], im[reversed_[i]]);
        }
    const double* turnRe = turnRe_.data();
    const double* turnIm = turnIm_.data();
    for (std::size_t half = 1; half < n; half *= 2) {
        for (std::size_t i = 0; i < n; i += 2 * half) {
            double *ar = re + i, *ai = im + i, *br = ar + half, *bi = ai + half;
            for (std::size_t k = 0; k < half; ++k) {
                const double tr = br[k] * turnRe[k] - bi[k] * turnIm[k], ti = br[k] * turnIm[k] + bi[k] * turnRe[k];
                br[k] = ar[k] - tr;
                bi[k] = ai[k] - ti;
                ar[k] += tr;
                ai[k] += ti;
            }
        }
        turnRe += half;
        turnIm += half;
    }
}

void SpectralProcessor::shape(Channel& c, bool freezeStarts) noexcept {
    const std::size_t bins = c.now.size();
    if (s_.freeze) {
        // Hold every level and let every phase run on at the speed it had.
        for (std::size_t k = 0; k < bins; ++k) {
            if (freezeStarts) {
                const double level = magnitude(c.now[k]), before = magnitude(c.last[k]);
                c.level[k] = level;
                c.pointer[k] = level > 1e-12 ? c.now[k] / level : Complex{1.0, 0.0};
                c.advance[k] = level > 1e-12 && before > 1e-12 ? times(c.pointer[k], std::conj(c.last[k] / before)) : Complex{1.0, 0.0};
            } else {
                const Complex p = times(c.pointer[k], c.advance[k]);
                c.pointer[k] = p / magnitude(p);
            }
            c.now[k] = c.level[k] * c.pointer[k];
        }
    } else {
        std::copy(c.now.begin(), c.now.end(), c.last.begin());
        const double keep = 0.97 * s_.smear;
        if (s_.smear <= 0.0) std::fill(c.level.begin(), c.level.end(), 0.0);
        else for (std::size_t k = 0; k < bins; ++k) {
            const double level = magnitude(c.now[k]);
            // Averaging power, not magnitude, keeps the energy the same.
            c.level[k] = std::sqrt(keep * c.level[k] * c.level[k] + (1.0 - keep) * level * level);
            const double spread = random_.bipolar() * s_.smear; // how far this phase is thrown, in half turns
            const auto index = static_cast<std::size_t>((0.5 + 0.5 * spread) * (kScatterSize - 1));
            const Complex phase = level > 1e-12 ? c.now[k] / level : Complex{1.0, 0.0};
            c.now[k] = c.level[k] * times(phase, scatter_[index]);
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
        if (power > std::norm(c.moved[t])) c.moved[t] = times(c.now[k], kQuarter[((turns % 4) + 4) % 4]);
        c.power[t] += power;
    }
    for (std::size_t k = 0; k < bins; ++k) {
        const double one = std::norm(c.moved[k]);
        c.now[k] = one > 0.0 ? c.moved[k] * std::sqrt(c.power[k] / one) : Complex{};
    }
}

void SpectralProcessor::restoreEnergy(double frameEnergy) noexcept {
    // The energies of all frames add up to the energy the sound should have. Compare with what was
    // heard, two frames later because a frame is centred that far ahead.
    const double due = pending_[count_ & 1];
    pending_[count_ & 1] = frameEnergy;
    intended_ += 0.12 * (due - intended_);
    produced_ += 0.12 * (heard_ - produced_);
    heard_ = 0.0;
    // Fully scrambled phases need a factor of 2 on average; the limit leaves room for variation.
    const bool useful = s_.smear > 0.0 && !s_.freeze && produced_ > 1e-12;
    makeupTarget_ = useful ? std::clamp(std::sqrt(intended_ / produced_), 1.0, 3.0) : 1.0;
}

void SpectralProcessor::frame() noexcept {
    const std::size_t n = re_.size(), half = n / 2, start = z(position_);
    for (std::size_t i = 0; i < n; ++i) { // both channels in one transform
        const Stereo& v = input_[(start + i) & (n - 1)];
        re_[i] = window_[i] * v.l;
        im_[i] = window_[i] * v.r;
    }
    transform(false);
    for (std::size_t k = 0; k <= half; ++k) {
        const std::size_t m = (n - k) & (n - 1);
        l_.now[k] = {0.5 * (re_[k] + re_[m]), 0.5 * (im_[k] - im_[m])};
        r_.now[k] = {0.5 * (im_[k] + im_[m]), 0.5 * (re_[m] - re_[k])};
    }
    const bool starts = s_.freeze && !frozen_;
    frozen_ = s_.freeze;
    shape(l_, starts);
    shape(r_, starts);
    double energy = 0.0; // of the frame in the time domain (Parseval), both halves of the spectrum
    for (std::size_t k = 1; k < half; ++k) energy += std::norm(l_.now[k]) + std::norm(r_.now[k]);
    restoreEnergy(2.0 * energy / size_);
    count_ = (count_ + 1) & 3;
    for (std::size_t k = 0; k <= half; ++k) {
        const Complex a = l_.now[k], b = r_.now[k];
        if (k == 0 || k == half) { // these two have no phase in a real signal
            re_[k] = a.real();
            im_[k] = b.real();
            continue;
        }
        re_[k] = a.real() - b.imag();
        im_[k] = a.imag() + b.real();
        re_[n - k] = a.real() + b.imag();
        im_[n - k] = b.real() - a.imag();
    }
    transform(true);
    const double scale = 1.0 / size_;
    for (std::size_t i = 0; i < n; ++i) {
        Stereo& o = output_[(start + i) & (n - 1)];
        o.l += scale * window_[i] * re_[i];
        o.r += scale * window_[i] * im_[i];
    }
}

Stereo SpectralProcessor::process(Stereo x) noexcept {
    const std::size_t p = z(position_);
    const Stereo clean = input_[p];
    Stereo wet = output_[p];
    heard_ += wet.l * wet.l + wet.r * wet.r;
    makeup_ += (makeupTarget_ - makeup_) * makeupK_;
    if (makeup_ - 1.0 > 1e-9) wet = {makeup_ * wet.l, makeup_ * wet.r};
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
