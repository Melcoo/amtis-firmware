# AMTIS Firmware — Phase 1 Execution Plan (Contracts, Core C++17 & HAL)

**Scope:** Strictly inside `amtis-firmware/`. Reconciles preliminary `docs/CODEBASE_MAP.md` & `docs/designs/design_draft.md` against Chief Architect's locked Phase 1 deliverables. Zero TFT libraries/code, zero heap in core/HAL, zero `setInsecure()`.

---

## 1. Reconciliation Matrix (`design_draft.md` / `CODEBASE_MAP.md` -> Locked Phase 1)

| Area | Preliminary Draft (`CODEBASE_MAP.md` / `design_draft.md`) | Locked Phase 1 Authoritative Target |
| :--- | :--- | :--- |
| Binary structs | `include/contracts/records_v2.h` | `include/telemetry_types.h` |
| CRC-16 | `include/contracts/crc16.h` (header-only) | `include/crc16.h` + `src/core/crc16.cpp` |
| Pack / clamps | `include/contracts/record_codec.h` | `include/telemetry_pack.h` + `src/core/telemetry_pack.cpp` |
| HAL interfaces | Split `iblock_storage.h`, `thermal.h`, `led_status.h` | Unified `include/hal/hal_interfaces.h` (7 pure C++17 interfaces) |
| `fix_flags` layout | `design_draft.md:100` put `fixType` in bits 0..3 (**bug**) | Bits 0..2 = `gnssOk`/`diffSoln`/`headVehValid`, bits 3..5 = `fixType` (`<<3`, mask `0x38`), bit 7 = `0` (`0x1D` for Timisoara) |
| Device ID format | `design_draft.md:193` `90da724ae310` | Canonical uppercase colon MAC `90:DA:72:4A:E3:10` in API/HMAC (raw 6 bytes in `FileHeaderV2::device_mac`) |
| HTTP headers | `X-Device-Id`, `X-Content-Sha256`, `X-Signature` | `X-Device-ID`, `X-Timestamp`, `X-Nonce`, `X-Content-SHA256`, `X-HMAC-Signature`, `X-Ride-Filename` |
| Ride filename | `ride_<boot>_<unixms>.bin` | `RID_<boot>_<unixms>.bin` (`^RID_[0-9]+_[0-9]+\.bin$`) |
| Contract tests & script | `test/test_records_v2/`, `test/test_hmac_contract/`, `contracts/verify_contract_sha256.py` | `test/test_contracts/` + `scripts/verify_contracts.py` + `docs/traceability_matrix.md` |

---

## 2. Ordered Phase 1 Implementation Steps & EGM Delegation

### Step 1 — Core C++17 Headers, Implementation & HAL (`@glm-coder`)
Zero heap (`malloc`/`new`/`String`/`std::vector`), zero Arduino/ESP-IDF includes. Must compile cleanly under `native_test` flags (`-std=c++17 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow`). Use explicit `static_cast` and byte-safe CRC reads (no taking addresses of packed members).

1. **`include/board_pins.h`**:
   - Pure `constexpr` pin map matching `docs/hw_m10_valset_ref.md` inside `namespace amtis::pins`:
     - UART1 GNSS: `PIN_GNSS_RX = 1`, `PIN_GNSS_TX = 2`, `GNSS_UART_BAUD = 115200u`.
     - Reserved SPI2 MicroSD (Rev B): `PIN_SD_SCK = 4`, `PIN_SD_MOSI = 5`, `PIN_SD_MISO = 6`, `PIN_SD_CS = 7`, `SD_SPI_FREQ_HZ = 20000000u`.
     - Overrideable status LED: `#ifndef AMTIS_PIN_STATUS_LED` -> `#define AMTIS_PIN_STATUS_LED 48`, `inline constexpr int PIN_STATUS_LED = AMTIS_PIN_STATUS_LED;` (and support `-DPIN_STATUS_LED=...` safely without macro collision if preferred, keeping `PIN_STATUS_LED` available).
     - Compile-time `static_assert` ensuring no pin collisions and zero TFT pins/headers.
