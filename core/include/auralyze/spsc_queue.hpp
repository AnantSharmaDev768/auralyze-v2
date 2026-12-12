#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace auralyze
{

namespace detail
{

inline constexpr std::size_t kCacheLineBytes = 64;

template <typename T, std::size_t Capacity, std::size_t Remainder = (sizeof(std::array<T, Capacity>) % kCacheLineBytes)>
struct alignas(kCacheLineBytes) AlignedStorage
{
    std::array<T, Capacity> data{};
    std::array<std::byte, kCacheLineBytes - Remainder> pad{};
};

template <typename T, std::size_t Capacity>
struct alignas(kCacheLineBytes) AlignedStorage<T, Capacity, 0>
{
    std::array<T, Capacity> data{};
};

} // namespace detail

/**
 * @brief Lock-free, wait-free Single-Producer Single-Consumer ring buffer.
 *
 * Uses monotonic unsigned indices masked with (Capacity - 1), exposing all
 * Capacity slots with zero heap allocations and 64-byte cache-line isolation
 * between producer and consumer indices.
 */
template <typename T, std::size_t Capacity>
class SpscQueue
{
    static_assert(Capacity >= 2, "SpscQueue Capacity must be at least 2");
    static_assert((Capacity & (Capacity - 1)) == 0, "SpscQueue Capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>, "SpscQueue T must be trivially copyable");
    static_assert(std::atomic<std::size_t>::is_always_lock_free,
                  "std::atomic<std::size_t> must be always lock-free");
    static_assert(sizeof(std::atomic<std::size_t>) < detail::kCacheLineBytes,
                  "std::atomic<std::size_t> must fit within a 64-byte cache line");
    static_assert(alignof(T) <= detail::kCacheLineBytes,
                  "Element alignment must not exceed 64 bytes");

public:
    SpscQueue() noexcept
    {
        static_assert(sizeof(CacheLineIndex) == detail::kCacheLineBytes,
                      "CacheLineIndex must occupy exactly 64 bytes");
        static_assert(sizeof(SpscQueue) >= (2 * detail::kCacheLineBytes) + sizeof(std::array<T, Capacity>),
                      "write_index_ and read_index_ must reside on separate cache lines");
        static_assert((sizeof(SpscQueue) % detail::kCacheLineBytes) == 0,
                      "SpscQueue must be explicitly padded to a 64-byte multiple");
    }

    ~SpscQueue() noexcept = default;

    SpscQueue(const SpscQueue&) = delete;
    SpscQueue& operator=(const SpscQueue&) = delete;
    SpscQueue(SpscQueue&&) = delete;
    SpscQueue& operator=(SpscQueue&&) = delete;

    [[nodiscard]] bool try_push(const T& value) noexcept
    {
        const std::size_t w = write_index_.value.load(std::memory_order_relaxed);
        const std::size_t r = read_index_.value.load(std::memory_order_acquire);
        if ((w - r) == Capacity)
        {
            return false;
        }

        storage_.data[w & kMask] = value;
        write_index_.value.store(w + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] bool try_pop(T& out) noexcept
    {
        const std::size_t r = read_index_.value.load(std::memory_order_relaxed);
        const std::size_t w = write_index_.value.load(std::memory_order_acquire);
        if (r == w)
        {
            return false;
        }

        out = storage_.data[r & kMask];
        read_index_.value.store(r + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] std::size_t size_approx() const noexcept
    {
        const std::size_t w = write_index_.value.load(std::memory_order_acquire);
        const std::size_t r = read_index_.value.load(std::memory_order_acquire);
        return w - r;
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return size_approx() == 0;
    }

    [[nodiscard]] constexpr std::size_t capacity() const noexcept
    {
        return Capacity;
    }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    struct alignas(detail::kCacheLineBytes) CacheLineIndex
    {
        std::atomic<std::size_t> value{0};
        std::array<std::byte, detail::kCacheLineBytes - sizeof(std::atomic<std::size_t>)> pad{};
    };

    static_assert(sizeof(CacheLineIndex) == detail::kCacheLineBytes,
                  "CacheLineIndex must be exactly 64 bytes");
    static_assert(alignof(CacheLineIndex) == detail::kCacheLineBytes,
                  "CacheLineIndex must be 64-byte aligned");

    CacheLineIndex write_index_{};
    CacheLineIndex read_index_{};
    detail::AlignedStorage<T, Capacity> storage_{};
};

} // namespace auralyze
