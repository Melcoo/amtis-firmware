# AMTIS Firmware - Codebase Map

**Status:** Phase 2 core modules plus Phase 3 ESP32-S3 HAL and static FreeRTOS task wiring implemented. `native_test` passes 70/70; both ESP32-S3 firmware targets build clean with `-Werror`.
**Authoritative specs:** `docs/ERIS_v6.0.md`, `docs/hw_m10_valset_ref.md`, `.kilocoderules`.

## 1. Current Entry Points

| Path | Purpose |
| :--- | :--- |
| `test/test_contracts/test_contracts.cpp` | Frozen contract gate: CRC/header/telemetry/diag/HMAC/UBX vectors, layout, HAL mocks. |
| `test/test_spsc_ring_buffer/test_spsc_ring_buffer.cpp` | SPSC ring boundaries, wrap, high-water, two-thread stress. |
| `test/test_ubx_protocol/test_ubx_protocol.cpp` | UBX CFG-VALSET framing, NAV-PVT decode, resync, ACK/NAK, time conversion. |
| `test/test_ride_recorder/test_ride_recorder.cpp` | Ride recording, 5 s sync cadence, recovery/truncate, storage GC. |
| `test/test_diagnostics/test_diagnostics.cpp` | NVS diag state, breadcrumbs, thermal model, health JSON. |
| `test/test_amtis_fsm/test_amtis_fsm.cpp` | HMAC/canonical/upload/health contract plus FSM dwell, abort, garage sync. |
| `src/main.cpp` + `src/tasks/task_context.h` | Firmware entry point, static runtime, settings, TWDT setup, and static task creation. |
| `src/tasks/task_{gnss,storage,state,diag_led}.cpp` | ESP32-S3 Core 0/1 task bodies for GNSS ingest, storage/recorder, FSM/network, and diagnostics/CLI. |

## 2. Contracts & Persistence

| Path | Purpose | Key Symbols |
| :--- | :--- | :--- |
| `include/telemetry_types.h` | Packed 32-byte structs, offsets, bitmasks, `ResetReason`, `static_assert` guards. | `FileHeaderV2`, `TelemetryRecordV2`, `DiagRecordV2`, `kMagic`, `kSchemaVersion` |
| `include/crc16.h` + `src/core/crc16.cpp` | CRC-16/CCITT-FALSE (poly `0x1021`, init `0xFFFF`). | `crc16_ccitt_false()` |
| `include/telemetry_pack.h` + `src/core/telemetry_pack.cpp` | Saturating clamps, fix-flag packing, seal/verify/discriminator helpers. | `hacc_mm_to_cm_clamped()`, `gspeed_mms_to_cms_clamped()`, `headmot_e5_to_cdeg_normalized()`, `pdop_clamped()`, `pack_fix_flags()`, `seal_*()`, `verify_block_crc()` |
| `contracts/telemetry_v2_vectors.json` | Frozen golden vectors: CRC/header/telemetry/diag/clamps/HMAC/UBX. | - |
| `contracts/api_ingestion_contract.md` | Frozen upload/health endpoints, headers, canonical HMAC string. | - |
| `contracts/CONTRACT_SHA256.txt` | SHA-256 manifest for both contract files (LF, two-space format). | - |
| `scripts/generate_contracts.py` | Deterministic stdlib generator for vectors JSON + manifest. | - |
| `scripts/verify_contracts.py` | Independent cross-repo contract verifier (recomputes all groups). | - |
| `docs/traceability_matrix.md` | ERIS v6.0 requirement -> contract -> code -> test mapping. | - |

## 3. HAL

| Path | Purpose | Key Symbols |
| :--- | :--- | :--- |
| `include/hal/hal_interfaces.h` | Unified zero-heap HAL: 7 pure C++17 interfaces + `IFileVisitor`. | `IUartBus`, `IBlockStorage`, `IClock`, `ITempSensor`, `INvsStore`, `INetworkClient`, `IStatusLed` |
| `include/board_pins.h` | Sole location for GPIO macros (GNSS UART1, SD SPI2, LED). | - |

## 4. Core Runtime

| Path | Purpose | Key Symbols |
| :--- | :--- | :--- |
| `include/core/spsc_ring_buffer.h` | Header-only lock-free SPSC ring, 1024 x 32 B (32 KB static), drop/high-water accounting. | `SpscRingBuffer` |
| `include/core/ubx_protocol.h` + `src/core/ubx_protocol.cpp` | UBX framing/Fletcher, CFG-VALSET builder, NAV-PVT decode, byte-stream parser, UBX time conversion. | `UbxParser`, `build_m10_valset_frame()`, `decode_nav_pvt()`, `utc_from_ubx_nano()` |
| `include/core/ride_recorder.h` + `src/core/ride_recorder.cpp` | 4 KB staging buffer, header write/close patch, 5 s `sync()`, `.part` recovery, GC. | `RideRecorder`, `recover_orphaned_parts()`, `run_storage_gc()` |
| `include/core/diagnostics.h` + `src/core/diagnostics.cpp` | NVS diag state, RTC breadcrumb, thermal estimate, diag record builder, health JSON. | `DiagnosticsEngine`, `format_health_json()`, `crc32_ieee()` |
| `include/core/sync_protocol.h` + `src/core/sync_protocol.cpp` | HMAC-SHA256, canonical signing, nonce, upload ACK verification, ride promotion, health POST. | `SoftwareCryptoProvider`, `format_device_id()`, `is_valid_ride_filename()`, `build_canonical_string()`, `sign_request()`, `verify_upload_ack()`, `upload_ride_file()`, `post_health_snapshot()` |
| `include/core/amtis_fsm.h` + `src/core/amtis_fsm.cpp` | 7-state FSM, geofence/dwell hysteresis, garage no-fix sync, LED mapping. | `AmtisFsm`, `FsmState`, `fsm_to_led()`, `fsm_state_to_str()`, `haversine_distance_m()` |