2. **`include/telemetry_types.h`**:
   - `__attribute__((packed))` LE 32-byte structs:
     - `FileHeaderV2` (`<4sBB6sIQIbbH`): `magic[4]`, `schema_ver`, `record_size`, `device_mac[6]`, `boot_count`, `start_unix_ms`, `fw_git_hash`, `boot_temp_c`, `max_temp_c`, `header_crc16`.
     - `TelemetryRecordV2` (`<QiiiHHHHBBH`): `unix_ms`, `lat_e7`, `lon_e7`, `alt_mm`, `speed_cms`, `heading_cdeg`, `hacc_cm`, `pdop_c`, `fix_flags`, `sats`, `crc16`.
     - `DiagRecordV2` (`<QbBHHHHHIb3sBBH`): `unix_ms`, `mcu_temp_c`, `reset_reason`, `free_sram_kb`, `rb_high_water`, `storage_max_write_ms`, `uart_rx_drops`, `storage_write_errors`, `uptime_sec`, `housing_temp_c`, `reserved_debug[3]`, `record_type`, `reserved_flags`, `crc16`.
   - Required `static_assert` guards:
     - `sizeof(FileHeaderV2) == 32`, `sizeof(TelemetryRecordV2) == 32`, `sizeof(DiagRecordV2) == 32`.
     - `offsetof(FileHeaderV2, header_crc16) == 30`.
     - `offsetof(TelemetryRecordV2, fix_flags) == 28`, `offsetof(TelemetryRecordV2, crc16) == 30`.
     - `offsetof(DiagRecordV2, record_type) == 28`, `offsetof(DiagRecordV2, crc16) == 30`.
   - Constants/bitmasks: `kMagic = {'A','M','T','S'}`, `kSchemaVersion = 2`, `kRecordSize = 32`, `kRecordTypeDiagMask = 0x80`, `kDiagHotBootMask = 0x01`, `kFixFlagGnssOk = 0x01`, `kFixFlagDiffSoln = 0x02`, `kFixFlagHeadVehValid = 0x04`, `kFixTypeShift = 3`, `kFixTypeMask = 0x38`, `kTempUncalibrated = -128` (`int8_t`).
   - Platform-independent `enum class ResetReason : uint8_t` (0..11, verified against ESP-IDF ESP32-S3 `esp_reset_reason_t`): `UNKNOWN=0`, `POWERON=1`, `EXT=2`, `SW=3`, `PANIC=4`, `INT_WDT=5`, `TASK_WDT=6`, `WDT=7`, `DEEPSLEEP=8`, `BROWNOUT=9`, `SDIO=10`, `USB=11`.
3. **`include/crc16.h` & `src/core/crc16.cpp`**:
   - `uint16_t crc16_ccitt_false(const uint8_t* data, size_t len) noexcept`: poly `0x1021`, init `0xFFFF`, non-reflected, xorout `0x0000` (check `"123456789"` -> `0x29B1`, empty/null -> `0xFFFF`).
4. **`include/telemetry_pack.h` & `src/core/telemetry_pack.cpp`**:
   - `hacc_mm_to_cm_clamped(uint32_t hacc_mm) -> uint16_t`: `hacc_mm / 10u`, saturated to `UINT16_MAX`.
   - `gspeed_mms_to_cms_clamped(int32_t gspeed_mms) -> uint16_t`: `<= 0 -> 0`, else `uint32_t(gspeed_mms) / 10u`, saturated to `UINT16_MAX`.
   - `headmot_e5_to_cdeg_normalized(int32_t headmot_e5) -> uint16_t`: `int64_t` modulo into `[0, 36000000)` then `/ 1000` -> strictly `0..35999` (safe on `INT32_MIN`/`INT32_MAX`).
   - `pdop_clamped(uint32_t pdop_c) -> uint16_t`: saturated to `UINT16_MAX`.
   - `pack_fix_flags(uint8_t fix_type, bool gnss_fix_ok, bool diff_soln, bool head_veh_valid) -> uint8_t`: packs bits 0..5 and forces bit 7 (`0x80`) = `0`.
   - `seal_file_header(FileHeaderV2&)`, `seal_telemetry_record(TelemetryRecordV2&)` (clears bit 7), `seal_diag_record(DiagRecordV2&)` (sets bit 7).
   - `verify_block_crc(const uint8_t block[32]) -> bool` (LE decode bytes 30..31 vs `crc16_ccitt_false(block, 30)`).
   - `is_diag_block(const uint8_t block[32]) -> bool` (`(block[28] & kRecordTypeDiagMask) != 0`).
