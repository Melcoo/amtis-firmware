# AMTIS Firmware — Phase 3 Architecture & Implementation Plan (ESP32-S3 HAL, Static FreeRTOS Tasks & Bench CLI)

**Status:** Implementation-Ready Plan (Phase 3 Clearance `eaf0fb154dc135cdc82cf24b9071190dcfd148bf`)
**Scope:** Concrete ESP32-S3 HAL drivers (`include/hal/esp_*.h`, `src/hal/esp_*.cpp`), pinned Root CA (`include/certs/root_ca.h`), static dual-core FreeRTOS tasks (`src/tasks/*`, `src/main.cpp`), zero-heap USB CDC Bench CLI, local bench config template (`include/config_local.h.example`), and Gate 2 defense-in-depth closures.
**Out of Scope:** Modifying frozen `contracts/*`, flashing `COM5` (deferred to Phase 4 bench validation), BLE Android target (`esp32s3_ble_android`), any TFT/display code.

---

## 1. Critical Pre-Implementation Findings (Codebase & SDK Audit)

Inspecting Phase 2 sources and the local PlatformIO environment uncovered six critical engineering issues that this plan resolves up front:

1. **16 KB Stack Overflow Trap in `src/core/sync_protocol.cpp:728`:** `post_health_snapshot()` allocates `char body[kHealthJsonCap]` (`16,384 B`) on the stack, which would immediately overflow `Task_State_Mgr`'s 8 KB stack on ESP32-S3. `format_health_json()` produces < 350 B; reduce the stack buffer to `512 B` (retaining `kHealthJsonCap = 16384u` as the protocol cap constant) and shrink `upload_ride_file()`'s hash buffer (`line 631`) from `2048 B` to `1024 B` in a separate lexical scope before `resp[1024]`.
2. **`O_APPEND` Breaks Header Patching on Close (`src/core/ride_recorder.cpp:258`):** `RideRecorder::start_ride()` calls `open_append("RID_...bin.part")` (note: no leading `/`), then `close_ride()` calls `seek(0)` + `write(&header_, 32)` to patch `max_temp_c`. On POSIX/ESP-IDF VFS, `O_APPEND` (`"a"`) forces all writes to EOF regardless of `lseek(0)`. Both `LittleFsStorage` and `SdSpiStorage` MUST open with `O_RDWR | O_CREAT` + `lseek(fd, 0, SEEK_END)` and normalize relative paths to the VFS mount point (`/littlefs/` or `/sd/`).
3. **Zero-Heap Core 1 Storage Requires Raw POSIX VFS (`fd`), Not Arduino `fs::File`:** Arduino `fs::File` allocates a `VFSFileImpl` via `std::make_shared` (`new`) on every `open()`. Mounting with `LittleFS.begin(...)` / `SD.begin(...)` once at boot and performing all `IBlockStorage` I/O via POSIX VFS (`open`, `read`, `write`, `lseek`, `fsync`, `ftruncate`, `close`, `stat`, `rename`, `unlink`, `opendir`/`readdir`) guarantees zero heap churn on Core 1 AND real `fsync(fd)`.
4. **Dual-Core Race Prevention on `IBlockStorage` / `RideRecorder`:** `AmtisFsm` was tested single-threaded in Phase 2 (`on_telemetry()` calls `recorder_.append_telemetry()`). On ESP32-S3, Core 1 `Task_Storage` is the sole SPSC consumer and writer to `RideRecorder`, while Core 0 `Task_State_Mgr` owns FSM/Wi-Fi/TLS. Running both concurrently against the same stateful `IBlockStorage` would corrupt `fd_`. Section 3 defines a deterministic `StorageCmdQueue` + `PAUSED_FOR_SYNC` ownership handoff with an additive `external_recorder_pipeline` mode in `FsmConfig` (keeping all 64 Phase 2 tests intact).
5. **Host `native_test` Isolation (`platformio.ini:6`):** `[env:native_test]` sets `test_build_src = yes`. Add `build_src_filter = +<core/>` to `[env:native_test]` AND guard all ESP32 `.cpp` files (`src/hal/*.cpp`, `src/tasks/*.cpp`, `src/main.cpp`) with `#if defined(ESP_PLATFORM)` so host builds never pull Arduino/ESP-IDF headers.
6. **ESP32-S3 Framework Not Yet Cached Locally:** `<PIO_CORE>/packages/` currently contains only `contrib-piohome` and `tool-scons` (only `native` platform has been installed). **Task 0** MUST install/cache `espressif32` packages (`pio pkg install -e esp32s3_test_littlefs`) and inspect the actual installed headers under `<PIO_CORE>/packages/framework-arduinoespressif32/` before writing any HAL driver. All version-sensitive APIs (temp sensor, TWDT, RGB LED, mbedTLS SHA-256, `esp_mac.h`) are explicitly mapped for both ESP-IDF 4.4 (Arduino 2.x) and ESP-IDF 5.x (Arduino 3.x).

