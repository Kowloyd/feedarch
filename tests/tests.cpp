// Expected values come from the maths of the design, not from recorded output.
#include "feedarch/AudioEngine.h"
#include "feedarch/Routing.h"
#include "feedarch/Audition.h"
#include "feedarch/MutateEngine.h"

#include <atomic>
#include <chrono>
#include <complex>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <thread>

using namespace feedarch;

// ---- allocation counter ---------------------------------------------------------------------
static thread_local bool gCounting = false;
static thread_local long gAllocations = 0;
void* operator new(std::size_t n) {
    if (gCounting) ++gAllocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { if (gCounting) ++gAllocations; std::free(p); }
void operator delete(void* p, std::size_t) noexcept { if (gCounting) ++gAllocations; std::free(p); }

// ---- helpers --------------------------------------------------------------------------------
static int gFailures = 0;
#define CHECK(cond, ...) \
    do { if (!(cond)) { ++gFailures; std::printf("    FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond); std::printf(__VA_ARGS__); std::puts(""); } } while (0)

static constexpr Param kDelay = lineParam(0, LineParam::Delay), kFeedback = lineParam(0, LineParam::Feedback), kFilter = lineParam(0, LineParam::FilterFreq);
using Buf = std::vector<float>;
struct Out { Buf l, r; };
static const double kRates[] = {44100, 48000, 88200, 96000, 176400, 192000};
static double db(double x) { return 20.0 * std::log10(std::max(x, 1e-300)); }

static void setAll(AudioEngine& e, float delay, float fb, float damp, float mix, float inDb = 0, float outDb = 0) {
    auto& p = e.parameters();
    p.set(kDelay, delay); p.set(kFeedback, fb); p.set(kFilter, damp);
    p.set(Param::Mix, mix); p.set(Param::InputLevel, inDb); p.set(Param::OutputLevel, outDb);
}
static void run(AudioEngine& e, const Buf& l, const Buf& r, Out& o, int block = 512) {
    const int n = static_cast<int>(l.size());
    o.l.assign(l.size(), 0); o.r.assign(l.size(), 0);
    for (int s = 0; s < n; s += block) {
        const float* in[] = {l.data() + s, r.data() + s};
        float* out[] = {o.l.data() + s, o.r.data() + s};
        e.process(in, 2, out, 2, std::min(block, n - s));
    }
}
static double rms(const float* x, std::size_t n) {
    double s = 0; for (std::size_t i = 0; i < n; ++i) s += double(x[i]) * x[i];
    return std::sqrt(s / double(n));
}
static Buf noise(std::size_t n, float amp, unsigned seed) {
    std::mt19937 g(seed); std::uniform_real_distribution<float> d(-amp, amp);
    Buf b(n); for (auto& x : b) x = d(g); return b;
}

// ---- tests ----------------------------------------------------------------------------------
static void testEchoes() {
    for (double fs : kRates) {
        AudioEngine e; CHECK(e.prepare(fs), "fs %g", fs);
        setAll(e, 250, 50, 20000, 100);
        Buf x(std::size_t(fs * 1.6)); x[0] = 0.5f;
        Out o; run(e, x, x, o);
        const auto d = std::size_t(std::llround(0.25 * fs));
        const auto lat = std::size_t(e.latencySamples());
        // Peak of a bilinear high-pass's impulse response is 1 - k.
        const double kIn = OnePole::coefficient(5, fs), kLoop = OnePole::coefficient(0.1, fs);
        double expected = 0.5 * (1 - kIn) * (1 - kLoop);
        for (std::size_t n = 1; n <= 6; ++n) {
            CHECK(std::abs(o.l[n * d + lat] - expected) < 2e-4 * expected, "fs %g echo %zu: %g vs %g", fs, n, double(o.l[n * d + lat]), expected);
            CHECK(o.l[n * d + lat] == o.r[n * d + lat], "channels differ");
            expected *= 0.5 * (1 - kLoop);
        }
    }
}

static void testDryNull() {
    AudioEngine e; e.prepare(48000); setAll(e, 300, 100, 5000, 0);
    const Buf l = noise(48000, 0.8f, 1), r = noise(48000, 0.8f, 2);
    Out o; run(e, l, r, o);
    const auto lat = std::size_t(e.latencySamples()); long diff = 0;
    for (std::size_t i = lat; i < l.size(); ++i) diff += o.l[i] != l[i - lat] || o.r[i] != r[i - lat];
    CHECK(diff == 0, "%ld samples differ", diff);
}

static void testBlockSizes() {
    const Buf l = noise(60000, 0.9f, 3), r = noise(60000, 0.9f, 4);
    for (float delay : {1.0f, 7.3f, 333.0f}) {
        Out ref;
        { AudioEngine e; e.prepare(44100); setAll(e, delay, 110, 6000, 60); run(e, l, r, ref, 60000); }
        for (int block : {1, 7, 31, 32, 33, 64, 441, 1024, 4096}) {
            AudioEngine e; e.prepare(44100); setAll(e, delay, 110, 6000, 60);
            Out o; run(e, l, r, o, block);
            CHECK(o.l == ref.l && o.r == ref.r, "delay %g block %d changed the sound", double(delay), block);
        }
    }
}

static void testChannelLayouts() {
    const Buf x = noise(20000, 0.5f, 5);
    AudioEngine a, b, c; for (auto* e : {&a, &b, &c}) { e->prepare(48000); setAll(*e, 50, 70, 20000, 50); }
    Buf l1(x.size()), r1(x.size()), l2(x.size()), r2(x.size()), inPlace = x;
    const float* mono[] = {x.data()}; const float* both[] = {x.data(), x.data()};
    float* o1[] = {l1.data(), r1.data()}; float* o2[] = {l2.data(), r2.data()};
    a.process(mono, 1, o1, 2, 20000); b.process(both, 2, o2, 2, 20000);
    CHECK(l1 == l2 && r1 == r2, "mono input differs from dual mono");
    const float* pin[] = {inPlace.data()}; float* pout[] = {inPlace.data()};
    c.process(pin, 1, pout, 1, 20000);
    CHECK(inPlace == l1, "in-place mono output differs");
    c.process(nullptr, 0, pout, 1, 20000);
    CHECK(rms(inPlace.data(), 1000) > 0, "tail stopped when the input disappeared");
}

static void testAbuse() {
    double worst = 0; long bad = 0;
    for (unsigned seed = 0; seed < 40; ++seed) {
        std::mt19937 g(seed); std::uniform_real_distribution<float> u(0, 1);
        AudioEngine e; e.prepare(kRates[seed % 6]);
        std::vector<float> l(512), r(512), ol(512), orr(512);
        for (int b = 0; b < 600; ++b) {
            for (std::size_t p = 0; p < kNumParams; ++p)
                if (u(g) < 0.2f) e.parameters().set(Param(p), kParameterInfo[p].min + u(g) * (kParameterInfo[p].max - kParameterInfo[p].min));
            const float amp = u(g) < 0.1f ? 1000.0f : 1.0f;
            for (std::size_t i = 0; i < 512; ++i) { l[i] = amp * (2 * u(g) - 1); r[i] = amp * (2 * u(g) - 1); }
            if (b % 50 == 7) { l[3] = NAN; r[9] = INFINITY; l[100] = -INFINITY; r[101] = std::numeric_limits<float>::max(); }
            const float* in[] = {l.data(), r.data()}; float* out[] = {ol.data(), orr.data()};
            e.process(in, 2, out, 2, 512);
            for (std::size_t i = 0; i < 512; ++i) {
                bad += !std::isfinite(ol[i]) || !std::isfinite(orr[i]);
                worst = std::max({worst, std::abs(double(ol[i])), std::abs(double(orr[i]))});
            }
        }
    }
    CHECK(bad == 0, "%ld non-finite samples", bad);
    CHECK(worst <= double(float(AudioEngine::kOutputCeiling)), "peak %g", worst);
    std::printf("    worst peak %.3f dBFS over 12.3 M samples\n", db(worst));
    ParameterStore p; CHECK(!p.set(Param::Mix, NAN) && p.get(Param::Mix) == 50.0f, "NaN parameter accepted");
    CHECK(p.set(kFeedback, 1e9f) && p.get(kFeedback) == 120.0f, "range not enforced");
}

static void testLimiter() {
    LookaheadLimiter lim; lim.prepare(48000, 0.002, 0.15, 0.5);
    const Buf x = noise(400000, 4.0f, 6); double peak = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double env = 0.5 + 0.5 * std::sin(double(i) * 0.0003); // moves in and out of limiting
        const Stereo y = lim.process({x[i] * env * env, 0});
        peak = std::max(peak, std::abs(y.l));
    }
    CHECK(peak <= 0.5 * (1 + 1e-12), "peak %.15g", peak);
}

static void testDc() {
    AudioEngine e; e.prepare(48000); setAll(e, 120, 100, 20000, 100);
    Buf x(48000 * 60, 0.5f); Out o; run(e, x, x, o);
    // Average over whole 120 ms loop periods, otherwise the repeating pattern itself leaks into the mean.
    const std::size_t span = 5760 * 8; double mean = 0;
    for (std::size_t i = x.size() - span; i < x.size(); ++i) mean += o.l[i];
    mean /= double(span); std::printf("    residual DC %.1e from an input DC of 0.5\n", mean); CHECK(std::abs(mean) < 1e-4, "DC %g", mean);
}

static void testClicks() {
    // Largest second difference; a click raises it far above that of the pure tone.
    AudioEngine e; e.prepare(48000); setAll(e, 400, 0, 20000, 100);
    const double w = 2 * std::numbers::pi * 200 / 48000; Buf x(48000 * 4);
    for (std::size_t i = 0; i < x.size(); ++i) x[i] = float(0.5 * std::sin(w * double(i)));
    Buf y(x.size());
    for (std::size_t s = 0; s < x.size(); s += 512) {
        if (s == 512 * 150) e.parameters().set(kDelay, 131.7f);
        if (s == 512 * 220) e.parameters().set(kFilter, 900.0f);
        if (s == 512 * 260) e.parameters().set(Param::OutputLevel, -20.0f);
        if (s == 512 * 300) e.parameters().set(Param::Mix, 0.0f);
        const float* in[] = {x.data() + s}; float* out[] = {y.data() + s};
        e.process(in, 1, out, 1, int(std::min<std::size_t>(512, x.size() - s)));
    }
    double worst = 0;
    for (std::size_t i = 48000; i < y.size(); ++i) worst = std::max(worst, std::abs(double(y[i]) - 2.0 * y[i - 1] + y[i - 2]));
    const double tone = 0.5 * w * w;
    // A ramp of length T with values up to 0.5 adds at most a corner of about 1/T per path.
    CHECK(worst < 4 * tone, "second difference %g, tone alone %g", worst, tone);
    std::printf("    roughness %.2f x the pure tone (a hard switch gives > 100 x)\n", worst / tone);
}

static void testInterpolationGain() {
    // The loop is stable only if interpolation never amplifies any frequency.
    double worst = 0;
    for (int ti = 0; ti <= 100; ++ti) for (int wi = 0; wi <= 1000; ++wi) {
        const double t = ti / 100.0, w = std::numbers::pi * wi / 1000.0;
        std::complex<double> h{};
        for (int k = 0; k < 4; ++k)
            h += catmullRom(k == 0, k == 1, k == 2, k == 3, t) * std::polar(1.0, -w * k);
        worst = std::max(worst, std::abs(h));
    }
    std::printf("    largest gain %.6f\n", worst);
    CHECK(worst <= 1.0 + 1e-9, "gain %.6f", worst);
}

static void testDecayRate() {
    // 80 % feedback at 100 ms loses 1.938 dB per pass, that is 19.38 dB per second.
    AudioEngine e; e.prepare(48000); setAll(e, 100, 80, 20000, 100);
    Buf x = noise(48000 * 5, 0.05f, 9); std::fill(x.begin() + 48000, x.end(), 0.0f);
    Out o; run(e, x, x, o);
    const double slope = (db(rms(&o.l[48000 * 3], 4800)) - db(rms(&o.l[48000 * 2], 4800)));
    CHECK(std::abs(slope - 200 * std::log10(0.8)) < 0.05, "%.3f dB/s", slope);
    std::printf("    %.3f dB/s, theory %.3f\n", slope, 200 * std::log10(0.8));
}

static void testRealtimeSafety() {
    AudioEngine e; e.prepare(96000); const Buf x = noise(4096, 1, 11); Buf a(4096), b(4096);
    const float* in[] = {x.data(), x.data()}; float* out[] = {a.data(), b.data()};
    gAllocations = 0; gCounting = true;
    for (int i = 0; i < 200; ++i) { e.parameters().set(kDelay, float(1 + i * 20)); e.process(in, 2, out, 2, 4096); }
    e.reset(); gCounting = false;
    CHECK(gAllocations == 0, "%ld allocations or frees", gAllocations);
}

static void testThreads() {
    AudioEngine e; e.prepare(48000); std::atomic<bool> stop{false};
    std::thread ui([&] { std::mt19937 g(1); std::uniform_real_distribution<float> u(0, 1);
        while (!stop) for (std::size_t p = 0; p < kNumParams; ++p) e.parameters().set(Param(p), kParameterInfo[p].min + u(g) * (kParameterInfo[p].max - kParameterInfo[p].min)); });
    const Buf x = noise(256, 0.7f, 12); Buf a(256), b(256); long bad = 0;
    const float* in[] = {x.data(), x.data()}; float* out[] = {a.data(), b.data()};
    for (int i = 0; i < 4000; ++i) { e.process(in, 2, out, 2, 256); for (float v : a) bad += !std::isfinite(v); }
    stop = true; ui.join(); CHECK(bad == 0, "%ld", bad);
}

static void testReprepare() {
    const Buf x = noise(30000, 0.5f, 13); Out a, b;
    AudioEngine e; e.prepare(192000); setAll(e, 80, 90, 8000, 70); run(e, x, x, a);
    e.prepare(44100); run(e, x, x, a);
    AudioEngine f; f.prepare(44100); setAll(f, 80, 90, 8000, 70); run(f, x, x, b);
    CHECK(a.l == b.l, "state left over from the old sample rate");
    e.reset(); run(e, x, x, b); CHECK(a.l == b.l, "state left over after reset");
    CHECK(!f.prepare(8000) && !f.prepare(NAN), "bad sample rate accepted");
    run(f, x, x, b); CHECK(rms(b.l.data(), b.l.size()) == 0, "unprepared engine made sound");
}

static void testGovernorAfterDelayChange() {
    // The governor's equilibrium is feedback x target: 1.15 x 0.25 = -10.83 dBFS RMS. It must
    // return there after the loop changes length, which fails if the stored energy is miscounted.
    AudioEngine e; e.prepare(48000); setAll(e, 400, 115, 20000, 100);
    // A chord, because its peaks stay below the safety curve and the limiter. Noise peaks touch
    // both and settle about 0.5 dB lower.
    Buf x(48000 * 2); Out o;
    for (std::size_t i = 0; i < x.size(); ++i)
        for (double hz : {55.0, 220.0, 3520.0}) x[i] += float(0.1 * std::sin(2 * std::numbers::pi * hz * double(i) / 48000));
    run(e, x, x, o);
    const Buf silent(48000 * 18, 0.0f);
    for (float ms : {900.0f, 5000.0f, 150.0f, 400.0f}) {
        e.parameters().set(kDelay, ms);
        run(e, Buf(48000 * 60, 0.0f), Buf(48000 * 60, 0.0f), o); run(e, silent, silent, o); // 18 s = whole loops for all four
        const double level = db(rms(o.l.data(), o.l.size()));
        CHECK(std::abs(level - db(1.15 * 0.25)) < 0.1, "%g ms: %.2f dB", double(ms), level);
        std::printf("    %4g ms loop settles at %.2f dB RMS\n", double(ms), level);
    }
}

// ---- Phase 2: eight lines and their controls ------------------------------------------------
using L = LineParam;
static void only(AudioEngine& e, int line) { for (int i = 0; i < kNumLines; ++i) e.parameters().set(i, L::Enabled, i == line); }
static Buf sine(std::size_t n, double hz, double amp, double fs = 48000) {
    Buf x(n); for (std::size_t i = 0; i < n; ++i) x[i] = float(amp * std::sin(2 * std::numbers::pi * hz * double(i) / fs)); return x;
}
static double toneLevel(const float* x, std::size_t n, double hz, double fs = 48000) {
    std::complex<double> z{}; double w = 0;
    for (std::size_t i = 0; i < n; ++i) { const double h = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * double(i) / double(n)); w += h;
        z += h * double(x[i]) * std::polar(1.0, -2 * std::numbers::pi * hz * double(i) / fs); }
    return 2 * std::abs(z) / w;
}
// Line 1 alone, fully wet, no feedback, transparent; the tests below change one control at a time.
static void plain(AudioEngine& e) { e.prepare(48000); setAll(e, 100, 0, 20000, 100); }

static void testParameterTable() {
    for (std::size_t i = 0; i < kNumParams; ++i) { const auto& a = kParameterInfo[i];
        CHECK(a.min < a.max && a.def >= a.min && a.def <= a.max, "%s", a.name);
        for (std::size_t j = 0; j < i; ++j) CHECK(a.id != kParameterInfo[j].id && parameterKey(a) != parameterKey(kParameterInfo[j]), "duplicate %s", parameterKey(a).c_str()); }
    // Spot checks that the table and the enum have the same order.
    const auto name = [](L p) { return std::string(kParameterInfo[std::size_t(lineParam(4, p))].name); };
    CHECK(name(L::Delay) == "delay" && name(L::Resonance) == "resonance" && name(L::ModRate) == "mod.rate" && name(L::Width) == "width" && name(L::Freeze) == "freeze", "order");
    std::printf("    %zu parameters, all IDs and keys unique\n", kNumParams);
}

static void testLineIndependence() {
    // All eight together must equal the sum of the eight rendered alone.
    const Buf l = noise(48000 * 3, 0.02f, 21), r = noise(48000 * 3, 0.02f, 22); double worst = 0, loudest = 0;
    const auto build = [](AudioEngine& e) { e.prepare(48000); e.parameters().set(Param::Mix, 100); std::mt19937 g(5); std::uniform_real_distribution<float> u(0, 1);
        for (int i = 0; i < kNumLines; ++i) { auto& p = e.parameters(); p.set(i, L::Enabled, 1); p.set(i, L::Delay, 2 + 600 * u(g)); p.set(i, L::Feedback, 110 * u(g));
            p.set(i, L::Pitch, std::round(24 * u(g) - 12)); p.set(i, L::Resonance, 60 * u(g)); p.set(i, L::Saturation, 80 * u(g)); p.set(i, L::ModDepth, 30 * u(g)); p.set(i, L::Width, 200 * u(g)); p.set(i, L::Mix, 100 * u(g)); } };
    Out all; { AudioEngine e; build(e); run(e, l, r, all); }
    std::vector<double> sum(l.size());
    for (int i = 0; i < kNumLines; ++i) { AudioEngine e; build(e); only(e, i); Out o; run(e, l, r, o); CHECK(rms(o.l.data(), o.l.size()) > 1e-4, "line %d silent", i + 1);
        for (std::size_t k = 0; k < sum.size(); ++k) sum[k] += o.l[k]; }
    for (std::size_t k = 0; k < sum.size(); ++k) { worst = std::max(worst, std::abs(sum[k] - all.l[k])); loudest = std::max(loudest, std::abs(double(all.l[k]))); }
    CHECK(loudest < 0.89, "limiter active, test invalid: %g", loudest);
    std::printf("    largest difference %.1f dBFS\n", db(worst)); CHECK(worst < 5e-7, "%g", worst);
}

static void testEveryLineAlike() {
    const Buf x = noise(48000, 0.3f, 23); Out ref;
    for (int i = 0; i < kNumLines; ++i) { AudioEngine e; e.prepare(48000); only(e, i); auto& p = e.parameters();
        p.set(i, L::Delay, 77); p.set(i, L::Feedback, 70); p.set(i, L::Pitch, 7); p.set(i, L::FilterFreq, 3000); p.set(i, L::Resonance, 50); p.set(i, L::Pan, 25); p.set(i, L::ModDepth, 20);
        Out o; run(e, x, x, o); if (i == 0) ref = o; CHECK(o.l == ref.l && o.r == ref.r, "line %d differs", i + 1); }
}

static void testPitch() {
    // Every shift must land on pitch, not only near it.
    for (double cents : {-2400.0, -1200.0, -700.0, 35.0, 400.0, 1200.0, 2400.0}) {
        AudioEngine e; plain(e); const double st = std::trunc(cents / 100); e.parameters().set(0, L::Pitch, float(st)); e.parameters().set(0, L::FinePitch, float(cents - 100 * st));
        const Buf x = sine(48000 * 6, 440, 0.5); Out o; run(e, x, x, o); const double hz = 440 * std::exp2(cents / 1200);
        // Phase advance between two long windows gives the frequency far more finely than an FFT bin.
        const auto phase = [&](std::size_t at) { std::complex<double> z{}; for (std::size_t i = 0; i < 96000; ++i) z += double(o.l[at + i]) * (0.5 - 0.5 * std::cos(2 * std::numbers::pi * double(i) / 96000)) * std::polar(1.0, -2 * std::numbers::pi * hz * double(at + i) / 48000); return z; };
        const double off = std::arg(phase(96000) / phase(48000)) / (2 * std::numbers::pi), err = 1200 * std::log2((hz + off) / hz), level = db(toneLevel(&o.l[48000], 192000, hz) / 0.5);
        CHECK(std::abs(err) < 1 && level > -1, "%g cents: error %.3f cents, level %.2f dB", cents, err, level);
    }
    double worst = 0;
    for (double f : {82.4, 233.0, 440.0, 1010.0, 3300.0}) { AudioEngine e; plain(e); e.parameters().set(0, L::Pitch, 12); const Buf x = sine(48000 * 4, f, 0.5); Out o; run(e, x, x, o);
        double inBand = 0, total = 0; for (int k = -200; k <= 200; ++k) { const double v = toneLevel(&o.l[48000], 96000, 2 * f + k * 0.5); total += v * v; if (std::abs(k) <= 2) inBand += v * v; } worst = std::max(worst, 1 - inBand / total); }
    std::printf("    at most %.2f %% of the energy strays from the shifted note\n", 100 * worst); CHECK(worst < 0.02, "%g", worst);
}

static void testFilter() {
    const auto gain = [](double f, float cut, float res) { AudioEngine e; plain(e); e.parameters().set(kFilter, cut); e.parameters().set(0, L::Resonance, res);
        const Buf x = sine(48000 * 3, f, 0.5); Out o; run(e, x, x, o); return db(toneLevel(&o.l[48000], 48000, f) / 0.5); };
    CHECK(std::abs(gain(1000, 1000, 0) + 3.01) < 0.03, "cutoff %.3f", gain(1000, 1000, 0));
    CHECK(std::abs(gain(100, 1000, 0)) < 0.03, "passband"); CHECK(gain(8000, 1000, 0) < -36, "slope %.2f", gain(8000, 1000, 0));
    double hottest = -99; for (float res : {30.0f, 70.0f, 100.0f}) for (double f = 700; f < 1200; f += 20) hottest = std::max(hottest, gain(f, 1000, res));
    CHECK(hottest < 0.02 && hottest > -0.3, "resonant peak %.3f dB", hottest); CHECK(gain(1000, 1000, 100) - gain(100, 1000, 100) > 20, "resonance too weak");
}

static void testSaturation() {
    double prev = -9; for (int i = -3000; i <= 3000; ++i) { const double x = i / 1000.0, y = SaturationProcessor::shape(SaturationType::Soft, x, 8); CHECK(std::abs(y) <= std::abs(x) && y >= prev, "x %g", x); prev = y; }
    AudioEngine e; plain(e); e.parameters().set(0, L::Saturation, 100); const Buf x = sine(96000, 500, 0.5); Out o; run(e, x, x, o);
    const double third = db(toneLevel(&o.l[48000], 48000, 1500) / toneLevel(&o.l[48000], 48000, 500));
    CHECK(third > -12, "third harmonic %.1f dB", third); std::printf("    third harmonic %.1f dB at full saturation\n", third);
}

static void testStereoControls() {
    const Buf l = sine(48000, 500, 0.4), r = sine(48000, 900, 0.4);
    const auto render = [&](L p, float v) { AudioEngine e; plain(e); e.parameters().set(0, p, v); Out o; run(e, l, r, o); return o; };
    const auto lev = [](const Buf& b, double f) { return toneLevel(&b[24000], 24000, f); };
    Out o = render(L::Pan, -100); CHECK(lev(o.l, 500) > 0.39 && rms(&o.r[24000], 24000) == 0, "pan left");
    o = render(L::Pan, 100); CHECK(lev(o.r, 900) > 0.39 && rms(&o.l[24000], 24000) == 0, "pan right");
    o = render(L::Width, 0); CHECK(o.l == o.r && std::abs(lev(o.l, 500) - 0.2) < 1e-3, "mono");
    o = render(L::Width, 200); CHECK(std::abs(lev(o.l, 500) - 0.6) < 1e-3 && std::abs(lev(o.l, 900) - 0.2) < 1e-3, "wide %g %g", lev(o.l, 500), lev(o.l, 900));
    o = render(L::OutputLevel, -6); CHECK(std::abs(db(lev(o.l, 500) / 0.4) + 6) < 0.01, "output level");
    o = render(L::InputLevel, -6); CHECK(std::abs(db(lev(o.l, 500) / 0.4) + 6) < 0.01, "input level");
    AudioEngine e; plain(e); e.parameters().set(0, L::Mix, 0); Buf click(9600); click[0] = 0.5f; Out d; run(e, click, click, d);
    CHECK(std::abs(d.l[std::size_t(e.latencySamples())]) > 0.49 && std::abs(d.l[std::size_t(4800 + e.latencySamples())]) < 1e-3, "line dry/wet");
}

static void testModulation() {
    // Vibrato from a sine sweep of the delay: peak pitch deviation is 2 pi x rate x depth.
    AudioEngine e; plain(e); e.parameters().set(0, L::ModDepth, 25); e.parameters().set(0, L::ModRate, 2); // 2 ms, 2 Hz
    const Buf x = sine(48000 * 4, 500, 0.5); Out o; run(e, x, x, o); double lo = 1e9, hi = 0, last = 0;
    for (std::size_t i = 48000; i < o.l.size(); ++i) if (o.l[i - 1] < 0 && o.l[i] >= 0) { const double t = double(i) - double(o.l[i]) / (double(o.l[i]) - o.l[i - 1]);
        if (last > 0) { lo = std::min(lo, 48000 / (t - last)); hi = std::max(hi, 48000 / (t - last)); } last = t; }
    const double expected = 500 * 2 * std::numbers::pi * 2 * 0.002;
    CHECK(std::abs(hi - 500 - expected) < 0.3 && std::abs(500 - lo - expected) < 0.3, "%.2f / %.2f Hz, theory %.2f", hi - 500, 500 - lo, expected);
    std::printf("    vibrato +%.2f / -%.2f Hz, theory %.2f\n", hi - 500, 500 - lo, expected);
}

static void testMuteSolo() {
    const Buf x = noise(24000, 0.05f, 25), silent(24000, 0.0f);
    const auto level = [&](std::initializer_list<std::pair<Param, float>> sets) { AudioEngine e; e.prepare(48000); e.parameters().set(Param::Mix, 100);
        for (int i = 0; i < 3; ++i) { e.parameters().set(i, L::Enabled, 1); e.parameters().set(i, L::Delay, float(20 + i)); e.parameters().set(i, L::Feedback, 0); e.parameters().set(i, L::Pan, 0); e.parameters().set(i, L::FilterFreq, 20000); }
        for (auto [p, v] : sets) e.parameters().set(p, v); Out o; run(e, x, x, o); return rms(&o.l[4800], 19200); };
    const double three = level({}), two = level({{lineParam(1, L::Mute), 1.0f}}), solo = level({{lineParam(2, L::Solo), 1.0f}}), both = level({{lineParam(2, L::Solo), 1.0f}, {lineParam(2, L::Mute), 1.0f}});
    CHECK(std::abs(db(two / three) - 10 * std::log10(2.0 / 3)) < 0.3 && std::abs(db(solo / three) - 10 * std::log10(1.0 / 3)) < 0.3 && both == 0, "%g %g %g %g", three, two, solo, both);
    // A muted loop keeps running and is still there when unmuted.
    AudioEngine e; e.prepare(48000); setAll(e, 100, 100, 20000, 100); Out o; run(e, x, x, o); const double before = rms(o.l.data() + 12000, 12000);
    e.parameters().set(0, L::Mute, 1); run(e, silent, silent, o); CHECK(rms(&o.l[4800], 19200) == 0, "mute leaks"); e.parameters().set(0, L::Mute, 0); run(e, silent, silent, o);
    CHECK(rms(&o.l[12000], 12000) > 0.3 * before, "loop lost while muted");
}

static void testFreeze() {
    AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 50); p.set(0, L::Saturation, 60); p.set(0, L::Pitch, 5);
    Out o; const Buf x = noise(48000, 0.4f, 26); run(e, x, x, o); p.set(0, L::Freeze, 1); run(e, x, x, o); p.set(0, L::Pitch, 0); run(e, x, x, o);
    const Buf other = noise(48000 * 60, 0.4f, 27); run(e, other, other, o); long diff = 0; const std::size_t d = 4800, end = o.l.size();
    for (std::size_t i = end - d; i < end; ++i) diff += o.l[i] != o.l[i - d * 500]; // 500 repeats earlier
    CHECK(diff == 0 && rms(&o.l[end - d], d) > 0.01, "%ld samples changed", diff);
    p.set(0, L::Freeze, 0); const Buf silent(48000 * 5, 0.0f); run(e, silent, silent, o); CHECK(rms(&o.l[48000 * 4], 48000) < 1e-5, "does not release");
}

static void testEnable() {
    AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 3000); p.set(kFeedback, 100); Out o; const Buf x = noise(48000 * 4, 0.4f, 28), silent(48000 * 4, 0.0f);
    run(e, x, x, o); p.set(0, L::Enabled, 0); run(e, silent, silent, o); CHECK(rms(&o.l[4800], 48000) == 0, "still audible when off");
    p.set(0, L::Enabled, 1); run(e, silent, silent, o); CHECK(rms(o.l.data(), o.l.size()) == 0, "old sound came back");
    run(e, x, x, o); p.set(0, L::Enabled, 0); run(e, Buf(1200, 0.0f), Buf(1200, 0.0f), o); p.set(0, L::Enabled, 1); run(e, silent, silent, o); // back on before clearing finished
    // The input's own 5 Hz filter still settles after the noise stops, so compare with the level before.
    CHECK(rms(&o.l[4800], 48000 * 3) < 0.005, "old sound came back after a quick off/on: %g", rms(&o.l[4800], 48000 * 3)); run(e, x, x, o); CHECK(rms(&o.l[48000 * 3 + 9600], 24000) > 0.05, "line did not restart");
}

