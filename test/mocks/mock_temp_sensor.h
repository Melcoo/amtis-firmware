#pragma once

#include <cstdint>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockTempSensor final : public ITempSensor {
public:
    bool begin() noexcept override {
        begun_ = true;
        return begin_result_;
    }

    bool read_celsius(int8_t& out_c) noexcept override {
        if (!read_ok_) {
            return false;
        }
        out_c = temp_c_;
        ++read_calls_;
        return true;
    }

    void set_temp_c(int8_t value) noexcept { temp_c_ = value; }
    void set_read_ok(bool ok) noexcept { read_ok_ = ok; }
    void set_begin_result(bool result) noexcept { begin_result_ = result; }

    bool begun() const noexcept { return begun_; }
    uint32_t read_calls() const noexcept { return read_calls_; }

private:
    bool begun_ = false;
    bool begin_result_ = true;
    bool read_ok_ = true;
    int8_t temp_c_ = 25;
    uint32_t read_calls_ = 0u;
};

} // namespace test
} // namespace amtis