---

## 2. Static Memory Map, TWDT, NVS & Flash Fit Check

### 2.1 Static Internal SRAM Budget (ESP32-S3: 512 KB SRAM; ~320–350 KB App Headroom)

*Note: On ESP-IDF FreeRTOS, `StackType_t` is `uint8_t`, so `ulStackDepth` in `xTaskCreateStaticPinnedToCore()` is in **bytes**.*

| Component | Allocation | Core / Prio | Exact Static Size | Notes |
| :--- | :--- | :--- | :--- | :--- |
| `Task_GNSS_Rx` stack + TCB | Static | Core 1 / Prio 5 | 4,096 + ~352 B | UART1 -> `UbxParser` -> `SpscRingBuffer::try_push` (sole producer) |
| `Task_Storage` stack + TCB | Static | Core 1 / Prio 4 | 6,144 + ~352 B | SPSC consumer + `DiagMailbox` consumer -> `RideRecorder`; TWDT |
| `Task_State_Mgr` stack + TCB | Static | Core 0 / Prio 3 | 8,192 + ~352 B | FSM, Wi-Fi, SNTP, TLS upload, backoff, FAULT retry; TWDT |
| `Task_Diag_LED` stack + TCB | Static | Core 0 / Prio 2 | 4,096 + ~352 B | Temp sensor (Core 0 only), NVS/RTC crumbs, LED, 128 B USB CLI |
| `SpscRingBuffer` (`g_spsc_ring`) | Static, `alignas(64)` | Core 1 SPSC | 33,024 B | 1024 × 32 B (`32,768 B`) + 4 padded atomics (`256 B`) |
| `RideRecorder` (`g_recorder`) | Static, `alignas(64)` | Core 1 | ~4,288 B | 4,096 B cluster staging buffer + header/path/metrics |
| `DiagMailbox` (`xQueueCreateStatic`) | Static | Core 0 -> Core 1 | 128 + ~84 B | Depth 4 × `sizeof(DiagRecordV2)` (32 B) + `StaticQueue_t` |
| `StorageCmdQueue` (`xQueueCreateStatic`) | Static | Core 0 -> Core 1 | 64 + ~84 B | Depth 4 × `sizeof(StorageCmd)` (16 B) + `StaticQueue_t` |
| Static Sync Primitives | Static | Cross-core | ~256 B | `g_storage_mutex`, `g_storage_ack_sem`, `g_cfg_mutex` |
| `EspNetworkClient` buffers | Static member | Core 0 | ~2,560 B | `stream_buf_[2048]` + header/URL scratch (off task stack) |
| `UbxParser` + UART chunk + `BenchCli` + HALs | Static | Core 1 / Core 0 | ~1,088 B | 128 B UBX + 128 B UART buf + 128 B CLI line + `AmtisRuntimeConfig` + `NvsDiagState` + `mbedtls_sha256_context` |
| `g_rtc_breadcrumb` (`RTC_NOINIT_ATTR`) | RTC Slow RAM | Core 0 | 24 B | Survives WDT / panic / SW / brownout resets |
| **Total Static App SRAM** | — | — | **~64.8 KB** | Leaves **~255+ KB** free SRAM while riding (Wi-Fi OFF) and **~120–150+ KB** free during TLS 1.3 sync |
| UART1 RX Ring (`setRxBufferSize(2048)`) | Driver boot-once | Core 1 | 2,048 B | Allocated once in `setup()` before tasks start; zero runtime allocs |

