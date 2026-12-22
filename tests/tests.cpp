// Expected values come from the maths of the design, not from recorded output.
#include "feedarch/AudioEngine.h"

#include <atomic>
#include <chrono>
#include <complex>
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
    double prev = -9; for (int i = -3000; i <= 3000; ++i) { const double x = i / 1000.0, y = saturate(x, 8); CHECK(std::abs(y) <= std::abs(x) && y >= prev, "x %g", x); prev = y; }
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
    AudioEngine full; full.prepare(48000);
    for (int i = 0; i < kNumLines; ++i) { auto& p = full.parameters(); p.set(i, LineParam::Enabled, 1); p.set(i, LineParam::Pitch, 5); p.set(i, LineParam::ModDepth, 50); p.set(i, LineParam::Saturation, 50); p.set(i, LineParam::Feedback, 110); }
    std::printf("    eight lines with every control in use: %.1f %% of one core at 48 kHz\n", 100 * secondsFor(full, x, 1000) / (1000 * 512 / 48000.0));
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
        if (c.delay >= 20) CHECK(hi - lo < 0.1, "level drifted over %.2f dB", hi - lo);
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

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--soak") { soak(std::atoi(argv[2])); soakAll(std::atoi(argv[2])); }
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
            {"decaying tail stays cheap", testDenormals}};
        for (const auto& t : tests) { const int before = gFailures; std::printf("%s\n", t.name); t.fn(); std::printf("  %s\n", gFailures == before ? "ok" : "FAILED"); }
    }
    std::printf("%s (%d failures)\n", gFailures ? "FAILED" : "PASSED", gFailures);
    return gFailures != 0;
}
