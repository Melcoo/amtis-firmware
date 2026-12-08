#pragma once

#include "hal/hal_interfaces.h"

namespace amtis {

class EspNvs final : public INvsStore {
public:
    EspNvs() noexcept = default;
    ~EspNvs() noexcept override;

    bool begin() noexcept override;
    bool get_u32(const char* key, uint32_t& out) noexcept override;
    bool set_u32(const char* key, uint32_t value) noexcept override;
    bool get_blob(const char* key, uint8_t* out, size_t cap, size_t& out_len) noexcept override;
    bool set_blob(const char* key, const uint8_t* data, size_t len) noexcept override;
    bool commit() noexcept override;

private:
    uint32_t handle_ = 0;
    bool begun_ = false;
};

}