### 2.2 Task Watchdog Timer (TWDT) Configuration

- **Timeout:** **15,000 ms (15 s)**, `trigger_panic = true` (coredump written to `coredump` partition, reset reason recorded as `TASK_WDT`, RTC breadcrumb preserved).
- **Subscribed Tasks:** `Task_Storage` (Core 1) and `Task_State_Mgr` (Core 0).
- **Feed Guarantees:**
  - `Task_Storage` feeds `esp_task_wdt_reset()` every iteration (20–50 ms while logging; every 500 ms while `PAUSED_FOR_SYNC` or `FAULT`).
  - `Task_State_Mgr` feeds `esp_task_wdt_reset()` every loop tick, inside Wi-Fi association wait (100 ms steps), SNTP wait (100 ms steps), every 2 KB chunk during TLS upload, and every 500 ms during 60 s `FAULT` recovery waits.
  - `WiFiClientSecure` socket timeout set to **10 s** (`< 15 s` TWDT timeout) so stalled TCP/TLS handshakes fail gracefully instead of triggering a false WDT panic.
- **IDF Compatibility:** On ESP-IDF 4.4 call `esp_task_wdt_init(15, true)` (tolerate `ESP_OK`); on ESP-IDF 5.x call `esp_task_wdt_reconfigure(&cfg)` (fallback to `esp_task_wdt_init(&cfg)` if `ESP_ERR_INVALID_STATE` not returned).

### 2.3 NVS Layout (`nvs` Partition: `0x9000`, `0x5000` = 20 KB = 5 Pages, 4 Usable = ~504 Entries)

| Namespace | Key (<=15 chars) | Type | Size | Semantics / Wear Policy |
| :--- | :--- | :--- | :--- | :--- |
| `amtis_diag` | `diag_state` | Blob | 104 B (`sizeof(NvsDiagState)`) | CRC32-protected lifetime counters; written on boot, sync completion, and at most once per 5 minutes |
| `amtis_cfg` | `wifi_ssid` | Blob (NUL-term) | <= 33 B | Home Wi-Fi SSID (written via `SET_WIFI`) |
| `amtis_cfg` | `wifi_psk` | Blob (NUL-term) | <= 65 B | Home Wi-Fi PSK (never echoed) |
| `amtis_cfg` | `srv_url` | Blob (NUL-term) | <= 128 B | `https://...` ingestion base URL (written via `SET_SERVER`) |
| `amtis_cfg` | `dev_psk` | Blob | 32 B | Per-device HMAC-SHA256 key (written via `SET_PSK`, never echoed) |
| `amtis_cfg` | `home_lat` | `u32` (bit-cast `i32`) | 4 B | Home latitude `deg * 1e7` |
| `amtis_cfg` | `home_lon` | `u32` (bit-cast `i32`) | 4 B | Home longitude `deg * 1e7` |
| `amtis_cfg` | `home_rad` | `u32` | 4 B | Geofence radius in meters (default `150`) |
| `amtis_cfg` | `led_gpio` | `u32` | 4 B | WS2812B GPIO override (default `PIN_STATUS_LED` = `48`) |

Total NVS footprint including ESP-IDF `nvs.net80211` PHY cal (`WiFi.persistent(false)` disables automatic credential writes): **~45 / 504 entries (< 9%)**.

### 2.4 `partitions_4mb.csv` Fit Check (4 MB = `0x400000`)

| Partition | Offset | Size | Capacity | Fit Assessment |
| :--- | :--- | :--- | :--- | :--- |
| Bootloader + Part Table | `0x0000` | `0x9000` | 36 KB | Standard ESP32-S3 |
| `nvs` | `0x9000` | `0x5000` | 20 KB | < 9% used; ample wear-leveling headroom |
| `otadata` | `0xE000` | `0x2000` | 8 KB | Standard OTA slot selector |
| `app0` (`ota_0`) | `0x10000` | `0x280000` | **2,560 KB** | Expected firmware binary ~1.0–1.25 MB (< 50% of slot) |
| `spiffs` (LittleFS) | `0x290000` | `0x160000` | **1,408 KB** | ~320 B/s @ 10 Hz -> ~60–65 min continuous Rev A logging before GC |
| `coredump` | `0x3F0000` | `0x10000` | 64 KB | Ends cleanly at `0x400000` (exact 4 MB, zero overlap) |