static void testLineClicks() {
    // Every control jumps across its range while a pure tone plays.
    const Buf x = sine(48000 * 3, 200, 0.3); const double tone = 0.3 * std::pow(2 * std::numbers::pi * 200 / 48000, 2);
    double worst = 0; std::string which;
    for (std::size_t k = 0; k < kNumLineParams; ++k) { const auto p = L(k); const auto& info = kParameterInfo[std::size_t(lineParam(0, p))];
        if (p == L::Saturation || p == L::InputLevel || p == L::OutputLevel) continue; // change the tone itself; ramps covered above
        AudioEngine e; plain(e); e.parameters().set(kDelay, 200); Buf y(x.size()); Buf z(x.size());
        for (std::size_t s = 0; s < x.size(); s += 480) { const std::size_t b = s / 480;
            if (b == 120) e.parameters().set(0, p, info.min); if (b == 170) e.parameters().set(0, p, info.max); if (b == 220) e.parameters().set(0, p, info.def);
            if (p == L::ModRate || p == L::ModDepth) { e.parameters().set(0, L::ModRate, p == L::ModRate ? e.parameters().get(0, p) : 2.0f); if (p == L::ModRate) e.parameters().set(0, L::ModDepth, 5); }
            const float* in[] = {&x[s], &x[s]}; float* out[] = {&y[s], &z[s]}; e.process(in, 2, out, 2, 480); }
        double d2 = 0; for (std::size_t i = 48000; i < y.size(); ++i) d2 = std::max(d2, std::abs(double(y[i]) - 2.0 * y[i - 1] + y[i - 2]));
        // Pitch +24 legitimately raises the tone four times, and curvature by sixteen.
        const double allowed = p == L::Pitch ? 24 : (p == L::Width ? 3 : 6);
        CHECK(d2 < allowed * tone, "%s: %.1f x the pure tone", info.name, d2 / tone); if (p != L::Pitch && d2 > worst) { worst = d2; which = info.name; } }
    std::printf("    roughest: %s, %.2f x the pure tone\n", which.c_str(), worst / tone);
}

// ---- Phase 3: the matrix --------------------------------------------------------------------
// All lines on, transparent, no feedback, silent output and closed input; tests open what they need.
static void bare(AudioEngine& e, double fs = 48000) { e.prepare(fs); auto& p = e.parameters(); p.set(Param::Mix, 100); clearSends(p);
    for (int i = 0; i < kNumLines; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::InputLevel, -60); p.set(i, L::Mute, 1); p.set(i, L::Feedback, 0); p.set(i, L::FilterFreq, 20000); p.set(i, L::Pan, 0); p.set(i, L::Delay, float(20 + 3 * i)); } }
static void openAll(ParameterStore& p) { for (int i = 0; i < kNumLines; ++i) { p.set(i, L::InputLevel, 0); p.set(i, L::Mute, 0); p.set(i, L::OutputLevel, -9); } }

static void testEveryConnection() {
    // Input only into one line, listen only to another: silent unless exactly that connection is open.
    Buf x(9600); x[0] = 0.5f; int good = 0;
    for (int from = 0; from < kNumLines; ++from) for (int to = 0; to < kNumLines; ++to) {
        AudioEngine e; bare(e); auto& p = e.parameters(); p.set(from, L::InputLevel, 0); p.set(to, L::Mute, 0); Out o;
        if (from != to) { run(e, x, x, o); CHECK(rms(o.l.data(), o.l.size()) == 0, "%d reaches %d without a connection", from + 1, to + 1); e.reset(); }
        p.set(sendParam(from, to), -50); run(e, x, x, o);
        // Two delays in series, and the polarity follows the sign.
        const auto pos = std::size_t(48 * (20 + 3 * from) + 48 * (20 + 3 * to) + e.latencySamples());
        const double want = -0.25 * (1 - OnePole::coefficient(5, 48000)); good += std::abs(o.l[pos] - want) < 5e-4; // the first echo's faint 5 Hz tail reaches 2e-4
        CHECK(std::abs(o.l[pos] - want) < 5e-4, "%d to %d: %g, expected %g", from + 1, to + 1, double(o.l[pos]), want);
    }
    std::printf("    %d of 64 connections correct in time, level and polarity\n", good);
}

static void testSerialParallel() {
    Buf x(48000); x[0] = 0.5f; const double first = 0.5 * (1 - OnePole::coefficient(5, 48000));
    { AudioEngine e; bare(e); const int order[] = {4, 0, 7, 2}; routeSerial(e.parameters(), order, 80); Out o; run(e, x, x, o);
      std::size_t hits = 0; for (float v : o.l) hits += std::abs(v) > 0.01f; const auto pos = std::size_t(48 * (32 + 20 + 41 + 26) + e.latencySamples());
      CHECK(hits == 1 && std::abs(o.l[pos] - first * 0.512) < 1e-4, "serial: %zu echoes, %g", hits, double(o.l[pos])); }
    { AudioEngine e; bare(e); for (int i = 0; i < kNumLines; ++i) e.parameters().set(i, L::OutputLevel, 0); routeParallel(e.parameters()); Out o; run(e, x, x, o);
      // Looser: each echo also sits on the faint 5 Hz tails of the ones before it.
      for (int i = 0; i < kNumLines; ++i) CHECK(std::abs(o.l[std::size_t(48 * (20 + 3 * i) + e.latencySamples())] - first) < 5e-3, "parallel line %d", i + 1); }
}

static void testGrouping() {
    MatrixGains m{}; m[1][0] = 1; m[2][1] = 1; m[0][2] = 1; m[3][2] = 1; m[5][4] = 1; m[4][5] = -1; m[6][6] = 1; // 0>1>2>0, 2>3, 4<>5, 6 alone
    const auto g = FeedbackMatrix::findGroups(m, 0xFF);
    CHECK(g[0] == 7 && g[1] == 7 && g[2] == 7 && g[3] == 8 && g[4] == 48 && g[5] == 48 && g[6] == 64 && g[7] == 128, "groups");
    CHECK(FeedbackMatrix::findGroups(m, 0xFD)[0] == 1, "a frozen or disabled line must break the loop");
    CHECK(std::abs(FeedbackMatrix::gainBound(m, 7) - 1) < 1e-4, "ring %g", FeedbackMatrix::gainBound(m, 7));
    MatrixGains full; for (auto& r : full) r.fill(-0.5); CHECK(std::abs(FeedbackMatrix::gainBound(full, 0xFF) - 4) < 1e-6, "full");
    MatrixGains two{}; two[0][0] = 0.5; two[1][1] = 0.2; two[0][1] = 0.6; two[1][0] = 0.4; const double root = 0.35 + std::sqrt(0.0225 + 0.24);
    CHECK(std::abs(FeedbackMatrix::gainBound(two, 3) - root) < 1e-5, "2 x 2: %g, exact %g", FeedbackMatrix::gainBound(two, 3), root);
}

