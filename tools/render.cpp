// Offline renderer: runs a WAV file (or a built-in plucked note) through the engine.
#include "feedarch/AudioEngine.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

using namespace feedarch;
using Bytes = std::vector<unsigned char>;

struct Audio { double rate = 48000; std::vector<float> l, r; };

static std::uint32_t u32(const Bytes& b, std::size_t i) { return b[i] | b[i + 1] << 8 | b[i + 2] << 16 | std::uint32_t(b[i + 3]) << 24; }
static unsigned u16(const Bytes& b, std::size_t i) { return unsigned(b[i] | b[i + 1] << 8); }

static bool readWav(const char* path, Audio& a) {
    std::ifstream f(path, std::ios::binary);
    const Bytes b{std::istreambuf_iterator<char>(f), {}};
    if (b.size() < 12 || std::memcmp(&b[0], "RIFF", 4) || std::memcmp(&b[8], "WAVE", 4)) return false;
    unsigned format = 0, channels = 0, bits = 0;
    for (std::size_t p = 12; p + 8 <= b.size();) {
        const std::size_t body = p + 8, size = std::min<std::size_t>(u32(b, p + 4), b.size() - body);
        if (!std::memcmp(&b[p], "fmt ", 4) && size >= 16) {
            format = u16(b, body); channels = u16(b, body + 2); a.rate = u32(b, body + 4); bits = u16(b, body + 14);
            if (format == 0xFFFE && size >= 26) format = u16(b, body + 24);
        } else if (!std::memcmp(&b[p], "data", 4)) {
            const bool ok = (format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32);
            if (!ok || channels == 0) return false;
            const std::size_t width = bits / 8, frame = width * channels;
            for (std::size_t i = body; i + frame <= body + size; i += frame) {
                float v[2];
                for (unsigned c = 0; c < 2; ++c) {
                    const std::size_t s = i + width * std::min(c, channels - 1);
                    std::uint32_t raw = 0;
                    for (std::size_t k = 0; k < width; ++k) raw |= std::uint32_t(b[s + k]) << (8 * (4 - width + k));
                    if (format == 3) std::memcpy(&v[c], &raw, 4);
                    else v[c] = float(double(std::int32_t(raw)) / 2147483648.0);
                }
                a.l.push_back(v[0]); a.r.push_back(v[1]);
            }
            return true;
        }
        p = body + size + (size & 1);
    }
    return false;
}

static bool writeWav24(const char* path, const Audio& a) {
    Bytes b;
    const auto put = [&b](std::uint32_t v, int n) { for (int i = 0; i < n; ++i) b.push_back(static_cast<unsigned char>(v >> (8 * i))); };
    const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
    const auto rate = std::uint32_t(a.rate), size = std::uint32_t(a.l.size() * 6);
    tag("RIFF"); put(36 + size, 4); tag("WAVE"); tag("fmt "); put(16, 4); put(1, 2); put(2, 2);
    put(rate, 4); put(rate * 6, 4); put(6, 2); put(24, 2); tag("data"); put(size, 4);
    for (std::size_t i = 0; i < a.l.size(); ++i)
        for (float v : {a.l[i], a.r[i]}) put(std::uint32_t(std::int32_t(std::lround(double(v) * 8388607.0))), 3);
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
    return bool(f);
}

// Plucked string (Karplus-Strong), A2, panned slightly by using different noise per side.
static Audio pluck() {
    Audio a; std::uint32_t seed = 1;
    for (auto* ch : {&a.l, &a.r}) {
        std::vector<double> s(436);
        for (auto& x : s) { seed = seed * 1664525u + 1013904223u; x = double(seed) / 4294967296.0 - 0.5; }
        std::size_t p = 0;
        for (int i = 0; i < 48000 * 2; ++i) {
            const std::size_t q = (p + 1) % s.size();
            const double fade = std::min(1.0, (96000 - i) / 4800.0);
            ch->push_back(float(0.7 * fade * s[p]));
            s[p] = 0.498 * (s[p] + s[q]); p = q;
        }
    }
    return a;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::puts("usage: feedarch_render <in.wav | --pluck> <out.wav> [--tail seconds] [key=value ...]");
        std::puts("Parameters (lines 2-8 have the same set as line 1):");
        for (const auto& i : kParameterInfo) if (i.line <= 1) std::printf("  %-18s %g to %g %s (default %g)\n", parameterKey(i).c_str(), double(i.min), double(i.max), i.unit, double(i.def));
        return 1;
    }
    Audio a;
    if (std::string(argv[1]) == "--pluck") a = pluck();
    else if (!readWav(argv[1], a)) { std::fprintf(stderr, "cannot read %s (needs PCM 16/24/32 or float 32 WAV)\n", argv[1]); return 1; }

    AudioEngine e;
    if (!e.prepare(a.rate)) { std::fprintf(stderr, "unsupported sample rate %g\n", a.rate); return 1; }
    double tail = 10;
    for (int i = 3; i < argc; ++i) {
        const std::string s = argv[i];
        if (s == "--tail" && i + 1 < argc) { tail = std::max(0.0, std::atof(argv[++i])); continue; }
        const auto eq = s.find('=');
        bool found = false;
        for (std::size_t p = 0; p < kNumParams && eq != std::string::npos; ++p)
            if (s.substr(0, eq) == parameterKey(kParameterInfo[p])) found = e.parameters().set(Param(p), std::strtof(s.c_str() + eq + 1, nullptr));
        if (!found) { std::fprintf(stderr, "unknown setting %s\n", s.c_str()); return 1; }
    }
    const std::size_t n = a.l.size() + std::size_t(tail * a.rate);
    a.l.resize(n); a.r.resize(n);
    for (std::size_t s = 0; s < n; s += 512) {
        const float* in[] = {&a.l[s], &a.r[s]};
        float* out[] = {&a.l[s], &a.r[s]};
        e.process(in, 2, out, 2, int(std::min<std::size_t>(512, n - s)));
    }
    if (!writeWav24(argv[2], a)) { std::fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    std::printf("%s: %.1f s at %g Hz\n", argv[2], double(n) / a.rate, a.rate);
}