---

## 3. Dual-Core Concurrency & Ownership Protocol

```
Core 1 (Zero-Heap Real-Time)                         Core 0 (Control, Network, Thermal, CLI)
============================                         ======================================
[Task_GNSS_Rx | Prio 5 | 4KB]                        [Task_State_Mgr | Prio 3 | 8KB | TWDT]
  EspUartBus (Serial1, GPIO1/2, 2048B RX)              AmtisFsm (external_recorder_pipeline=true)
  -> UbxParser (VALSET RAM|BBR 0x03 + NAV-PVT)          <- reads LatestFixSnapshot (seqlock)
  -> SpscRingBuffer::try_push() [SOLE PRODUCER]         -> sends StorageCmd via StorageCmdQueue
  -> updates LatestFixSnapshot (seqlock)                <- waits g_storage_ack_sem (PAUSED_FOR_SYNC)
                                                        -> Wi-Fi STA + SNTP (10s fallback) + TLS 1.3
[Task_Storage | Prio 4 | 6KB | TWDT]                    -> upload_ride_file() + run_storage_gc()
  <- SpscRingBuffer::try_pop() [SOLE CONSUMER]          -> post_health_snapshot()
  <- DiagMailbox::receive() (depth 4)                   -> Wi-Fi OFF + StorageCmd::RESUME_LOGGING
  <- StorageCmdQueue::receive()                         -> Backoff: 30s -> 60s -> 120s -> cap 300s
  -> RideRecorder (4KB stage, 5s fsync)                 -> FAULT: bounded 60s remount/re-init retry
  -> IBlockStorage (LittleFS or SD POSIX VFS)
                                                     [Task_Diag_LED | Prio 2 | 4KB]
                                                        -> EspTempSensor (Core 0 ONLY, auto-range)
                                                        -> DiagMailbox::send() (every 60s)
                                                        -> RTC breadcrumb + NVS amtis_diag (<=1/5m)
                                                        -> EspStatusLed::tick() (100ms)
                                                        -> Zero-heap 128B USB CDC Bench CLI
```

### Key Concurrency Invariants
- **`LatestFixSnapshot`:** Static struct protected by a lock-free even/odd `std::atomic<uint32_t> seq_` (seqlock) written only by `Task_GNSS_Rx`, read by `Task_State_Mgr` and CLI `STATUS` without ever touching `SpscRingBuffer`.
- **`StorageCmd` Handshake (`START_RIDE`, `CLOSE_AND_YIELD`, `RESUME_LOGGING`, `REMOUNT_STORAGE`):**
  - During `ACQUIRE_FIX`, `RIDING_LOG`, and `HOME_DWELL_WIFI_SCAN`, `Task_Storage` exclusively owns `RideRecorder` and `IBlockStorage` (Wi-Fi is OFF during `ACQUIRE_FIX`/`RIDING_LOG`; during `HOME_DWELL_WIFI_SCAN`, `.part` remains open so red-light stops never split rides).
  - Only after Home Wi-Fi associates does `Task_State_Mgr` send `CLOSE_AND_YIELD` and wait up to 5 s on `g_storage_ack_sem`. `Task_Storage` drains remaining ring/diag records, calls `recorder.close_ride(max_temp_c)`, and enters `PAUSED_FOR_SYNC` (feeding TWDT every 500 ms). `Task_State_Mgr` then has exclusive `IBlockStorage` ownership for `list_dir`, `upload_ride_file`, `run_storage_gc`, and `post_health_snapshot`.
  - If motion resumes (`speed_cms >= 140`) mid-sync, `SpscRingBuffer` buffers up to **102.4 seconds** of 10 Hz fixes while `Task_State_Mgr` tears down Wi-Fi and issues `RESUME_LOGGING`.
  - Bench CLI `LS` acquires `g_storage_mutex` (500 ms timeout) and calls `opendir`/`readdir`/`stat` without touching `IBlockStorage::fd_`.

---

## 4. Gate 2 Medium Defense-in-Depth Closures

