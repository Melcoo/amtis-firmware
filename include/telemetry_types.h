#pragma once

#include <cstddef>
#include <cstdint>

namespace amtis {

struct __attribute__((packed)) FileHeaderV2 {
    char magic[4];
    uint8_t schema_ver;
    uint8_t record_size;
    uint8_t device_mac[6];
    uint32_t boot_count;
    uint64_t start_unix_ms;
    uint32_t fw_git_hash;
    int8_t boot_temp_c;
    int8_t max_temp_c;
    uint16_t header_crc16;
};

struct __attribute__((packed)) TelemetryRecordV2 {
    uint64_t unix_ms;
    int32_t lat_e7;
    int32_t lon_e7;
    int32_t alt_mm;
    uint16_t speed_cms;
    uint16_t heading_cdeg;
    uint16_t hacc_cm;
    uint16_t pdop_c;
    uint8_t fix_flags;
    uint8_t sats;
    uint16_t crc16;
};

struct __attribute__((packed)) DiagRecordV2 {
    uint64_t unix_ms;
    int8_t mcu_temp_c;
    uint8_t reset_reason;
    uint16_t free_sram_kb;
    uint16_t rb_high_water;
    uint16_t storage_max_write_ms;
    uint16_t uart_rx_drops;
    uint16_t storage_write_errors;
    uint32_t uptime_sec;
    int8_t housing_temp_c;
    uint8_t reserved_debug[3];
    uint8_t record_type;
    uint8_t reserved_flags;
    uint16_t crc16;
};

static_assert(sizeof(FileHeaderV2) == 32, "FileHeaderV2 must be 32 bytes");
static_assert(sizeof(TelemetryRecordV2) == 32, "TelemetryRecordV2 must be 32 bytes");
static_assert(sizeof(DiagRecordV2) == 32, "DiagRecordV2 must be 32 bytes");

static_assert(offsetof(FileHeaderV2, header_crc16) == 30, "FileHeaderV2 header_crc16 offset must be 30");
static_assert(offsetof(TelemetryRecordV2, fix_flags) == 28, "TelemetryRecordV2 fix_flags offset must be 28");
static_assert(offsetof(TelemetryRecordV2, crc16) == 30, "TelemetryRecordV2 crc16 offset must be 30");
static_assert(offsetof(DiagRecordV2, record_type) == 28, "DiagRecordV2 record_type offset must be 28");
static_assert(offsetof(DiagRecordV2, crc16) == 30, "DiagRecordV2 crc16 offset must be 30");

inline constexpr char kMagic[4] = {'A', 'M', 'T', 'S'};
inline constexpr uint8_t kSchemaVersion = 2;
inline constexpr uint8_t kRecordSize = 32;
inline constexpr uint8_t kRecordTypeDiagMask = 0x80;
inline constexpr uint8_t kDiagHotBootMask = 0x01;
inline constexpr uint8_t kFixFlagGnssOk = 0x01;
inline constexpr uint8_t kFixFlagDiffSoln = 0x02;
inline constexpr uint8_t kFixFlagHeadVehValid = 0x04;
inline constexpr uint8_t kFixTypeShift = 3;
inline constexpr uint8_t kFixTypeMask = 0x38;
inline constexpr int8_t kTempUncalibrated = -128;

enum class ResetReason : uint8_t {
    UNKNOWN = 0,
    POWERON = 1,
    EXT = 2,
    SW = 3,
    PANIC = 4,
    INT_WDT = 5,
    TASK_WDT = 6,
    WDT = 7,
    DEEPSLEEP = 8,
    BROWNOUT = 9,
    SDIO = 10,
    USB = 11,
};

}
