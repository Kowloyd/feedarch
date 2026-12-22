#include "feedarch/MutateEngine.h"

namespace feedarch {

namespace {
bool isStepped(const ParameterInfo& i) noexcept { return std::string_view(i.unit) == "switch" || std::string_view(i.unit) == "choice" || std::string_view(i.unit) == "id"; }
bool starts(const ParameterInfo& i, std::string_view s) noexcept { return std::string_view(i.name).starts_with(s); }
} // namespace

bool MutationScope::contains(std::size_t index) const noexcept {
    if (!inScope(index, RandomScope::All)) return false;
    const auto& i = kParameterInfo[index];
    if (inScope(index, RandomScope::Routing)) return routing;
    if (starts(i, "evolution") || starts(i, "sculptor")) return evolution;
    if (inScope(index, RandomScope::Evolution) || starts(i, "mod.")) return modulation;
    if (starts(i, "pitch") || starts(i, "fine")) return pitch;
    if (starts(i, "reson")) return resonance;
    return rest;
}

ParameterValues mutate(const ParameterValues& current, const ParameterValues& origin, const MutationOptions& o, const ParameterLocks& locks, std::uint32_t seed) {
    ParameterValues out = current;
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (locks.locked(i) || !o.scope.contains(i)) continue;
        const auto& info = kParameterInfo[i];
        if (hashed(seed, info.id, 0) >= o.amount) continue;
        const double push = hashed(seed, info.id, 1) + hashed(seed, info.id, 2) - 1.0; // mostly small, -1 to 1
        const bool send = inScope(i, RandomScope::Routing);
        if (isStepped(info)) {
            // Types and switches are what a sound is recognised by.
            if (!o.preserveCharacter && std::string_view(info.unit) == "choice" && hashed(seed, info.id, 3) < 0.25 * o.depth)
                out[i] = std::round(info.min + static_cast<float>(hashed(seed, info.id, 4)) * (info.max - info.min));
            continue;
        }
        if (std::string_view(info.name) == "pitch") { // stays on notes
            const double steps = std::round(push * 24.0 * o.depth);
            const double limit = o.preserveCharacter ? std::ceil(7.0 * o.depth) : 48.0;
            out[i] = static_cast<float>(std::clamp(static_cast<double>(origin[i]) + std::clamp(static_cast<double>(current[i] - origin[i]) + steps, -limit, limit), -24.0, 24.0));
            if (o.preserveCharacter && origin[i] == 0.0f) out[i] = 0.0f; // a line that did not transpose still does not
            continue;
        }
        if (send && o.preserveCharacter) { // connections keep their sign and none appear or vanish
            const double scale = std::exp2(push * o.depth), kept = std::exp2(0.8 * o.depth);
            const double ratio = origin[i] != 0.0f ? std::clamp(static_cast<double>(current[i] / origin[i]) * scale, 1.0 / kept, kept) : 0.0;
            out[i] = std::clamp(static_cast<float>(static_cast<double>(origin[i]) * ratio), info.min, info.max);
            continue;
        }
        const double home = toNormal(info, static_cast<double>(origin[i])), now = toNormal(info, static_cast<double>(current[i]));
        double next = now + 0.5 * push * o.depth;
        if (o.preserveCharacter) {
            const double limit = 0.25 * o.depth;
            next = std::clamp(next, home - limit, home + limit);
            // A module that is off stays off.
            if (info.min == 0.0f && origin[i] == 0.0f && std::string_view(info.unit) == "%") next = home;
        }
        out[i] = std::clamp(static_cast<float>(fromNormal(info, next)), info.min, info.max);
    }
    return out;
}

ParameterValues between(const ParameterValues& a, const ParameterValues& b, double t) noexcept {
    if (t <= 0.0) return a;
    if (t >= 1.0) return b;
    ParameterValues out = a;
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (a[i] == b[i]) continue;
        const auto& info = kParameterInfo[i];
        if (isStepped(info)) out[i] = t < 0.5 ? a[i] : b[i];
        else {
            const double x = toNormal(info, static_cast<double>(a[i])), y = toNormal(info, static_cast<double>(b[i]));
            out[i] = std::clamp(static_cast<float>(fromNormal(info, x + t * (y - x))), info.min, info.max);
        }
    }
    return out;
}

void MutateEngine::start(const ParameterValues& origin, std::uint32_t seed) noexcept {
    origin_ = from_ = to_ = origin;
    seed_ = seed;
    position_ = 1.0;
    count_ = 0;
}

ParameterValues MutateEngine::advance(double seconds, const ParameterLocks& locks) {
    position_ += seconds * perMinute_ / 60.0;
    if (position_ >= 1.0) {
        from_ = to_;
        to_ = mutate(from_, origin_, options_, locks, seed_ + 0x9E3779B9u * static_cast<std::uint32_t>(++count_));
        position_ = std::min(position_ - 1.0, 1.0);
        if (count_ == 1) position_ = 0.0;
    }
    return between(from_, to_, position_);
}

} // namespace feedarch