1. **Hardware TRNG Only on ESP32-S3 (`esp_fill_random()`):**
   - `EspCryptoProvider::random_bytes()` (and `generate_nonce(uint8_t out[16])`) calls `esp_fill_random()` directly (`<esp_random.h>`).
   - In `src/core/sync_protocol.cpp`, gate `SoftwareCryptoProvider::fallback_random()` behind `#if defined(UNIT_TEST)`. When `!defined(UNIT_TEST)`, `SoftwareCryptoProvider::random_bytes()` fails closed (`return false`) if no hardware RNG callback is bound — deterministic fallback is never compiled into ESP32-S3 binaries.
2. **Bounded 60 s `FAULT` Recovery Retry & Exponential Wi-Fi Sync Backoff (`30s -> 60s -> 120s`, cap `300s`):**
   - Extend `FsmConfig` (additive defaults preserving all existing Phase 2 tests):
     - `uint32_t fault_retry_ms = 60000u;`
     - `uint32_t sync_backoff_init_ms = 30000u;`
     - `uint32_t sync_backoff_max_ms = 300000u;`
     - `bool enable_sync_backoff = false;` (default `false` for existing unit tests; `true` on ESP32-S3 and new backoff unit tests)
     - `bool external_recorder_pipeline = false;` (default `false`; `true` on ESP32-S3)
     - Optional callbacks (`void* cb_ctx`, `on_start_ride`, `on_close_and_yield`, `on_resume_logging`, `on_fault_recovery`, `on_sntp_sync`, `fill_live_metrics`).
   - In `AmtisFsm::tick()`:
     - **`FAULT` state:** after `fault_retry_ms` (60 s), invoke `on_fault_recovery()` (sends `REMOUNT_STORAGE` while feeding TWDT); if it returns `true`, re-enter `BOOT_RECOVERY -> ACQUIRE_FIX`, else arm next 60 s timer.
     - **`HOME_DWELL_WIFI_SCAN` / `SYNCING_CLOUD` backoff:** on Wi-Fi connect failure, upload error, or health POST error, disconnect Wi-Fi (`net_.disconnect()`), schedule next attempt at `now + backoff_ms_`, and double `backoff_ms_` (`30s -> 60s -> 120s -> 240s -> cap 300s`). Reset `backoff_ms_` to `sync_backoff_init_ms` (30 s) on sync success, fresh ride dwell, or `force_sync()`.
   - Add `AmtisFsm::request_force_sync()` for Bench CLI `FORCE_SYNC`.
3. **Strict `recover_orphaned_parts()` Length/Alignment Guard (`src/core/ride_recorder.cpp`):**
   - Explicitly enforce before any subtraction or truncation:
     - `const uint64_t valid_len = 32u + static_cast<uint64_t>(valid_records) * 32u;`
     - Verify `file_len >= 32u && valid_len >= 32u && ((valid_len - 32u) % 32u) == 0u && static_cast<uint64_t>(file_len) >= valid_len`; otherwise discard and increment `stats.discarded`.
     - Verify `plen > 5u && plen < sizeof(final_path)` before computing `plen - 5u`.
   - Add Unity regression tests in `test/test_ride_recorder/test_ride_recorder.cpp` covering 0 B, 1 B, 15 B, 31 B, 32 B (header-only), and mid-file CRC-corrupted `.bin.part` files.

---

## 5. Ordered Implementation Plan

### Step 0 — Anti-Hallucination SDK Grounding (Mandatory First Action in Code Mode)
- Run `pio pkg install -e esp32s3_test_littlefs` (or dry-run compile) so `<PIO_CORE>/packages/framework-arduinoespressif32/` is populated.
- Inspect the installed `package.json` and exact headers on disk:
  - `driver/temperature_sensor.h` vs `driver/temp_sensor.h`
  - `LittleFS.h` (`esp_littlefs` `ftruncate` support) and `SD.h` (`FSPI` / `SPI2_HOST`)
  - `WiFiClientSecure.h` (`setCACert`, `setTimeout`, `connect`, `write`, `read`)
  - `esp_task_wdt.h` (IDF 4.4 vs 5.x signature)
  - `mbedtls/md.h` & `mbedtls/sha256.h` (`MBEDTLS_VERSION_NUMBER`)
  - `esp32-hal-rgb-led.h` (`neopixelWrite` vs `rgbLedWrite`)
  - `esp_random.h`, `esp_system.h` / `esp_mac.h`, `nvs_flash.h`, `nvs.h`