5. **`include/hal/hal_interfaces.h`**:
   - Zero-heap pure C++17 abstract interfaces (`<cstdint>`, `<cstddef>` only):
     - `IUartBus`: `begin`, `read`, `write`, `available`, `flush`.
     - `IBlockStorage` + `IFileVisitor`: `begin`, `open_append`, `open_read`, `open_read_write`, `seek`, `write`, `read`, `truncate`, `sync`, `close`, `exists`, `rename`, `remove`, `file_size`, `list_dir` (`open_read_write`/`seek`/`truncate` included now so Phase 2 header patching & `.part` recovery need no HAL break).
     - `IClock`: `monotonic_ms`, `monotonic_us`, `wall_unix_ms`, `set_wall_unix_ms`.
     - `ITempSensor`: `begin`, `read_celsius(int8_t& out_c)` (documented Core 0 only, auto-range >75 °C to 125 °C).
     - `INvsStore`: `begin`, `get_u32`, `set_u32`, `get_blob`, `set_blob`, `commit`.
     - `INetworkClient`: Wi-Fi connect/disconnect/status/RSSI, pinned Root CA TLS POST (buffer & stream callback) with response status/body buffer; strictly no `setInsecure()`.
     - `IStatusLed`: `enum class LedState : uint8_t { OFF = 0, ACQUIRING, LOGGING, SYNCING, IDLE_SYNCED, FAULT }`, `begin`, `set_state`, `tick`.

---

### Step 2 — Frozen Contracts, Golden Vectors, Scripts, Tests & Docs (`@swe-qwen4` / `Code`)
All contract files MUST be written with Unix LF (`\n`) endings so SHA-256 hashes match across Windows (`amtis-firmware`) and Linux (`amtis-cloud`).

1. **`contracts/telemetry_v2_vectors.json`** (6 groups, computed deterministically via Python `struct`/`hmac`/`hashlib`, zero hand-estimated hex):
   - `crc16_ccitt_false`: empty (`0xFFFF`), `"123456789"` (`0x29B1`), 30×`0x00`, 30×`0xFF`.
   - `file_header_v2`: MAC `90:da:72:4a:e3:10` (`[0x90,0xDA,0x72,0x4A,0xE3,0x10]`), `fw_git_hash = 0xe578f4d6`, `magic = "AMTS"`, `schema_ver = 2`, `record_size = 32`, exact 32-byte `raw_hex` + `crc16_hex`.
   - `telemetry_record_v2` (4 vectors):
     1. Timisoara nominal 3D fix (`fixType=3`, `gnssFixOK=1`, `diffSoln=0`, `headVehValid=1` -> `fix_flags = 0x1D`).
     2. Negative altitude (`alt_mm < 0`, signed `int32_t` LE verification).
     3. Saturation & heading wrap (`hAcc`/`gSpeed`/`pDOP` overflow clamping to `65535`, negative `gSpeed -> 0`, negative / `>=360 deg` `headMot -> 0..35999`).
     4. Invalid / no-fix (`fix_flags = 0x00`, `sats = 0`).
   - `diag_record_v2` (2 vectors):
     1. Cold boot (`record_type = 0x80`, calibrated `housing_temp_c`, `reset_reason = 1` POWERON).
     2. Hot boot (`record_type = 0x81`, `housing_temp_c = -128` uncalibrated, high MCU temp >75 °C, e.g. `reset_reason = 9` BROWNOUT).
   - `hmac_sha256_vectors` (2 vectors):
     1. `POST /api/v1/telemetry/upload` with `X-Device-ID = 90:DA:72:4A:E3:10`, exact 7-line canonical string (no trailing `\n`), exact SHA-256 and HMAC-SHA256 hex.
     2. `POST /api/v1/devices/health` with `X-Device-ID = 90:DA:72:4A:E3:10`, Tier 1/3 JSON body, exact canonical string and HMAC-SHA256 hex.
   - `ubx_vectors`:
     1. 7-key `UBX-CFG-VALSET` (`Class 0x06, ID 0x8A`, `version=0x00`, `layers=0x03` RAM|BBR, `reserved=0x0000`, all 7 keys from `docs/hw_m10_valset_ref.md`, 44 B payload / 52 B total frame, Fletcher `CK_A`/`CK_B`).
     2. 92-byte `UBX-NAV-PVT` (`Class 0x01, ID 0x07`, 100 B frame, Fletcher `CK_A`/`CK_B`) whose decoded fields match the Timisoara nominal `telemetry_record_v2` vector.
