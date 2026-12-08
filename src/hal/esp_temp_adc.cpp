#include "hal/esp_temp_adc.h"

#if defined(ESP_PLATFORM)

#include <cmath>

#include <driver/temperature_sensor.h>
#include <freertos/FreeRTOS.h>

namespace amtis {

namespace {
constexpr int kBandMin[] = {-10, 20, 50};
constexpr int kBandMax[] = {80, 100, 125};
constexpr int kBandCount = 3;

temperature_sensor_handle_t as_handle(void* handle) noexcept {
    return static_cast<temperature_sensor_handle_t>(handle);
}
}

EspTempAdc::~EspTempAdc() noexcept {
    uninstall_();
}

bool EspTempAdc::begin() noexcept {
    if (handle_ != nullptr) {
        return true;
    }
    if (xPortGetCoreID() != 0) {
        return false;
    }
    return install_band_(0);
}

bool EspTempAdc::install_band_(int band) noexcept {
    if (band < 0 || band >= kBandCount || handle_ != nullptr) {
        return false;
    }

    temperature_sensor_config_t config =
        TEMPERATURE_SENSOR_CONFIG_DEFAULT(kBandMin[band], kBandMax[band]);
    temperature_sensor_handle_t handle = nullptr;
    if (::temperature_sensor_install(&config, &handle) != ESP_OK || handle == nullptr) {
        return false;
    }
    if (::temperature_sensor_enable(handle) != ESP_OK) {
        ::temperature_sensor_uninstall(handle);
        return false;
    }

    handle_ = handle;
    band_ = static_cast<int8_t>(band);
    return true;
}

bool EspTempAdc::switch_band_(int band) noexcept {
    if (band < 0 || band >= kBandCount) {
        return false;
    }
    if (band == band_) {
        return true;
    }

    const int old_band = band_;
    uninstall_();
    if (install_band_(band)) {
        return true;
    }
    if (old_band >= 0) {
        (void)install_band_(old_band);
    }
    return false;
}

void EspTempAdc::uninstall_() noexcept {
    if (handle_ == nullptr) {
        band_ = -1;
        return;
    }

    const temperature_sensor_handle_t handle = as_handle(handle_);
    (void)::temperature_sensor_disable(handle);
    (void)::temperature_sensor_uninstall(handle);
    handle_ = nullptr;
    band_ = -1;
}

bool EspTempAdc::read_celsius(int8_t& out_c) noexcept {
    if (handle_ == nullptr || xPortGetCoreID() != 0) {
        return false;
    }

    float celsius = 0.0f;
    if (::temperature_sensor_get_celsius(as_handle(handle_), &celsius) != ESP_OK ||
        !std::isfinite(celsius)) {
        return false;
    }

    long rounded = std::lround(celsius);
    if (rounded < -128) {
        rounded = -128;
    } else if (rounded > 127) {
        rounded = 127;
    }
    out_c = static_cast<int8_t>(rounded);

    const int measured = static_cast<int>(rounded);
    if (band_ == 0 && measured >= 75) {
        (void)switch_band_(1);
    } else if (band_ == 1) {
        if (measured >= 95) {
            (void)switch_band_(2);
        } else if (measured <= 65) {
            (void)switch_band_(0);
        }
    } else if (band_ == 2 && measured <= 85) {
        (void)switch_band_(1);
    }
    return true;
}

}

#endif