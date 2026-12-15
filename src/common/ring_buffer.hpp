#pragma once

#include <vector>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <cstdint>

namespace laserbridge {

// Lock-free single-producer single-consumer (SPSC) ring buffer for high-throughput frame transport
template<typename T, size_t Capacity = 8>
class BoundedFrameQueue {
public:
    BoundedFrameQueue() : head_(0), tail_(0) {
        static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of 2");
        buffer_.resize(Capacity);
    }

    bool push(const T& item) {
        const size_t current_tail = tail_.load(std::memory_order_relaxed);
        const size_t current_head = head_.load(std::memory_order_acquire);

        if ((current_tail - current_head) >= Capacity) {
            // Queue full - backpressure drop
            dropped_count_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        buffer_[current_tail & (Capacity - 1)] = item;
        tail_.store(current_tail + 1, std::memory_order_release);
        pushed_count_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool push(T&& item) {
        const size_t current_tail = tail_.load(std::memory_order_relaxed);
        const size_t current_head = head_.load(std::memory_order_acquire);

        if ((current_tail - current_head) >= Capacity) {
            dropped_count_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        buffer_[current_tail & (Capacity - 1)] = std::move(item);
        tail_.store(current_tail + 1, std::memory_order_release);
        pushed_count_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    std::optional<T> pop() {
        const size_t current_head = head_.load(std::memory_order_relaxed);
        const size_t current_tail = tail_.load(std::memory_order_acquire);

        if (current_head == current_tail) {
            return std::nullopt;
        }

        T item = std::move(buffer_[current_head & (Capacity - 1)]);
        head_.store(current_head + 1, std::memory_order_release);
        popped_count_.fetch_add(1, std::memory_order_relaxed);
        return item;
    }

    bool pop(T& out_item) {
        const size_t current_head = head_.load(std::memory_order_relaxed);
        const size_t current_tail = tail_.load(std::memory_order_acquire);

        if (current_head == current_tail) {
            return false;
        }

        out_item = std::move(buffer_[current_head & (Capacity - 1)]);
        head_.store(current_head + 1, std::memory_order_release);
        popped_count_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    // Drain queue and return only the newest item (0-latency consumer mode).
    // Optionally reports how many stale intermediate items were skipped.
    bool popLatest(T& out_item, size_t* skipped_out = nullptr) {
        size_t popped = 0;
        while (pop(out_item)) {
            popped++;
        }
        if (skipped_out) {
            *skipped_out = (popped > 1) ? (popped - 1) : 0;
        }
        return popped > 0;
    }

    size_t size() const {
        const size_t h = head_.load(std::memory_order_acquire);
        const size_t t = tail_.load(std::memory_order_acquire);
        return (t >= h) ? (t - h) : 0;
    }

    bool empty() const {
        return head_.load(std::memory_order_acquire) == tail_.load(std::memory_order_acquire);
    }

    uint64_t getDroppedCount() const { return dropped_count_.load(std::memory_order_relaxed); }
    uint64_t getPushedCount() const { return pushed_count_.load(std::memory_order_relaxed); }
    uint64_t getPoppedCount() const { return popped_count_.load(std::memory_order_relaxed); }

    void reset() {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        dropped_count_.store(0, std::memory_order_relaxed);
        pushed_count_.store(0, std::memory_order_relaxed);
        popped_count_.store(0, std::memory_order_relaxed);
    }

private:
    std::vector<T> buffer_;
    alignas(64) std::atomic<size_t> head_;
    alignas(64) std::atomic<size_t> tail_;
    std::atomic<uint64_t> dropped_count_{0};
    std::atomic<uint64_t> pushed_count_{0};
    std::atomic<uint64_t> popped_count_{0};
};

// Thread-safe versioned snapshot container for cross-thread Config / Telemetry exchange
// (e.g., Resolume GL thread -> Worker thread, or Worker -> UI thread).
template<typename T>
class ThreadSafeSnapshot {
public:
    ThreadSafeSnapshot() = default;
    explicit ThreadSafeSnapshot(const T& initial) : value_(initial) {}

    void store(const T& val) {
        std::lock_guard<std::mutex> lock(mutex_);
        value_ = val;
        version_.fetch_add(1, std::memory_order_release);
    }

    void store(T&& val) {
        std::lock_guard<std::mutex> lock(mutex_);
        value_ = std::move(val);
        version_.fetch_add(1, std::memory_order_release);
    }

    template<typename Fn>
    void modify(Fn&& fn) {
        std::lock_guard<std::mutex> lock(mutex_);
        fn(value_);
        version_.fetch_add(1, std::memory_order_release);
    }

    T load() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return value_;
    }

    // Copies only if version changed since last_version; returns true if updated.
    bool loadIfChanged(T& out, uint64_t& last_version) const {
        const uint64_t cur = version_.load(std::memory_order_acquire);
        if (cur == last_version) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        out = value_;
        last_version = version_.load(std::memory_order_relaxed);
        return true;
    }

    uint64_t version() const {
        return version_.load(std::memory_order_acquire);
    }

private:
    mutable std::mutex mutex_;
    T value_{};
    std::atomic<uint64_t> version_{1};
};

} // namespace laserbridge
