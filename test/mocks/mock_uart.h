#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "hal/hal_interfaces.h"

namespace amtis {
namespace test {

class MockUart final : public IUartBus {
public:
    bool begin(uint32_t baud, int rx_pin, int tx_pin) noexcept override {
        baud_ = baud;
        rx_pin_ = rx_pin;
        tx_pin_ = tx_pin;
        begun_ = true;
        return true;
    }

    size_t read(uint8_t* dst, size_t len) noexcept override {
        if (dst == nullptr) {
            return 0u;
        }
        size_t allowed = len;
        const size_t avail = rx_.size() - rx_pos_;
        if (avail < allowed) {
            allowed = avail;
        }
        for (size_t i = 0; i < allowed; ++i) {
            dst[i] = rx_[rx_pos_ + i];
        }
        rx_pos_ += allowed;
        return allowed;
    }

    size_t write(const uint8_t* src, size_t len) noexcept override {
        if (src == nullptr) {
            return 0u;
        }
        for (size_t i = 0; i < len; ++i) {
            tx_.push_back(src[i]);
        }
        return len;
    }

    size_t available() noexcept override { return rx_.size() - rx_pos_; }

    void flush() noexcept override {
        rx_.clear();
        rx_pos_ = 0u;
    }

    void inject_rx(const uint8_t* data, size_t len) noexcept {
        for (size_t i = 0; i < len; ++i) {
            rx_.push_back(data[i]);
        }
    }
    void inject_rx(const std::vector<uint8_t>& data) noexcept {
        for (const uint8_t b : data) {
            rx_.push_back(b);
        }
    }
    void clear_tx() noexcept { tx_.clear(); }

    bool begun() const noexcept { return begun_; }
    uint32_t baud() const noexcept { return baud_; }
    int rx_pin() const noexcept { return rx_pin_; }
    int tx_pin() const noexcept { return tx_pin_; }
    const std::vector<uint8_t>& tx() const noexcept { return tx_; }

private:
    bool begun_ = false;
    uint32_t baud_ = 0u;
    int rx_pin_ = -1;
    int tx_pin_ = -1;
    std::vector<uint8_t> rx_;
    size_t rx_pos_ = 0u;
    std::vector<uint8_t> tx_;
};

} // namespace test
} // namespace amtis