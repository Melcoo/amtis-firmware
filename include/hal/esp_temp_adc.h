#pragma once

#include "hal/hal_interfaces.h"

namespace amtis {

class EspTempAdc final : public ITempSensor {
public:
    EspTempAdc() noexcept = default;
    ~EspTempAdc() noexcept override;

    bool begin() noexcept override;
    bool read_celsius(int8_t& out_c) noexcept override;

private:
    bool install_band_(int band) noexcept;
    bool switch_band_(int band) noexcept;
    void uninstall_() noexcept;

    void* handle_ = nullptr;
    int8_t band_ = -1;
};

}