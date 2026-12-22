// Renders the listening demo: one short phrase, first dry, then through eight lines.
#include "feedarch/AudioEngine.h"

#include <cstdio>
#include <fstream>
#include <functional>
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

int main(int argc, char** argv) {
    if (argc != 2) { std::puts("usage: feedarch_demo <out.wav>"); return 1; }
    using P = ParameterStore;
    const Track source = phrase();
    // `move` is called every 10 ms with the time in seconds and plays the part of the user's hand.
    const struct { const char* name; double seconds; std::function<void(P&)> init; std::function<void(P&, double)> move; } parts[] = {
        {"1 dry phrase, no effect", 5, [&](P& p) { p.set(Param::Mix, 0); }, {}},
        {"2 eight echoes across the stereo field", 14, [&](P& p) { setAll(p, 60, -2, {{
             {250, 70, 0, 0, 9000, 0, 0, 0, 1, 100, -90, -4}, {375, 72, 0, 0, 7000, 0, 0, 0, 1, 100, 90, -4}, {500, 68, 0, 0, 5000, 0, 0, 0, 1, 100, -45, -4}, {625, 66, 0, 0, 3500, 0, 0, 0, 1, 100, 50, -4},
             {875, 60, 0, 0, 2500, 30, 0, 0, 1, 100, -70, -4}, {1125, 55, 0, 0, 2000, 30, 0, 0, 1, 100, 70, -4}, {125, 60, 0, 0, 1200, 40, 0, 0, 1, 100, 0, -6}, {1500, 50, 0, 0, 12000, 0, 0, 0, 1, 100, 20, -4}}}); }, {}},
        {"3 octaves and fifths climbing into a cloud", 28, [&](P& p) { setAll(p, 80, -3, {{
             {730, 104, 12, 0, 9000, 0, 10, 8, 0.23f, 160, -40, -8}, {910, 100, 7, 0, 7000, 0, 10, 8, 0.17f, 160, 50, -7}, {1230, 104, -12, 0, 3000, 0, 20, 4, 0.11f, 100, 0, -4}, {1610, 100, 0, 8, 6000, 0, 0, 15, 0.31f, 180, -70, -4},
             {1430, 100, 0, -8, 6000, 0, 0, 15, 0.27f, 180, 70, -4}, {2130, 98, 5, 0, 5000, 0, 0, 10, 0.13f, 150, 30, -8}, {1870, 98, 19, 0, 8000, 0, 0, 10, 0.19f, 200, -20, -14}, {2570, 102, -5, 0, 4000, 0, 0, 10, 0.07f, 150, -10, -8}}}); }, {}},
        {"4 eight tuned resonators ring as a metal chord", 18, [&](P& p) {
             const float hz[8] = {82.41f, 123.47f, 185.0f, 277.18f, 311.13f, 415.3f, 554.37f, 739.99f};
             std::array<Line, kNumLines> v;
             for (std::size_t i = 0; i < 8; ++i) v[i] = {1000 / hz[i], 99.7f, 0, 0, 20000, 0, 0, 0.4f, 0.2f + 0.1f * float(i), 200, i % 2 ? 70.0f : -70.0f, -3};
             setAll(p, 95, -1, v); }, {}},
        {"5 lines freeze one by one, then are transposed", 32, [&](P& p) { setAll(p, 85, -2, {{
             {610, 60, 0, 0, 12000, 0, 0, 0, 1, 120, -60, -3}, {430, 60, 0, 0, 12000, 0, 0, 0, 1, 120, 60, -3}, {970, 60, 0, 0, 9000, 0, 0, 0, 1, 120, 0, -3}, {290, 60, 0, 0, 12000, 0, 0, 0, 1, 120, -85, -5},
             {1330, 60, 0, 0, 5000, 0, 0, 0, 1, 120, 30, -3}, {170, 60, 0, 0, 12000, 0, 0, 0, 1, 120, 85, -7}, {1730, 60, 0, 0, 4000, 0, 0, 0, 1, 120, -30, -3}, {83, 60, 0, 0, 9000, 0, 0, 0, 1, 120, 0, -9}}}); },
         [](P& p, double t) {
             const double at[8] = {0.9, 1.3, 1.7, 0.4, 2.2, 1.45, 2.6, 0.6};
             for (int i = 0; i < 8; ++i) if (t > at[i]) p.set(i, L::Freeze, 1);
             const float steps[6][8] = {{0, 0, 0, 0, 0, 0, 0, 0}, {0, 7, -12, 12, -5, 0, -12, 19}, {-4, 3, -12, 8, -5, 12, -9, 15}, {-7, 5, -19, 12, -7, 17, -12, 0}, {2, 2, -10, 14, -3, 9, -15, 7}, {-12, -12, -24, 0, -12, 12, -24, -12}};
             const int k = t < 7 ? 0 : std::min(5, 1 + int((t - 7) / 4));
             for (int i = 0; i < 8; ++i) p.set(i, L::Pitch, steps[k][i]);
         }},
        {"6 everything above 100 %: saturation, moving filters, drifting pitch", 34, [&](P& p) { setAll(p, 90, 3, {{
             {340, 118, 0, 31, 12000, 0, 45, 20, 0.4f, 150, -50, -5}, {520, 120, -12, 0, 6000, 10, 60, 10, 0.2f, 120, 40, -3}, {21, 112, 0, -17, 12000, 0, 50, 60, 0.13f, 200, -80, -9}, {780, 120, 6, 0, 9000, 0, 40, 25, 0.7f, 150, 70, -7},
             {1190, 116, -1, 0, 12000, 5, 55, 30, 0.09f, 180, 0, -4}, {13, 114, 0, 0, 12000, 0, 70, 80, 0.21f, 200, 85, -10}, {260, 120, 1, 50, 12000, 0, 50, 40, 0.33f, 160, -20, -7}, {91, 118, -24, 0, 5000, 0, 80, 0, 1, 100, 10, -3}}}); },
         [](P& p, double t) {
             for (int i = 0; i < 8; ++i) p.set(i, L::FilterFreq, float(2500 * std::pow(6.0, 0.5 + 0.5 * std::sin(t * (0.23 + 0.07 * i) + i))));
             // Pitch wanders around its origin. A constant shift would carry a line out of range.
             for (int i : {0, 4, 6}) { p.set(i, L::Pitch, 0); p.set(i, L::FinePitch, float(60 * std::sin(t * (0.5 + 0.11 * i) + 2 * i))); }
             if (t > 22) p.set(6, L::Solo, 1);
             if (t > 24) p.set(0, L::Solo, 1);
             if (t > 26) for (int i = 0; i < 8; ++i) p.set(i, L::Solo, 0);
         }}};

    Track out;
    for (const auto& part : parts) {
        AudioEngine e;
        e.prepare(kRate);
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
