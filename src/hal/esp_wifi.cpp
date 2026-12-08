#include "hal/esp_wifi.h"

#if defined(ESP_PLATFORM)

#include <Arduino.h>
#include <WiFi.h>
#include <esp_task_wdt.h>

namespace amtis {

bool EspWifi::begin() noexcept {
    WiFi.mode(WIFI_STA);
    (void)WiFi.setTxPower(WIFI_POWER_8_5dBm);
    WiFi.setSleep(false);
    radio_ready_ = true;
    return true;
}

bool EspWifi::connect(const char* ssid, const char* psk, uint32_t timeout_ms) noexcept {
    if (ssid == nullptr || psk == nullptr || ssid[0] == '\0') {
        return false;
    }
    if (!radio_ready_ && !begin()) {
        return false;
    }

    WiFi.begin(ssid, psk);
    (void)WiFi.setTxPower(WIFI_POWER_8_5dBm);

    const uint32_t start_ms = millis();
    while (WiFi.status() != WL_CONNECTED) {
        (void)esp_task_wdt_reset();
        if (static_cast<uint32_t>(millis() - start_ms) >= timeout_ms) {
            Serial.printf("WIFI fail status=%d\n", static_cast<int>(WiFi.status()));
            return false;
        }
        delay(50);
    }
    (void)esp_task_wdt_reset();
    Serial.printf("WIFI ok rssi=%d\n", static_cast<int>(WiFi.RSSI()));
    return true;
}

void EspWifi::disconnect() noexcept {
    WiFi.disconnect();
}

bool EspWifi::is_connected() noexcept {
    return WiFi.status() == WL_CONNECTED;
}

bool EspWifi::rssi_dbm(int8_t& out) noexcept {
    if (WiFi.status() != WL_CONNECTED) {
        return false;
    }

    int32_t rssi = WiFi.RSSI();
    if (rssi < -128) {
        rssi = -128;
    } else if (rssi > 127) {
        rssi = 127;
    }
    out = static_cast<int8_t>(rssi);
    return true;
}

bool EspWifi::mac_address(uint8_t out[6]) noexcept {
    if (out == nullptr) {
        return false;
    }
    return WiFi.macAddress(out) != nullptr;
}

}

#endif