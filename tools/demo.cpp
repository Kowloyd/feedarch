// Renders the listening demo: one short phrase, first dry, then through the feedback matrix.
#include "feedarch/AudioEngine.h"
#include "feedarch/Routing.h"

#include <cstdio>
#include <fstream>
#include <functional>
#include <random>
#include <utility>

using namespace feedarch;

constexpr int kRate = 48000;
using Buffer = std::vector<float>;
struct Track { Buffer l, r; };

// Four struck-string notes (additive, higher partials fade faster), three seconds in total.
static Track phrase() {
    Track t{Buffer(kRate * 3), Buffer(kRate * 3)};
    const struct { double start, hz, pan; } notes[] = {{0.0, 164.81, 0.35}, {0.45, 246.94, 0.65}, {0.9, 392.0, 0.3}, {1.35, 493.88, 0.7}};
    for (const auto& n : notes)
        for (int i = int(n.start * kRate); i < kRate * 3; ++i) {
            const double s = double(i) / kRate - n.start;
            double v = 0;
            for (int k = 1; k <= 14; ++k)
                v += std::sin(2 * std::numbers::pi * n.hz * k * std::sqrt(1 + 0.0004 * k * k) * s) * std::exp(-s * (1.5 + 0.9 * k)) / std::pow(k, 1.1);
            v *= 0.2 * std::min(1.0, s / 0.002) * std::min(1.0, (3.0 - double(i) / kRate) / 0.3);
            t.l[std::size_t(i)] += float(v * std::sqrt(1 - n.pan) * 1.4);
            t.r[std::size_t(i)] += float(v * std::sqrt(n.pan) * 1.4);
        }
    return t;
}

using L = LineParam;
struct Line { float delay, feedback, pitch, fine, filter, resonance, saturation, modDepth, modRate, width, pan, output; };

static void setLine(ParameterStore& p, int i, const Line& v) {
    p.set(i, L::Enabled, 1);
    const std::pair<L, float> values[] = {{L::Delay, v.delay}, {L::Feedback, v.feedback}, {L::Pitch, v.pitch}, {L::FinePitch, v.fine}, {L::FilterFreq, v.filter},
                                          {L::Resonance, v.resonance}, {L::Saturation, v.saturation}, {L::ModDepth, v.modDepth}, {L::ModRate, v.modRate},
                                          {L::Width, v.width}, {L::Pan, v.pan}, {L::OutputLevel, v.output}};
    for (const auto& [k, x] : values) p.set(i, k, x);
}
static void setAll(ParameterStore& p, float mix, float level, const std::array<Line, kNumLines>& lines) {
    p.set(Param::Mix, mix);
    p.set(Param::OutputLevel, level);
    for (int i = 0; i < kNumLines; ++i) setLine(p, i, lines[std::size_t(i)]);
}

// Every line feeds every other one, with gains that lose nothing at 100 %.
static void mesh(ParameterStore& p, float percent) {
    for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) p.set(sendParam(from, to), to == from ? 0.75f * percent : -0.25f * percent);
}
static const Line plain = {400, 0, 0, 0, 20000, 0, 0, 0, 1, 100, 0, 0};
static const std::array<Line, kNumLines> garden = {{
    {211, 45, 0, 0, 16000, 0, 0, 3, 0.31f, 130, -80, -4}, {307, 45, 0, 0, 12000, 0, 0, 3, 0.23f, 130, 80, -4}, {401, 45, 0, 0, 14000, 0, 0, 3, 0.17f, 130, -50, -4}, {503, 45, 0, 0, 10000, 0, 0, 3, 0.29f, 130, 50, -4},
    {613, 45, 0, 0, 12000, 0, 0, 3, 0.13f, 130, -25, -4}, {709, 45, 0, 0, 9000, 0, 0, 3, 0.19f, 130, 25, -4}, {89, 45, 0, 0, 12000, 0, 0, 3, 0.41f, 130, 0, -4}, {997, 45, 12, 0, 8000, 0, 0, 3, 0.11f, 130, 0, -6}}};

