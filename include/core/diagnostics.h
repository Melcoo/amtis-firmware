#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "hal/hal_interfaces.h"
#include "telemetry_types.h"

namespace amtis {

uint32_t crc32_ieee(const uint8_t* data, size_t len) noexcept;

struct NvsDiagState {
    uint32_t version;
    uint32_t boot_count;
    uint32_t reset_hist[12];
    uint32_t rides_started;
    uint32_t parts_recovered;
    uint32_t parts_discarded;
    uint32_t uploads_ok;
    uint32_t uploads_err;
    uint32_t http_err;
    uint32_t uart_drops_total;
    uint32_t storage_err_total;
    uint64_t last_shutdown_unix_s;
    int8_t max_mcu_temp_c;
    uint8_t pad[3];
    uint32_t crc32;
};

static_assert(std::is_trivially_copyable_v<NvsDiagState>,
              "NvsDiagState must be trivially copyable");

struct RtcCrashBreadcrumb {
    uint32_t magic;
    uint32_t version;
    uint32_t uptime_sec;
    uint16_t free_sram_kb;
    uint8_t fsm_state;
    uint8_t reset_reason;
    int8_t max_temp_c;
    uint8_t pad[3];
    uint32_t crc32;
};

static_assert(std::is_trivially_copyable_v<RtcCrashBreadcrumb>,
              "RtcCrashBreadcrumb must be trivially copyable");

inline constexpr uint32_t kCrashBreadcrumbMagic = 0x414D5442u;

struct HealthSnapshot {
    char device_id[18];
    uint32_t uptime_sec;
    uint8_t reset_reason;
    const char* fsm_state;
    uint16_t free_sram_kb;
    uint16_t ring_high_water;
    uint16_t storage_max_write_ms;
    uint16_t uart_rx_drops;
    uint16_t storage_write_errors;
    int8_t rssi_dbm;
    int8_t mcu_temp_c;
    int8_t housing_temp_c;
};

class DiagnosticsEngine {
public:
    DiagnosticsEngine() noexcept;

    static bool load_nvs(INvsStore& nvs, NvsDiagState& out) noexcept;
    static bool save_nvs(INvsStore& nvs, NvsDiagState& st) noexcept;

    static bool validate_breadcrumb(const RtcCrashBreadcrumb& bc) noexcept;
    static void seal_breadcrumb(RtcCrashBreadcrumb& bc) noexcept;

    void init_boot_thermal(ResetReason reason, uint64_t now_unix_s,
                           uint64_t last_shutdown_unix_s, int8_t self_heat_offset_c) noexcept;
    int8_t estimate_housing_temp_c(int8_t mcu_temp_c) const noexcept;
    bool is_hot_boot() const noexcept { return hot_boot_; }

    DiagRecordV2 build_diag_record(uint64_t unix_ms, int8_t mcu_temp_c, ResetReason reason,
                                   uint16_t free_sram_kb, uint16_t rb_hw, uint16_t max_wr_ms,
                                   uint16_t rx_drops, uint16_t wr_errs,
                                   uint32_t uptime_sec) const noexcept;

private:
    bool hot_boot_;
    int8_t self_heat_offset_c_;
};

bool format_health_json(const HealthSnapshot& s, char* out, size_t cap,
                        size_t& out_len) noexcept;

}