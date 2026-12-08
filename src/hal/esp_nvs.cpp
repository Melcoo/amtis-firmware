#include "hal/esp_nvs.h"

#if defined(ESP_PLATFORM)

#include <nvs.h>
#include <nvs_flash.h>

namespace amtis {

namespace {
constexpr char kNvsNamespace[] = "amtis";

bool ensure_flash() noexcept {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        if (nvs_flash_erase() != ESP_OK) {
            return false;
        }
        err = nvs_flash_init();
    }
    return err == ESP_OK;
}
}

EspNvs::~EspNvs() noexcept {
    if (begun_) {
        nvs_close(static_cast<nvs_handle_t>(handle_));
        begun_ = false;
        handle_ = 0;
    }
}

bool EspNvs::begin() noexcept {
    if (begun_) {
        return true;
    }
    if (!ensure_flash()) {
        return false;
    }

    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }

    handle_ = static_cast<uint32_t>(handle);
    begun_ = true;
    return true;
}

bool EspNvs::get_u32(const char* key, uint32_t& out) noexcept {
    if (!begun_ || key == nullptr) {
        return false;
    }

    uint32_t value = 0;
    if (nvs_get_u32(static_cast<nvs_handle_t>(handle_), key, &value) != ESP_OK) {
        return false;
    }
    out = value;
    return true;
}

bool EspNvs::set_u32(const char* key, uint32_t value) noexcept {
    if (!begun_ || key == nullptr) {
        return false;
    }
    return nvs_set_u32(static_cast<nvs_handle_t>(handle_), key, value) == ESP_OK;
}

bool EspNvs::get_blob(const char* key, uint8_t* out, size_t cap, size_t& out_len) noexcept {
    if (!begun_ || key == nullptr || out == nullptr) {
        return false;
    }

    size_t len = cap;
    if (nvs_get_blob(static_cast<nvs_handle_t>(handle_), key, out, &len) != ESP_OK) {
        return false;
    }
    out_len = len;
    return true;
}

bool EspNvs::set_blob(const char* key, const uint8_t* data, size_t len) noexcept {
    if (!begun_ || key == nullptr || (data == nullptr && len != 0u)) {
        return false;
    }
    return nvs_set_blob(static_cast<nvs_handle_t>(handle_), key, data, len) == ESP_OK;
}

bool EspNvs::commit() noexcept {
    if (!begun_) {
        return false;
    }
    return nvs_commit(static_cast<nvs_handle_t>(handle_)) == ESP_OK;
}

}

#endif