int main(int argc, char** argv) {
    if (argc != 2) { std::puts("usage: feedarch_demo <out.wav>"); return 1; }
    using P = ParameterStore;
    const Track source = phrase();
    // `move` is called every 10 ms with the time in seconds and plays the part of the user's hand.
    const struct { const char* name; double seconds; std::function<void(P&)> init; std::function<void(P&, double)> move; } parts[] = {
        {"1 dry phrase, no effect", 5, [&](P& p) { p.set(Param::Mix, 0); }, {}},
        {"2 eight separate lines", 12, [&](P& p) { setAll(p, 70, -4, garden); }, {}},
        {"3 the same eight lines, now feeding each other", 30, [&](P& p) { setAll(p, 80, -10, garden); mesh(p, 102); }, {}},
        {"4 serial chain: each line reworks the previous one", 14, [&](P& p) {
             setAll(p, 85, -11, {{
                 {310, 82, 7, 0, 12000, 0, 0, 0, 1, 100, 0, 0}, {9.1f, 93, 0, 0, 14000, 0, 0, 30, 0.3f, 150, 0, 0}, {450, 80, 5, 0, 12000, 0, 30, 0, 1, 100, 0, 0}, {5.3f, -92, 0, 0, 14000, 0, 0, 40, 0.2f, 200, 0, 0},
                 {620, 70, -12, 0, 9000, 0, 20, 20, 0.4f, 200, 0, 6}, plain, plain, plain}});
             const int order[] = {0, 1, 2, 3, 4};
             routeSerial(p, order, 110); }, {}},
        {"5 ring of transpositions that always returns home", 40, [&](P& p) {
             const float pitch[8] = {7, -12, 5, 12, -7, -5, 12, -12}; // adds up to zero, so the ring never drifts away
             const float ms[8] = {370, 610, 290, 740, 450, 530, 330, 890};
             std::array<Line, kNumLines> v;
             for (std::size_t i = 0; i < 8; ++i) v[i] = {ms[i], 0, pitch[i], 0, 9000, 0, 10, 6, 0.1f + 0.05f * float(i), 160, i % 2 ? 65.0f : -65.0f, -4};
             setAll(p, 85, -9, v);
             for (int i = 0; i < kNumLines; ++i) p.set(sendParam(i, (i + 1) % kNumLines), 119); }, {}},
        {"6 matrix rewired by hand every four seconds", 40, [&](P& p) { setAll(p, 90, -5, {{
             {17, 95, 0, 0, 9000, 0, 12, 30, 0.2f, 180, -70, -6}, {230, 100, 0, 0, 7000, 0, 12, 10, 0.5f, 150, 60, -4}, {41, 80, 12, 0, 8000, 0, 8, 0, 1, 150, 30, -7}, {520, 90, -12, 0, 5000, 0, 15, 20, 0.3f, 120, -30, -3},
             {7.7f, 90, 0, 0, 12000, 0, 15, 60, 0.13f, 200, 85, -8}, {960, 105, 0, 0, 9000, 0, 8, 15, 0.21f, 180, -85, -4}, {130, 90, 7, 0, 8000, 0, 10, 0, 1, 150, 0, -6}, {1450, 100, 0, 0, 6000, 0, 12, 10, 0.17f, 160, 15, -3}}}); },
         [step = -1](P& p, double t) mutable {
             const int k = int(t / 4);
             if (k == step) return;
             step = k;
             std::mt19937 g(static_cast<unsigned>(100 + k));
             for (int i = 0; i < kNumLines; ++i) p.set(i, L::Mute, (i * 3 + k * 5) % 8 < 3 ? 0.0f : 1.0f); // three lines audible
             for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) {
                 const auto roll = g() % 100;
                 if (to != from) p.set(sendParam(from, to), roll < 22 ? float(int(g() % 240) - 120) : 0.0f);
             }
         }}};

    Track out;
    for (const auto& part : parts) {
        AudioEngine e;
        e.prepare(kRate);
        e.parameters().set(Param::Oversampling, 0); // keeps this demo identical to Phase 3
        part.init(e.parameters());
        const auto n = std::size_t(part.seconds * kRate);
        Track t = source;
        t.l.resize(n); t.r.resize(n);
        for (std::size_t s = 0; s < n; s += 480) {
            const double time = double(s) / kRate;
            if (part.move) part.move(e.parameters(), time);
            const float* in[] = {&t.l[s], &t.r[s]};
            float* o[] = {&t.l[s], &t.r[s]};
            e.process(in, 2, o, 2, 480);
        }
        for (std::size_t i = 0; i < kRate * 2; ++i) { // two-second fade-out between parts
            const float g = float(i) / float(kRate * 2);
            t.l[n - 1 - i] *= g; t.r[n - 1 - i] *= g;
        }
        std::printf("%5.1f s  %s\n", double(out.l.size()) / kRate, part.name);
        out.l.insert(out.l.end(), t.l.begin(), t.l.end()); out.r.insert(out.r.end(), t.r.begin(), t.r.end());
        out.l.resize(out.l.size() + kRate); out.r.resize(out.r.size() + kRate);
    }

    std::ofstream f(argv[1], std::ios::binary);
    const auto put = [&f](std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) f.put(char(v >> (8 * i))); };
    const auto size = std::uint32_t(out.l.size() * 4);
    f << "RIFF"; put(36 + size, 4); f << "WAVEfmt "; put(16, 4); put(1, 2); put(2, 2);
    put(kRate, 4); put(kRate * 4, 4); put(4, 2); put(16, 2); f << "data"; put(size, 4);
    for (std::size_t i = 0; i < out.l.size(); ++i)
        for (float v : {out.l[i], out.r[i]}) put(std::uint32_t(std::lround(double(v) * 32767)) & 0xFFFF, 2);
    return f ? 0 : 1;
}