static void testChainUngoverned() {
    // No way back means no growth, so a loud signal must pass three lines at full level.
    AudioEngine e; bare(e); const int order[] = {0, 1, 2}; routeSerial(e.parameters(), order); const Buf x = sine(96000, 500, 0.8); Out o; run(e, x, x, o);
    CHECK(std::abs(toneLevel(&o.l[48000], 48000, 500) / 0.8 - 1) < 1e-3, "level %g", toneLevel(&o.l[48000], 48000, 500)); CHECK(e.governorGain() == 1.0f, "governor active");
}

static void house(ParameterStore& p, float scale) { // I - 2/8: lossless at scale 1, every line feeds every line
    for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) if (to != from) p.set(sendParam(from, to), -25 * scale); }
static void testDecayBelowUnity() {
    // A lossless matrix scaled by 0.9: per pass energy drops by 0.915 dB; with equal delays the rate is exact.
    AudioEngine e; bare(e); auto& p = e.parameters(); openAll(p); house(p, 0.9f);
    // The diagonal of the matrix is +75 %, which the Feedback control covers.
    for (int i = 0; i < kNumLines; ++i) { p.set(i, L::Feedback, 67.5f); p.set(i, L::Delay, 50); }
    Buf x = noise(48000 * 3, 0.05f, 40); std::fill(x.begin() + 24000, x.end(), 0.0f); Out o; run(e, x, x, o);
    const double rate = db(rms(&o.l[48000 * 2], 2400)) - db(rms(&o.l[48000], 2400)), want = 20 * 20 * std::log10(0.9);
    CHECK(std::abs(rate - want) < 0.05, "%.3f dB/s, theory %.3f", rate, want); std::printf("    %.3f dB/s, theory %.3f\n", rate, want);
}

static void testRandomMatrices() {
    long bad = 0; double worst = 0, loud = -99, quiet = 99, dead = -999; int sustaining = 0;
    for (unsigned seed = 0; seed < 300; ++seed) {
        std::mt19937 g(seed); std::uniform_real_distribution<float> u(0, 1); AudioEngine e; bare(e, kRates[seed % 2]); auto& p = e.parameters(); openAll(p); p.set(Param::OutputLevel, -12);
        const float density = u(g); const int kind = int(seed % 3); MatrixGains m{}; // 0 any sign, 1 all positive, 2 scaled below unity
        for (int to = 0; to < kNumLines; ++to) { p.set(to, L::Delay, std::exp(u(g) * 6.5f)); for (int from = 0; from < kNumLines; ++from) if (u(g) < density) m[std::size_t(to)][std::size_t(from)] = kind == 0 ? 2.4 * u(g) - 1.2 : 1.2 * u(g); }
        double bound = 0; for (unsigned grp : FeedbackMatrix::findGroups(m, 0xFF)) bound = std::max(bound, FeedbackMatrix::gainBound(m, grp));
        if (kind == 2 && bound > 0) for (auto& r : m) for (auto& v : r) v *= 0.8 / std::max(bound, 0.8);
        for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) p.set(sendParam(from, to), float(100 * m[std::size_t(to)][std::size_t(from)]));
        const Buf x = noise(24000, 0.5f, seed), silent(48000 * 10, 0.0f); Out o; run(e, x, x, o); for (float v : o.l) { bad += !std::isfinite(v); worst = std::max(worst, std::abs(double(v))); }
        run(e, silent, silent, o); for (float v : o.l) { bad += !std::isfinite(v); worst = std::max(worst, std::abs(double(v))); }
        const double end = db(rms(&o.l[48000 * 8], 96000));
        if (kind == 1 && bound > 1.3) { ++sustaining; loud = std::max(loud, end); quiet = std::min(quiet, end); }
        if (kind == 2) dead = std::max(dead, end);
    }
    CHECK(bad == 0 && worst <= double(float(AudioEngine::kOutputCeiling)), "%ld, peak %g", bad, worst); CHECK(sustaining > 40 && quiet > -40, "%d sustained, quietest %.1f", sustaining, quiet); CHECK(dead < -45, "a network below unity still sounds: %.1f", dead);
    std::printf("    300 networks bounded; %d self-sustaining ones settle at %.1f to %.1f dB; loudest one below unity after 10 s: %.0f dB\n", sustaining, quiet, loud, dead);
}

static void testMatrixBlocksAndClicks() {
    const auto build = [](AudioEngine& e) { bare(e); auto& p = e.parameters(); openAll(p); std::mt19937 g(77); std::uniform_real_distribution<float> u(-60, 60);
        for (int a = 0; a < kNumLines; ++a) for (int b = 0; b < kNumLines; ++b) p.set(sendParam(a, b), u(g)); p.set(3, L::Pitch, 7); p.set(5, L::ModDepth, 40); };
    const Buf x = noise(48000, 0.3f, 41); Out ref; { AudioEngine e; build(e); run(e, x, x, ref, 48000); }
    for (int block : {1, 33, 64, 500}) { AudioEngine e; build(e); Out o; run(e, x, x, o, block); CHECK(o.l == ref.l && o.r == ref.r, "block %d changed the sound", block); }
    // Rewire everything while a pure tone circulates below unity.
    AudioEngine e; bare(e); auto& p = e.parameters(); openAll(p); for (int i = 0; i < kNumLines; ++i) p.set(i, L::Delay, 100); const Buf tone = sine(48000 * 6, 200, 0.1); Buf y(tone.size()), z(tone.size()); std::mt19937 g(3); std::uniform_real_distribution<float> u(0, 12);
    for (std::size_t s = 0; s < tone.size(); s += 480) { if (s % 4800 == 0) for (int a = 0; a < kNumLines; ++a) for (int b = 0; b < kNumLines; ++b) p.set(sendParam(a, b), u(g) > 8 ? u(g) : 0);
        const float* in[] = {&tone[s], &tone[s]}; float* out[] = {&y[s], &z[s]}; e.process(in, 2, out, 2, 480); }
    double d2 = 0, top = 0; for (std::size_t i = 48000; i < y.size(); ++i) { d2 = std::max(d2, std::abs(double(y[i]) - 2.0 * y[i - 1] + y[i - 2])); top = std::max(top, std::abs(double(y[i]))); }
    const double pure = top * std::pow(2 * std::numbers::pi * 200 / 48000, 2); CHECK(d2 < 3 * pure, "roughness %.1f", d2 / pure); std::printf("    60 complete rewirings: roughness %.2f x the pure tone\n", d2 / pure);
}

static void testRegroupLoud() {
    // Two loud self-sustaining lines are joined and separated again; the level must stay controlled throughout.
    AudioEngine e; bare(e); auto& p = e.parameters(); for (int i : {0, 1}) { p.set(i, L::InputLevel, 0); p.set(i, L::Mute, 0); p.set(i, L::Feedback, 115); p.set(i, L::Delay, float(150 + 70 * i)); } p.set(Param::OutputLevel, -12);
    const Buf x = noise(48000, 0.3f, 42), silent(48000 * 3, 0.0f); Out o; run(e, x, x, o); double lo = 99, hi = -99;
    for (int k = 0; k < 12; ++k) { p.set(sendParam(0, 1), k % 2 ? 0.0f : 40.0f); p.set(sendParam(1, 0), k % 2 ? 0.0f : 40.0f); run(e, silent, silent, o); if (k < 2) continue; for (std::size_t i = 0; i + 4800 <= o.l.size(); i += 4800) { const double v = db(rms(&o.l[i], 4800)); lo = std::min(lo, v); hi = std::max(hi, v); } }
    CHECK(hi < -12 && lo > -30, "%.1f to %.1f", lo, hi); std::printf("    level stays between %.1f and %.1f dB\n", lo, hi);
}

// ---- Phase 4a: filter types, distortion, resonators -----------------------------------------
static void testFilterTypes() {
    const auto gain = [](FilterType type, double f, float res) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFilter, 1000); p.set(0, L::FilterType, float(int(type))); p.set(0, L::Resonance, res);
        const Buf x = sine(48000 * 3, f, 0.5); Out o; run(e, x, x, o); return db(toneLevel(&o.l[96000], 48000, f) / 0.5); };
    using F = FilterType;
    CHECK(gain(F::Highpass, 100, 0) < -36 && std::abs(gain(F::Highpass, 8000, 0)) < 0.05, "high-pass");
    CHECK(std::abs(gain(F::Bandpass, 1000, 50)) < 0.05 && gain(F::Bandpass, 100, 50) < -20 && gain(F::Bandpass, 9000, 50) < -20, "band-pass");
    CHECK(gain(F::Notch, 1000, 50) < -60 && std::abs(gain(F::Notch, 100, 50)) < 0.3, "notch");
    CHECK(std::abs(gain(F::Comb, 2000, 90)) < 0.3 && gain(F::Comb, 1500, 90) < -15, "comb");
    CHECK(gain(F::Twin, 1000, 80) > -7 && gain(F::Twin, 2700, 80) > -7 && gain(F::Twin, 1640, 80) < -12, "twin");
    double highest = -99; for (int t = 0; t < int(F::Count); ++t) for (float res : {0.0f, 60.0f, 100.0f}) for (double f : {250.0, 500.0, 900.0, 1000.0, 1100.0, 2000.0, 2700.0, 5000.0}) highest = std::max(highest, gain(F(t), f, res));
    CHECK(highest < 0.02, "a filter amplifies: %.3f dB", highest);
}

static void testDistortionTypes() {
    using S = SaturationType;
    for (int t = 0; t < int(S::Count); ++t) for (double drive : {0.0, 0.1, 1.0, 8.0}) for (int i = -4000; i <= 4000; ++i) { const double x = i / 1000.0;
        CHECK(std::abs(SaturationProcessor::shape(S(t), x, drive)) <= std::abs(x) * (1 + 1e-12), "type %d drive %g raises %g", t, drive, x); }
    // The fifth harmonic of 7 kHz lies at 35 kHz and folds back to 13 kHz at 48 kHz.
    const auto alias = [](float over) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(Param::Oversampling, over); p.set(0, L::Saturation, 100); p.set(0, L::SaturationType, float(int(S::Hard)));
        const Buf x = sine(96000, 7000, 0.5); Out o; run(e, x, x, o); return db(toneLevel(&o.l[48000], 48000, 13000) / toneLevel(&o.l[48000], 48000, 7000)); };
    const double off = alias(0), best = alias(3); CHECK(best < off - 25, "aliasing %.1f dB off, %.1f dB at 8x", off, best); std::printf("    fold-back %.1f dB without, %.1f dB with 8x oversampling\n", off, best);
}

static void testOversamplingKeepsTime() {
    // Almost clean drive: every factor must give the same echo times, and a held loop must not lose treble.
    for (float over : {0.0f, 1.0f, 2.0f, 3.0f}) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(Param::Oversampling, over); p.set(0, L::Saturation, 1); p.set(kFeedback, 100); p.set(kDelay, 100);
        Buf x(48000 * 20); x[0] = 0.01f; Out o; run(e, x, x, o);
        for (std::size_t n : {std::size_t(1), std::size_t(2), std::size_t(150)}) { const auto at = n * 4800 + std::size_t(e.latencySamples()); CHECK(std::abs(o.l[at] / 0.01 - 1) < 0.01, "%gx, echo %zu: %g", std::exp2(double(over)), n, o.l[at] / 0.01); } }
}

static void testResonator() {
    for (int model = 0; model < int(ResonatorModel::Count); ++model) {
        AudioEngine e; plain(e); auto& p = e.parameters(); p.set(0, L::Resonator, 100); p.set(0, L::ResonatorModel, float(model)); p.set(0, L::ResonatorTune, 440); p.set(0, L::ResonatorDecay, 1);
        Buf x(48000 * 3); x[0] = 0.5f; Out o; run(e, x, x, o); const double early = toneLevel(&o.l[9600], 9600, 440), late = toneLevel(&o.l[9600 + 24000], 9600, 440);
        const double fall = db(early / late); CHECK(early > 1e-4 && fall > 20 && fall < 40, "model %d fades %.1f dB in half a second, expected about 30", model, fall);
        p.set(kFeedback, 100); p.set(0, L::ResonatorDecay, 20); const Buf hit = noise(24000, 0.3f, 60), silent(48000 * 20, 0.0f); run(e, hit, hit, o); run(e, silent, silent, o);
        CHECK(rms(&o.l[48000 * 19], 48000) <= rms(&o.l[48000 * 2], 48000) * 1.05, "model %d grows at 100 %% feedback", model);
        CHECK(rms(&o.l[48000 * 19], 48000) > 0.1 * rms(&o.l[48000 * 2], 48000), "model %d dies at 100 %% feedback", model);
    }
}

// ---- Phase 4b: time, grains, spectrum, space, master ----------------------------------------
static double bestMatch(const Buf& a, std::size_t ia, const Buf& b, std::size_t ib, std::size_t n) { // correlation, 1 = same shape
    double ab = 0, aa = 1e-30, bb = 1e-30; for (std::size_t i = 0; i < n; ++i) { ab += double(a[ia + i]) * b[ib + i]; aa += double(a[ia + i]) * a[ia + i]; bb += double(b[ib + i]) * b[ib + i]; } return ab / std::sqrt(aa * bb); }

static void testTime() {
    const Buf x = noise(48000 * 6, 0.3f, 70);
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(0, L::Time, 100); p.set(0, L::TimeSpeed, 100); Out o; run(e, x, x, o);
      const double m = bestMatch(o.l, 96000 + 9600 + std::size_t(e.latencySamples()), x, 96000, 48000); CHECK(m > 0.999, "normal speed changes the sound: %g", m); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(0, L::Time, 100); p.set(0, L::TimeSpeed, -100); p.set(0, L::TimeSegment, 200); Out o; run(e, x, x, o);
      double best = 0; const std::size_t n = 2400; // some 50 ms of the output must be the input played backwards
      Buf back(x.rbegin(), x.rend()); for (std::size_t at = 90000; at < 91200; at += 1200) for (std::size_t c = 0; c + n < back.size(); ++c) { double ab = 0; for (std::size_t i = 0; i < n; i += 16) ab += double(o.l[at + i]) * back[c + i]; if (std::abs(ab) > 0.5) best = std::max(best, bestMatch(o.l, at, back, c, n)); }
      CHECK(best > 0.95, "not reversed: %g", best); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(0, L::Time, 100); p.set(0, L::TimeSpeed, 50); const Buf t = sine(48000 * 5, 440, 0.4); Out o; run(e, t, t, o);
      const double level = toneLevel(&o.l[96000], 96000, 440) / 0.4; CHECK(level > 0.95, "stretching damages a steady tone: %g", level); }
}

static void testGrains() {
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(0, L::Grain, 100); p.set(0, L::GrainSpray, 0); p.set(0, L::GrainDensity, 60); p.set(0, L::GrainSize, 100); const Buf x = noise(96000, 0.3f, 71); Out o; run(e, x, x, o);
      const double m = bestMatch(o.l, 48000 + 9600 + std::size_t(e.latencySamples()), x, 48000, 30000); CHECK(m > 0.99, "without spray the grains must rebuild the loop: %g", m); }
    { double level[3]; int k = 0; for (float density : {10.0f, 40.0f, 100.0f}) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 500); p.set(0, L::Grain, 100); p.set(0, L::GrainSpray, 400); p.set(0, L::GrainDensity, density); p.set(0, L::GrainSize, 120); const Buf x = noise(48000 * 5, 0.3f, 72); Out o; run(e, x, x, o); level[k++] = db(rms(&o.l[96000], 96000) / rms(x.data(), 96000)); }
      std::printf("    cloud level at 10, 40, 100 grains per second: %.1f, %.1f, %.1f dB\n", level[0], level[1], level[2]); CHECK(std::abs(level[2]) < 1.5 && level[0] > -9, "density changes loudness"); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(0, L::Pitch, 12); p.set(0, L::Grain, 100); p.set(0, L::GrainDensity, 40); const Buf x = sine(48000 * 3, 500, 0.4); Out o; run(e, x, x, o);
      double up = 0, down = 0; for (int f = -12; f <= 12; ++f) { up += std::pow(toneLevel(&o.l[48000], 48000, 1000 + 2 * f), 2); down += std::pow(toneLevel(&o.l[48000], 48000, 500 + 2 * f), 2); } CHECK(up > 100 * down, "grains ignore pitch"); }
}

static void testSpectral() {
    for (double fs : {48000.0, 96000.0}) { // neutral: the loop keeps its time and its sound
        AudioEngine e; e.prepare(fs); setAll(e, 300, 100, 20000, 100); auto& p = e.parameters(); p.set(0, L::Spectral, 100); Buf x = noise(std::size_t(fs * 3), 0.05f, 73); std::fill(x.begin() + long(fs * 0.25), x.end(), 0.0f); Out o; run(e, x, x, o);
        const auto d = std::size_t(0.3 * fs), lat = std::size_t(e.latencySamples()), n = std::size_t(0.25 * fs); for (std::size_t k : {std::size_t(1), std::size_t(8)}) { const double m = bestMatch(o.l, k * d + lat, x, 0, n), g = rms(&o.l[k * d + lat], n) / rms(x.data(), n); CHECK(m > 0.999 && std::abs(g - 1) < 0.01, "pass %zu at %g Hz: match %g, level %g", k, fs, m, g); } }
    { AudioEngine e; setAll(e, 400, 100, 20000, 100); e.prepare(48000); auto& p = e.parameters(); p.set(0, L::Spectral, 100); p.set(0, L::SpectralSmear, 100); Buf x = noise(48000 * 2, 0.1f, 76), silent(48000 * 60, 0.0f); Out o; run(e, x, x, o); run(e, silent, silent, o);
      const double a = db(rms(&o.l[48000 * 4], 96000)), b = db(rms(&o.l[48000 * 57], 96000)); CHECK(b - a > -12 && b - a < 1, "a smeared 100 %% loop went from %.1f to %.1f dB in a minute", a, b); std::printf("    smeared 100 %% loop: %.1f dB, a minute later %.1f dB\n", a, b); }
    const double bin = 48000.0 / 2048;
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(0, L::Spectral, 100); p.set(0, L::SpectralShift, 300); const Buf x = sine(48000 * 4, 1000, 0.4); Out o; run(e, x, x, o); const double hz = 1000 + std::round(300 / bin) * bin; const double g = toneLevel(&o.l[96000], 48000, hz) / 0.4;
      CHECK(g > 0.9 && toneLevel(&o.l[96000], 48000, 1000) < 0.01, "shift: level %g", g); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(0, L::Spectral, 100); const Buf x = sine(48000 * 3, 700, 0.3), silent(48000 * 30, 0.0f); Out o; run(e, x, x, o); p.set(0, L::SpectralFreeze, 1); run(e, x, x, o); run(e, silent, silent, o);
      const double a = toneLevel(&o.l[48000], 48000, 700), b = toneLevel(&o.l[48000 * 28], 48000, 700); CHECK(a > 0.25 && std::abs(b / a - 1) < 0.02, "spectral freeze: %g then %g", a, b);
      p.set(0, L::SpectralFreeze, 0); run(e, silent, silent, o); CHECK(rms(&o.l[96000], 48000) < 1e-6, "freeze does not release"); }
}

