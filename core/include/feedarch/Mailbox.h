#pragma once
#include <array>
#include <atomic>

namespace feedarch {

// Hands complete values from one thread to one other thread without locks. The reader always gets
// the newest finished value, never half of one. T is copied by the writer only.
template <typename T>
class Mailbox {
public:
    // Writer thread.
    void post(const T& value) {
        slots_[back_] = value;
        back_ = middle_.exchange(back_ | kFresh, std::memory_order_acq_rel) & kIndex;
    }
    // Reader thread. Returns nullptr if nothing new has arrived. The value stays valid until the
    // next successful call.
    const T* take() noexcept {
        if ((middle_.load(std::memory_order_relaxed) & kFresh) == 0) return nullptr;
        front_ = middle_.exchange(front_, std::memory_order_acq_rel) & kIndex;
        return &slots_[front_];
    }

private:
    static constexpr unsigned kFresh = 4, kIndex = 3;
    std::array<T, 3> slots_{};
    std::atomic<unsigned> middle_{1};
    unsigned back_ = 0, front_ = 2;
};

} // namespace feedarch
