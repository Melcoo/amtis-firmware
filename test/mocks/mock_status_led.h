#pragma once

#include <cstdint>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockStatusLed final : public IStatusLed {
public:
    bool begin() noexcept override {
        begun_ = true;
        return begin_result_;
    }

    void set_state(LedState state) noexcept override {
        current_ = state;
        ++state_changes_;
    }

    void tick() noexcept override { ++ticks_; }

    void set_begin_result(bool result) noexcept { begin_result_ = result; }

    bool begun() const noexcept { return begun_; }
    LedState current() const noexcept { return current_; }
    uint32_t ticks() const noexcept { return ticks_; }
    uint32_t state_changes() const noexcept { return state_changes_; }

private:
    bool begun_ = false;
    bool begin_result_ = true;
    LedState current_ = LedState::OFF;
    uint32_t ticks_ = 0u;
    uint32_t state_changes_ = 0u;
};

} // namespace test
} // namespace amtis