2. **`contracts/api_ingestion_contract.md`**:
   - Canonical Device ID `90:DA:72:4A:E3:10` (`^[0-9A-F]{2}(:[0-9A-F]{2}){5}$`).
   - Auth headers: `X-Device-ID`, `X-Timestamp` (`±300 s`), `X-Nonce` (16 B hex, `600 s` replay window), `X-Content-SHA256`, `X-HMAC-Signature`.
   - Canonical string (LF-delimited, no trailing `\n`):
     `{METHOD}\n{PATH}\n{X-Device-ID}\n{X-Timestamp}\n{X-Nonce}\n{CONTENT_LENGTH}\n{X-Content-SHA256}`
   - `POST /api/v1/telemetry/upload`: `application/octet-stream`, 50 MB hard cap (`52428800` B), `X-Ride-Filename` regex `^RID_[0-9]+_[0-9]+\.bin$` (metadata only; server stores under UUID), `ACCEPTED` (`201`) / `DUPLICATE` (`200`) idempotency with `sha256` receipt for 2-phase delete.
   - `POST /api/v1/devices/health`: `application/json`, 16 KB hard cap (`16384` B), full Tier 1/3 JSON schema & status codes.
3. **`contracts/CONTRACT_SHA256.txt`**:
   - Generated programmatically in LF format for `contracts/telemetry_v2_vectors.json` and `contracts/api_ingestion_contract.md`.
4. **`scripts/verify_contracts.py`**:
   - Python 3 stdlib-only verifier checking: `CONTRACT_SHA256.txt` binary SHA-256 digests, LF cleanliness, independent recomputation of all 6 vector groups (`struct.pack`, CRC-16, saturating clamps, HMAC-SHA256, UBX Fletcher & VALSET key encoding), and `api_ingestion_contract.md` required anchors.
5. **`test/test_contracts/test_contracts.cpp`**:
   - Unity test suite (no external JSON lib; tiny test-local JSON parser reading `contracts/telemetry_v2_vectors.json` directly so C++ tests cannot drift from frozen vectors).
   - Verifies compile-time `sizeof`/`offsetof`/`ResetReason`/`board_pins` assertions, all CRC/header/telemetry/diag vectors, saturating clamp edge cases (`INT32_MIN`, `INT32_MAX`, `UINT32_MAX`, `-1`, `36000000`), corrupt-CRC rejection, discriminator bit-7 enforcement, and compile-time instantiation of mock implementations of all 7 HAL interfaces.
6. **Documentation Sync**:
   - Create **`docs/traceability_matrix.md`** mapping ERIS v6.0 requirements -> contracts -> code -> tests.
   - Update **`docs/CODEBASE_MAP.md`** (keep `< 150` lines) and **`docs/designs/design_draft.md`** to reflect the reconciled Phase 1 paths, `fix_flags` bit layout, Device ID, headers, and `RID_*` filename regex.

---

### Step 3 — Verification Loop (`@debug`)
Run isolated build & contract verification commands (clip output to last 60 lines):
1. `& "$env:USERPROFILE\.platformio\penv\Scripts\pio.exe" test -e native_test 2>&1 | Select-Object -Last 60`
   - Gate: 0 compiler warnings (`-Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow`), 100% Unity tests PASS.
   - Note: `esp32s3_*` firmware builds start in Phase 2 once `src/main.cpp` and concrete HAL drivers exist.
2. `python scripts/verify_contracts.py`
   - Gate: Exit code `0`, all 6 vector groups + `CONTRACT_SHA256.txt` + API anchors PASS.

---

### Step 4 — Elephant-Goldfish Gate 1 & Handoff (`@goldfish` + Orchestrator)
1. Spawn stateless read-only `@goldfish` (`shared_agent_board: false`), passing ONLY file paths (`docs/ERIS_v6.0.md`, `docs/hw_m10_valset_ref.md`, `docs/CODEBASE_MAP.md`, `docs/traceability_matrix.md`, all Phase 1 headers/sources/contracts/tests/scripts).
2. Fix any FAIL/WARN findings and re-run Step 3.
3. Update `.kilo/HANDOFF.md` (`<= 80` lines) summarizing Gate 1 verdict, frozen SHA-256 digests, and Phase 2 entry step, then STOP for fresh session reset.

---

## 3. Risks & Mitigations
- **Windows CRLF drift breaking `CONTRACT_SHA256.txt`**: Write all `contracts/*` with explicit `newline="\n"` in Python and assert no `\r\n` in `scripts/verify_contracts.py`.
- **`-Wconversion` / `-Waddress-of-packed-member` under `g++ 16.2.0`**: Never pass packed struct field references to functions; cast integer narrowings explicitly; inspect via `native_test`.
- **Single source of truth for vectors**: Generate hex/CRCs/HMACs/UBX frames via Python script (no manual math) and parse `contracts/telemetry_v2_vectors.json` directly inside `test/test_contracts/test_contracts.cpp`.
