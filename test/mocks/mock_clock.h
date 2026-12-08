#pragma once

#include <cstdint>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockClock final : public IClock {
public:
    MockClock() noexcept : monotonic_ms_(0u), wall_us_(0u) {}

    uint32_t monotonic_ms() noexcept override { return monotonic_ms_; }

    uint64_t monotonic_us() noexcept override {
        return static_cast<uint64_t>(monotonic_ms_) * 1000u;
    }

    uint64_t wall_unix_ms() noexcept override {
        return wall_us_ / 1000u;
    }

    bool set_wall_unix_ms(uint64_t unix_ms) noexcept override {
        wall_us_ = unix_ms * 1000u;
        return true;
    }

    void advance_ms(uint32_t delta_ms) noexcept { monotonic_ms_ += delta_ms; }
    void set_monotonic_ms(uint32_t ms) noexcept { monotonic_ms_ = ms; }
    void advance_wall_ms(uint64_t delta_ms) noexcept { wall_us_ += delta_ms * 1000u; }

    uint32_t monotonic_ms_ = 0u;
    uint64_t wall_us_ = 0u;
};

} // namespace test
} // namespace amtis