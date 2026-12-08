#include "core/diagnostics.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "telemetry_pack.h"

namespace amtis {
namespace {

constexpr const char* kNvsDiagKey = "diag_state";

uint32_t crc32_prefix(const void* data, size_t len) noexcept {
    return crc32_ieee(static_cast<const uint8_t*>(data), len);
}

} // namespace

uint32_t crc32_ieee(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

DiagnosticsEngine::DiagnosticsEngine() noexcept
    : hot_boot_(false), self_heat_offset_c_(0) {}

bool DiagnosticsEngine::load_nvs(INvsStore& nvs, NvsDiagState& out) noexcept {
    NvsDiagState tmp;
    std::memset(&tmp, 0, sizeof(tmp));
    size_t len = 0u;
    if (!nvs.get_blob(kNvsDiagKey, reinterpret_cast<uint8_t*>(&tmp), sizeof(tmp), len)) {
        return false;
    }
    if (len != sizeof(tmp)) {
        return false;
    }
    const uint32_t expect = crc32_prefix(&tmp, offsetof(NvsDiagState, crc32));
    if (tmp.crc32 != expect) {
        return false;
    }
    out = tmp;
    return true;
}

bool DiagnosticsEngine::save_nvs(INvsStore& nvs, NvsDiagState& st) noexcept {
    st.crc32 = crc32_prefix(&st, offsetof(NvsDiagState, crc32));
    if (!nvs.set_blob(kNvsDiagKey, reinterpret_cast<const uint8_t*>(&st), sizeof(st))) {
        return false;
    }
    return nvs.commit();
}

bool DiagnosticsEngine::validate_breadcrumb(const RtcCrashBreadcrumb& bc) noexcept {
    if (bc.magic != kCrashBreadcrumbMagic) {
        return false;
    }
    const uint32_t expect = crc32_prefix(&bc, offsetof(RtcCrashBreadcrumb, crc32));
    return bc.crc32 == expect;
}

void DiagnosticsEngine::seal_breadcrumb(RtcCrashBreadcrumb& bc) noexcept {
    bc.magic = kCrashBreadcrumbMagic;
    bc.pad[0] = 0u;
    bc.pad[1] = 0u;
    bc.pad[2] = 0u;
    bc.crc32 = crc32_prefix(&bc, offsetof(RtcCrashBreadcrumb, crc32));
}

void DiagnosticsEngine::init_boot_thermal(ResetReason reason, uint64_t now_unix_s,
                                          uint64_t last_shutdown_unix_s,
                                          int8_t self_heat_offset_c) noexcept {
    self_heat_offset_c_ = self_heat_offset_c;
    const uint64_t delta = (now_unix_s >= last_shutdown_unix_s)
                               ? (now_unix_s - last_shutdown_unix_s)
                               : 0u;
    hot_boot_ = (reason != ResetReason::POWERON) || (delta < 1800u);
}

int8_t DiagnosticsEngine::estimate_housing_temp_c(int8_t mcu_temp_c) const noexcept {
    if (hot_boot_) {
        return kTempUncalibrated;
    }
    int v = static_cast<int>(mcu_temp_c) - static_cast<int>(self_heat_offset_c_);
    if (v < -127) {
        v = -127;
    }
    if (v > 127) {
        v = 127;
    }
    return static_cast<int8_t>(v);
}

DiagRecordV2 DiagnosticsEngine::build_diag_record(uint64_t unix_ms, int8_t mcu_temp_c,
                                                   ResetReason reason, uint16_t free_sram_kb,
                                                   uint16_t rb_hw, uint16_t max_wr_ms,
                                                   uint16_t rx_drops, uint16_t wr_errs,
                                                   uint32_t uptime_sec) const noexcept {
    DiagRecordV2 r;
    std::memset(&r, 0, sizeof(r));
    r.unix_ms = unix_ms;
    r.mcu_temp_c = mcu_temp_c;
    r.reset_reason = static_cast<uint8_t>(reason);
    r.free_sram_kb = free_sram_kb;
    r.rb_high_water = rb_hw;
    r.storage_max_write_ms = max_wr_ms;
    r.uart_rx_drops = rx_drops;
    r.storage_write_errors = wr_errs;
    r.uptime_sec = uptime_sec;
    r.housing_temp_c = estimate_housing_temp_c(mcu_temp_c);
    r.record_type =
        static_cast<uint8_t>(kRecordTypeDiagMask | (hot_boot_ ? kDiagHotBootMask : 0u));
    r.reserved_flags = 0u;
    seal_diag_record(r);
    return r;
}

bool format_health_json(const HealthSnapshot& s, char* out, size_t cap,
                        size_t& out_len) noexcept {
    if (out == nullptr || cap == 0u) {
        return false;
    }
    const char* state = (s.fsm_state != nullptr) ? s.fsm_state : "";
    const int n = std::snprintf(
        out, cap,
        "{\"device_id\":\"%s\",\"uptime_sec\":%lu,\"reset_reason\":%u,\"fsm_state\":\"%s\","
        "\"free_sram_kb\":%u,\"ring_high_water\":%u,\"storage_max_write_ms\":%u,"
        "\"uart_rx_drops\":%u,\"storage_write_errors\":%u,\"rssi_dbm\":%d,"
        "\"mcu_temp_c\":%d,\"housing_temp_c\":%d}",
        s.device_id, static_cast<unsigned long>(s.uptime_sec),
        static_cast<unsigned>(s.reset_reason), state,
        static_cast<unsigned>(s.free_sram_kb), static_cast<unsigned>(s.ring_high_water),
        static_cast<unsigned>(s.storage_max_write_ms),
        static_cast<unsigned>(s.uart_rx_drops),
        static_cast<unsigned>(s.storage_write_errors), static_cast<int>(s.rssi_dbm),
        static_cast<int>(s.mcu_temp_c), static_cast<int>(s.housing_temp_c));
    if (n < 0 || static_cast<size_t>(n) >= cap) {
        return false;
    }
    out_len = static_cast<size_t>(n);
    return true;
}

} // namespace amtis