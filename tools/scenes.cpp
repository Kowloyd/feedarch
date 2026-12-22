// Renders the SCENES demo and records it with FEEDARCH's own capture engine: one phrase, then four
// scenes with glides between them, then the morph control moved by hand.
#include "feedarch/Audition.h"

#include <cstdio>
#include <thread>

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
    if (argc < 2) { std::puts("usage: feedarch_scenes <out.wav>"); return 1; }
    static AudioEngine e;
    e.prepare(kRate);
    Audition audition;
    RandomizeEngine random(audition.listener());
    SceneManager scenes;
    const std::uint32_t seeds[] = {1002, 4002, 3010, 2002};
    for (int k = 0; k < kNumScenes; ++k) {
        ParameterValues v = random.generate(defaultValues(), {}, {}, seeds[k]).values;
        v[std::size_t(Param::Regeneration)] = 80.0f;
        scenes.store(k, v);
    }
    e.setScenes(scenes.bank());
    auto& p = e.parameters();
    p.set(Param::Mix, 0);
    p.set(Param::OutputLevel, -2);
    const auto control = [&](ControlParam c, float v) { p.set(controlParam(c), v); };
    const Track source = phrase();
    if (!e.capture().start(argv[1], CaptureFormat::Pcm24)) { std::puts(e.capture().error().c_str()); return 1; }
    const double total = 92;
    for (std::size_t s = 0; s < std::size_t(total * kRate); s += 480) {
        const double t = double(s) / kRate;
        // The phrase: dry at 0 s, then once at 4 s and once at 40 s. Everything else is feedback.
        std::vector<float> l(480), r(480);
        for (const double at : {0.0, 4.0, 40.0}) {
            const auto from = std::size_t(at * kRate);
            if (s >= from && s - from + 480 <= source.l.size())
                for (std::size_t i = 0; i < 480; ++i) { l[i] = source.l[s - from + i]; r[i] = source.r[s - from + i]; }
        }
        p.set(Param::Mix, t < 3.5 ? 0.0f : 85.0f);
        control(ControlParam::SceneTime, t < 28 ? 0.6f : 6.0f);
        control(ControlParam::SceneSelect, t < 12 ? 1.0f : (t < 20 ? 2.0f : (t < 28 ? 3.0f : (t < 46 ? 4.0f : 1.0f))));
        control(ControlParam::SceneMorphTo, 2);
        control(ControlParam::SceneMorph, t < 56 || t > 88 ? 0.0f : float(50 - 50 * std::cos(2 * std::numbers::pi * (t - 56) / 16)));
        if (t > total - 3) p.set(Param::OutputLevel, float(-2 - 19 * (t - total + 3)));
        const float* in[] = {l.data(), r.data()};
        float* out[] = {l.data(), r.data()};
        e.process(in, 2, out, 2, 480);
        if (s % 48000 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(25)); // faster than real time: let the writer keep up
    }
    e.capture().stop();
    std::printf("%s: %.1f s recorded, %llu samples lost\n", argv[1], e.capture().secondsRecorded(), static_cast<unsigned long long>(e.capture().samplesLost()));
    return 0;
}