### Step 1 — Core Defense-in-Depth & Stack-Safety Fixes (Host-Tested First)
- **`src/core/sync_protocol.cpp`:**
  - Reduce `post_health_snapshot()` stack buffer from `kHealthJsonCap` (16 KB) to `512 B` (`static_assert(512 <= kHealthJsonCap)`).
  - Reduce `upload_ride_file()` SHA-256 read buffer from `2048 B` to `1024 B`.
  - Gate `SoftwareCryptoProvider::fallback_random()` with `#if defined(UNIT_TEST)`; return `false` otherwise.
- **`src/core/ride_recorder.cpp`:**
  - Add explicit `file_len >= 32u && valid_len >= 32u && ((valid_len - 32u) % 32u) == 0u` and `plen > 5u` guards in `recover_orphaned_parts()`.
- **`include/core/amtis_fsm.h` & `src/core/amtis_fsm.cpp`:**
  - Add additive `FsmConfig` fields for `fault_retry_ms`, `sync_backoff_init_ms`, `sync_backoff_max_ms`, `enable_sync_backoff`, `external_recorder_pipeline`, and pipeline/metrics callbacks.
  - Implement bounded 60 s `FAULT` recovery retry, exponential Wi-Fi sync backoff (`30s -> 60s -> 120s`, cap `300s`), `request_force_sync()`, and live `HealthSnapshot` metrics hook.
- **`test/test_ride_recorder/` & `test/test_amtis_fsm/`:**
  - Add unit tests for `< 32 B` orphan files, 60 s `FAULT` recovery, exponential sync backoff (`30s -> 60s -> 120s -> 240s -> 300s` cap + reset), and `request_force_sync()`.
- **`platformio.ini` & `.gitignore`:**
  - Add `build_src_filter = +<core/>` to `[env:native_test]`.
  - Add `include/config_local.h` to `.gitignore`.
  - Optionally add `scripts/inject_git_hash.py` (graceful `0` fallback) to pass `-D AMTIS_FW_GIT_HASH=0x...u` to ESP32-S3 envs.

### Step 2 — Certificates & Local Bench Config Template
- **`include/certs/root_ca.h`:** Embed verified **Let's Encrypt ISRG Root X1** PEM certificate (`constexpr char kIsrgRootX1Pem[]`).
- **`include/config_local.h.example`:** Template with bench placeholders (`AMTIS_LOCAL_WIFI_SSID`, `AMTIS_LOCAL_WIFI_PSK`, `AMTIS_LOCAL_SERVER_URL`, `AMTIS_LOCAL_DEVICE_KEY_HEX`, `AMTIS_LOCAL_HOME_LAT_E7`, `AMTIS_LOCAL_HOME_LON_E7`, `AMTIS_LOCAL_HOME_RADIUS_M`) and comment noting NVS overrides compile-time defaults.