static void testSpace() {
    { SpaceProcessor s; s.prepare(48000); SpaceProcessor::Settings v; v.diffusion = 1; v.swirl = 0.37; s.apply(v, true); double e = 0; for (int i = 0; i < 48000 * 4; ++i) { const Stereo y = s.inLoop({i == 0 ? 1.0 : 0.0, 0}); e += y.l * y.l + y.r * y.r; } CHECK(std::abs(e - 1) < 1e-6, "diffusion and swirl must keep all energy: %g", e); }
    { SpaceProcessor s; s.prepare(48000); SpaceProcessor::Settings v; v.distance = 1; s.apply(v, true); double e = 0; for (int i = 0; i < 9600; ++i) { const double t = 0.5 * std::sin(i * 0.02); const Stereo y = s.atOutput({t, t}); if (i > 4800) e = std::max(e, std::abs(y.l)); } CHECK(e > 0.08 && e < 0.13, "distance level %g", e); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(0, L::Movement, 100); p.set(0, L::MoveRate, 1); const Buf x = sine(48000 * 3, 500, 0.3); Out o; run(e, x, x, o); double lo = 9, hi = 0; for (std::size_t i = 48000; i + 2400 < o.l.size(); i += 2400) { const double v = rms(&o.l[i], 2400) / (rms(&o.r[i], 2400) + 1e-9); lo = std::min(lo, v); hi = std::max(hi, v); } CHECK(lo < 0.1 && hi > 10, "movement %g to %g", lo, hi); }
}

static void testNothingAmplifies() {
    // Below 90 % feedback the governor is off. If any setting of the new modules added energy, some
    // of these loops would grow or hang instead of fading out.
    double worst = -999; for (unsigned seed = 0; seed < 60; ++seed) { std::mt19937 g(seed); std::uniform_real_distribution<float> u(0, 1); AudioEngine e; e.prepare(48000); setAll(e, 60 + 500 * u(g), 88, 20000, 100); auto& p = e.parameters();
        for (int k = int(L::Grain); k < int(L::Count); ++k) if (u(g) < 0.6f) { const auto& i = kParameterInfo[std::size_t(lineParam(0, L(k)))]; p.set(0, L(k), i.min + u(g) * (i.max - i.min)); }
        p.set(0, L::SpectralFreeze, 0); p.set(0, L::Distance, 0); p.set(0, L::OutputLevel, 0);
        const Buf x = noise(24000, 0.2f, seed), silent(48000 * 30, 0.0f); Out o; run(e, x, x, o); const double start = rms(&o.l[4800], 19200); run(e, silent, silent, o); const double end = db(rms(&o.l[48000 * 28], 96000)); worst = std::max(worst, end); CHECK(end < -50, "seed %u still at %.1f dB after 28 s (started at %.1f)", seed, end, db(start)); }
    std::printf("    60 random settings at 88 %% feedback: loudest after 28 s %.0f dB\n", worst);
}

static void testMaster() {
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(Param::MasterCompressor, 100); double out[2]; int k = 0; for (double a : {0.05, 0.5}) { const Buf x = sine(96000, 500, a); Out o; run(e, x, x, o); out[k++] = db(toneLevel(&o.l[48000], 48000, 500)); } CHECK(out[1] - out[0] < 8 && out[1] - out[0] > 2, "20 dB of input becomes %.1f dB", out[1] - out[0]); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(Param::Reverb, 100); p.set(Param::ReverbDecay, 2); p.set(Param::ReverbDamping, 20000); Buf x = noise(48000 * 4, 0.3f, 74); std::fill(x.begin() + 24000, x.end(), 0.0f); Out o; run(e, x, x, o); const double fall = db(rms(&o.l[48000], 9600) / rms(&o.l[48000 * 2], 9600)); CHECK(std::abs(fall - 30) < 5, "2 s reverb falls %.1f dB per second", fall); std::printf("    2 s reverb falls %.1f dB per second, theory 30\n", fall); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(Param::MasterFilter, 500); p.set(Param::MasterWidth, 0); const Buf l = sine(48000, 5000, 0.3), r = sine(48000, 100, 0.3); Out o; run(e, l, r, o); CHECK(o.l == o.r && toneLevel(&o.l[24000], 24000, 5000) < 0.005 && toneLevel(&o.l[24000], 24000, 100) > 0.14, "master filter and width"); }
}

static void testAllModulesBlocks() {
    const auto build = [](AudioEngine& e) { e.prepare(44100); auto& p = e.parameters(); p.set(Param::Reverb, 40); p.set(Param::MasterCompressor, 50); p.set(Param::MasterMovement, 50);
        for (int i = 0; i < 4; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::Feedback, 90); p.set(i, L::Grain, 50); p.set(i, L::GrainScatter, 5); p.set(i, L::GrainReverse, 30); p.set(i, L::Time, 50); p.set(i, L::Spectral, i % 2 ? 60.0f : 0.0f); p.set(i, L::SpectralSmear, 50); p.set(i, L::Diffusion, 60); p.set(i, L::Saturation, 30); p.set(i, L::Movement, 40); p.set(i, L::Resonator, i == 2 ? 40.0f : 0.0f); } };
    const Buf x = noise(44100, 0.3f, 75); Out ref; { AudioEngine e; build(e); run(e, x, x, ref, 44100); } for (int b : {1, 47, 512}) { AudioEngine e; build(e); Out o; run(e, x, x, o, b); CHECK(o.l == ref.l && o.r == ref.r, "block %d changed the sound", b); }
}

// ---- Phase 5: movement ----------------------------------------------------------------------
static float idOf(Param p) { return float(kParameterInfo[std::size_t(p)].id); }
static void connect(ParameterStore& p, int slot, ModSource source, Param target, float amount) { p.set(slotParam(slot, SlotParam::Source), float(int(source))); p.set(slotParam(slot, SlotParam::Target), idOf(target)); p.set(slotParam(slot, SlotParam::Amount), amount); }
// Runs `seconds` in 10 ms blocks and records the sounding value of some parameters after each block.
static std::vector<std::vector<float>> trace(AudioEngine& e, double seconds, const std::vector<Param>& ps, float level = 0.0f, Transport* t = nullptr) {
    std::vector<std::vector<float>> v(ps.size()); Buf x(480, level), a(480), b(480); const float* in[] = {x.data(), x.data()}; float* out[] = {a.data(), b.data()};
    for (int k = 0; k < int(seconds * 100); ++k) { if (t) { e.setTransport(*t); if (t->playing) { t->seconds += 0.01; t->beats += 0.01 * t->bpm / 60; } } e.process(in, 2, out, 2, 480); for (std::size_t i = 0; i < ps.size(); ++i) v[i].push_back(e.soundingValue(ps[i])); } return v; }
static const Param kPan = lineParam(0, L::Pan), kReso = lineParam(0, L::Resonance);
static int crossings(const std::vector<float>& v, float at) { int n = 0; for (std::size_t i = 1; i < v.size(); ++i) n += v[i - 1] < at && v[i] >= at; return n; }

static void testLfos() {
    for (int shape = 0; shape < int(LfoShape::Count); ++shape) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(lfoParam(1, LfoParam::Shape), float(shape)); p.set(lfoParam(1, LfoParam::Rate), 2); connect(p, 5, ModSource::Lfo2, kPan, 50);
        const auto v = trace(e, 20, {kPan, kReso}); const auto [lo, hi] = std::minmax_element(v[0].begin(), v[0].end()); // 50 % = a quarter of the range each way
        CHECK(*lo >= -50.01f && *hi <= 50.01f && *hi - *lo > 60, "shape %d: %g to %g", shape, double(*lo), double(*hi)); if (shape < 4) CHECK(std::abs(crossings(v[0], 0) - 40) <= 1, "shape %d: %d cycles in 20 s, expected 40", shape, crossings(v[0], 0)); CHECK(v[1].front() == 0 && v[1].back() == 0, "untouched parameter moved"); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(lfoParam(0, LfoParam::Sync), 1); p.set(lfoParam(0, LfoParam::Division), 2); connect(p, 0, ModSource::Lfo1, kPan, 100); Transport t{true, 0, 0, 90}; const auto v = trace(e, 32, {kPan}, 0, &t); // 1 bar at 90 bpm = 2.667 s
      CHECK(std::abs(crossings(v[0], 0) - 12) <= 1, "synchronised: %d bars in 32 s, expected 12", crossings(v[0], 0)); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); connect(p, 0, ModSource::Follower1, kReso, 100); p.set(followerParam(0, FollowerParam::Gain), 0); const auto loud = trace(e, 1, {kReso}, 0.8f), quiet = trace(e, 3, {kReso}, 0.0f); CHECK(std::abs(loud[0].back() - 40) < 1 && quiet[0].back() < 1, "follower %g then %g", double(loud[0].back()), double(quiet[0].back())); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); connect(p, 0, ModSource::Lfo1, kFilter, 100); p.set(kFilter, 1000); const auto v = trace(e, 10, {kFilter}); const auto [lo, hi] = std::minmax_element(v[0].begin(), v[0].end()); CHECK(*lo >= 20 && *hi <= 20000 && *lo < 40 && *hi > 15000, "filter %g to %g", double(*lo), double(*hi)); } // octaves, not hertz
}

static void testEvolution() {
    std::vector<Param> all; for (std::size_t i = 0; i < kNumSoundParams; ++i) all.push_back(Param(i)); const auto ranges = defaultEvolutionRanges();
    const auto run_ = [&](std::initializer_list<std::pair<ControlParam, float>> sets, double seconds = 60) { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(controlParam(ControlParam::Evolution), 1); p.set(controlParam(ControlParam::EvolutionSpeed), 70); for (auto [k, v] : sets) p.set(controlParam(k), v); return trace(e, seconds, all); };
    const auto summary = [&](const std::vector<std::vector<float>>& v) { int moved = 0; double way = 0; for (std::size_t i = 0; i < all.size(); ++i) { const auto& info = kParameterInfo[i]; const auto [lo, hi] = std::minmax_element(v[i].begin(), v[i].end()); const double span = toNormal(info, *hi) - toNormal(info, *lo);
            const float eps = 1e-3f * (info.max - info.min); if (ranges[i].allowed) CHECK(*lo >= std::min(ranges[i].lowest, info.def) - eps && *hi <= std::max(ranges[i].highest, info.def) + eps, "%s left its range: %g to %g", parameterKey(info).c_str(), double(*lo), double(*hi)); else CHECK(*lo == *hi, "%s must not evolve", parameterKey(info).c_str());
            moved += span > 0.01; way += span; } return std::pair{moved, way}; };
    const auto few = summary(run_({{ControlParam::Complexity, 10}, {ControlParam::MutationDepth, 100}})), many = summary(run_({{ControlParam::Complexity, 100}, {ControlParam::MutationDepth, 100}})), shallow = summary(run_({{ControlParam::Complexity, 100}, {ControlParam::MutationDepth, 20}})), calm = summary(run_({{ControlParam::Complexity, 100}, {ControlParam::MutationDepth, 100}, {ControlParam::Stability, 100}})), off = summary(run_({{ControlParam::Evolution, 0}}));
    CHECK(few.first < many.first / 3 && few.first > 5, "complexity %d / %d", few.first, many.first); CHECK(shallow.second < 0.35 * many.second, "depth"); CHECK(calm.second < 0.6 * many.second, "stability %g of %g", calm.second, many.second); CHECK(off.first == 0, "manual mode moves %d parameters", off.first);
    std::printf("    parameters moving in a minute: %d at 10 %% complexity, %d at 100 %%\n", few.first, many.first);
    { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(controlParam(ControlParam::Evolution), 1); p.set(controlParam(ControlParam::EvolutionSpeed), 90); p.set(controlParam(ControlParam::MutationDepth), 100); p.set(controlParam(ControlParam::Complexity), 100); ControlProgram c; for (auto& r : c.ranges) r.allowed = false; c.ranges[std::size_t(kFilter)] = {true, 500, 900}; p.set(kFilter, 700); e.setControlProgram(c); const auto v = trace(e, 60, {kFilter, kPan}); const auto [lo, hi] = std::minmax_element(v[0].begin(), v[0].end()); CHECK(*lo >= 499.9f && *hi <= 900.1f && *hi - *lo > 150 && v[1].front() == v[1].back(), "own range %g to %g", double(*lo), double(*hi)); }
}

static void testSculptor() {
    const Param density = lineParam(0, L::GrainDensity), distance = lineParam(0, L::Distance);
    const auto go = [&](SculptorMode m, int seed = 1) { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(controlParam(ControlParam::SculptorMode), float(int(m))); p.set(controlParam(ControlParam::SculptorTime), 20); p.set(controlParam(ControlParam::SculptorIntensity), 100); p.set(controlParam(ControlParam::Seed), float(seed)); p.set(distance, 25); return trace(e, 60, {density, distance}); };
    const auto up = go(SculptorMode::Growth), down = go(SculptorMode::Decay), wave = go(SculptorMode::Oscillation), wild = go(SculptorMode::Chaotic), other = go(SculptorMode::Chaotic, 2);
    CHECK(up[0].back() > 59 && up[1].back() < 1, "growth: density %g, distance %g", double(up[0].back()), double(up[1].back())); CHECK(down[0].back() < 5.1 && down[1].back() > 49, "decay"); for (std::size_t i = 1; i < up[0].size(); ++i) CHECK(up[0][i] >= up[0][i - 1], "growth must not turn back");
    CHECK(std::abs(crossings(wave[0], 20) - 3) <= 1, "oscillation: %d periods in 60 s, expected 3", crossings(wave[0], 20)); const auto [lo, hi] = std::minmax_element(wild[0].begin(), wild[0].end()); CHECK(*lo >= 5 && *hi <= 60 && *hi - *lo > 15, "chaos %g to %g", double(*lo), double(*hi)); CHECK(wild[0] != other[0], "chaos ignores the seed");
}

static void testTimeline() {
    using T = TimelineStage; const std::vector<T> stages = {{10, CurveShape::Linear, 0, {{kPan, 0}}}, {10, CurveShape::Linear, 0, {{kPan, 100}, {kReso, 50}}}, {10, CurveShape::Hold, 0, {{kPan, -50}}}, {10, CurveShape::Smooth, 0, {{kReso, 0}}}};
    AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kPan, 40); p.set(controlParam(ControlParam::Timeline), 1); ControlProgram c; CHECK(c.timeline.build(stages), "build"); e.setControlProgram(c); const auto v = trace(e, 45, {kPan, kReso}); const auto at = [&](int k, double s) { return double(v[std::size_t(k)][std::size_t(s * 100) - 1]); };
    CHECK(std::abs(at(0, 5) - 20) < 0.3 && std::abs(at(0, 10) - 0) < 0.3 && std::abs(at(0, 15) - 50) < 0.3 && std::abs(at(0, 29.9) - 100) < 0.01 && std::abs(at(0, 30.1) + 50) < 0.01, "pan %g %g %g %g %g", at(0, 5), at(0, 10), at(0, 15), at(0, 29.9), at(0, 30.1));
    CHECK(at(1, 9) == 0 && std::abs(at(1, 15) - 25) < 0.2 && std::abs(at(1, 35) - 25) < 0.2 && std::abs(at(1, 32) - 50 * (1 - 0.104)) < 0.2 && at(1, 44) == 0, "resonance %g %g %g %g", at(1, 9), at(1, 15), at(1, 35), at(1, 32));
    { Transport t{true, 100, 0, 120}; AudioEngine f; plain(f); f.parameters().set(kPan, 40); f.parameters().set(controlParam(ControlParam::Timeline), 1); ControlProgram d; d.timeline.build(stages, 95); f.setControlProgram(d); const auto w = trace(f, 1, {kPan}, 0, &t); CHECK(std::abs(w[0][0] - 20) < 0.5, "timeline ignores the song position: %g", double(w[0][0])); }
    TimelineTracks bad; CHECK(!bad.build(std::vector<T>(17, T{1, CurveShape::Linear, 0, {}})) && !bad.build(std::vector<T>{{0, CurveShape::Linear, 0, {}}}) && !bad.build(std::vector<T>{{1, CurveShape::Linear, 0, {{controlParam(ControlParam::Seed), 1}}}}) && !bad.build(std::vector<T>{{1, CurveShape::Linear, 0, {{kPan, 1}, {kPan, 2}}}}) && bad.count == 0, "bad timelines accepted");
}

static void everythingMoves(ParameterStore& p, int seed) {
    p.set(Param::Mix, 90); p.set(controlParam(ControlParam::Seed), float(seed)); p.set(controlParam(ControlParam::Evolution), 1); p.set(controlParam(ControlParam::EvolutionSpeed), 80); p.set(controlParam(ControlParam::Complexity), 100); p.set(controlParam(ControlParam::MutationDepth), 90); p.set(controlParam(ControlParam::SculptorMode), 4); p.set(controlParam(ControlParam::SculptorTime), 20);
    for (int i = 0; i < kNumLines; ++i) p.set(i, L::Enabled, 1); p.set(lfoParam(0, LfoParam::Shape), 4); p.set(lfoParam(0, LfoParam::Rate), 5); connect(p, 0, ModSource::Lfo1, lineParam(2, L::Pitch), 60); connect(p, 1, ModSource::Follower2, lineParam(1, L::FilterFreq), -80); connect(p, 2, ModSource::Lfo2, lineParam(3, L::Freeze), 100); }
static void testRepeatable() {
    const Buf x = noise(48000 * 6, 0.2f, 80); Out a, b, c, d;
    { AudioEngine e; e.prepare(48000); everythingMoves(e.parameters(), 7); run(e, x, x, a, 512); e.reset(); run(e, x, x, b, 512); CHECK(a.l == b.l && a.r == b.r, "a second render differs"); }
    { AudioEngine e; e.prepare(48000); everythingMoves(e.parameters(), 7); run(e, x, x, c, 77); CHECK(a.l == c.l, "buffer size changes the movement"); }
    { AudioEngine e; e.prepare(48000); everythingMoves(e.parameters(), 8); run(e, x, x, d, 512); CHECK(bestMatch(a.l, 144000, d.l, 144000, 96000) < 0.9, "another seed sounds the same"); }
    // Playback in a session that has been open for a while, against a fresh bounce from the same position.
    const auto play = [&](bool used) { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); everythingMoves(p, 7); for (int i = 0; i < kNumLines; ++i) { p.set(i, L::Feedback, 45); p.set(i, L::Grain, 30); } ControlProgram c2; for (std::size_t i = 0; i < kNumSoundParams; ++i) if (std::string(kParameterInfo[i].name) == "feedback" || std::string(kParameterInfo[i].name).starts_with("from")) c2.ranges[i].allowed = false; e.setControlProgram(c2); p.set(slotParam(2, SlotParam::Amount), 0);
        Out o; if (used) { run(e, x, x, o); const Buf quiet(48000 * 40, 0.0f); run(e, quiet, quiet, o); } Buf l(x.size()), r(x.size()); for (std::size_t s = 0; s < x.size(); s += 480) { e.setTransport({true, 30 + double(s) / 48000, 60 + 2 * double(s) / 48000, 120}); const float* in[] = {&x[s], &x[s]}; float* out[] = {&l[s], &r[s]}; e.process(in, 2, out, 2, 480); } return l; };
    const Buf fresh = play(false), used = play(true); double diff = 0; for (std::size_t i = 0; i < fresh.size(); ++i) diff = std::max(diff, std::abs(double(fresh[i]) - used[i])); std::printf("    bounce against playback in a used session: largest difference %.0f dBFS\n", db(diff)); CHECK(diff < 1e-3, "%g", diff);
}

