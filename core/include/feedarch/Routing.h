#pragma once
// Ready-made routings. Each only writes parameters, so the result stays fully editable and FREE
// MATRIX routing is simply any other set of values. Not for the audio thread.
#include <span>

#include "feedarch/Parameters.h"

namespace feedarch {

inline void clearSends(ParameterStore& p) noexcept {
    for (int to = 0; to < kNumLines; ++to)
        for (int from = 0; from < kNumLines; ++from)
            if (to != from) p.set(sendParam(from, to), 0.0f);
}

// The input goes to all lines and each feeds back only into itself.
inline void routeParallel(ParameterStore& p) noexcept {
    clearSends(p);
    for (int i = 0; i < kNumLines; ++i) {
        p.set(i, LineParam::InputLevel, 0.0f);
        p.set(i, LineParam::Mute, 0.0f);
    }
}

// The input goes through the given lines in sequence and only the last one is heard. Each line
// keeps its own feedback. Lines that are not listed are switched off.
inline void routeSerial(ParameterStore& p, std::span<const int> order, float amountPercent = 100.0f) noexcept {
    clearSends(p);
    for (int i = 0; i < kNumLines; ++i) p.set(i, LineParam::Enabled, 0.0f);
    for (std::size_t k = 0; k < order.size(); ++k) {
        const int line = order[k];
        p.set(line, LineParam::Enabled, 1.0f);
        p.set(line, LineParam::InputLevel, k == 0 ? 0.0f : -60.0f);
        p.set(line, LineParam::Mute, k + 1 == order.size() ? 0.0f : 1.0f);
        if (k > 0) p.set(sendParam(order[k - 1], line), amountPercent);
    }
}

} // namespace feedarch
