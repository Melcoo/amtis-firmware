#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "telemetry_types.h"

namespace amtis {

class SpscRingBuffer {
public:
    static constexpr size_t kCapacity = 1024;
    static constexpr uint32_t kMask = static_cast<uint32_t>(kCapacity - 1);

    static_assert((kCapacity & (kCapacity - 1)) == 0,
                  "SpscRingBuffer capacity must be a power of two");

    SpscRingBuffer() noexcept : head_(0), tail_(0), dropped_(0), high_water_(0) {}

    bool try_push(const TelemetryRecordV2& rec) noexcept {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        const uint32_t tail = tail_.load(std::memory_order_acquire);
        if (static_cast<uint32_t>(head - tail) >= static_cast<uint32_t>(kCapacity)) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        slots_[head & kMask] = rec;
        const uint32_t used = static_cast<uint32_t>(head - tail) + 1u;
        if (used > static_cast<uint32_t>(high_water_.load(std::memory_order_relaxed))) {
            high_water_.store(static_cast<uint16_t>(used), std::memory_order_relaxed);
        }
        head_.store(head + 1u, std::memory_order_release);
        return true;
    }

    bool try_pop(TelemetryRecordV2& out) noexcept {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        const uint32_t head = head_.load(std::memory_order_acquire);
        if (head == tail) {
            return false;
        }
        out = slots_[tail & kMask];
        tail_.store(tail + 1u, std::memory_order_release);
        return true;
    }

    uint32_t size_approx() const noexcept {
        const uint32_t head = head_.load(std::memory_order_acquire);
        const uint32_t tail = tail_.load(std::memory_order_acquire);
        return static_cast<uint32_t>(head - tail);
    }

    uint16_t high_water_mark() const noexcept {
        return high_water_.load(std::memory_order_relaxed);
    }

    uint32_t dropped_count() const noexcept {
        return dropped_.load(std::memory_order_relaxed);
    }

    void reset() noexcept {
        head_.store(0u, std::memory_order_relaxed);
        tail_.store(0u, std::memory_order_relaxed);
        dropped_.store(0u, std::memory_order_relaxed);
        high_water_.store(0u, std::memory_order_relaxed);
    }

private:
    alignas(64) TelemetryRecordV2 slots_[kCapacity];
    alignas(64) std::atomic<uint32_t> head_;
    alignas(64) std::atomic<uint32_t> tail_;
    alignas(64) std::atomic<uint32_t> dropped_;
    alignas(64) std::atomic<uint16_t> high_water_;
};

static_assert(sizeof(TelemetryRecordV2) * SpscRingBuffer::kCapacity == 32768,
              "SpscRingBuffer payload must be 32 KB");

}