static void testRegeneration() {
    const Buf hit = noise(48000, 0.1f, 95), silent(48000 * 60, 0.0f); Out o;
    for (float fb : {40.0f, 70.0f, 100.0f}) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 300); p.set(kFeedback, fb); p.set(Param::Regeneration, 100); run(e, hit, hit, o); run(e, silent, silent, o); const double a = db(rms(&o.l[48000 * 5], 96000)), b = db(rms(&o.l[48000 * 57], 96000));
        // At 40 % each pass loses 8 dB; the loop settles where the boost makes up for exactly that.
        const double want = fb < 99 ? db(0.16 * fb / 100) : a; CHECK(std::abs(b - want) < 0.3 && std::abs(b - a) < 0.3, "%g %%: %.1f dB, a minute later %.1f, expected %.1f", double(fb), a, b, want);
        p.set(Param::Regeneration, 0); run(e, silent, silent, o); if (fb < 99) CHECK(rms(&o.l[48000 * 50], 48000) < 1e-6, "does not end when switched off"); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 90); p.set(Param::Regeneration, 100); Buf faint = noise(48000, 1e-5f, 96); run(e, faint, faint, o); run(e, silent, silent, o); CHECK(rms(o.l.data(), o.l.size()) < 1e-4, "noise pulled up from nothing"); }
}

static void testMovementClicks() {
    // A square LFO throws one control back and forth while a pure tone plays.
    const Buf x = sine(48000 * 4, 200, 0.2); const double tone = 0.2 * std::pow(2 * std::numbers::pi * 200 / 48000, 2); double worst = 0; std::string which;
    for (const L k : {L::Delay, L::FilterFreq, L::Resonance, L::Width, L::Pan, L::Mix, L::OutputLevel, L::Mute, L::Diffusion, L::Distance, L::Resonator, L::Feedback, L::Freeze}) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(kFilter, 2000); p.set(lfoParam(0, LfoParam::Shape), 3); p.set(lfoParam(0, LfoParam::Rate), 3); connect(p, 0, ModSource::Lfo1, lineParam(0, k), k == L::Mute || k == L::Freeze ? 100.0f : 40.0f); Out o; run(e, x, x, o, 480);
        double d2 = 0, top = 1e-9; for (std::size_t i = 48000; i < o.l.size(); ++i) { d2 = std::max(d2, std::abs(double(o.l[i]) - 2.0 * o.l[i - 1] + o.l[i - 2])); top = std::max(top, std::abs(double(o.l[i]))); } d2 /= tone * std::max(1.0, top / 0.2); CHECK(d2 < 8, "%s: %.1f x the pure tone", kParameterInfo[std::size_t(lineParam(0, k))].name, d2); if (d2 > worst) { worst = d2; which = kParameterInfo[std::size_t(lineParam(0, k))].name; } }
    std::printf("    roughest: %s, %.2f x the pure tone\n", which.c_str(), worst);
}

static void testControlSafety() {
    AudioEngine e; e.prepare(48000); everythingMoves(e.parameters(), 3); ControlProgram c; c.timeline.build(std::vector<TimelineStage>{{2, CurveShape::Smooth, 0.5, {{kPan, 50}}}}); const Buf x = noise(512, 0.5f, 81); Buf a(512), b(512); const float* in[] = {x.data(), x.data()}; float* out[] = {a.data(), b.data()};
    long allocations = 0; for (int i = 0; i < 400; ++i) { if (i % 20 == 0) e.setControlProgram(c); gAllocations = 0; gCounting = true; e.setTransport({true, i * 512 / 48000.0, 0, 120}); e.process(in, 2, out, 2, 512); gCounting = false; allocations += gAllocations; } CHECK(allocations == 0, "%ld allocations", allocations);
    // A line switched on while everything moves must start.
    e.parameters().set(6, L::Enabled, 0); Out o; const Buf n = noise(48000, 0.3f, 82); run(e, n, n, o); e.parameters().set(6, L::Enabled, 1); for (int i = 0; i < kNumLines; ++i) e.parameters().set(i, L::Solo, i == 6); run(e, n, n, o); run(e, n, n, o); CHECK(rms(&o.l[24000], 24000) > 1e-3, "line does not start");
    // Complete programs arrive whole: every timeline here has all targets equal.
    static Mailbox<std::array<int, 4096>> mail; std::atomic<bool> stop{false}; std::thread writer([&] { std::array<int, 4096> v; for (int k = 1; !stop; ++k) { v.fill(k); mail.post(v); } }); long torn = 0, got = 0; int last = 0; while (got < 2000) if (const auto* m = mail.take()) { ++got; for (int k : *m) torn += k != (*m)[0]; torn += (*m)[0] < last; last = (*m)[0]; } stop = true; writer.join(); CHECK(torn == 0, "%ld torn values", torn);
}

// ---- Phase 6: INFINITE and memory -----------------------------------------------------------
static void testInfinite() {
    const Buf silent(48000 * 60, 0.0f), loud = noise(48000 * 2, 0.5f, 101); Out o;
    for (float fb : {0.0f, 50.0f, 100.0f}) { // a single note, held from whatever feedback the line has
        AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 600); p.set(kFeedback, fb); const Buf note = sine(48000, 330, 0.12); run(e, note, note, o); const double before = db(rms(&o.l[33600], 14400));
        p.set(Param::Infinite, 1); run(e, silent, silent, o); const double a = db(rms(&o.l[48000 * 3], 115200)); for (int k = 0; k < 4; ++k) run(e, silent, silent, o); const double b = db(rms(&o.l[48000 * 57], 115200)); // four whole loops
        if (fb > 60) CHECK(a >= before, "level lost: %.1f, %.1f", before, a); // the loop was still filling up when "before" was measured
        CHECK((fb > 60 || std::abs(a - before) < 3.5) && std::abs(b - a) < 0.3, "%g %% feedback: %.1f dB before, %.1f held, %.1f five minutes later", double(fb), before, a, b);
        const Buf held(o.l.end() - 28800 * 2, o.l.end()); run(e, loud, loud, o); CHECK(std::abs(db(rms(&o.l[48000], 48000)) - b) < 0.5, "new input gets in"); (void)held;
        if (fb > 60) continue; p.set(Param::InfiniteRelease, 4); p.set(Param::Infinite, 0); run(e, silent, silent, o); const double half = db(rms(&o.l[96000 - 14400], 28800)), end = db(rms(&o.l[48000 * 6], 28800)); // The output follows the stored level by up to one loop length, here 0.6 s.
        CHECK(half < b - 12 && half > b - 40 && end < b - 55, "release: %.1f dB, halfway %.1f, afterwards %.1f", b, half, end); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 300); p.set(Param::Infinite, 1); run(e, silent, silent, o); CHECK(rms(o.l.data(), o.l.size()) == 0, "INFINITE makes sound from nothing"); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 50); run(e, loud, loud, o); p.set(Param::InfiniteFreeze, 1); run(e, loud, loud, o); run(e, loud, loud, o); long diff = 0; for (std::size_t i = 48000; i < o.l.size(); ++i) diff += o.l[i] != o.l[i - 4800]; CHECK(diff == 0 && rms(&o.l[48000], 48000) > 0.05, "global freeze: %ld samples differ", diff); }
}

static void testNoCollapse() {
    // A held chord must keep its shape: over an hour its peaks may not grow out of its average.
    struct Case { const char* name; float feedback, filter; bool infinite; }; double worst = 0;
    for (const Case& c : {Case{"INFINITE from 60 %, filter 12 kHz", 60, 12000, true}, Case{"100 %, filter 12 kHz", 100, 12000, false}, Case{"118 %, filter 12 kHz", 118, 12000, false}, Case{"INFINITE from 60 %, filter open", 60, 20000, true}}) {
        AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 310); p.set(kFilter, c.filter); p.set(kFeedback, c.feedback); Buf x(48000 * 2), a(480), b(480), none(480, 0.0f); for (std::size_t i = 0; i < x.size(); ++i) for (double hz : {110.0, 277.2, 415.3}) x[i] += float(0.06 * std::sin(2 * std::numbers::pi * hz * double(i) / 48000) * std::sin(std::numbers::pi * double(i) / 96000));
        Out o; run(e, x, x, o); if (c.infinite) p.set(Param::Infinite, 1); const Buf quiet(48000 * 60, 0.0f); double early = 0, late = 0, first = 0; for (int m = 0; m < 25; ++m) { run(e, quiet, quiet, o); double top = 0; for (std::size_t i = 48000 * 55; i < o.l.size(); ++i) top = std::max(top, std::abs(double(o.l[i]))); const double level = rms(&o.l[48000 * 55], 48000 * 5); if (m == 0) { early = top / level; first = db(level); } late = std::max(late, top / level); if (m == 24) CHECK(std::abs(db(level) - first) < 0.3, "%s: level %.2f then %.2f dB", c.name, first, db(level)); }
        worst = std::max(worst, late / early); CHECK(late < 1.35 * early && late < 5, "%s: peak to average %.2f after a minute, up to %.2f within 25 minutes", c.name, early, late); }
    std::printf("    peak to average grows by at most %.0f %% in 25 minutes\n", 100 * (worst - 1));
}

static void testPropagation() {
    // Loops that transpose must stay in the audible range while INFINITE is on.
    { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(Param::Mix, 100); for (int i = 0; i < 4; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::Pitch, i % 2 ? 7.0f : -12.0f); p.set(i, L::Delay, float(300 + 170 * i)); }
      Out o; const Buf note = sine(48000 * 2, 330, 0.3), silent(48000 * 60, 0.0f); run(e, note, note, o); p.set(Param::Infinite, 1); for (int m = 0; m < 5; ++m) run(e, silent, silent, o); OnePole hp, lp; double inside = 0, total = 0; const double a = OnePole::coefficient(60, 48000), b = OnePole::coefficient(4000, 48000); for (std::size_t i = 48000 * 20; i < o.l.size(); ++i) { const double v = lp.lowpass(hp.highpass(o.l[i], a), b); inside += v * v; total += double(o.l[i]) * o.l[i]; }
      CHECK(db(std::sqrt(total / (48000 * 40))) > -35 && inside > 0.7 * total, "level %.1f dB, %.0f %% of it between 60 Hz and 4 kHz", db(std::sqrt(total / (48000 * 40))), 100 * inside / total); std::printf("    four transposing loops after five minutes: %.1f dB, %.0f %% of it between 60 Hz and 4 kHz\n", db(std::sqrt(total / (48000 * 40))), 100 * inside / total); }
    // A plain held loop repeats itself; propagation keeps changing it without losing its level.
    double same[2], level[2]; for (int k = 0; k < 2; ++k) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 500); p.set(kFeedback, 90); p.set(Param::Propagation, k ? 80.0f : 0.0f); Out o; const Buf note = sine(48000 * 2, 330, 0.2), silent(48000 * 60, 0.0f); run(e, note, note, o); p.set(Param::Infinite, 1); run(e, silent, silent, o); run(e, silent, silent, o); same[k] = bestMatch(o.l, 48000 * 10, o.l, 48000 * 50, 24000); level[k] = db(rms(&o.l[48000 * 30], 48000 * 30)); }
    CHECK(same[0] > 0.99 && same[1] < 0.9, "after 40 s the loop matches itself by %g without and %g with propagation", same[0], same[1]); CHECK(std::abs(level[1] - level[0]) < 6, "level %.1f and %.1f dB", level[0], level[1]);
}

static void testMemoryPlayback() {
    const Buf x = noise(48000 * 10, 0.3f, 102), silent(48000 * 8, 0.0f); // hold ten seconds of noise, then play
    const auto play = [&](std::initializer_list<std::pair<Param, float>> sets) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 0); p.set(0, L::Enabled, 0); p.set(Param::MemorySource, 0); Out o; run(e, x, x, o); p.set(Param::MemoryHold, 1); p.set(Param::MemoryToOutput, 100); p.set(Param::MemoryLength, 3); for (auto [k, v] : sets) p.set(k, v); run(e, silent, silent, o); return o.l; };
    const auto find = [&](const Buf& y, std::size_t at, const Buf& in) { double best = 0; std::size_t where = 0; for (std::size_t c = 0; c + 2400 < in.size(); ++c) { double ab = 0; for (std::size_t i = 0; i < 2400; i += 24) ab += double(y[at + i]) * in[c + i]; if (ab > best) { best = ab; where = c; } } return std::pair{bestMatch(y, at, in, where, 2400), double(where) / 48000}; };
    { const Buf y = play({{Param::MemoryPosition, 6}}); const auto [m, at] = find(y, 48000, x); CHECK(m > 0.98 && std::abs(at - 5) < 0.02, "played from %.3f s (match %g), expected 5", at, m); const auto [m2, at2] = find(y, 48000 * 3 + 40000, x); CHECK(m2 > 0.98 && at2 < 5.1, "does not repeat: %.3f s", at2); }
    { Buf back(x.rbegin(), x.rend()); const Buf y = play({{Param::MemoryPosition, 6}, {Param::MemorySpeed, -100}}); const auto [m, at] = find(y, 48000, back); CHECK(m > 0.98 && std::abs(at - 4) < 0.02, "backwards from %.3f s (match %g), expected 4", at, m); }
    for (float mode : {1.0f, 2.0f}) { const Buf y = play({{Param::MemoryMode, mode}}); double lo = 9; for (std::size_t i = 48000; i + 9600 < y.size(); i += 9600) lo = std::min(lo, rms(&y[i], 9600)); CHECK(lo > 0.05, "mode %g has gaps", double(mode)); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 0); Out o; const Buf quiet(48000 * 70, 0.0f); run(e, x, x, o); run(e, quiet, quiet, o); p.set(Param::MemoryToOutput, 100); p.set(Param::MemoryMode, 2); run(e, silent, silent, o); CHECK(rms(o.l.data(), o.l.size()) < 1e-6, "older than 60 s is not forgotten"); }
    { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kFeedback, 0); p.set(Param::MemorySource, 0); Out o; run(e, x, x, o); p.set(Param::MemoryHold, 1); const Buf quiet(48000 * 120, 0.0f), tone = sine(48000 * 30, 500, 0.3); run(e, quiet, quiet, o); p.set(Param::MemoryToOutput, 100); p.set(Param::MemoryPosition, 6); run(e, silent, silent, o); CHECK(find(o.l, 48000, x).first > 0.98, "hold does not last");
      p.set(Param::MemoryRegeneration, 100); run(e, tone, tone, o); p.set(Param::MemoryRegeneration, 0); run(e, silent, silent, o); CHECK(toneLevel(&o.l[96000], 96000, 500) > 0.2, "regeneration does not rewrite the memory: %g", toneLevel(&o.l[96000], 96000, 500)); }
    { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(Param::Mix, 100); p.set(Param::OutputLevel, -12); for (int i = 0; i < kNumLines; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::Feedback, 85); } p.set(Param::MemoryToLines, 100); p.set(Param::MemoryMode, 2); const Buf quiet(48000 * 120, 0.0f); Out o; run(e, x, x, o); double first = 0, last = 0; for (int k = 0; k < 5; ++k) { run(e, quiet, quiet, o); last = db(rms(&o.l[48000 * 60], 48000 * 60)); if (!k) first = last; } std::printf("    memory feeding eight lines, ten minutes: %.1f then %.1f dB\n", first, last); // Random fragments make the level wander by a few dB; over an hour it stays between -10.5 and -13.6.
        CHECK(last < -9 && last > -20 && last - first < 5, "runs away: %.1f then %.1f dB", first, last); }
}

static void testSaveSound() {
    Buf x = noise(48000 * 5, 1.0f, 103); OnePole low; for (auto& v : x) v = float(low.lowpass(v, OnePole::coefficient(800, 48000))); // no treble: sample rates differ by half a sample in latency
    const Buf silent(48000 * 2, 0.0f); Out a, b; std::vector<std::uint8_t> saved;
    const auto set = [](AudioEngine& e) { auto& p = e.parameters(); p.set(Param::Mix, 100); for (int i = 0; i < 3; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::Delay, float(250 + 333 * i)); p.set(i, L::Feedback, 100); p.set(i, L::FilterFreq, 20000); } p.set(Param::MemoryHold, 1); };
    AudioEngine e; e.prepare(48000); set(e); e.parameters().set(Param::MemoryHold, 0); run(e, x, x, a); e.parameters().set(Param::MemoryHold, 1); run(e, silent, silent, a); saved = e.saveSound(); run(e, silent, silent, a);
    { AudioEngine f; f.prepare(48000); set(f); CHECK(f.restoreSound(saved), "refused"); run(f, silent, silent, b); CHECK(bestMatch(a.l, 9600, b.l, 9600, 48000) > 0.999, "restored sound differs: %g", bestMatch(a.l, 9600, b.l, 9600, 48000)); f.parameters().set(Param::MemoryToOutput, 100); f.parameters().set(Param::OutputLevel, 0); for (int i = 0; i < 3; ++i) f.parameters().set(i, L::Mute, 1); run(f, silent, silent, b); CHECK(rms(&b.l[48000], 48000) > 0.05, "held memory not restored"); }
    { AudioEngine f; f.prepare(96000); set(f); CHECK(f.restoreSound(saved), "refused at 96 kHz"); const Buf s2(96000, 0.0f); f.setTransport({true, 0, 0, 120}); run(f, s2, s2, b); Buf half(48000); for (std::size_t i = 0; i < half.size(); ++i) half[i] = b.l[2 * i]; double best = 0; for (std::size_t off = 9500; off < 9700; ++off) best = std::max(best, bestMatch(a.l, 9600, half, off, 24000)); CHECK(best > 0.95, "at another sample rate: %g", best); }
    AudioEngine f; f.prepare(48000); auto bad = saved; bad.resize(bad.size() / 2); CHECK(!f.restoreSound(bad) && !f.restoreSound({}), "damaged data accepted"); bad = saved; bad[16] = 0xFF; bad[23] = 0xFF; CHECK(!f.restoreSound(bad), "impossible size accepted"); bad = saved; for (std::size_t i = 24; i < 4000; ++i) bad[i] = 0xFF; set(f); f.restoreSound(bad); run(f, silent, silent, b); for (float v : b.l) CHECK(std::isfinite(v), "NaN from a damaged file"); std::printf("    three loops and seven seconds of memory: %.1f MB\n", double(saved.size()) / 1e6);
}