### Step 3 — Concrete ESP32-S3 HAL Drivers (`include/hal/esp_*.h`, `src/hal/esp_*.cpp`)
All `.cpp` files guarded with `#if defined(ESP_PLATFORM)` and compiled cleanly under `-Wall -Wextra -Werror`:
1. **`EspUartBus`** (`esp_uart_bus.{h,cpp}`): `Serial1.setRxBufferSize(2048)` before `Serial1.begin(115200, SERIAL_8N1, PIN_GNSS_RX, PIN_GNSS_TX)`; non-blocking `read()` clamped to `available()`.
2. **`LittleFsStorage`** (`esp_littlefs_storage.{h,cpp}`, `#ifdef AMTIS_STORAGE_LITTLEFS`): `LittleFS.begin(true, "/littlefs", 4, "spiffs")` + zero-heap POSIX VFS (`O_RDWR | O_CREAT` + `lseek(SEEK_END)`, `fsync`, `ftruncate` with verified fallback if `ENOSYS`, path normalization, `totalBytes`/`usedBytes`).
3. **`SdSpiStorage`** (`esp_sd_storage.{h,cpp}`, `#ifdef AMTIS_STORAGE_SD`): `SPIClass(FSPI)` on GPIO 4/5/6/7 @ 20 MHz + `SD.begin(PIN_SD_CS, spi_, SD_SPI_FREQ_HZ, "/sd", 4)` + zero-heap POSIX VFS + `remount()` support.
4. **`EspClock`** (`esp_clock.{h,cpp}`): `esp_timer_get_time()`, `gettimeofday()` (returns `0` when `< 1700000000` unsynced), `settimeofday()`, `vTaskDelay()`.
5. **`EspTempSensor`** (`esp_temp_sensor.{h,cpp}`): Core 0 check (`xPortGetCoreID() == 0`), 3-band hysteresis auto-ranging (`-10..80 C` -> `+20..100 C` at >=75 C -> `+50..125 C` at >=95 C, with 10 C down-hysteresis), IDF 4.4 / 5.x guarded.
6. **`EspNvsStore`** (`esp_nvs_store.{h,cpp}`): `nvs_flash_init` (erase-on-version/no-free-pages), `INvsStore` wrapper for `"amtis_diag"` and `"amtis_cfg"`, `RTC_NOINIT_ATTR RtcCrashBreadcrumb`, `esp_reset_reason()` -> `ResetReason` mapper, `esp_efuse_mac_get_default()`, typed config loader/saver (`AmtisRuntimeConfig`).
7. **`EspCryptoProvider`** (`esp_crypto_provider.{h,cpp}`): member `mbedtls_sha256_context` (zero heap), `mbedtls_md_hmac(MBEDTLS_MD_SHA256, ...)`, hardware TRNG `esp_fill_random()` in `random_bytes()` / `generate_nonce()`.
8. **`EspNetworkClient`** (`esp_network_client.{h,cpp}`): `WiFi.persistent(false); WiFi.mode(WIFI_OFF)` on boot; connect with TWDT-friendly 100 ms polling; SNTP UTC fallback (10 s timeout when wall clock unsynced); direct `WiFiClientSecure` TLS with `setCACert(root_ca_pem)` (**`setInsecure()` strictly banned**), `https://`-only check, exact `Content-Length` HTTP/1.1 framing (NEVER `Transfer-Encoding: chunked`), 2 KB member `stream_buf_` streaming upload with TWDT feed per chunk, 10 s socket timeout.
9. **`EspStatusLed`** (`esp_status_led.{h,cpp}`): RMT `rgbLedWrite`/`neopixelWrite` on configurable `pin_` (default `PIN_STATUS_LED` = 48), non-blocking state animations (`OFF`, `ACQUIRING`, `LOGGING`, `SYNCING`, `IDLE_SYNCED`, `FAULT`), plus `start_test_sequence()` for `TEST_LED`.

### Step 4 — Static FreeRTOS Tasks, Zero-Heap Bench CLI & `src/main.cpp`
- **`src/tasks/task_context.h`:** Centralized static `AmtisRuntime` owning all HALs, `SpscRingBuffer`, `RideRecorder`, `DiagnosticsEngine`, `AmtisFsm`, `LatestFixSnapshot`, static queues (`DiagMailbox`, `StorageCmdQueue`), static semaphores/mutexes, and atomic telemetry/control flags.
- **`src/tasks/task_gnss.cpp`:** `Task_GNSS_Rx` (Core 1, Prio 5, 4 KB static): initializes UART1, sends M10 `UBX-CFG-VALSET` (layers `0x03`, up to 3 retries), feeds `UbxParser`, pushes `TelemetryRecordV2` to `SpscRingBuffer`, updates `LatestFixSnapshot` & wall clock on valid UTC fix. Zero heap.
- **`src/tasks/task_storage.cpp`:** `Task_Storage` (Core 1, Prio 4, 6 KB static, TWDT): runs `recover_orphaned_parts()` + `run_storage_gc()` on boot, drains `DiagMailbox` (priority) then up to 64 records/cycle from `SpscRingBuffer`, handles `StorageCmdQueue` (`START_RIDE`, `CLOSE_AND_YIELD`, `RESUME_LOGGING`, `REMOUNT_STORAGE`), calls `poll_sync()` (5 s `fsync`), feeds TWDT. Zero heap.
- **`src/tasks/task_state.cpp`:** `Task_State_Mgr` (Core 0, Prio 3, 8 KB static, TWDT): waits for boot recovery, polls `LatestFixSnapshot`, ticks `AmtisFsm` (dwell, geofence, garage 30 s fallback, Wi-Fi connect + SNTP fallback + `CLOSE_AND_YIELD` + streaming upload + health POST + `RESUME_LOGGING`, `FORCE_SYNC`, 30s->300s backoff, 60 s `FAULT` remount retry), feeds TWDT.
- **`src/tasks/task_diag_led.cpp`:** `Task_Diag_LED` (Core 0, Prio 2, 4 KB static): samples `EspTempSensor` every 60 s (Core 0 only), builds & sends `DiagRecordV2` to `DiagMailbox`, updates `g_rtc_breadcrumb` every 10 s and NVS `amtis_diag` on milestones / <=1 per 5 min, ticks `EspStatusLed` every 100 ms, and runs the **zero-heap 128 B USB CDC Bench CLI**:
  - `STATUS`, `DIAG`, `LS`, `LED <gpio>` (validates safe GPIO, persists NVS), `TEST_LED`, `SET_WIFI <ssid> <psk>` (redacts PSK), `SET_SERVER <https-url>`, `SET_PSK <64-hex>` (validates 32 B, redacts key), `SET_HOME <lat> <lon> [rad_m]`, `FORCE_SYNC`.
