#include "feedarch/RandomizeEngine.h"

#include <numeric>

#include "feedarch/FeedbackMatrix.h"
#include "feedarch/ReadHeads.h"

namespace feedarch {

namespace {
using L = LineParam;
constexpr std::size_t index(Param p) noexcept { return static_cast<std::size_t>(p); }
constexpr std::size_t kFirstSend = kNumGlobalParams + kNumLines * kNumLineParams;
bool isSend(std::size_t i) noexcept { return i >= kFirstSend && i < kNumSoundParams; }
bool isLineParam(std::size_t i) noexcept { return i >= kNumGlobalParams && i < kFirstSend; }
L lineParamOf(std::size_t i) noexcept { return static_cast<L>((i - kNumGlobalParams) % kNumLineParams); }
bool isStepped(const ParameterInfo& i) noexcept { return std::string_view(i.unit) == "switch" || std::string_view(i.unit) == "choice" || std::string_view(i.unit) == "id"; }

// Dice with a memory of nothing but the seed.
class Dice {
public:
    explicit Dice(std::uint32_t seed) noexcept : r_(seed) { for (int i = 0; i < 8; ++i) r_.next(); }
    double between(double a, double b) noexcept { return a + (b - a) * r_.next(); }
    double octaves(double a, double b) noexcept { return a * std::pow(b / a, r_.next()); } // even in pitch
    int pick(int n) noexcept { return std::min(n - 1, static_cast<int>(r_.next() * n)); }
    bool chance(double p) noexcept { return r_.next() < p; }
    double sign() noexcept { return chance(0.5) ? 1.0 : -1.0; }
    template <std::size_t N> double of(const double (&v)[N]) noexcept { return v[static_cast<std::size_t>(pick(static_cast<int>(N)))]; }

private:
    Random r_;
};

enum class Role { Echo, Pitch, Resonance, Spectral, Granular, Time, Space, Chaos };

class Composer {
public:
    explicit Composer(std::uint32_t seed) : dice_(seed), v_(defaultValues()) {}

    ParameterValues compose() {
        const int count = 3 + dice_.pick(6); // 3 to 8 lines
        std::array<int, kNumLines> order{};
        std::iota(order.begin(), order.end(), 0);
        for (int i = kNumLines - 1; i > 0; --i) std::swap(order[static_cast<std::size_t>(i)], order[static_cast<std::size_t>(dice_.pick(i + 1))]);
        for (int i = 0; i < kNumLines; ++i) put(order[static_cast<std::size_t>(i)], L::Enabled, i < count);
        // Two or three leading roles give the configuration a character; a free mix of all eight
        // would always sound like the same average.
        std::array<Role, 3> leading{};
        for (auto& r : leading) r = static_cast<Role>(dice_.pick(8));
        int spectral = 0;
        const int rhythm = dice_.pick(4);
        const double unit = dice_.octaves(90, 330), root = 55.0 * std::exp2(dice_.pick(24) / 12.0);
        for (int i = 0; i < kNumLines; ++i) {
            const int line = order[static_cast<std::size_t>(i)];
            Role role = dice_.chance(0.8) ? leading[static_cast<std::size_t>(dice_.pick(3))] : static_cast<Role>(dice_.pick(8));
            if (role == Role::Spectral && ++spectral > 3) role = Role::Space; // the costliest module
            common(line, i, rhythm, unit);
            play(line, role, root);
        }
        route(order, count);
        master();
        movement(order, count);
        return v_;
    }

private:
    void put(Param p, double x) noexcept {
        const auto& info = kParameterInfo[index(p)];
        v_[index(p)] = std::clamp(static_cast<float>(x), info.min, info.max);
    }
    void put(int line, L p, double x) noexcept { put(lineParam(line, p), x); }

    void common(int line, int place, int rhythm, double unit) {
        double ms = 0;
        if (rhythm == 0) ms = unit * dice_.of({1, 1.5, 2, 3, 4, 5, 6}); // multiples of one beat
        else if (rhythm == 1) ms = unit * std::pow(1.309, place);        // spread, no common beat
        else if (rhythm == 2) ms = dice_.octaves(400, 3200);             // long and slow
        else ms = dice_.octaves(60, 1500);
        put(line, L::Delay, std::min(ms, 4500.0));
        put(line, L::Feedback, dice_.between(35, 85));
        // Every other line keeps the bass out, or in the end nothing but bass remains.
        if (place % 2 == 1) {
            put(line, L::FilterType, 1);
            put(line, L::FilterFreq, dice_.octaves(90, 420));
        } else {
            put(line, L::FilterType, 0);
            put(line, L::FilterFreq, dice_.octaves(2200, 15000));
        }
        put(line, L::Resonance, dice_.chance(0.3) ? dice_.between(5, 45) : 0);
        put(line, L::Pan, (place % 2 ? 1 : -1) * dice_.between(15, 90));
        put(line, L::Width, dice_.between(80, 170));
        put(line, L::OutputLevel, dice_.between(-9, -3));
        if (dice_.chance(0.35)) {
            put(line, L::ModDepth, dice_.between(2, 20));
            put(line, L::ModRate, dice_.octaves(0.05, 1.2));
        }
    }