static void testPhase6Details() {
    const auto build = [](AudioEngine& e) { e.prepare(44100); auto& p = e.parameters(); p.set(Param::Mix, 90); for (int i = 0; i < 4; ++i) p.set(i, L::Enabled, 1); p.set(Param::MemoryToLines, 60); p.set(Param::MemoryToOutput, 40); p.set(Param::MemorySpeed, -73); p.set(Param::MemoryLength, 0.4f); p.set(Param::MemoryPosition, 0.6f); p.set(Param::Infinite, 1); p.set(Param::InfiniteInput, 60); p.set(Param::Propagation, 100); };
    const Buf x = noise(44100 * 3, 0.3f, 104); Out ref; { AudioEngine e; build(e); run(e, x, x, ref, 44100 * 3); } for (int b : {1, 47, 512}) { AudioEngine e; build(e); Out o; run(e, x, x, o, b); CHECK(o.l == ref.l && o.r == ref.r, "block %d changed the sound", b); }
    // Switching INFINITE and memory playback on and off while a tone plays.
    const Buf t = sine(48000 * 6, 200, 0.15); const double tone = 0.15 * std::pow(2 * std::numbers::pi * 200 / 48000, 2);
    for (const Param k : {Param::Infinite, Param::InfiniteFreeze, Param::MemoryToOutput, Param::MemoryToLines, Param::Regeneration}) { AudioEngine e; plain(e); auto& p = e.parameters(); p.set(kDelay, 200); p.set(kFeedback, 60); p.set(Param::MemorySpeed, -100); Buf y(t.size()), z(t.size()); for (std::size_t s = 0; s < t.size(); s += 480) { if (s % 48000 == 0) p.set(k, s / 48000 % 2 ? 100.0f : 0.0f); const float* in[] = {&t[s], &t[s]}; float* out[] = {&y[s], &z[s]}; e.process(in, 2, out, 2, 480); }
        double d2 = 0, top = 0.15; for (std::size_t i = 24000; i < y.size(); ++i) { d2 = std::max(d2, std::abs(double(y[i]) - 2.0 * y[i - 1] + y[i - 2])); top = std::max(top, std::abs(double(y[i]))); } d2 /= tone * top / 0.15; CHECK(d2 < 6, "%s: %.1f x the pure tone", kParameterInfo[std::size_t(k)].name, d2); }
}

// ---- Phase 7: Randomize and Mutate ----------------------------------------------------------
static ParameterValues someConfiguration() { ParameterValues v = randomize(defaultValues(), {}, {}, 4242); v[std::size_t(Param::Mix)] = 77; v[std::size_t(Param::OutputLevel)] = -7; v[std::size_t(Param::InputLevel)] = 3; v[std::size_t(lineParam(2, L::Mute))] = 1; v[std::size_t(Param::MemoryHold)] = 1; v[std::size_t(Param::Infinite)] = 1; return v; }

static void testRandomRules() {
    const ParameterValues base = someConfiguration(); long outside = 0, forbidden = 0, broken = 0, leaked = 0, uneven = 0; ParameterLocks locks; locks.setLine(1, true); locks.setModule("reverb", true); locks.setModule("lfo", true); locks.set(lineParam(4, L::Delay), true);
    int lockedCount = 0; for (std::size_t i = 0; i < kNumParams; ++i) lockedCount += locks.locked(i); CHECK(lockedCount == int(kNumLineParams) + 7 + 4 + 16 + 1, "%d parameters locked", lockedCount);
    for (std::uint32_t seed = 0; seed < 2000; ++seed) { const auto scope = RandomScope(seed % 4); const double intensity = seed % 3 ? 1.0 : 0.05 * (seed % 20); const auto v = randomize(base, {scope, intensity}, locks, seed); CHECK(v == randomize(base, {scope, intensity}, locks, seed), "seed %u is not repeatable", seed);
        for (std::size_t i = 0; i < kNumParams; ++i) { const auto& info = kParameterInfo[i]; outside += !(v[i] >= info.min && v[i] <= info.max); const bool stepped = std::string_view(info.unit) == "switch" || std::string_view(info.unit) == "choice" || std::string_view(info.unit) == "id"; uneven += stepped && v[i] != std::round(v[i]); if (v[i] == base[i]) continue; broken += locks.locked(i); leaked += !inScope(i, scope); const std::string_view n = info.name; forbidden += n == "output.level" || n == "output.mix" || n == "input.level" || n == "mute" || n == "solo" || n == "freeze" || n == "seed" || n.starts_with("memory") || n.starts_with("infinite"); }
        const auto same = randomize(base, {scope, 0.0}, locks, seed); CHECK(same == base, "0 %% intensity changes something"); }
    CHECK(outside == 0 && forbidden == 0 && broken == 0 && leaked == 0 && uneven == 0, "%ld out of range, %ld forbidden, %ld locked, %ld out of scope, %ld between steps", outside, forbidden, broken, leaked, uneven);
    double last = 0; for (double t : {0.1, 0.3, 0.6, 1.0}) { double d = 0; for (std::uint32_t seed = 0; seed < 50; ++seed) d += distance(base, randomize(base, {RandomScope::All, t}, {}, seed)) / 50; CHECK(d > last * 1.3, "intensity %g: distance %g after %g", t, d, last); last = d; }
    double closest = 1; std::vector<ParameterValues> all; for (std::uint32_t seed = 0; seed < 100; ++seed) all.push_back(randomize(defaultValues(), {}, {}, seed)); for (std::size_t a = 0; a < 100; ++a) for (std::size_t b = 0; b < a; ++b) closest = std::min(closest, distance(all[a], all[b])); CHECK(closest > 0.05, "two seeds give nearly the same: %g", closest);
}

static void testSmartRandom() {
    static Audition audition; static RandomizeEngine engine(audition.listener()); int silent = 0, shrill = 0, tries = 0, alive = 0; double lowest = 99, highest = -99, closest = 99; const ParameterValues base = defaultValues();
    for (std::uint32_t k = 0; k < 24; ++k) { const auto entry = engine.generate(base, {}, {}, 100 + 37 * k); tries += engine.candidatesHeard(); const Impression m = audition.listen(entry.values); silent += m.level < -45; shrill += m.brightness > 6.3 || m.brightness < -0.7; alive += m.tail > -45; lowest = std::min(lowest, m.level); highest = std::max(highest, m.level);
        for (std::size_t j = 1; j < std::min<std::size_t>(engine.history().size(), 9); ++j) closest = std::min(closest, difference(entry.impression, engine.history().at(j).impression)); }
    std::printf("    24 smart random configurations: %.1f candidates each, %d still sounding after 5 s, level %.0f to %.0f dB, closest pair %.2f\n", tries / 24.0, alive, lowest, highest, closest); CHECK(silent == 0 && shrill == 0, "%d silent, %d outside the useful range", silent, shrill); CHECK(lowest > -36 && highest < -9, "levels %.1f to %.1f", lowest, highest); CHECK(closest > 0.3, "near copies: %.2f", closest); CHECK(engine.history().size() == 24, "history %zu", engine.history().size());
    const HistoryEntry kept = engine.history().at(5); RandomizeEngine again(audition.listener()); CHECK(randomize(base, {}, {}, kept.seed)[std::size_t(lineParam(0, L::Delay))] == kept.values[std::size_t(lineParam(0, L::Delay))], "the stored seed does not lead back"); (void)again;
    RandomHistory h; for (int i = 0; i < 40; ++i) { HistoryEntry e; e.seed = std::uint32_t(i); h.add(e); } CHECK(h.size() == 32 && h.at(0).seed == 39 && h.at(31).seed == 8, "history order");
    { RandomizeEngine deaf; ParameterLocks locks; locks.setMatrix(true); const auto& e = deaf.generate(base, {}, locks, 9); CHECK(e.values == randomize(base, {}, locks, 9), "without a listener"); }
}

static void testMutate() {
    static Audition audition; const ParameterValues origin = [] { static RandomizeEngine r(audition.listener()); return r.generate(defaultValues(), {}, {}, 777).values; }(); ParameterLocks locks; locks.setLine(0, true); MutationOptions o; o.amount = 0.5; o.depth = 0.5;
    ParameterValues v = origin; double far = 0; for (std::uint32_t k = 0; k < 500; ++k) { v = mutate(v, origin, o, locks, k); far = std::max(far, distance(v, origin)); for (std::size_t i = 0; i < kNumParams; ++i) { const auto& info = kParameterInfo[i]; if (locks.locked(i) || !inScope(i, RandomScope::All)) CHECK(v[i] == origin[i], "%s must not change", parameterKey(info).c_str()); CHECK(v[i] >= info.min && v[i] <= info.max, "%s = %g", parameterKey(info).c_str(), double(v[i]));
            if (inScope(i, RandomScope::Routing)) CHECK((origin[i] == 0) == (v[i] == 0) && origin[i] * v[i] >= 0, "connection %s: %g became %g", parameterKey(info).c_str(), double(origin[i]), double(v[i])); if (std::string_view(info.unit) == "choice" || std::string_view(info.unit) == "switch") CHECK(v[i] == origin[i], "%s changed type", parameterKey(info).c_str()); } }
    double unrelated = 0; for (std::uint32_t k = 0; k < 20; ++k) unrelated += distance(origin, randomize(origin, {}, {}, k)) / 20; CHECK(far < 0.4 * unrelated && far > 0.005, "500 mutations moved %g away, another random sound is %g away", far, unrelated);
    // By ear: a mutated sound stays closer to its origin than another random sound does.
    const Impression home = audition.listen(origin); double mutated = 0, random = 0; for (std::uint32_t k = 0; k < 8; ++k) { mutated += difference(home, audition.listen(mutate(origin, origin, o, {}, k))) / 8; random += difference(home, audition.listen(randomize(origin, {}, {}, k))) / 8; } std::printf("    audible difference from the origin: %.2f after a mutation, %.2f for another random sound\n", mutated, random); CHECK(mutated < 0.5 * random && mutated > 0.01, "%g %g", mutated, random);
    { MutationOptions wild = o; wild.preserveCharacter = false; wild.depth = 1; wild.amount = 1; CHECK(distance(origin, mutate(origin, origin, wild, {}, 3)) > 2 * far, "without preserving it should go further"); MutationOptions only = o; only.scope = {false, true, false, false, false, false}; only.amount = 1; const auto w = mutate(origin, origin, only, {}, 5); for (std::size_t i = 0; i < kNumParams; ++i) if (w[i] != origin[i]) CHECK(std::string_view(kParameterInfo[i].name) == "pitch" || std::string_view(kParameterInfo[i].name) == "fine", "%s changed", kParameterInfo[i].name); }
    { MutateEngine m; m.setOptions(o, 30); m.start(origin, 1); ParameterValues before = origin; double jump = 0; for (int i = 0; i < 30 * 20; ++i) { const auto now = m.advance(1.0 / 30, {}); for (std::size_t k = 0; k < kNumParams; ++k) if (std::string_view(kParameterInfo[k].unit) == "%") jump = std::max(jump, std::abs(toNormal(kParameterInfo[k], now[k]) - toNormal(kParameterInfo[k], before[k]))); before = now; } CHECK(m.mutations() == 10 || m.mutations() == 11, "%d mutations in 20 s at 30 per minute", m.mutations()); CHECK(jump < 0.01, "continuous mutation jumps by %g", jump); }
}

static void testWholeConfigurations() {
    // The audio thread must never see half of one: every value here belongs to one of two sets.
    ParameterStore store; std::atomic<bool> stop{false}; const ParameterValues a = randomize(defaultValues(), {}, {}, 1), b = randomize(defaultValues(), {}, {}, 2); store.setAll(a); std::thread writer([&] { for (int k = 0; !stop; ++k) { store.setAll(k % 2 ? a : b); std::this_thread::sleep_for(std::chrono::microseconds(20)); } }); long mixed = 0, got = 0; ParameterValues v = a; for (int k = 0; k < 40000; ++k) if (store.readAll(v)) { ++got; mixed += !(v == a || v == b); } stop = true; writer.join(); CHECK(mixed == 0 && got > 100, "%ld of %ld mixed", mixed, got);
    // A new configuration every half second while playing.
    AudioEngine e; e.prepare(48000); const Buf x = noise(512, 0.3f, 110); Buf l(512), r(512); const float* in[] = {x.data(), x.data()}; float* out[] = {l.data(), r.data()}; double peak = 0; long bad = 0, allocations = 0; for (int k = 0; k < 47 * 60; ++k) { if (k % 47 == 0) e.parameters().setAll(randomize(defaultValues(), {}, {}, std::uint32_t(k))); gAllocations = 0; gCounting = true; e.process(in, 2, out, 2, 512); gCounting = false; allocations += gAllocations; for (float s : l) { bad += !std::isfinite(s); peak = std::max(peak, std::abs(double(s))); } } CHECK(bad == 0 && allocations == 0 && peak <= double(float(AudioEngine::kOutputCeiling)), "%ld bad, %ld allocations, peak %g", bad, allocations, peak);
}

// ---- Phase 8: scenes and capture ------------------------------------------------------------
static void testScenes() {
    const ParameterValues a = randomize(defaultValues(), {}, {}, 11), b = randomize(defaultValues(), {}, {}, 12); SceneManager m; m.store(0, a); m.store(1, b); const Param select = controlParam(ControlParam::SceneSelect), time = controlParam(ControlParam::SceneTime), morph = controlParam(ControlParam::SceneMorph);
    static AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(Param::OutputLevel, -8); p.set(Param::Mix, 63); p.set(kFilter, 1234); e.setScenes(m.bank()); std::vector<Param> all; for (std::size_t i = 0; i < kNumSoundParams; ++i) all.push_back(Param(i));
    const auto still = [&](ParameterValues v) { v[std::size_t(controlParam(ControlParam::Evolution))] = 0; v[std::size_t(controlParam(ControlParam::SculptorMode))] = 0; for (int s = 0; s < kNumSlots; ++s) v[std::size_t(slotParam(s, SlotParam::Amount))] = 0; return v; }; m.store(0, still(a)); m.store(1, still(b)); e.setScenes(m.bank());
    const auto equals = [&](const ParameterValues& want) { int wrong = 0; for (std::size_t i = 0; i < kNumSoundParams; ++i) wrong += std::abs(e.soundingValue(Param(i)) - (belongsToScene(i) ? want[i] : p.get(Param(i)))) > 1e-4f * (kParameterInfo[i].max - kParameterInfo[i].min); return wrong; };
    const ParameterValues knobs = [&] { ParameterValues v; p.readAll(v); return v; }(); trace(e, 0.1, {kPan}); CHECK(equals(knobs) == 0, "off is not the knobs"); p.set(time, 3); p.set(select, 1); trace(e, 1.5, {kPan}); CHECK(equals(knobs) > 20 && equals(m.bank().values[0]) > 20, "no glide"); trace(e, 1.7, {kPan}); CHECK(equals(m.bank().values[0]) == 0, "scene A: %d values differ after the glide", equals(m.bank().values[0]));
    CHECK(e.soundingValue(Param::OutputLevel) == -8.0f && e.soundingValue(Param::Mix) == 63.0f, "a scene touches the player's levels"); p.set(Param::OutputLevel, -3); trace(e, 0.1, {kPan}); CHECK(e.soundingValue(Param::OutputLevel) == -3.0f, "output level stuck while a scene plays");
    p.set(morph, 100); trace(e, 0.1, {kPan}); CHECK(equals(m.bank().values[1]) == 0, "full morph is not scene B"); p.set(morph, 50); trace(e, 0.1, {kPan}); CHECK(equals(m.bank().values[0]) > 20 && equals(m.bank().values[1]) > 20, "half morph"); p.set(morph, 0); p.set(select, 0); trace(e, 3.2, {kPan}); CHECK(equals(knobs) == 0, "back to the knobs"); p.set(select, 3); trace(e, 3.2, {kPan}); CHECK(equals(knobs) == 0, "an empty scene must be the knobs");
    // Interrupted glide: values continue from where they are.
    p.set(select, 1); trace(e, 1.2, {kPan}); p.set(select, 2); double jump = 0; float before[4]; const Param watch[4] = {lineParam(0, L::Pan), lineParam(1, L::Width), Param::Reverb, sendParam(1, 0)}; for (int k = 0; k < 4; ++k) before[k] = e.soundingValue(watch[k]); for (int i = 0; i < 300; ++i) { trace(e, 0.01, {kPan}); for (int k = 0; k < 4; ++k) { const auto& info = kParameterInfo[std::size_t(watch[k])]; const float v = e.soundingValue(watch[k]); jump = std::max(jump, double(std::abs(v - before[k]) / (info.max - info.min))); before[k] = v; } } CHECK(jump < 0.02, "a change in mid-glide jumps by %g", jump);
    SceneManager s; s.store(0, a); s.copy(0, 2); s.swap(1, 2); CHECK(s.filled(0) && s.filled(1) && !s.filled(2) && s.load(1, b)[std::size_t(kFilter)] == a[std::size_t(kFilter)] && s.load(1, b)[std::size_t(Param::Mix)] == b[std::size_t(Param::Mix)] && s.load(3, b) == b, "scene slots");
}

static void testSceneBlend() {
    ParameterValues a = defaultValues(), b = a; const auto at = [](int line, L p) { return std::size_t(lineParam(line, p)); }; a[at(0, L::Resonator)] = 0; a[at(0, L::ResonatorTune)] = 100; b[at(0, L::Resonator)] = 80; b[at(0, L::ResonatorTune)] = 900; b[at(3, L::Enabled)] = 1; b[at(3, L::Delay)] = 77; b[at(3, L::Pitch)] = 12; b[std::size_t(sendParam(0, 3))] = 60; a[at(0, L::FilterFreq)] = 100; b[at(0, L::FilterFreq)] = 10000;
    const auto v = blendScenes(a, b, 0.25); CHECK(v[at(0, L::ResonatorTune)] == 900 && std::abs(v[at(0, L::Resonator)] - 20) < 1e-3, "a module that is off must take the other side's settings"); CHECK(v[at(3, L::Enabled)] == 1 && v[at(3, L::Delay)] == 77 && v[at(3, L::Pitch)] == 12 && v[at(3, L::OutputLevel)] < -30 && std::abs(v[std::size_t(sendParam(0, 3))] - 15) < 1e-3, "a new line must fade in with its own settings"); CHECK(std::abs(v[at(0, L::FilterFreq)] - 316.2f) < 1, "frequencies move in octaves: %g", double(v[at(0, L::FilterFreq)])); CHECK(blendScenes(a, b, 0) == a && blendScenes(a, b, 1) == b, "ends");
}

