#include "hal/esp_uart_gnss.h"

#if defined(ESP_PLATFORM)

#include <cstdint>
#include <limits>

#include <driver/uart.h>
#include <freertos/FreeRTOS.h>

namespace amtis {

namespace {
constexpr size_t kRxRingBufferSize = 2048u;
constexpr uint8_t kUbxSync1 = 0xB5u;
constexpr uint8_t kUbxSync2 = 0x62u;

bool valid_baud(uint32_t baud) noexcept {
    return baud > 0u && baud <= static_cast<uint32_t>(std::numeric_limits<int>::max());
}
}

EspUartGnss::EspUartGnss(int uart_num) noexcept : uart_num_(uart_num) {}

EspUartGnss::~EspUartGnss() noexcept {
    if (installed_) {
        ::uart_driver_delete(static_cast<uart_port_t>(uart_num_));
        installed_ = false;
    }
}

bool EspUartGnss::begin(uint32_t baud, int rx_pin, int tx_pin) noexcept {
    if (installed_) {
        return true;
    }
    if (uart_num_ < 0 || rx_pin < 0 || tx_pin < 0 || !valid_baud(baud)) {
        return false;
    }

    const uart_port_t port = static_cast<uart_port_t>(uart_num_);

    uart_config_t config{};
    config.baud_rate = static_cast<int>(baud);
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_DISABLE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    config.rx_flow_ctrl_thresh = 0;
    config.source_clk = UART_SCLK_DEFAULT;

    if (::uart_param_config(port, &config) != ESP_OK) {
        return false;
    }
    if (::uart_set_pin(port, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        return false;
    }
    if (::uart_driver_install(port, kRxRingBufferSize, 0, 0, nullptr, 0) != ESP_OK) {
        return false;
    }

    installed_ = true;
    ::uart_flush_input(port);
    return true;
}

size_t EspUartGnss::read(uint8_t* dst, size_t len) noexcept {
    if (!installed_ || dst == nullptr || len == 0u) {
        return 0u;
    }

    const uart_port_t port = static_cast<uart_port_t>(uart_num_);
    size_t buffered = 0u;
    if (::uart_get_buffered_data_len(port, &buffered) != ESP_OK || buffered == 0u) {
        return 0u;
    }

    const size_t want = len < buffered ? len : buffered;
    const int got = ::uart_read_bytes(port, dst, static_cast<uint32_t>(want), 0);
    return got > 0 ? static_cast<size_t>(got) : 0u;
}

size_t EspUartGnss::write(const uint8_t* src, size_t len) noexcept {
    if (!installed_ || src == nullptr || len == 0u) {
        return 0u;
    }

    const uart_port_t port = static_cast<uart_port_t>(uart_num_);
    size_t sent = 0u;
    while (sent < len) {
        const int written = ::uart_write_bytes(port, src + sent, len - sent);
        if (written <= 0) {
            break;
        }
        sent += static_cast<size_t>(written);
    }

    if (sent > 0u) {
        ::uart_wait_tx_done(port, pdMS_TO_TICKS(200));
    }
    return sent;
}

size_t EspUartGnss::available() noexcept {
    if (!installed_) {
        return 0u;
    }

    size_t buffered = 0u;
    if (::uart_get_buffered_data_len(static_cast<uart_port_t>(uart_num_), &buffered) != ESP_OK) {
        return 0u;
    }
    return buffered;
}

void EspUartGnss::flush() noexcept {
    if (!installed_) {
        return;
    }

    const uart_port_t port = static_cast<uart_port_t>(uart_num_);
    ::uart_wait_tx_done(port, pdMS_TO_TICKS(200));
    ::uart_flush_input(port);
}

bool EspUartGnss::set_baud(uint32_t baud) noexcept {
    if (!installed_ || !valid_baud(baud)) {
        return false;
    }

    const uart_port_t port = static_cast<uart_port_t>(uart_num_);
    if (::uart_set_baudrate(port, baud) != ESP_OK) {
        return false;
    }
    ::uart_wait_tx_done(port, pdMS_TO_TICKS(200));
    return true;
}

bool EspUartGnss::write_all_(const uint8_t* src, size_t len) noexcept {
    return write(src, len) == len;
}

bool EspUartGnss::write_ubx(uint8_t cls, uint8_t id, const uint8_t* payload, uint16_t len) noexcept {
    if (!installed_ || (len > 0u && payload == nullptr)) {
        return false;
    }

    uint8_t frame[6] = {
        kUbxSync1,
        kUbxSync2,
        cls,
        id,
        static_cast<uint8_t>(len & 0xFFu),
        static_cast<uint8_t>((len >> 8u) & 0xFFu),
    };

    uint8_t checksum_a = 0u;
    uint8_t checksum_b = 0u;
    for (size_t i = 2u; i < sizeof(frame); ++i) {
        checksum_a = static_cast<uint8_t>(checksum_a + frame[i]);
        checksum_b = static_cast<uint8_t>(checksum_b + checksum_a);
    }
    for (uint16_t i = 0u; i < len; ++i) {
        checksum_a = static_cast<uint8_t>(checksum_a + payload[i]);
        checksum_b = static_cast<uint8_t>(checksum_b + checksum_a);
    }

    const uint8_t checksum[2] = {checksum_a, checksum_b};
    return write_all_(frame, sizeof(frame)) &&
           (len == 0u || write_all_(payload, len)) &&
           write_all_(checksum, sizeof(checksum));
}

}

#endif