    void play(int line, Role role, double root) {
        switch (role) {
            case Role::Echo: put(line, L::Diffusion, dice_.chance(0.3) ? dice_.between(10, 50) : 0); break;
            case Role::Pitch:
                put(line, L::Pitch, dice_.of({12, 12, -12, 7, -5, 5, -7, 19, 3, -24}));
                put(line, L::FinePitch, dice_.chance(0.25) ? dice_.between(-50, 50) : dice_.between(-6, 6));
                break;
            case Role::Resonance:
                put(line, L::Resonator, dice_.between(35, 90));
                put(line, L::ResonatorModel, dice_.pick(4));
                put(line, L::ResonatorTune, root * dice_.of({1, 1.5, 2, 2.5, 3, 4, 5}));
                put(line, L::ResonatorDecay, dice_.octaves(0.6, 12));
                if (dice_.chance(0.3)) put(line, L::Delay, dice_.octaves(3, 20));
                break;
            case Role::Spectral:
                put(line, L::Spectral, dice_.between(55, 100));
                switch (dice_.pick(3)) {
                    case 0: put(line, L::SpectralSmear, dice_.between(50, 100)); break;
                    case 1: put(line, L::SpectralShift, dice_.sign() * dice_.octaves(24, 500)); break;
                    default: put(line, L::SpectralWarp, dice_.sign() * dice_.between(3, 25)); break;
                }
                break;
            case Role::Granular:
                put(line, L::Grain, dice_.between(55, 100));
                put(line, L::GrainSize, dice_.octaves(18, 350));
                put(line, L::GrainDensity, dice_.octaves(4, 70));
                put(line, L::GrainSpray, dice_.octaves(10, 900));
                put(line, L::GrainReverse, dice_.chance(0.5) ? dice_.between(10, 100) : 0);
                put(line, L::GrainScatter, dice_.chance(0.4) ? dice_.of({0.15, 1, 5, 7, 12}) : 0);
                break;
            case Role::Time:
                put(line, L::Time, dice_.between(60, 100));
                put(line, L::TimeSpeed, dice_.of({-100, -100, -50, 0, 15, 35, 60}));
                put(line, L::TimeSegment, dice_.octaves(70, 900));
                break;
            case Role::Space:
                put(line, L::Diffusion, dice_.between(50, 100));
                put(line, L::SpaceSize, dice_.octaves(35, 200));
                put(line, L::Swirl, dice_.between(-40, 40));
                put(line, L::Movement, dice_.chance(0.5) ? dice_.between(20, 90) : 0);
                put(line, L::MoveRate, dice_.octaves(0.04, 1.5));
                put(line, L::Distance, dice_.chance(0.3) ? dice_.between(10, 50) : 0);
                break;
            case Role::Chaos:
                put(line, L::Saturation, dice_.between(25, 75));
                put(line, L::SaturationType, dice_.pick(6));
                put(line, L::ModDepth, dice_.between(10, 70));
                put(line, L::ModRate, dice_.octaves(0.1, 6));
                put(line, L::Resonance, dice_.between(10, 60));
                if (dice_.chance(0.4)) put(line, L::FilterType, 2 + dice_.pick(4)), put(line, L::FilterFreq, dice_.octaves(150, 3500));
                break;
        }
    }

