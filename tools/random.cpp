// Renders the RANDOMIZE and MUTATE demo: one phrase, first dry, then through configurations made
// by RANDOM ALL, then through one of them while MUTATE changes it.
#include "feedarch/Audition.h"
#include "feedarch/MutateEngine.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>

using namespace feedarch;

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

int main(int argc, char** argv) {
    if (argc < 2) { std::puts("usage: feedarch_random <out.wav> [first seed]"); return 1; }
    const auto seed = static_cast<std::uint32_t>(argc > 2 ? std::atoi(argv[2]) : 1);
    const Track source = phrase();
    static AudioEngine e;
    e.prepare(kRate);
    Track out;
    ParameterValues neutral = defaultValues();
    neutral[std::size_t(Param::Mix)] = 85.0f;
    const auto play = [&](const char* name, const ParameterValues& v, double seconds, MutateEngine* mutation) {
        e.parameters().setAll(v);
        e.reset();
        const auto n = std::size_t(seconds * kRate);
        Track t = source;
        t.l.resize(n); t.r.resize(n);
        // Mutation is easier to follow when the phrase comes back.
        if (mutation) for (std::size_t i = kRate * 8; i < n; ++i) { t.l[i] = t.l[i - kRate * 8]; t.r[i] = t.r[i - kRate * 8]; }
        const ParameterLocks none;
        for (std::size_t s = 0; s < n; s += 1600) {
            if (mutation) e.parameters().setAll(mutation->advance(1600.0 / kRate, none));
            const float* in[] = {&t.l[s], &t.r[s]};
            float* o[] = {&t.l[s], &t.r[s]};
            e.process(in, 2, o, 2, int(std::min<std::size_t>(1600, n - s)));
        }
        for (std::size_t i = 0; i < kRate * 2; ++i) { const float g = float(i) / float(kRate * 2); t.l[n - 1 - i] *= g; t.r[n - 1 - i] *= g; }
        std::printf("%6.1f s  %s\n", double(out.l.size()) / kRate, name);
        out.l.insert(out.l.end(), t.l.begin(), t.l.end()); out.r.insert(out.r.end(), t.r.begin(), t.r.end());
        out.l.resize(out.l.size() + kRate / 2); out.r.resize(out.r.size() + kRate / 2);
    };
    ParameterValues dry = neutral;
    dry[std::size_t(Param::Mix)] = 0.0f;
    play("dry phrase", dry, 4.5, nullptr);
    Audition audition;
    RandomizeEngine random(audition.listener());
    for (std::uint32_t k = 0; k < 7; ++k) {
        const HistoryEntry& h = random.generate(neutral, {}, {}, seed + 1000 * k);
        char name[160];
        std::snprintf(name, sizeof name, "RANDOM ALL, seed %u (heard %d): level %.0f dB, tail %.0f dB, centre %.0f Hz", h.seed, random.candidatesHeard(), h.impression.level, h.impression.tail, 100 * std::exp2(h.impression.brightness));
        play(name, h.values, 15, nullptr);
    }
    MutateEngine m;
    MutationOptions o;
    o.amount = 0.5;
    o.depth = 0.6;
    m.setOptions(o, 15);
    m.start(random.history().at(3).values, 3);
    play("MUTATE: a new variation of the fourth one every four seconds", random.history().at(3).values, 40, &m);

    std::ofstream f(argv[1], std::ios::binary);
    const auto put = [&f](std::uint32_t v, int bytes) { for (int i = 0; i < bytes; ++i) f.put(char(v >> (8 * i))); };
    const auto size = std::uint32_t(out.l.size() * 4);
    f << "RIFF"; put(36 + size, 4); f << "WAVEfmt "; put(16, 4); put(1, 2); put(2, 2);
    put(kRate, 4); put(kRate * 4, 4); put(4, 2); put(16, 2); f << "data"; put(size, 4);
    for (std::size_t i = 0; i < out.l.size(); ++i) for (float v : {out.l[i], out.r[i]}) put(std::uint32_t(std::lround(double(v) * 32767)) & 0xFFFF, 2);
    return f ? 0 : 1;
}