static void testSceneSound() {
    // A held loop must sound on through scene changes, without clicks, and repeat exactly.
    SceneManager m; for (int k = 0; k < 4; ++k) { ParameterValues v = defaultValues(); v[std::size_t(kDelay)] = 200; v[std::size_t(kFeedback)] = 100; v[std::size_t(kPan)] = float(-60 + 40 * k); v[std::size_t(lineParam(0, L::Width))] = float(60 + 30 * k); v[std::size_t(kFilter)] = 20000; if (k > 1) { v[std::size_t(lineParam(1, L::Enabled))] = 1; v[std::size_t(lineParam(1, L::Delay))] = 330; v[std::size_t(sendParam(0, 1))] = 40; } m.store(k, v); }
    const auto play = [&](int block) { AudioEngine e; e.prepare(48000); e.setScenes(m.bank()); auto& p = e.parameters(); p.set(Param::Mix, 100); p.set(controlParam(ControlParam::SceneSelect), 1); p.set(controlParam(ControlParam::SceneTime), 0.5f); Buf x = sine(48000 * 8, 200, 0.12); for (std::size_t i = 24000; i < x.size(); ++i) x[i] *= i < 48000 ? float(48000 - i) / 24000 : 0.0f; for (std::size_t i = 0; i < 4800; ++i) x[i] *= float(i) / 4800; Out o; o.l.resize(x.size()); o.r.resize(x.size()); for (std::size_t s = 0; s < x.size(); s += std::size_t(block)) { if (s % 48000 == 0) p.set(controlParam(ControlParam::SceneSelect), float(1 + (s / 48000) % 4)); const float* in[] = {&x[s], &x[s]}; float* out[] = {&o.l[s], &o.r[s]}; e.process(in, 2, out, 2, block); } return o; };
    const Out o = play(480), again = play(480), small = play(96); CHECK(o.l == again.l, "not repeatable"); CHECK(o.l == small.l, "buffer size changes a scene change"); double d2 = 0, top = 0, low = 9; for (std::size_t i = 72000; i < o.l.size(); ++i) { d2 = std::max(d2, std::abs(double(o.l[i]) - 2.0 * o.l[i - 1] + o.l[i - 2])); top = std::max(top, std::abs(double(o.l[i]))); } for (std::size_t i = 72000; i + 9600 < o.l.size(); i += 9600) low = std::min(low, std::hypot(rms(&o.l[i], 9600), rms(&o.r[i], 9600))); d2 /= top * std::pow(2 * std::numbers::pi * 200 / 48000, 2);
    CHECK(d2 < 1.6, "scene changes click: %.1f x the pure tone", d2); CHECK(low > 0.03, "the sound breaks off: %g", low); std::printf("    seven scene changes: roughness %.2f x the pure tone\n", d2);
    { AudioEngine e; e.prepare(48000); SceneManager r; for (int k = 0; k < 4; ++k) r.store(k, randomize(defaultValues(), {}, {}, 300 + std::uint32_t(k))); e.setScenes(r.bank()); auto& p = e.parameters(); p.set(controlParam(ControlParam::SceneTime), 0.7f); const Buf x = noise(512, 0.3f, 130); Buf l(512), rr(512); const float* in[] = {x.data(), x.data()}; float* out[] = {l.data(), rr.data()}; long bad = 0, allocations = 0; double peak = 0; for (int k = 0; k < 94 * 30; ++k) { if (k % 47 == 0) { p.set(controlParam(ControlParam::SceneSelect), float((k / 47 * 3) % 5)); p.set(controlParam(ControlParam::SceneMorph), float((k / 47 * 37) % 101)); p.set(controlParam(ControlParam::SceneMorphTo), float(k / 47 % 4)); } gAllocations = 0; gCounting = true; e.process(in, 2, out, 2, 512); gCounting = false; allocations += gAllocations; for (float s : l) { bad += !std::isfinite(s); peak = std::max(peak, std::abs(double(s))); } } CHECK(bad == 0 && allocations == 0 && peak <= double(float(AudioEngine::kOutputCeiling)), "%ld bad, %ld allocations, peak %g", bad, allocations, peak); }
    { AudioEngine e; e.prepare(48000); e.setScenes(m.bank()); auto& p = e.parameters(); p.set(controlParam(ControlParam::SceneTime), 10); trace(e, 0.5, {kPan}); p.set(controlParam(ControlParam::SceneSelect), 4); Transport t{true, 50, 100, 120}; const auto v = trace(e, 0.05, {kPan}, 0, &t); CHECK(std::abs(v[0][0] - 60) < 0.01f, "a jump of the transport must not glide: %g", double(v[0][0])); }
}

static void testRestoreInfinite() {
    // A sound held by INFINITE must reopen at the level it had and stay there.
    for (int lines = 1; lines <= 3; ++lines) for (const double rate : {48000.0, 96000.0}) { const auto set = [&](AudioEngine& e, float on) { auto& p = e.parameters(); p.set(Param::Mix, 100); for (int k = 0; k < lines; ++k) { p.set(k, L::Enabled, 1); p.set(k, L::Delay, float(410 + 170 * k)); p.set(k, L::Feedback, 90); } p.set(Param::Infinite, on); }; Buf x = noise(48000 * 2, 0.3f, 160); OnePole low; for (auto& v : x) v = float(low.lowpass(v, OnePole::coefficient(900, 48000))); const Buf silent(48000 * 2, 0.0f), long1(48000 * 6, 0.0f), long2(std::size_t(rate * 6), 0.0f); AudioEngine e, f; e.prepare(48000); set(e, 0); Out a, b; run(e, x, x, a); set(e, 1); run(e, silent, silent, a); const auto saved = e.saveSound(); run(e, long1, long1, a); f.prepare(rate); set(f, 1); CHECK(f.restoreSound(saved), "refused"); run(f, long2, long2, b); const auto level = [](const Out& o, double r, double from) { const auto s = std::size_t(from * r), n = std::size_t(2 * r); return std::hypot(rms(&o.l[s], n), rms(&o.r[s], n)); }; for (const double from : {0.1, 3.9}) { const double was = level(a, 48000, from), is = level(b, rate, from); CHECK(was > 0.01 && std::abs(20 * std::log10(is / was)) < 0.5, "%d lines at %g Hz: %.4f instead of %.4f after %g s", lines, rate, is, was, from); } }
}

static void testNewSampleRates() {
    // Hosts prepare the same engine again and again. It must then be as good as new: nothing may survive from a longer buffer.
    for (std::uint32_t seed = 1; seed <= 6; ++seed) { AudioEngine used; double last = 0; for (const double rate : {192000.0, 44100.0, 96000.0, 48000.0, 44100.0}) { ParameterValues v = randomize(defaultValues(), {}, {}, seed); for (int k = 0; k < kNumLines; ++k) for (const L p : {L::Enabled, L::Diffusion, L::Grain, L::Spectral, L::Resonator, L::Time, L::Saturation, L::Movement}) if (v[std::size_t(lineParam(k, p))] == 0) v[std::size_t(lineParam(k, p))] = p == L::Enabled ? 1.0f : 30.0f; v[std::size_t(Param::Reverb)] = 30; v[std::size_t(Param::MasterFilterType)] = 4; v[std::size_t(Param::MemoryToOutput)] = 40; AudioEngine fresh; CHECK(used.prepare(rate) && fresh.prepare(rate), "prepare"); used.parameters().setAll(v); fresh.parameters().setAll(v); const Buf x = noise(int(rate * 0.35), 0.3f, 150 + seed); Out a, b; run(used, x, x, a); run(fresh, x, x, b); CHECK(a.l == b.l && a.r == b.r, "seed %u at %g Hz after %g Hz differs from a new engine", seed, rate, last); last = rate; } }
}

struct Wav { int format = 0, bits = 0; std::uint32_t rate = 0; std::vector<double> x; bool ok = false; };
static Wav readWavFile(const std::filesystem::path& p) { Wav w; std::ifstream f(p, std::ios::binary); const std::vector<unsigned char> b{std::istreambuf_iterator<char>(f), {}}; if (b.size() < 44) return w; const auto u = [&](std::size_t i, int n) { std::uint32_t v = 0; for (int k = 0; k < n; ++k) v |= std::uint32_t(b[i + std::size_t(k)]) << (8 * k); return v; }; w.format = int(u(20, 2)); w.rate = u(24, 4); w.bits = int(u(34, 2)); w.ok = !std::memcmp(b.data(), "RIFF", 4) && u(4, 4) == b.size() - 8 && u(40, 4) == b.size() - 44 && u(22, 2) == 2 && u(32, 2) == std::uint32_t(w.bits / 4); const auto step = std::size_t(w.bits / 8); for (std::size_t i = 44; i + step <= b.size(); i += step) { if (w.format == 3) { float v; std::memcpy(&v, &b[i], 4); w.x.push_back(v); } else { const auto v = std::int32_t(u(i, int(step)) << (32 - w.bits)) >> (32 - w.bits); w.x.push_back(v / (w.bits == 16 ? 32767.0 : 8388607.0)); } } return w; }

static void testCapture() {
    const auto dir = std::filesystem::temp_directory_path() / "feedarch_capture_test"; std::filesystem::remove_all(dir); std::filesystem::create_directories(dir); static AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(kFeedback, 80); auto& c = e.capture(); const Buf x = noise(48000 * 2, 0.4f, 140); const auto pace = [&](const Buf& in, Out& o) { o.l.assign(in.size(), 0); o.r.assign(in.size(), 0); for (std::size_t s = 0; s < in.size(); s += 512) { const int n = int(std::min<std::size_t>(512, in.size() - s)); const float* i[] = {&in[s], &in[s]}; float* q[] = {&o.l[s], &o.r[s]}; gAllocations = 0; gCounting = true; e.process(i, 2, q, 2, n); gCounting = false; CHECK(gAllocations == 0, "recording allocates on the audio thread"); if (s % 24576 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(3)); } };
    for (const CaptureFormat f : {CaptureFormat::Float32, CaptureFormat::Pcm24, CaptureFormat::Pcm16}) { const auto file = dir / ("a" + std::to_string(int(f)) + ".wav"); CHECK(c.start(file, f), "%s", c.error().c_str()); Out o; pace(x, o); c.stop(); const Wav w = readWavFile(file); CHECK(w.ok && w.rate == 48000 && w.x.size() == 2 * x.size() && c.samplesLost() == 0, "file: ok %d, %zu samples, %llu lost", w.ok, w.x.size(), (unsigned long long)c.samplesLost()); double worst = 0; for (std::size_t i = 0; i < std::min(o.l.size(), w.x.size() / 2); ++i) worst = std::max({worst, std::abs(w.x[2 * i] - o.l[i]), std::abs(w.x[2 * i + 1] - o.r[i])}); const double allowed = f == CaptureFormat::Float32 ? 0 : (f == CaptureFormat::Pcm24 ? 0.6 / 8388607 : 0.6 / 32767); CHECK(worst <= allowed, "recording differs from the output by %g", worst); }
    { const auto file = dir / "pause.wav"; const Buf t = sine(48000, 300, 0.4); p.set(Param::Mix, 0); c.start(file, CaptureFormat::Float32); Out o; pace(t, o); c.pause(); CHECK(c.state() == SoundCaptureEngine::State::Paused, "state"); pace(t, o); c.resume(); pace(t, o); c.stop(); const Wav w = readWavFile(file); const double seconds = double(w.x.size()) / 96000; CHECK(w.ok && std::abs(seconds - 2.005) < 0.002, "%g s recorded, expected 2.005", seconds); double d2 = 0; for (std::size_t i = 48000 - 2000; i < 48000 + 2000; ++i) d2 = std::max(d2, std::abs(w.x[2 * i] - 2 * w.x[2 * i - 2] + w.x[2 * i - 4])); CHECK(d2 < 4 * 0.4 * std::pow(2 * std::numbers::pi * 300 / 48000, 2), "the pause clicks: %g", d2); p.set(Param::Mix, 50); }
    { c.setLimits(30000, 0); const auto file = dir / "long.wav"; c.start(file, CaptureFormat::Float32); Out o; pace(x, o); c.stop(); c.setLimits(0, 0); std::vector<double> joined; for (const char* n : {"long.wav", "long-2.wav", "long-3.wav", "long-4.wav"}) { const Wav w = readWavFile(dir / n); CHECK(w.ok, "%s is not a valid file", n); joined.insert(joined.end(), w.x.begin(), w.x.end()); } long wrong = 0; for (std::size_t i = 0; i < std::min(o.l.size(), joined.size() / 2); ++i) wrong += joined[2 * i] != o.l[i]; CHECK(joined.size() == 2 * x.size() && wrong == 0, "split files: %zu samples, %ld wrong", joined.size(), wrong); }
    { c.setLimits(0, 400); const auto file = dir / "slow.wav"; c.start(file, CaptureFormat::Pcm24); Out o; const Buf much = noise(48000 * 9, 0.3f, 141); const auto t0 = std::chrono::steady_clock::now(); for (std::size_t s = 0; s < much.size(); s += 4800) { const float* i[] = {&much[s], &much[s]}; Buf l(4800), r(4800); float* q[] = {l.data(), r.data()}; e.process(i, 2, q, 2, 4800); } const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); c.stop(); c.setLimits(0, 0); const Wav w = readWavFile(file); CHECK(w.ok && w.x.size() / 2 + c.samplesLost() == much.size(), "written %zu + lost %llu", w.x.size() / 2, (unsigned long long)c.samplesLost()); (void)took; std::printf("    disk too slow: %.1f of 9 s written, the rest counted as lost\n", double(w.x.size()) / 96000); }
    { const auto file = dir / "lines.wav"; p.set(Param::OutputLevel, -40); c.start(file, CaptureFormat::Float32, CaptureSource::LinesOnly); Out o; pace(x, o); c.stop(); p.set(Param::OutputLevel, 0); const Wav w = readWavFile(file); double s = 0; for (double v : w.x) s += v * v; CHECK(w.ok && std::sqrt(s / double(w.x.size())) > 10 * rms(o.l.data(), o.l.size()), "lines only must not depend on the output level"); }
    CHECK(!c.start(dir / "no" / "such" / "folder.wav", CaptureFormat::Pcm24) && !c.error().empty() && c.state() == SoundCaptureEngine::State::Idle, "a bad path must fail"); { static AudioEngine fresh; CHECK(!fresh.capture().start(dir / "x.wav", CaptureFormat::Pcm24), "recording before prepare()"); } c.start(dir / "z.wav", CaptureFormat::Pcm24); e.prepare(96000); CHECK(c.state() == SoundCaptureEngine::State::Idle && readWavFile(dir / "z.wav").ok, "a new sample rate must end the recording cleanly"); std::filesystem::remove_all(dir);
}

static double secondsFor(AudioEngine& e, const Buf& x, int blocks) {
    Buf a(x.size()), b(x.size()); const float* in[] = {x.data(), x.data()}; float* out[] = {a.data(), b.data()};
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < blocks; ++i) e.process(in, 2, out, 2, int(x.size()));
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}
static void testDenormals() {
    // A decaying tail must not cost more than live audio.
    AudioEngine e; e.prepare(48000); setAll(e, 5, 50, 3000, 100);
    const Buf x = noise(512, 0.5f, 14), silent(512, 0.0f);
    const double live = secondsFor(e, x, 4000), tail = secondsFor(e, silent, 4000);
    std::printf("    tail / live cost %.2f; live cost %.2f %% of one core at 48 kHz\n", tail / live, 100 * live / (4000 * 512 / 48000.0));
    static AudioEngine full; full.prepare(48000);
    for (int i = 0; i < kNumLines; ++i) { auto& p = full.parameters(); p.set(i, LineParam::Enabled, 1); p.set(i, LineParam::Pitch, 5); p.set(i, LineParam::ModDepth, 50); p.set(i, LineParam::Saturation, 50); p.set(i, LineParam::Feedback, 110); for (int j = 0; j < kNumLines; ++j) p.set(sendParam(i, j), 30); }
    std::printf("    eight lines, every control and all 64 connections: %.1f %% of one core at 48 kHz\n", 100 * secondsFor(full, x, 1000) / (1000 * 512 / 48000.0));
    for (float over : {0.0f, 1.0f, 2.0f, 3.0f}) { full.parameters().set(Param::Oversampling, over); secondsFor(full, x, 50); std::printf("      oversampling %gx: %.1f %%\n", std::exp2(double(over)), 100 * secondsFor(full, x, 1000) / (1000 * 512 / 48000.0)); }
    for (int i = 0; i < kNumLines; ++i) full.parameters().set(i, LineParam::Resonator, 50);
    full.parameters().set(Param::Oversampling, 2); secondsFor(full, x, 50); std::printf("      4x and eight resonators: %.1f %%\n", 100 * secondsFor(full, x, 1000) / (1000 * 512 / 48000.0));
    for (int i = 0; i < kNumLines; ++i) { auto& p = full.parameters(); p.set(i, LineParam::Grain, 50); p.set(i, LineParam::GrainDensity, 60); p.set(i, LineParam::GrainSize, 200); p.set(i, LineParam::Time, 50); p.set(i, LineParam::Spectral, 50); p.set(i, LineParam::SpectralSmear, 50); p.set(i, LineParam::Diffusion, 50); }
    full.parameters().set(Param::Reverb, 50); full.parameters().set(Param::MasterCompressor, 50); secondsFor(full, x, 300);
    { static AudioEngine calm, busy; for (auto* q : {&calm, &busy}) { q->prepare(48000); for (int i = 0; i < kNumLines; ++i) q->parameters().set(i, LineParam::Enabled, 1); } secondsFor(calm, x, 100); const double c0 = secondsFor(calm, x, 1000); auto& p = busy.parameters(); p.set(controlParam(ControlParam::Evolution), 1); p.set(controlParam(ControlParam::Complexity), 100); for (int k = 0; k < kNumSlots; ++k) connect(p, k, ModSource::Lfo1, lineParam(k % 8, LineParam::Pan), 1); 
      ControlProgram pr; for (std::size_t k = 0; k < kNumSoundParams; ++k) if (std::string_view(kParameterInfo[k].name) != "pan" && std::string_view(kParameterInfo[k].name) != "width" && !std::string_view(kParameterInfo[k].name).starts_with("from")) pr.ranges[k].allowed = false; busy.setControlProgram(pr); secondsFor(busy, x, 100); std::printf("      evolution of 72 parameters and 16 modulations add %.1f %%\n", 100 * (secondsFor(busy, x, 1000) - c0) / (1000 * 512 / 48000.0)); }
    std::vector<double> times; times.reserve(8000); double total = 0; Buf oa(64), ob(64); const float* pin[] = {x.data(), x.data()}; float* pout[] = {oa.data(), ob.data()};
    for (int i = 0; i < 8000; ++i) { const auto t = std::chrono::steady_clock::now(); full.process(pin, 2, pout, 2, 64); const double d = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); times.push_back(d); total += d; }
    std::sort(times.begin(), times.end()); const auto share = [&](double q) { return 100 * times[std::size_t(q * 7999)] / (64 / 48000.0); };
    std::printf("      absolutely everything on: %.1f %%; 64-sample blocks: median %.0f %%, 99 %% under %.0f %%, 99.9 %% under %.0f %%, slowest %.0f %% of the deadline\n", 100 * total / (8000 * 64 / 48000.0), share(0.5), share(0.99), share(0.999), share(1));
    CHECK(tail < 2 * live, "tail %g s, live %g s", tail, live);
}

