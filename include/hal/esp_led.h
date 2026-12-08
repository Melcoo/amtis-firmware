#pragma once

#include "hal/hal_interfaces.h"
#include "board_pins.h"

namespace amtis {

class EspLed final : public IStatusLed {
public:
    explicit EspLed(int pin = pins::PIN_STATUS_LED) noexcept;
    ~EspLed() noexcept override = default;

    bool begin() noexcept override;
    void set_state(LedState state) noexcept override;
    void tick() noexcept override;

private:
    void apply_(uint8_t red, uint8_t green, uint8_t blue) noexcept;

    int pin_;
    LedState state_ = LedState::OFF;
    uint32_t last_tick_ms_ = 0;
    bool blink_on_ = true;
    uint32_t applied_color_ = 0xFFFFFFFFu;
};

}