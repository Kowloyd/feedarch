// Renders the INFINITE and memory demo. Each part hears a few seconds of input and nothing after it.
#include "feedarch/AudioEngine.h"

#include <cstdio>
#include <fstream>
#include <functional>

using namespace feedarch;
using L = LineParam;

constexpr int kRate = 48000;
struct Track { std::vector<float> l, r; };

static Track phrase() { // four struck-string notes
    Track t{std::vector<float>(kRate * 3), std::vector<float>(kRate * 3)};
    const struct { double start, hz, pan; } notes[] = {{0.0, 164.81, 0.35}, {0.45, 246.94, 0.65}, {0.9, 392.0, 0.3}, {1.35, 493.88, 0.7}};
    for (const auto& n : notes)
        for (int i = int(n.start * kRate); i < kRate * 3; ++i) {
            const double s = double(i) / kRate - n.start;
            double v = 0;
            for (int k = 1; k <= 14; ++k) v += std::sin(2 * std::numbers::pi * n.hz * k * std::sqrt(1 + 0.0004 * k * k) * s) * std::exp(-s * (1.5 + 0.9 * k)) / std::pow(k, 1.1);
            v *= 0.2 * std::min(1.0, s / 0.002) * std::min(1.0, (3.0 - double(i) / kRate) / 0.3);
            t.l[std::size_t(i)] += float(v * std::sqrt(1 - n.pan) * 1.4);
            t.r[std::size_t(i)] += float(v * std::sqrt(n.pan) * 1.4);
        }
    return t;
}

static Track chord() { // one struck chord
    Track t{std::vector<float>(kRate * 3), std::vector<float>(kRate * 3)};
    for (const double hz : {110.0, 164.81, 220.0, 277.18, 415.3})
        for (int i = 0; i < kRate * 3; ++i) {
            const double s = double(i) / kRate;
            double v = 0;
            for (int k = 1; k <= 12; ++k) v += std::sin(2 * std::numbers::pi * hz * k * s) * std::exp(-s * (1.0 + 0.8 * k)) / std::pow(k, 1.2);
            v *= 0.13 * std::min(1.0, s / 0.002) * std::min(1.0, (3.0 - s) / 0.3);
            t.l[std::size_t(i)] += float(v * (hz < 200 ? 1.0 : 0.7));
            t.r[std::size_t(i)] += float(v * (hz < 200 ? 0.7 : 1.0));
        }
    return t;
}
// Six lines feeding each other, high-pass on every other one so that the bass does not take over.
static void network(ParameterStore& p, float feedback, float send) {
    const float ms[6] = {730, 1130, 410, 970, 1490, 590};
    p.set(Param::Mix, 85);
    p.set(Param::Regeneration, 100);
    for (int i = 0; i < 6; ++i) {
        p.set(i, L::Enabled, 1);
        p.set(i, L::Delay, ms[i]);
        p.set(i, L::Feedback, feedback);
        p.set(i, L::OutputLevel, -5);
        p.set(i, L::FilterFreq, i % 2 ? 160.0f : 9000.0f);
        p.set(i, L::FilterType, i % 2 ? 1.0f : 0.0f);
        for (int from = 0; from < 6; ++from) if (from != i) p.set(sendParam(from, i), (i + from) % 3 == 0 ? -send : send);
    }
}