// Plays a two-second chord, stops the input and listens for `minutes`.
static void soak(int minutes) {
    struct Case { const char* name; float feedback, delay; double hz[3]; };
    const Case cases[] = {{"100 % feedback, 55/220/3520 Hz", 100, 400, {55, 220, 3520}},
                          {"115 % feedback, 55/220/3520 Hz", 115, 400, {55, 220, 3520}},
                          {"115 % feedback, 7.3 ms loop", 115, 7.3f, {110, 440, 1760}}};
    for (const auto& c : cases) {
        AudioEngine e; e.prepare(48000); setAll(e, c.delay, c.feedback, 20000, 100);
        Buf in(48000), l(48000), r(48000); double first = 0, last = 0, lo = 1e9, hi = -1e9, peak = 0, dc = 0; long bad = 0;
        double tone[2][3] = {};
        for (int s = 0; s < minutes * 60; ++s) {
            for (std::size_t i = 0; i < in.size(); ++i) {
                const double t = s + double(i) / 48000; in[i] = 0;
                if (s < 2) for (double hz : c.hz) in[i] += float(0.05 * std::sin(2 * std::numbers::pi * hz * t) * std::sin(std::numbers::pi * t / 2));
            }
            const float* pi[] = {in.data()}; float* po[] = {l.data(), r.data()};
            e.process(pi, 1, po, 2, 48000);
            double mean = 0;
            for (float v : l) { bad += !std::isfinite(v); peak = std::max(peak, std::abs(double(v))); mean += v; }
            const double level = db(rms(l.data(), l.size()));
            if (s == 60 || s == minutes * 60 - 1) {
                for (int k = 0; k < 3; ++k) { std::complex<double> z{};
                    for (std::size_t i = 0; i < l.size(); ++i) z += double(l[i]) * std::polar(1.0, -2 * std::numbers::pi * c.hz[k] * double(i) / 48000);
                    tone[s != 60][k] = db(std::abs(z) / 24000); }
            }
            if (s == 60) first = level;
            if (s >= 60) { last = level; lo = std::min(lo, level); hi = std::max(hi, level); dc = std::max(dc, std::abs(mean / 48000)); }
        }
        std::printf("    %-32s %d min: %.2f -> %.2f dB RMS (range %.2f dB), peak %.2f dBFS, DC %.1e\n", c.name, minutes, first, last, hi - lo, db(peak), dc);
        std::printf("      per tone change: %g Hz %+.3f, %g Hz %+.3f, %g Hz %+.3f dB\n", c.hz[0], tone[1][0] - tone[0][0], c.hz[1], tone[1][1] - tone[0][1], c.hz[2], tone[1][2] - tone[0][2]);
        if (c.feedback == 100) {
            // Theory: each pass through the 0.1 Hz high-pass costs 10 log10(1 + (0.1 / f)^2) dB.
            const double passes = (minutes * 60 - 61) / 0.4;
            for (int k = 0; k < 3; ++k) { const double th = -10 * passes * std::log10(1 + std::pow(0.1 / c.hz[k], 2));
                CHECK(std::abs(tone[1][k] - tone[0][k] - th) < 0.05, "%g Hz: %.3f dB, theory %.3f", c.hz[k], tone[1][k] - tone[0][k], th); }
        }
        CHECK(bad == 0, "%ld", bad); CHECK(peak <= double(float(AudioEngine::kOutputCeiling)), "%g", peak);
        if (c.delay >= 20) CHECK(hi - lo < 0.25, "level drifted over %.2f dB", hi - lo);
        CHECK(last > -30 && last < -3, "level %.2f", last); CHECK(dc < 1e-3, "DC %g", dc);
    }
}

// Eight different self-sustaining lines at once, some of them always changing.
static void soakAll(int minutes) {
    AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(Param::Mix, 100); p.set(Param::OutputLevel, -12);
    const float set[8][6] = {{400, 100, 0, 0, 0, 0}, {533, 115, 0, 0, 0, 0}, {11, 120, 0, 0, 40, 0}, {810, 120, 12, 0, 0, 0}, {187, 120, -7, 0, 0, 20}, {1250, 110, 0, 100, 0, 0}, {271, 120, 0.1f, 50, 70, 40}, {67, 115, 0, 80, 0, 100}};
    for (int i = 0; i < kNumLines; ++i) { p.set(i, LineParam::Enabled, 1); p.set(i, LineParam::Delay, set[i][0]); p.set(i, LineParam::Feedback, set[i][1]); p.set(i, LineParam::Pitch, set[i][2]);
        p.set(i, LineParam::Resonance, set[i][3]); p.set(i, LineParam::Saturation, set[i][4]); p.set(i, LineParam::ModDepth, set[i][5]); }
    Buf in = noise(48000, 0.2f, 30), l(48000), r(48000); double lo = 1e9, hi = -1e9, peak = 0, dc = 0; long bad = 0;
    for (int s = 0; s < minutes * 60; ++s) {
        if (s == 2) std::fill(in.begin(), in.end(), 0.0f);
        const float* pi[] = {in.data()}; float* po[] = {l.data(), r.data()}; e.process(pi, 1, po, 2, 48000);
        double mean = 0; for (std::size_t i = 0; i < l.size(); ++i) { bad += !std::isfinite(l[i]) || !std::isfinite(r[i]); peak = std::max({peak, std::abs(double(l[i])), std::abs(double(r[i]))}); mean += l[i]; }
        if (s >= 60) { const double v = db(std::hypot(rms(l.data(), 48000), rms(r.data(), 48000)) / std::sqrt(2.0)); lo = std::min(lo, v); hi = std::max(hi, v); dc = std::max(dc, std::abs(mean / 48000)); }
    }
    std::printf("    eight lines together              %d min: %.2f to %.2f dB RMS, peak %.2f dBFS, largest 1 s mean %.1e\n", minutes, lo, hi, db(peak), dc);
    CHECK(bad == 0, "%ld", bad); CHECK(hi - lo < 6 && lo > -40, "level %.2f to %.2f", lo, hi); CHECK(peak <= double(float(AudioEngine::kOutputCeiling)), "%g", peak); CHECK(dc < 5e-3, "%g", dc);
}

// Networks in which every line feeds every line.
static void soakNetwork(int minutes, int firstKind = 0) {
    for (int kind = firstKind; kind < 3; ++kind) {
        AudioEngine e; bare(e); auto& p = e.parameters(); openAll(p); std::mt19937 g(9); std::uniform_real_distribution<float> u(-120, 120);
        const float ms[8] = {211, 307, 401, 503, 613, 709, 811, 919};
        for (int i = 0; i < kNumLines; ++i) p.set(i, LineParam::Delay, ms[i]);
        if (kind == 2) { house(p, 1.3f); // each line with its own Phase 4 character. The modules use up some energy: at 110 % this network slowly fades
            for (int i = 0; i < kNumLines; ++i) p.set(i, LineParam::Feedback, 97.5f);
            // Sound settles in the lines that lose least, often as two lines of opposite polarity. At the
            // same pan position they cancel and a full network sounds empty. The default pans differ.
            for (int i = 0; i < kNumLines; ++i) p.set(i, LineParam::Pan, kParameterInfo[std::size_t(lineParam(i, L::Pan))].def);
            p.set(0, L::Resonator, 40); p.set(1, L::Grain, 80); p.set(1, L::GrainReverse, 30); p.set(2, L::Spectral, 80); p.set(2, L::SpectralSmear, 60); p.set(3, L::Time, 80); p.set(3, L::TimeSpeed, -60);
            p.set(4, L::Diffusion, 80); p.set(4, L::Swirl, 20); p.set(5, L::Saturation, 40); p.set(5, L::SaturationType, 3); p.set(6, L::FilterType, 4); p.set(6, L::FilterFreq, 220); p.set(6, L::Resonance, 40); p.set(7, L::Spectral, 60); p.set(7, L::SpectralWarp, 5); p.set(Param::Reverb, 40); }
        else if (kind == 0) { house(p, 1); for (int i = 0; i < kNumLines; ++i) p.set(i, LineParam::Feedback, 75); }
        else for (int a = 0; a < kNumLines; ++a) for (int b = 0; b < kNumLines; ++b) p.set(sendParam(a, b), u(g));
        Buf in = noise(48000, kind == 0 ? 0.05f : 0.2f, 50), l(48000), r(48000); double lo = 1e9, hi = -1e9, peak = 0, first = 0, last = 0; long bad = 0;
        for (int s = 0; s < minutes * 60; ++s) {
            if (s == 2) std::fill(in.begin(), in.end(), 0.0f);
            const float* pi[] = {in.data()}; float* po[] = {l.data(), r.data()}; e.process(pi, 1, po, 2, 48000);
            for (float v : l) { bad += !std::isfinite(v); peak = std::max(peak, std::abs(double(v))); }
            const double v = db(rms(l.data(), 48000)); if (s >= 60) { if (s < 120) first += v / 60; if (s >= minutes * 60 - 60) last += v / 60; lo = std::min(lo, v); hi = std::max(hi, v); }
        }
        std::printf("    %s %d min: minute average %.2f -> %.2f dB RMS (seconds %.2f to %.2f), peak %.2f dBFS\n", kind == 0 ? "lossless 8 x 8 network, 100 %   " : (kind == 1 ? "random 8 x 8 network, +/-120 %  " : "all Phase 4 modules, 130 %      "), minutes, first, last, lo, hi, db(peak));
        CHECK(bad == 0, "%ld", bad); CHECK(last > -35 && last < -6, "average %.1f dB", last);
        // In the module network sound keeps moving between lines of different loudness, so only its
        // presence and its bounds are fixed, not its level.
        if (kind < 2) CHECK(std::abs(last - first) < (kind == 0 ? 0.3 : 3.0), "drift %.2f dB", last - first);
    }
}

// Everything moves on its own: evolution, chaos and modulation on eight connected lines.
static void soakEvolution(int minutes) {
    AudioEngine e; e.prepare(48000); auto& p = e.parameters(); everythingMoves(p, 5); p.set(slotParam(2, SlotParam::Amount), 0); p.set(Param::Regeneration, 100); for (int i = 0; i < kNumLines; ++i) { p.set(i, L::Feedback, 95); if (i % 2) { p.set(i, L::FilterType, 1); p.set(i, L::FilterFreq, 160); } }
    Buf in = noise(48000, 0.2f, 90), l(48000), r(48000); double lo = 99, hi = -99, peak = 0, dc = 0; long bad = 0, silent = 0;
    for (int s = 0; s < minutes * 60; ++s) { if (s == 2) std::fill(in.begin(), in.end(), 0.0f); const float* pi[] = {in.data()}; float* po[] = {l.data(), r.data()}; e.process(pi, 1, po, 2, 48000); double mean = 0; for (float v : l) { bad += !std::isfinite(v); peak = std::max(peak, std::abs(double(v))); mean += v; }
        if (s < 60) continue; const double v = db(std::hypot(rms(l.data(), 48000), rms(r.data(), 48000)) / std::sqrt(2.0)); lo = std::min(lo, v); hi = std::max(hi, v); silent += v < -60; dc = std::max(dc, std::abs(mean / 48000)); }
    std::printf("    everything evolving %d min: seconds %.1f to %.1f dB RMS, peak %.2f dBFS, %ld silent seconds, largest 1 s mean %.1e\n", minutes, lo, hi, db(peak), silent, dc);
    CHECK(bad == 0 && silent == 0, "%ld bad, %ld silent", bad, silent); CHECK(peak <= double(float(AudioEngine::kOutputCeiling)) && dc < 0.02, "peak %g, DC %g", peak, dc);
}

// One two-second chord, INFINITE, and nothing else.
static void soakInfinite(int minutes) {
    for (int kind = 0; kind < 2; ++kind) { AudioEngine e; e.prepare(48000); auto& p = e.parameters(); p.set(Param::Mix, 100); for (int i = 0; i < 5; ++i) { p.set(i, L::Enabled, 1); p.set(i, L::Delay, float(310 + 230 * i)); p.set(i, L::Feedback, 60); p.set(i, L::FilterFreq, 12000); }
        if (kind == 1) { p.set(1, L::Pitch, 12); p.set(3, L::Pitch, -5); p.set(2, L::Grain, 60); p.set(Param::Propagation, 60); p.set(controlParam(ControlParam::Evolution), 1); }
        Buf in(48000), l(48000), r(48000); double first = 0, last = 0, lo = 99, hi = -99, peak = 0; long bad = 0; for (int s = 0; s < minutes * 60; ++s) { for (std::size_t i = 0; i < in.size(); ++i) { const double t = s + double(i) / 48000; in[i] = 0; if (s < 2) for (double hz : {110.0, 277.2, 415.3}) in[i] += float(0.06 * std::sin(2 * std::numbers::pi * hz * t) * std::sin(std::numbers::pi * t / 2)); } if (s == 2) p.set(Param::Infinite, 1);
            const float* pi[] = {in.data()}; float* po[] = {l.data(), r.data()}; e.process(pi, 1, po, 2, 48000); for (float v : l) { bad += !std::isfinite(v); peak = std::max(peak, std::abs(double(v))); } const double v = db(rms(l.data(), 48000)); if (s >= 60) { if (s < 120) first += v / 60; if (s >= minutes * 60 - 60) last += v / 60; lo = std::min(lo, v); hi = std::max(hi, v); } }
        std::printf("    INFINITE, one chord, %s %d min: minute average %.2f -> %.2f dB RMS (seconds %.1f to %.1f), peak %.2f dBFS\n", kind ? "propagation and evolution" : "five plain lines         ", minutes, first, last, lo, hi, db(peak)); CHECK(bad == 0 && lo > -55 && peak <= double(float(AudioEngine::kOutputCeiling)), "%ld bad, lowest %.1f", bad, lo); if (!kind) CHECK(std::abs(last - first) < 0.5, "drift %.2f dB", last - first); }
}

// Many random configurations, one minute each, straight into one another.
static void soakRandom(int count) {
    AudioEngine e; e.prepare(48000); const Buf quiet(48000, 0.0f); Buf x = noise(48000, 0.2f, 120), l(48000), r(48000); double peak = 0, dc = 0; long bad = 0; int alive = 0;
    for (int k = 0; k < count; ++k) { e.parameters().setAll(randomize(defaultValues(), {}, {}, std::uint32_t(5000 + k))); double last = 0; for (int s = 0; s < 60; ++s) { const Buf& now = s < 3 ? x : quiet; const float* in[] = {now.data()}; float* out[] = {l.data(), r.data()}; e.process(in, 1, out, 2, 48000); double mean = 0; for (float v : l) { bad += !std::isfinite(v); peak = std::max(peak, std::abs(double(v))); mean += v; } if (s > 5) dc = std::max(dc, std::abs(mean / 48000)); last = db(rms(l.data(), 48000)); } alive += last > -50; }
    std::printf("    %d random configurations, a minute each: peak %.2f dBFS, largest 1 s mean %.1e, %ld invalid samples, %d still sounding after a minute\n", count, db(peak), dc, bad, alive); CHECK(bad == 0 && peak <= double(float(AudioEngine::kOutputCeiling)) && dc < 0.02, "%ld, %g, %g", bad, peak, dc);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--soak-random") soakRandom(std::atoi(argv[2])); else
    if (argc == 3 && std::string(argv[1]) == "--soak-infinite") soakInfinite(std::atoi(argv[2])); else
    if (argc == 3 && std::string(argv[1]) == "--soak-evolution") soakEvolution(std::atoi(argv[2])); else
    if (argc == 3 && std::string(argv[1]) == "--soak-modules") soakNetwork(std::atoi(argv[2]), 2); else
    if (argc == 3 && std::string(argv[1]) == "--soak") { soak(std::atoi(argv[2])); soakAll(std::atoi(argv[2])); soakNetwork(std::atoi(argv[2])); soakEvolution(std::atoi(argv[2])); soakInfinite(std::atoi(argv[2])); }
    else {
        const struct { const char* name; void (*fn)(); } tests[] = {
            {"echo timing and level, all sample rates", testEchoes}, {"dry path is bit-exact", testDryNull},
            {"buffer size does not change the sound", testBlockSizes}, {"mono, stereo, in-place, no input", testChannelLayouts},
            {"random parameters, overloads, NaN and Inf", testAbuse}, {"limiter ceiling", testLimiter}, {"DC removal", testDc},
            {"no clicks on parameter changes", testClicks}, {"interpolation never amplifies", testInterpolationGain},
            {"decay rate matches theory", testDecayRate}, {"no allocation while processing", testRealtimeSafety},
            {"parameter writes from another thread", testThreads}, {"sample-rate change and reset", testReprepare},
            {"held level survives delay changes", testGovernorAfterDelayChange},
            {"parameter table", testParameterTable}, {"eight lines are independent", testLineIndependence}, {"all lines behave alike", testEveryLineAlike},
            {"pitch shift", testPitch}, {"filter and resonance", testFilter}, {"saturation", testSaturation}, {"level, pan, width, line mix", testStereoControls},
            {"delay modulation", testModulation}, {"mute and solo", testMuteSolo}, {"freeze repeats bit-exact", testFreeze}, {"line on/off", testEnable},
            {"no clicks from line controls", testLineClicks},
            {"every matrix connection", testEveryConnection}, {"serial and parallel routing", testSerialParallel}, {"feedback groups and loop gain", testGrouping},
            {"a chain without a loop is not held back", testChainUngoverned}, {"network decay matches theory", testDecayBelowUnity}, {"random matrices", testRandomMatrices},
            {"matrix: buffer sizes, live rewiring", testMatrixBlocksAndClicks}, {"joining and separating loud loops", testRegroupLoud},
            {"filter types", testFilterTypes}, {"distortion types and oversampling", testDistortionTypes}, {"oversampling keeps loop time and treble", testOversamplingKeepsTime},
            {"resonator models", testResonator},
            {"time processor", testTime}, {"grains", testGrains}, {"spectral processor", testSpectral}, {"space", testSpace}, {"master section", testMaster},
            {"new modules never amplify", testNothingAmplifies}, {"all modules: buffer sizes", testAllModulesBlocks},
            {"LFOs and followers", testLfos}, {"evolution keeps to its limits", testEvolution}, {"sound sculptor", testSculptor}, {"timeline", testTimeline},
            {"same seed, same sound", testRepeatable}, {"regeneration", testRegeneration}, {"no clicks from modulation", testMovementClicks}, {"control thread safety", testControlSafety},
            {"infinite holds and releases", testInfinite}, {"held sound keeps its shape", testNoCollapse}, {"self-propagation", testPropagation}, {"memory playback", testMemoryPlayback}, {"save and restore sound", testSaveSound}, {"infinite and memory: details", testPhase6Details},
            {"random: rules and locks", testRandomRules}, {"smart random by ear", testSmartRandom}, {"mutate keeps the character", testMutate}, {"whole configurations", testWholeConfigurations},
            {"scenes select and glide", testScenes}, {"scene blend rules", testSceneBlend}, {"scene changes in sound", testSceneSound}, {"capture to file", testCapture}, {"new sample rates", testNewSampleRates}, {"INFINITE survives reopening", testRestoreInfinite},
            {"decaying tail stays cheap", testDenormals}};
        const std::string only_ = argc == 3 && std::string(argv[1]) == "--only" ? argv[2] : "";
        for (const auto& t : tests) { if (std::string(t.name).find(only_) == std::string::npos) continue; const int before = gFailures; std::printf("%s\n", t.name); t.fn(); std::printf("  %s\n", gFailures == before ? "ok" : "FAILED"); }
    }
    std::printf("%s (%d failures)\n", gFailures ? "FAILED" : "PASSED", gFailures);
    return gFailures != 0;
}