    void route(const std::array<int, kNumLines>& order, int count) {
        const auto n = static_cast<std::size_t>(count);
        MatrixGains m{};
        const auto connect = [&](std::size_t from, std::size_t to, double gain) { m[static_cast<std::size_t>(order[to % n])][static_cast<std::size_t>(order[from % n])] = gain; };
        const int topology = dice_.pick(7);
        for (std::size_t i = 0; i < n; ++i) connect(i, i, 0.01 * static_cast<double>(v_[index(lineParam(order[i], L::Feedback))]));
        const auto amount = [&] { return dice_.sign() * dice_.between(0.25, 0.8); };
        switch (topology) {
            case 0: break; // separate lines
            case 1: // chain, loosely closed
                for (std::size_t i = 0; i + 1 < n; ++i) connect(i, i + 1, dice_.between(0.5, 1.0));
                connect(n - 1, 0, 0.3 * amount());
                break;
            case 2: // ring
                for (std::size_t i = 0; i < n; ++i) connect(i, i + 1, dice_.between(0.6, 1.0));
                break;
            case 3: // pairs that swap
                for (std::size_t i = 0; i + 1 < n; i += 2) connect(i, i + 1, amount()), connect(i + 1, i, amount());
                break;
            case 4: // one centre
                for (std::size_t i = 1; i < n; ++i) connect(0, i, amount()), connect(i, 0, amount());
                break;
            case 5: // everyone with everyone, no loss at full scale
                for (std::size_t a = 0; a < n; ++a) for (std::size_t b = 0; b < n; ++b) connect(a, b, (a == b ? 1.0 : 0.0) - 2.0 / count);
                break;
            default: // sparse
                for (std::size_t a = 0; a < n; ++a) for (std::size_t b = 0; b < n; ++b) if (a != b && dice_.chance(0.25)) connect(a, b, amount());
                break;
        }
        // Bring every feedback group near the point where it just sustains.
        const double goal = dice_.between(0.75, topology >= 4 ? 1.6 : 1.12);
        unsigned done = 0;
        for (const unsigned group : FeedbackMatrix::findGroups(m, 0xFF)) {
            if ((done & group) != 0) continue;
            done |= group;
            const double bound = FeedbackMatrix::gainBound(m, group);
            if (bound < 1e-6) continue;
            for (std::size_t to = 0; to < kNumLines; ++to)
                for (std::size_t from = 0; from < kNumLines; ++from)
                    if ((group >> to & 1u) && (group >> from & 1u)) m[to][from] = std::clamp(m[to][from] * goal / bound, -1.2, 1.2);
        }
        for (int to = 0; to < kNumLines; ++to)
            for (int from = 0; from < kNumLines; ++from)
                if (to != from || std::find(order.begin(), order.begin() + count, to) != order.begin() + count)
                    put(sendParam(from, to), 100.0 * m[static_cast<std::size_t>(to)][static_cast<std::size_t>(from)]);
        put(Param::Regeneration, dice_.chance(0.6) ? dice_.between(30, 100) : 0);
    }

    void master() {
        put(Param::MasterFilterType, dice_.chance(0.5) ? 1 : 0);
        put(Param::MasterFilter, v_[index(Param::MasterFilterType)] > 0.5f ? dice_.octaves(25, 90) : dice_.octaves(6000, 20000));
        put(Param::MasterCompressor, dice_.chance(0.4) ? dice_.between(10, 45) : 0);
        put(Param::MasterSaturation, dice_.chance(0.2) ? dice_.between(5, 25) : 0);
        put(Param::MasterWidth, dice_.between(90, 140));
        put(Param::Reverb, dice_.chance(0.6) ? dice_.between(8, 45) : 0);
        put(Param::ReverbSize, dice_.between(50, 200));
        put(Param::ReverbDecay, dice_.octaves(1, 14));
        put(Param::ReverbDamping, dice_.octaves(2000, 14000));
    }

