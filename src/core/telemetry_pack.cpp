#include "telemetry_pack.h"

#include "crc16.h"

namespace amtis {

namespace {

constexpr uint16_t kU16Max = 65535;
constexpr size_t kCrcLen = 30;
constexpr size_t kDiscriminatorByte = 28;

uint16_t saturate_u16(uint32_t value) noexcept {
    if (value > static_cast<uint32_t>(kU16Max)) {
        return kU16Max;
    }
    return static_cast<uint16_t>(value);
}

void store_crc16_le(uint8_t* block, uint16_t crc) noexcept {
    block[kCrcLen] = static_cast<uint8_t>(crc & 0xFFu);
    block[kCrcLen + 1u] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
}

}

uint16_t hacc_mm_to_cm_clamped(uint32_t hacc_mm) noexcept {
    return saturate_u16(hacc_mm / 10u);
}

uint16_t gspeed_mms_to_cms_clamped(int32_t gspeed_mms) noexcept {
    if (gspeed_mms <= 0) {
        return 0;
    }
    return saturate_u16(static_cast<uint32_t>(gspeed_mms) / 10u);
}

uint16_t headmot_e5_to_cdeg_normalized(int32_t headmot_e5) noexcept {
    constexpr int64_t kFullTurnE5 = 36000000;
    int64_t heading = static_cast<int64_t>(headmot_e5) % kFullTurnE5;
    if (heading < 0) {
        heading += kFullTurnE5;
    }
    return static_cast<uint16_t>(heading / 1000);
}

uint16_t pdop_clamped(uint32_t pdop_c) noexcept {
    return saturate_u16(pdop_c);
}

uint8_t pack_fix_flags(bool gnss_fix_ok, bool diff_soln, bool head_veh_valid, uint8_t fix_type) noexcept {
    unsigned int flags = 0u;
    if (gnss_fix_ok) {
        flags |= kFixFlagGnssOk;
    }
    if (diff_soln) {
        flags |= kFixFlagDiffSoln;
    }
    if (head_veh_valid) {
        flags |= kFixFlagHeadVehValid;
    }
    flags |= (static_cast<unsigned int>(fix_type) << kFixTypeShift) & kFixTypeMask;
    return static_cast<uint8_t>(flags & 0x3Fu);
}

void seal_file_header(FileHeaderV2& h) noexcept {
    uint8_t* const bytes = reinterpret_cast<uint8_t*>(&h);
    const uint16_t crc = crc16_ccitt_false(bytes, kCrcLen);
    store_crc16_le(bytes, crc);
}

void seal_telemetry_record(TelemetryRecordV2& r) noexcept {
    uint8_t* const bytes = reinterpret_cast<uint8_t*>(&r);
    bytes[kDiscriminatorByte] = static_cast<uint8_t>(bytes[kDiscriminatorByte] & 0x7Fu);
    const uint16_t crc = crc16_ccitt_false(bytes, kCrcLen);
    store_crc16_le(bytes, crc);
}

void seal_diag_record(DiagRecordV2& r) noexcept {
    uint8_t* const bytes = reinterpret_cast<uint8_t*>(&r);
    bytes[kDiscriminatorByte] = static_cast<uint8_t>(bytes[kDiscriminatorByte] | 0x80u);
    const uint16_t crc = crc16_ccitt_false(bytes, kCrcLen);
    store_crc16_le(bytes, crc);
}

bool verify_block_crc(const uint8_t block[32]) noexcept {
    if (block == nullptr) {
        return false;
    }
    const uint16_t computed = crc16_ccitt_false(block, kCrcLen);
    const uint16_t stored = static_cast<uint16_t>(
        static_cast<unsigned int>(block[kCrcLen]) |
        (static_cast<unsigned int>(block[kCrcLen + 1u]) << 8u));
    return computed == stored;
}

bool is_diag_block(const uint8_t block[32]) noexcept {
    if (block == nullptr) {
        return false;
    }
    return (block[kDiscriminatorByte] & kRecordTypeDiagMask) != 0;
}

}
