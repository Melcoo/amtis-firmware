#pragma once

#include "hal/hal_interfaces.h"

namespace amtis {

class EspUartGnss final : public IUartBus {
public:
    explicit EspUartGnss(int uart_num = 1) noexcept;
    ~EspUartGnss() noexcept override;

    bool begin(uint32_t baud, int rx_pin, int tx_pin) noexcept override;
    size_t read(uint8_t* dst, size_t len) noexcept override;
    size_t write(const uint8_t* src, size_t len) noexcept override;
    size_t available() noexcept override;
    void flush() noexcept override;

    bool set_baud(uint32_t baud) noexcept;
    bool write_ubx(uint8_t cls, uint8_t id, const uint8_t* payload, uint16_t len) noexcept;

private:
    bool write_all_(const uint8_t* src, size_t len) noexcept;

    int uart_num_;
    bool installed_ = false;
};

}