- **`src/main.cpp`:** `setup()` initializes USB CDC `Serial`, NVS, MAC, reset reason, previous RTC breadcrumb, storage mount, `EspTempSensor` boot read, `DiagnosticsEngine::init_boot_thermal()`, TWDT (15 s), and creates all 4 static tasks via `xTaskCreateStaticPinnedToCore()`. `loop()` deletes itself (`vTaskDelete(nullptr)`) or sleeps `vTaskDelay(portMAX_DELAY)` so Arduino `loopTask` consumes zero CPU.

---

## 6. Validation & Exit Gate (Gate 3 — Build & Static Audits Only; NO `COM5` Flash)

1. **Native Tests (`native_test`):**
   - `pio test -e native_test 2>&1 | tail -n 60` -> all existing 64 + new defense-in-depth tests PASS, 0 `-Werror` warnings.
2. **Firmware Cross-Compiles (Both Storage Targets, `-Wall -Wextra -Werror`):**
   - `pio run -e esp32s3_test_littlefs 2>&1 | tail -n 60` -> 0 errors, 0 warnings; record RAM/Flash usage vs `partitions_4mb.csv`.
   - `pio run -e esp32s3_wifi_cloud 2>&1 | tail -n 60` -> 0 errors, 0 warnings; record RAM/Flash usage vs `partitions_4mb.csv`.
3. **Frozen Contract & Static Security/Real-Time Audits:**
   - `python scripts/verify_contracts.py` -> ALL PASS (9/9 groups), `git status` confirms `contracts/*` UNMODIFIED.
   - `cppcheck --enable=warning,style,performance,portability --error-exitcode=1 --std=c++17 -I include src/core` -> 0 warnings.
   - Grep audit:
     - `setInsecure` across `include/` & `src/` -> **0 matches**.
     - `Transfer-Encoding` / `chunked` in outbound request code -> **0 matches**.
     - `LovyanGFX|Adafruit_GFX|TFT_eSPI` -> **0 matches**.
     - `malloc|calloc|realloc|\bnew\b|std::vector|\bString\b` in `src/tasks/task_gnss.cpp`, `src/tasks/task_storage.cpp`, `src/hal/esp_uart_bus.cpp`, `src/hal/esp_littlefs_storage.cpp`, `src/hal/esp_sd_storage.cpp`, `src/core/` -> **0 matches**.
     - `fallback_random` gated strictly under `#if defined(UNIT_TEST)`.
4. **Update Docs & Gate 3 Review:**
   - Update `docs/CODEBASE_MAP.md` (<150 lines) with exact Phase 3 paths and `.kilo/HANDOFF.md` (<=80 lines).
   - Spawn fresh-context `@goldfish` + `@red-team` audits before Phase 4 `COM5` bench flashing.