## 5. Firmware Task Wiring

| Path | Purpose |
| :--- | :--- |
| `src/tasks/task_context.h` | Static `AmtisRuntime`, `RuntimeSettings`, critical-section `LatestFixSnapshot`, correlated `StorageCmd`, static queues/semaphores/mutexes. |
| `src/tasks/task_context.cpp` | Settings defaults/NVS load, FSM config, static RTOS allocation, storage command/ACK handshake. |
| `src/tasks/task_gnss.cpp` | Core 1 `Task_GNSS_Rx` (prio 5), UART1, UBX VALSET, sole SPSC producer, fix snapshot/wall clock. |
| `src/tasks/task_storage.cpp` | Core 1 `Task_Storage` (prio 4), boot recovery/GC, SPSC + diag drain, recorder, 5 s sync, TWDT. |
| `src/tasks/task_state.cpp` | Core 0 `Task_State_Mgr` (prio 3), FSM callbacks, SNTP fallback, Wi-Fi/TLS sync, metrics, TWDT. |
| `src/tasks/task_diag_led.cpp` | Core 0 `Task_Diag_LED` (prio 2), thermal sampling, diag mailbox, RTC/NVS crumbs, LED, zero-heap CLI. |
| `src/main.cpp` | `setup()` boot init, MAC/reset/diag load, 15 s TWDT, `xTaskCreateStaticPinnedToCore()` for all 4 tasks. |
| `include/hal/esp_*.h` + `src/hal/esp_*.cpp` | 9 ESP32-S3 HAL pairs: clock, UART, storage, temp, LED, NVS, breadcrumb, Wi-Fi, HTTP/crypto. |
| `include/certs/root_ca.h` | Pinned dual ISRG Root X1 + X2 bundle exposed as `kRootCaPem`. |

## 6. Tests (`native_test` host target)

| Path | Covers |
| :--- | :--- |
| `test/test_contracts/` | Implemented: `tiny_json.h` + `test_contracts.cpp` - frozen vectors, clamp edges, discriminator/seal bit7, HAL mocks, layout/pins/`ResetReason`. |
| `test/test_spsc_ring_buffer/` | Full/empty boundaries, wrap over 5000 ops, high-water, drop accounting, two-thread stress. |
| `test/test_ubx_protocol/` | CFG-VALSET contract match, NAV-PVT decode/fragmentation, resync, bad checksum, oversize drop, ACK/NAK, leap years. |
| `test/test_ride_recorder/` | Header flush, 5 s sync, close rename, write errors, partial-tail truncate, CRC corruption, mixed records, GC. |
| `test/test_diagnostics/` | NVS CRC/roundtrip/rollover, save failure, breadcrumb validation, thermal boundaries, diag vectors, health JSON. |
| `test/test_amtis_fsm/` | SHA/HMAC vectors, canonical rejection, nonce uniqueness, device ID/filename validation, ACK statuses, upload promotion/rejection, health headers/signature, FSM mapping, red-light dwell, movement abort, garage sync. |
| `test/mocks/` | Zero-heap test doubles for all 7 HAL interfaces plus crypto provider. |

## 7. Build Matrix (`platformio.ini`)

| Environment | Storage | Notes |
| :--- | :--- | :--- |
| `native_test` | host mocks | Default; Unity; no Arduino deps; strict warnings. |
| `esp32s3_test_littlefs` | LittleFS `spiffs` | Bench Rev A; COM5; `AMTIS_STORAGE_LITTLEFS=1`. |
| `esp32s3_wifi_cloud` | MicroSD `SPI2_HOST` | Road Rev B; `AMTIS_STORAGE_SD=1`. |
| `esp32s3_ble_android` | - | Deferred; no files until cloud MVP ships. |

## 8. Task & Memory Budget (Static)

| Task | Core | Prio | Stack |
| :--- | :--- | :--- | :--- |
| `Task_GNSS_Rx` | 1 | 5 | 4 KB |
| `Task_Storage` | 1 | 4 | 6 KB |
| `Task_State_Mgr` | 0 | 3 | 8 KB |
| `Task_Diag_LED` | 0 | 2 | 4 KB |

Static: 32 KB SPSC ring, 4 KB recorder staging, 4-deep diag queue, task stacks/TCBs. No `new`/`malloc`/`String`/STL containers in Core 1 paths.

## 9. External Dependency Policy

- Custom UBX parser; no GPS convenience library in the hot path.
- Wi-Fi/TLS/SNTP, LittleFS, SD, and mbedTLS from the ESP32 Arduino core already pinned by PlatformIO.
- Any new library must be inspected in `.pio/libdeps/` and documented here before use.
- Zero display libraries.