int main(int argc, char** argv) {
    if (argc != 2) { std::puts("usage: feedarch_infinite <out.wav>"); return 1; }
    using P = ParameterStore;
    const Track notes = phrase(), one = chord();
    const auto lines = [](P& p) { network(p, 45, 10); p.set(Param::Regeneration, 0); p.set(Param::OutputLevel, 2); };
    // `move` is called every 10 ms with the time in seconds and plays the part of the user's hand.
    const struct { const char* name; double seconds; const Track* source; std::function<void(P&)> setup; std::function<void(P&, double)> move; } parts[] = {
        {"1 one chord, no effect", 4, &one, [](P& p) { p.set(Param::Mix, 0); }, {}},
        {"2 the same chord through six lines: it fades", 10, &one, lines, {}},
        {"3 the same, INFINITE on at 2 s, released at 24 s", 32, &one, [&](P& p) { lines(p); p.set(Param::InfiniteRelease, 5); },
         [](P& p, double t) { p.set(Param::Infinite, t > 2 && t < 24 ? 1.0f : 0.0f); }},
        {"4 INFINITE with propagation, transposing lines and evolution", 60, &one, [&](P& p) {
             lines(p);
             p.set(1, L::Pitch, 12); p.set(3, L::Pitch, 7); p.set(4, L::Pitch, -12);
             p.set(2, L::Grain, 50); p.set(5, L::Diffusion, 70);
             p.set(Param::Reverb, 20); p.set(Param::Propagation, 70); p.set(Param::InfiniteRelease, 6); p.set(Param::OutputLevel, 0);
             p.set(controlParam(ControlParam::Evolution), 1); p.set(controlParam(ControlParam::EvolutionSpeed), 55); p.set(controlParam(ControlParam::MutationDepth), 50);
         }, [](P& p, double t) { p.set(Param::Infinite, t > 2 && t < 50 ? 1.0f : 0.0f); }},
        {"5 memory: phrase kept, then backwards, half speed, scattered, frozen", 46, &notes, [&](P& p) {
             lines(p); p.set(Param::MemorySource, 0); p.set(Param::MemoryLength, 2.6f); p.set(Param::MemoryPosition, 3.0f); p.set(Param::OutputLevel, -1);
         }, [](P& p, double t) {
             p.set(Param::MemoryHold, t > 3 ? 1.0f : 0.0f);
             const bool on = t > 5 && t < 43;
             p.set(Param::MemoryToOutput, on ? 80.0f : 0.0f);
             p.set(Param::MemoryToLines, on && t > 14 ? 45.0f : 0.0f);
             p.set(Param::MemorySpeed, t < 14 ? -100.0f : (t < 24 ? 50.0f : 100.0f));
             if (t > 24) { p.set(Param::MemoryMode, t < 34 ? 2.0f : 1.0f); p.set(Param::MemoryLength, 0.5f); }
             if (t > 34) p.set(Param::MemoryPosition, 1.4f);
         }}};

    Track out;
    for (const auto& part : parts) {
        static AudioEngine e;
        for (std::size_t i = 0; i < kNumParams; ++i) e.parameters().set(Param(i), kParameterInfo[i].def);
        e.prepare(kRate);
        part.setup(e.parameters());
        const auto n = std::size_t(part.seconds * kRate);
        Track t = *part.source;
        t.l.resize(n); t.r.resize(n);
        for (std::size_t s = 0; s < n; s += 480) {
            const double now = double(s) / kRate;
            if (part.move) part.move(e.parameters(), now);
            const float* in[] = {&t.l[s], &t.r[s]};
            float* o[] = {&t.l[s], &t.r[s]};
            e.process(in, 2, o, 2, 480);
        }
        const std::size_t fade = std::min<std::size_t>(kRate * 2, n / 4);
        for (std::size_t i = 0; i < fade; ++i) { const float g = float(i) / float(fade); t.l[n - 1 - i] *= g; t.r[n - 1 - i] *= g; }
        std::printf("%5.1f s  %s\n", double(out.l.size()) / kRate, part.name);
        out.l.insert(out.l.end(), t.l.begin(), t.l.end()); out.r.insert(out.r.end(), t.r.begin(), t.r.end());
        out.l.resize(out.l.size() + kRate / 2); out.r.resize(out.r.size() + kRate / 2);
    }
    std::ofstream f(argv[1], std::ios::binary);
    const auto put = [&f](std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) f.put(char(v >> (8 * i))); };
    const auto size = std::uint32_t(out.l.size() * 4);
    f << "RIFF"; put(36 + size, 4); f << "WAVEfmt "; put(16, 4); put(1, 2); put(2, 2);
    put(kRate, 4); put(kRate * 4, 4); put(4, 2); put(16, 2); f << "data"; put(size, 4);
    for (std::size_t i = 0; i < out.l.size(); ++i) for (float v : {out.l[i], out.r[i]}) put(std::uint32_t(std::lround(double(v) * 32767)) & 0xFFFF, 2);
    return f ? 0 : 1;
}
