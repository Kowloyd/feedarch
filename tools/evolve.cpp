// Renders the movement demo: LFOs, the five-stage timeline from the specification and autonomous
// evolution. Each part hears one three-second phrase and nothing after it.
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

static void connect(ParameterStore& p, int slot, ModSource source, Param target, float amount) {
    p.set(slotParam(slot, SlotParam::Source), float(int(source)));
    p.set(slotParam(slot, SlotParam::Target), float(kParameterInfo[std::size_t(target)].id));
    p.set(slotParam(slot, SlotParam::Amount), amount);
}
static void lfo(ParameterStore& p, int i, LfoShape shape, float hz, int division = -1) {
    p.set(lfoParam(i, LfoParam::Shape), float(int(shape)));
    p.set(lfoParam(i, LfoParam::Rate), hz);
    p.set(lfoParam(i, LfoParam::Sync), division >= 0 ? 1.0f : 0.0f);
    if (division >= 0) p.set(lfoParam(i, LfoParam::Division), float(division));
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
    if (argc != 2) { std::puts("usage: feedarch_evolve <out.wav>"); return 1; }
    const Track source = phrase();
    const struct { const char* name; double seconds; std::function<void(AudioEngine&)> setup; } parts[] = {
        {"1 dry phrase", 4, [](AudioEngine& e) { e.parameters().set(Param::Mix, 0); }},
        {"2 held loop, LFOs in time at 100 bpm", 24, [](AudioEngine& e) {
             auto& p = e.parameters();
             network(p, 70, 22);
             p.set(Param::OutputLevel, -8);
             lfo(p, 0, LfoShape::SampleAndHold, 1, 5);
             lfo(p, 1, LfoShape::Square, 1, 6);
             lfo(p, 2, LfoShape::Sine, 1, 1);
             lfo(p, 3, LfoShape::SampleAndHold, 1, 4);
             p.set(0, L::Resonance, 45); p.set(2, L::Resonance, 45); p.set(4, L::Resonance, 45);
             for (int i = 0; i < 3; ++i) connect(p, i, ModSource::Lfo1, lineParam(2 * i, L::FilterFreq), 45);
             connect(p, 3, ModSource::Lfo2, lineParam(1, L::OutputLevel), 60);
             connect(p, 4, ModSource::Lfo2, lineParam(3, L::OutputLevel), -60);
             connect(p, 5, ModSource::Lfo3, lineParam(4, L::Pan), 100);
             connect(p, 6, ModSource::Lfo4, lineParam(5, L::Pan), 100);
         }},
        {"3 timeline: stable, denser, metallic, unstable, falling apart", 78, [](AudioEngine& e) {
             auto& p = e.parameters();
             network(p, 74, 24);
             p.set(Param::OutputLevel, -5);
             for (int i = 0; i < 6; ++i) { p.set(i, L::ResonatorModel, i % 2 ? 1.0f : 2.0f); p.set(i, L::ResonatorDecay, 5); p.set(i, L::ResonatorTune, 123.47f * float(1 + i % 3)); p.set(i, L::GrainSize, 70); p.set(i, L::GrainSpray, 400); p.set(i, L::GrainDensity, 12); }
             std::vector<TimelineStage> s(5);
             for (auto& x : s) x.seconds = 15;
             for (int i = 0; i < 6; ++i) {
                 const auto at = [i](L k) { return lineParam(i, k); };
                 s[1].targets.push_back({at(L::Grain), i % 2 ? 90.0f : 50.0f});
                 s[1].targets.push_back({at(L::GrainDensity), 55});
                 s[2].targets.push_back({at(L::Grain), 10});
                 s[2].targets.push_back({at(L::Resonator), 75});
                 s[2].targets.push_back({at(L::Feedback), 95});
                 s[3].targets.push_back({at(L::Resonator), 15});
                 s[3].targets.push_back({at(L::Saturation), 45});
                 s[3].targets.push_back({at(L::ModDepth), i % 2 ? 60.0f : 25.0f});
                 s[4].targets.push_back({at(L::Feedback), 25});
                 s[4].targets.push_back({at(L::Grain), 100});
                 s[4].targets.push_back({at(L::GrainDensity), 3});
             }
             s[1].targets.push_back({Param::Reverb, 15});
             s[4].targets.push_back({Param::Reverb, 45});
             s[4].targets.push_back({Param::Regeneration, 0});
             ControlProgram c;
             if (!c.timeline.build(s)) std::puts("timeline rejected");
             e.setControlProgram(c);
             p.set(controlParam(ControlParam::Timeline), 1);
         }},
        {"4 autonomous evolution, nobody touches anything", 75, [](AudioEngine& e) {
             auto& p = e.parameters();
             network(p, 86, 27);
             p.set(Param::OutputLevel, -2);
             p.set(Param::Reverb, 20);
             p.set(1, L::Pitch, 12); p.set(4, L::Pitch, -12);
             p.set(1, L::Feedback, 40); p.set(4, L::Feedback, 40);
             p.set(3, L::Spectral, 70);
             p.set(0, L::ResonatorModel, 3); p.set(2, L::ResonatorModel, 1);
             p.set(controlParam(ControlParam::Seed), 12);
             p.set(controlParam(ControlParam::Evolution), 1);
             p.set(controlParam(ControlParam::EvolutionSpeed), 62);
             p.set(controlParam(ControlParam::Complexity), 70);
             p.set(controlParam(ControlParam::MutationDepth), 75);
             p.set(controlParam(ControlParam::Stability), 15);
             p.set(controlParam(ControlParam::SculptorMode), float(int(SculptorMode::Oscillation)));
             p.set(controlParam(ControlParam::SculptorTime), 30);
             p.set(controlParam(ControlParam::SculptorIntensity), 45);
         }}};

    Track out;
    for (const auto& part : parts) {
        static AudioEngine e;
        for (std::size_t i = 0; i < kNumParams; ++i) e.parameters().set(Param(i), kParameterInfo[i].def);
        e.prepare(kRate);
        part.setup(e);
        const auto n = std::size_t(part.seconds * kRate);
        Track t = source;
        t.l.resize(n); t.r.resize(n);
        for (std::size_t s = 0; s < n; s += 480) {
            const double now = double(s) / kRate;
            e.setTransport({true, now, now * 100 / 60, 100});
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
