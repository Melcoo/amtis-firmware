#pragma once

#include <cstddef>
#include <cstdint>

namespace amtis {

class EspWifi final {
public:
    EspWifi() noexcept = default;

    bool begin() noexcept;
    bool connect(const char* ssid, const char* psk, uint32_t timeout_ms = 15000u) noexcept;
    void disconnect() noexcept;
    bool is_connected() noexcept;
    bool rssi_dbm(int8_t& out) noexcept;
    bool mac_address(uint8_t out[6]) noexcept;

private:
    bool radio_ready_ = false;
};

}