    void movement(const std::array<int, kNumLines>& order, int count) {
        put(controlParam(ControlParam::Evolution), dice_.chance(0.7));
        put(controlParam(ControlParam::EvolutionSpeed), dice_.between(15, 75));
        put(controlParam(ControlParam::Complexity), dice_.between(15, 80));
        put(controlParam(ControlParam::Randomness), dice_.between(20, 100));
        put(controlParam(ControlParam::MutationDepth), dice_.between(15, 60));
        put(controlParam(ControlParam::Stability), dice_.between(0, 70));
        const double pull = dice_.between(-50, 50);
        put(controlParam(ControlParam::Growth), pull);
        put(controlParam(ControlParam::Decay), -pull);
        put(controlParam(ControlParam::SculptorMode), dice_.chance(0.4) ? 1 + dice_.pick(4) : 0);
        put(controlParam(ControlParam::SculptorTime), dice_.octaves(12, 240));
        put(controlParam(ControlParam::SculptorIntensity), dice_.between(20, 70));
        for (int i = 0; i < kNumLfos; ++i) {
            put(lfoParam(i, LfoParam::Shape), dice_.pick(6));
            put(lfoParam(i, LfoParam::Rate), dice_.octaves(0.04, 6));
            put(lfoParam(i, LfoParam::Sync), dice_.chance(0.4));
            put(lfoParam(i, LfoParam::Division), dice_.pick(10));
        }
        for (int i = 0; i < kNumFollowers; ++i) {
            put(followerParam(i, FollowerParam::Attack), dice_.octaves(2, 200));
            put(followerParam(i, FollowerParam::Release), dice_.octaves(50, 2500));
        }
        constexpr L targets[] = {L::FilterFreq, L::Pan, L::Resonance, L::GrainDensity, L::ResonatorTune, L::Width, L::Swirl, L::FinePitch, L::Saturation, L::SpectralSmear, L::Diffusion};
        const int slots = dice_.pick(6);
        for (int s = 0; s < slots; ++s) {
            const int line = order[static_cast<std::size_t>(dice_.pick(count))];
            const L target = targets[static_cast<std::size_t>(dice_.pick(static_cast<int>(std::size(targets))))];
            put(slotParam(s, SlotParam::Source), 1 + dice_.pick(6));
            put(slotParam(s, SlotParam::Target), kParameterInfo[index(lineParam(line, target))].id);
            put(slotParam(s, SlotParam::Amount), dice_.sign() * dice_.between(10, target == L::ResonatorTune ? 25 : 60));
        }
    }

    Dice dice_;
    ParameterValues v_;
};
} // namespace

// ---- locks and scope --------------------------------------------------------------------------

void ParameterLocks::setLine(int line, bool locked) noexcept {
    for (std::size_t k = 0; k < kNumLineParams; ++k) set(lineParam(line, static_cast<L>(k)), locked);
    for (int from = 0; from < kNumLines; ++from) set(sendParam(from, line), locked);
}
void ParameterLocks::setMatrix(bool locked) noexcept {
    for (int to = 0; to < kNumLines; ++to)
        for (int from = 0; from < kNumLines; ++from) set(sendParam(from, to), locked);
}
void ParameterLocks::setModule(std::string_view name, bool locked) noexcept {
    for (std::size_t i = 0; i < kNumParams; ++i) {
        const std::string_view n = kParameterInfo[i].name;
        if (n == name || (n.size() > name.size() && n.starts_with(name) && (n[name.size()] == '.' || n[name.size()] == '#'))) set(static_cast<Param>(i), locked);
    }
}

bool inScope(std::size_t i, RandomScope scope) noexcept {
    if (scope == RandomScope::All) return inScope(i, RandomScope::Routing) || inScope(i, RandomScope::Character) || inScope(i, RandomScope::Evolution) || (isLineParam(i) && lineParamOf(i) == L::Enabled);
    if (isSend(i) || (isLineParam(i) && lineParamOf(i) == L::Feedback)) return scope == RandomScope::Routing;
    if (i >= kNumSoundParams) {
        const bool player = i == index(controlParam(ControlParam::Seed)) || i == index(controlParam(ControlParam::Timeline)) || i == index(controlParam(ControlParam::TimelineLoop));
        return scope == RandomScope::Evolution && !player;
    }
    if (scope != RandomScope::Character) return false;
    if (isLineParam(i)) {
        const L p = lineParamOf(i);
        return p != L::Enabled && p != L::InputLevel && p != L::Mix && p != L::Mute && p != L::Solo && p != L::Freeze && p != L::SpectralFreeze;
    }
    return i >= index(Param::MasterFilterType) && i <= index(Param::Regeneration);
}

ParameterValues randomize(const ParameterValues& current, const RandomOptions& options, const ParameterLocks& locks, std::uint32_t seed) {
    const ParameterValues fresh = Composer(seed).compose();
    const double t = std::clamp(options.intensity, 0.0, 1.0);
    ParameterValues out = current;
    for (std::size_t i = 0; i < kNumParams; ++i) {
        if (locks.locked(i) || !inScope(i, options.scope)) continue;
        const auto& info = kParameterInfo[i];
        if (t >= 1.0) out[i] = fresh[i];
        else if (isStepped(info)) out[i] = hashed(seed, info.id, 7) < t ? fresh[i] : current[i];
        else if (t > 0.0) {
            const double a = toNormal(info, static_cast<double>(current[i])), b = toNormal(info, static_cast<double>(fresh[i]));
            out[i] = std::clamp(static_cast<float>(fromNormal(info, a + t * (b - a))), info.min, info.max);
        }
    }
    // Half of an old and half of a new network can add up to more than either. Bring it back.
    if (options.scope == RandomScope::All || options.scope == RandomScope::Routing) {
        MatrixGains m{};
        for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) m[static_cast<std::size_t>(to)][static_cast<std::size_t>(from)] = 0.01 * static_cast<double>(out[index(sendParam(from, to))]);
        unsigned done = 0;
        for (const unsigned group : FeedbackMatrix::findGroups(m, 0xFF)) {
            if ((done & group) != 0) continue;
            done |= group;
            const double bound = FeedbackMatrix::gainBound(m, group);
            if (bound <= 1.8) continue;
            for (int to = 0; to < kNumLines; ++to) for (int from = 0; from < kNumLines; ++from) {
                const std::size_t i = index(sendParam(from, to));
                if ((group >> to & 1u) && (group >> from & 1u) && !locks.locked(i) && t > 0.0) out[i] *= static_cast<float>(1.8 / bound);
            }
        }
    }
    return out;
}

