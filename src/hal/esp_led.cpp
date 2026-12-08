#include "hal/esp_led.h"

#if defined(ESP_PLATFORM)

#include <Arduino.h>
#include <esp32-hal-rgb-led.h>

namespace amtis {

namespace {
constexpr uint32_t kInvalidColor = 0xFFFFFFFFu;
constexpr uint8_t kBrightness = 64u;
constexpr uint32_t kAcquiringIntervalMs = 500u;
constexpr uint32_t kSyncingIntervalMs = 200u;
constexpr uint32_t kFaultIntervalMs = 250u;

uint32_t pack_color(uint8_t red, uint8_t green, uint8_t blue) noexcept {
    return (static_cast<uint32_t>(red) << 16u) | (static_cast<uint32_t>(green) << 8u) |
           static_cast<uint32_t>(blue);
}

uint32_t blink_interval_ms(IStatusLed::LedState state) noexcept {
    switch (state) {
    case IStatusLed::LedState::ACQUIRING:
        return kAcquiringIntervalMs;
    case IStatusLed::LedState::SYNCING:
        return kSyncingIntervalMs;
    case IStatusLed::LedState::FAULT:
        return kFaultIntervalMs;
    case IStatusLed::LedState::OFF:
    case IStatusLed::LedState::LOGGING:
    case IStatusLed::LedState::IDLE_SYNCED:
    default:
        return 0u;
    }
}

uint32_t color_for(IStatusLed::LedState state, bool on) noexcept {
    const uint32_t interval = blink_interval_ms(state);
    if (interval != 0u && !on) {
        return pack_color(0u, 0u, 0u);
    }

    switch (state) {
    case IStatusLed::LedState::ACQUIRING:
        return pack_color(0u, 0u, kBrightness);
    case IStatusLed::LedState::LOGGING:
        return pack_color(0u, kBrightness, 0u);
    case IStatusLed::LedState::SYNCING:
        return pack_color(kBrightness, kBrightness / 2u, 0u);
    case IStatusLed::LedState::IDLE_SYNCED:
        return pack_color(0u, kBrightness / 2u, 0u);
    case IStatusLed::LedState::FAULT:
        return pack_color(kBrightness, 0u, 0u);
    case IStatusLed::LedState::OFF:
    default:
        return pack_color(0u, 0u, 0u);
    }
}
}

EspLed::EspLed(int pin) noexcept : pin_(pin) {}

bool EspLed::begin() noexcept {
    if (pin_ < 0 || pin_ > 63) {
        return false;
    }

    state_ = LedState::OFF;
    blink_on_ = true;
    applied_color_ = kInvalidColor;
    last_tick_ms_ = millis();
    tick();
    return true;
}

void EspLed::set_state(LedState state) noexcept {
    state_ = state;
    blink_on_ = true;
    applied_color_ = kInvalidColor;
    last_tick_ms_ = millis();
}

void EspLed::tick() noexcept {
    if (pin_ < 0 || pin_ > 63) {
        return;
    }

    const uint32_t now = millis();
    const uint32_t interval = blink_interval_ms(state_);
    const bool force = applied_color_ == kInvalidColor;
    if (!force && interval != 0u && (now - last_tick_ms_) < interval) {
        return;
    }

    if (interval != 0u && !force) {
        blink_on_ = !blink_on_;
    }
    last_tick_ms_ = now;

    const uint32_t color = color_for(state_, blink_on_);
    if (color != applied_color_) {
        apply_(static_cast<uint8_t>((color >> 16u) & 0xFFu),
               static_cast<uint8_t>((color >> 8u) & 0xFFu),
               static_cast<uint8_t>(color & 0xFFu));
        applied_color_ = color;
    }
}

void EspLed::apply_(uint8_t red, uint8_t green, uint8_t blue) noexcept {
    rgbLedWrite(static_cast<uint8_t>(pin_), red, green, blue);
}

}

#endif