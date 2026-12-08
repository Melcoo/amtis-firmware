#pragma once

#include <cstddef>
#include <cstdint>

#include "telemetry_types.h"

namespace amtis {

uint16_t hacc_mm_to_cm_clamped(uint32_t hacc_mm) noexcept;
uint16_t gspeed_mms_to_cms_clamped(int32_t gspeed_mms) noexcept;
uint16_t headmot_e5_to_cdeg_normalized(int32_t headmot_e5) noexcept;
uint16_t pdop_clamped(uint32_t pdop_c) noexcept;
uint8_t pack_fix_flags(bool gnss_fix_ok, bool diff_soln, bool head_veh_valid, uint8_t fix_type) noexcept;

void seal_file_header(FileHeaderV2& h) noexcept;
void seal_telemetry_record(TelemetryRecordV2& r) noexcept;
void seal_diag_record(DiagRecordV2& r) noexcept;
bool verify_block_crc(const uint8_t block[32]) noexcept;
bool is_diag_block(const uint8_t block[32]) noexcept;

}
