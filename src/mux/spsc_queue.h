#pragma once

#include <atomic>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace fr {

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4324)  // Intentional cache-line padding to avoid false sharing
#endif

// Lock-free Single-Producer Single-Consumer (SPSC) bounded ring buffer.
// Capacity must be a power of two. Used to decouple capture/encode from disk muxing.
template <typename T>
class SpscQueue {
public:
    explicit SpscQueue(size_t capacityPow2)
        : mask_(capacityPow2 - 1), buffer_(capacityPow2) {
        static_assert(std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>,
                      "SpscQueue element must be movable or copyable");
    }

    bool TryPush(T&& item) noexcept(std::is_nothrow_move_assignable_v<T>) {
        const size_t head = head_.load(std::memory_order_relaxed);
        const size_t next = (head + 1) & mask_;
        if (next == tail_.load(std::memory_order_acquire)) {
            return false;  // Full
        }
        buffer_[head] = std::move(item);
        head_.store(next, std::memory_order_release);
        return true;
    }

    bool TryPop(T& out) noexcept(std::is_nothrow_move_assignable_v<T>) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) {
            return false;  // Empty
        }
        out = std::move(buffer_[tail]);
        tail_.store((tail + 1) & mask_, std::memory_order_release);
        return true;
    }

    bool Empty() const noexcept {
        return tail_.load(std::memory_order_acquire) == head_.load(std::memory_order_acquire);
    }

    size_t Size() const noexcept {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (h - t) & mask_;
    }

private:
    const size_t mask_;
    std::vector<T> buffer_;

    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
};

#ifdef _MSC_VER
#pragma warning(pop)
#endif

}  // namespace fr
