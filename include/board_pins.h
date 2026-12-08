#pragma once

#include <cstdint>

#ifndef AMTIS_PIN_STATUS_LED
#define AMTIS_PIN_STATUS_LED 48
#endif

namespace amtis::pins {

inline constexpr int PIN_GNSS_RX = 1;
inline constexpr int PIN_GNSS_TX = 2;
inline constexpr uint32_t GNSS_UART_BAUD = 115200u;

inline constexpr int PIN_SD_SCK = 4;
inline constexpr int PIN_SD_MOSI = 5;
inline constexpr int PIN_SD_MISO = 6;
inline constexpr int PIN_SD_CS = 7;
inline constexpr uint32_t SD_SPI_FREQ_HZ = 20000000u;

inline constexpr int PIN_STATUS_LED = AMTIS_PIN_STATUS_LED;

inline constexpr int kPinCount = 7;

constexpr bool all_pins_distinct() noexcept {
    const int values[kPinCount] = {
        PIN_GNSS_RX,
        PIN_GNSS_TX,
        PIN_SD_SCK,
        PIN_SD_MOSI,
        PIN_SD_MISO,
        PIN_SD_CS,
        PIN_STATUS_LED,
    };
    for (int i = 0; i < kPinCount; ++i) {
        for (int j = i + 1; j < kPinCount; ++j) {
            if (values[i] == values[j]) {
                return false;
            }
        }
    }
    return true;
}

static_assert(kPinCount == 7, "board pin count changed");
static_assert(all_pins_distinct(), "board pins must be pairwise distinct");

}
