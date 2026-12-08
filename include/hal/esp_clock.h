#pragma once

#include "hal/hal_interfaces.h"

namespace amtis {

class EspClock final : public IClock {
public:
    EspClock() noexcept = default;
    ~EspClock() noexcept override;

    uint32_t monotonic_ms() noexcept override;
    uint64_t monotonic_us() noexcept override;
    uint64_t wall_unix_ms() noexcept override;
    bool set_wall_unix_ms(uint64_t unix_ms) noexcept override;

    bool begin_sntp(const char* server) noexcept;
    bool sntp_synced() noexcept;
    void stop_sntp() noexcept;
    const char* sntp_server() const noexcept;

private:
    bool sntp_started_ = false;
    char sntp_server_[64] = {};
};

}