double distance(const ParameterValues& a, const ParameterValues& b) noexcept {
    double sum = 0.0;
    for (std::size_t i = 0; i < kNumParams; ++i) {
        const auto& info = kParameterInfo[i];
        sum += isStepped(info) ? (a[i] != b[i] ? 1.0 : 0.0) : std::abs(toNormal(info, static_cast<double>(a[i])) - toNormal(info, static_cast<double>(b[i])));
    }
    return sum / kNumParams;
}

double difference(const Impression& a, const Impression& b) noexcept {
    const auto part = [](double x, double y, double scale) { return (x - y) * (x - y) / (scale * scale); };
    return std::sqrt(part(std::max(a.tail - a.level, -40.0), std::max(b.tail - b.level, -40.0), 10) + part(a.brightness, b.brightness, 0.8) + part(a.noisiness, b.noisiness, 0.2)
                     + part(a.width, b.width, 0.4) + part(a.movement, b.movement, 4));
}

// ---- history and smart random -------------------------------------------------------------------

void RandomHistory::add(HistoryEntry e) {
    entries_.push_front(std::move(e));
    if (entries_.size() > kSize) entries_.pop_back();
}

const HistoryEntry& RandomizeEngine::generate(const ParameterValues& current, const RandomOptions& options, const ParameterLocks& locks, std::uint32_t seed) {
    static constexpr const char* names[] = {"RANDOM ALL", "RANDOM ROUTING", "RANDOM CHARACTER", "RANDOM EVOLUTION"};
    constexpr int kTries = 5;
    constexpr double kLoudness = -20.0;
    HistoryEntry best;
    double bestScore = -1e9;
    heard_ = 0;
    for (int attempt = 0; attempt < (listener_ ? kTries : 1); ++attempt) {
        HistoryEntry e;
        e.seed = attempt == 0 ? seed : seed ^ (0x9E3779B9u * static_cast<std::uint32_t>(attempt));
        e.values = randomize(current, options, locks, e.seed);
        e.origin = names[static_cast<int>(options.scope)];
        e.intensity = options.intensity;
        if (!listener_) {
            best = std::move(e);
            break;
        }
        e.impression = listener_(e.values);
        ++heard_;
        double closest = 10.0;
        for (std::size_t k = 0; k < std::min<std::size_t>(history_.size(), 8); ++k) closest = std::min(closest, difference(e.impression, history_.at(k).impression));
        const Impression& i = e.impression;
        const bool audible = i.level > -45.0, inRange = i.brightness > -0.7 && i.brightness < 6.3; // 60 Hz to 8 kHz
        const bool fresh = options.intensity < 0.5 || closest > 0.6;
        const double score = (audible ? 4.0 : i.level / 45.0) + (inRange ? 2.0 : 0.0) + std::min(1.0, closest);
        if (score > bestScore) {
            bestScore = score;
            best = std::move(e);
        }
        if (audible && inRange && fresh) break;
    }
    // Match the loudness through the line outputs; the output level itself belongs to the player.
    if (listener_ && options.scope != RandomScope::Evolution && options.intensity > 0.0 && best.impression.level > -60.0) {
        const double trim = std::clamp(kLoudness - best.impression.level, -14.0, 12.0) * options.intensity;
        for (int line = 0; line < kNumLines; ++line) {
            const std::size_t i = index(lineParam(line, L::OutputLevel));
            if (!locks.locked(i)) best.values[i] = std::clamp(best.values[i] + static_cast<float>(trim), -59.0f, kParameterInfo[i].max);
        }
    }
    history_.add(std::move(best));
    return history_.at(0);
}

} // namespace feedarch
