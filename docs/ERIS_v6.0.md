# ERIS v6.0 — AMTIS Embedded & Cloud Architecture Specification

**Project:** AMTIS (Autonomous Motorcycle Telemetry & Ingestion System)  
**Target Vehicle:** Honda CB650R  
**Status:** Locked Phase 0 Baseline (TFT-Free)

---

## 1. System Overview & Two-Repo Architecture

AMTIS is a Store-and-Forward 10 Hz headless motorcycle GNSS logger with automatic Home Wi-Fi synchronization to an Oracle Cloud Ubuntu VM backend (`amtis-cloud`).

- **`amtis-firmware/`** (Git repo 1): ESP32-S3 SuperMini firmware developed via PlatformIO / C++17.
- **`amtis-cloud/`** (Git repo 2): FastAPI + PostgreSQL 16 + PostGIS 3.4 + NGINX TLS 1.3 + React/Vite/Leaflet/Chart.js SPA.
- **Frozen Contract Handoff:** `amtis-firmware` authors and freezes `contracts/telemetry_v2_vectors.json` and `contracts/api_ingestion_contract.md` (with `contracts/CONTRACT_SHA256.txt`) in Phase 1; before cloud development begins, those exact files are copied verbatim into `amtis-cloud/` and verified by SHA-256 in both repos' test suites.
- **TFT Display:** Explicitly removed from the design. Zero display libraries (`LovyanGFX`, `Adafruit_GFX`, `TFT_eSPI`) are permitted.

---

## 2. Probed Hardware Silicon Baseline (`COM5`)

Verified via non-destructive `esptool v5.7.0` probe on `COM5`:
- **MCU:** `ESP32-S3 (QFN56) (revision v0.2)` — Dual Core + LP Core, 240 MHz, 40 MHz crystal
- **Flash:** `4MB` Embedded Flash (`XMC`, Manufacturer `46`, Device `4016`, Quad 4 data lines in eFuse, `3.3V`)
- **PSRAM:** `2MB` Embedded PSRAM (`AP_3v3`, Quad QSPI -> `qio_qspi`)
- **USB Mode:** Native `USB-Serial/JTAG` (`COM5`)
- **Factory Base MAC:** `90:da:72:4a:e3:10`
- **GNSS Module:** SEQURE M10-252 (u-blox M10050, 115,200 baud / 10 Hz, MS621FE BBR cell, UBX-CFG-VALSET RAM|BBR `0x03`)
- **Pin Isolation:** All physical GPIO pins must be isolated inside `include/board_pins.h` per `docs/hw_m10_valset_ref.md`.

---

## 3. Storage HAL (`IBlockStorage`) & Build Targets

All ride persistence passes through an abstract `IBlockStorage` interface so logging, `.part` crash recovery, and sync logic are decoupled from the medium:

1. **Test Product Rev A (`[env:esp32s3_test_littlefs]`):** Internal 4 MB Flash `LittleFS` partition (`spiffs` subtype in `partitions_4mb.csv`) for bench and road prototyping without MicroSD hardware.
2. **Road Rev B (`[env:esp32s3_wifi_cloud]`):** High-Endurance MicroSD on `SPI2_HOST` (FSPI @ 20 MHz, `GPIO 4–7`, module powered from 5 V VBUS via its onboard 3.3 V LDO), 4 KB cluster-aligned writes, `fsync()` every 5 s.
3. **Alternative Variant (`esp32s3_ble_android`, Deferred):** Deferred until after Primary Cloud MVP; NimBLE LESC bonding + BLE 5.0 2M PHY + MTU 517 + offset-based resume.

---

## 4. Binary Protocol v2.1 (32-Byte Sector-Aligned, Little-Endian)

All structs are strictly 32 bytes (`static_assert(sizeof(...) == 32)`), packed little-endian, and protected by **CRC-16/CCITT-FALSE** (poly `0x1021`, init `0xFFFF`) computed over bytes `0..29` and stored in bytes `30..31`.

### 4.1 `FileHeaderV2` (`<4sBB6sIQIbbH`, 32 Bytes)
| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0..3` | 4 | `char[4]` | `magic` | `"AMTS"` |
| `4` | 1 | `uint8_t` | `schema_ver` | `2` |
| `5` | 1 | `uint8_t` | `record_size` | `32` |
| `6..11` | 6 | `uint8_t[6]` | `device_mac` | Factory Base MAC (`90:da:72:4a:e3:10`) |
| `12..15` | 4 | `uint32_t` | `boot_count` | Monotonic boot counter from NVS |
| `16..23` | 8 | `uint64_t` | `start_unix_ms` | Ride start UTC epoch (ms) |
| `24..27` | 4 | `uint32_t` | `fw_git_hash` | Truncated 32-bit firmware git hash |
| `28` | 1 | `int8_t` | `boot_temp_c` | Cold-boot MCU die temperature (°C) |
| `29` | 1 | `int8_t` | `max_temp_c` | Peak MCU temperature (°C, patched on close or `0` in `.part`) |
| `30..31` | 2 | `uint16_t` | `header_crc16` | CRC-16/CCITT-FALSE over bytes `0..29` |

### 4.2 `TelemetryRecordV2` (`<QiiiHHHHBBH`, 32 Bytes — 10 Hz GNSS)
| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0..7` | 8 | `uint64_t` | `unix_ms` | UTC epoch milliseconds |
| `8..11` | 4 | `int32_t` | `lat_e7` | Latitude (`deg * 1e7`) |
| `12..15` | 4 | `int32_t` | `lon_e7` | Longitude (`deg * 1e7`) |
| `16..19` | 4 | `int32_t` | `alt_mm` | Altitude MSL (mm) |
| `20..21` | 2 | `uint16_t` | `speed_cms` | Ground speed (`cm/s`, clamped `>=0` and saturated to `UINT16_MAX`) |
| `22..23` | 2 | `uint16_t` | `heading_cdeg` | Heading (`0..35999` cdeg, normalized & saturated) |
| `24..25` | 2 | `uint16_t` | `hacc_cm` | Horizontal accuracy (`mm / 10`, saturated to `UINT16_MAX`) |
| `26..27` | 2 | `uint16_t` | `pdop_c` | pDOP (`* 0.01`, saturated to `UINT16_MAX`) |
| `28` | 1 | `uint8_t` | `fix_flags` | **Bit 7 (`0x80`) = `0`** (Telemetry discriminator); lower bits: `fixType`, `gnssFixOK`, `diffSoln` |
| `29` | 1 | `uint8_t` | `sats` | Number of satellites (`numSV`) |
| `30..31` | 2 | `uint16_t` | `crc16` | CRC-16/CCITT-FALSE over bytes `0..29` |

### 4.3 `DiagRecordV2` (`<QbBHHHHHIb3sBBH`, 32 Bytes — 1-Minute Health)
| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0..7` | 8 | `uint64_t` | `unix_ms` | UTC epoch milliseconds |
| `8` | 1 | `int8_t` | `mcu_temp_c` | ESP32-S3 die temperature (°C, auto-ranged above 75 °C up to 125 °C) |
| `9` | 1 | `uint8_t` | `reset_reason` | `esp_reset_reason_t` code |
| `10..11` | 2 | `uint16_t` | `free_sram_kb` | Free internal SRAM (KB) |
| `12..13` | 2 | `uint16_t` | `rb_high_water` | SPSC ring buffer high-water mark (slots) |
| `14..15` | 2 | `uint16_t` | `storage_max_write_ms` | Max storage write latency in interval (ms) |
| `16..17` | 2 | `uint16_t` | `uart_rx_drops` | Cumulative UART / SPSC drop count |
| `18..19` | 2 | `uint16_t` | `storage_write_errors` | Cumulative storage write error count |
| `20..23` | 4 | `uint32_t` | `uptime_sec` | System uptime (seconds) |
| `24` | 1 | `int8_t` | `housing_temp_c` | Estimated housing temp (°C), or `-128` (`INT8_MIN`) if uncalibrated (hot restart) |
| `25..27` | 3 | `uint8_t[3]` | `reserved_debug` | Reserved debug bytes (zero-initialized) |
| `28` | 1 | `uint8_t` | `record_type` | **Bit 7 (`0x80`) = `1`** (Diag discriminator); **Bit 0 (`0x01`) = `hot_boot_flag`** |
| `29` | 1 | `uint8_t` | `reserved_flags` | Reserved flags (`0`) |
| `30..31` | 2 | `uint16_t` | `crc16` | CRC-16/CCITT-FALSE over bytes `0..29` |

---

## 5. Dual-Core FreeRTOS Architecture & Concurrency

- **Core 1 (Zero-Malloc Real-Time Pipeline):**
  - `Task_GNSS_Rx` (**Prio 5**): Reads UBX-NAV-PVT frames on UART1 (`115200` baud), validates Fletcher checksum, applies saturating clamps, and pushes `TelemetryRecordV2` as the **SOLE producer** into a statically allocated **32 KB Lock-Free SPSC ring buffer (1024 × 32 B slots)**.
  - `Task_Storage` (**Prio 4**): Sole consumer of the 32 KB SPSC ring buffer; also drains the separate statically allocated FreeRTOS **`DiagMailbox` queue (depth 4)** populated by Core 0. Performs 4 KB buffered appends, `fsync()` every 5 s, `.part` crash recovery on boot, and feeds the Task Watchdog Timer (TWDT).
- **Core 0 (Control, Thermal, Network & Diagnostics):**
  - `Task_State_Mgr` (**Prio 3**): Manages FSM (`BOOT_RECOVERY` -> `ACQUIRE_FIX` -> `RIDING_LOG` -> `HOME_SYNC`), geofence dwell hysteresis, garage zero-fix fallback, Root-CA-pinned TLS 1.3 client, SNTP fallback, and 2-Phase Sync.
  - `Task_Diag_LED` (**Prio 2**): Samples MCU die temperature on Core 0 only every 60 s (dynamically switching range above 75 °C up to 125 °C), updates `RTC_NOINIT_ATTR` & NVS `amtis_diag` breadcrumbs, posts `DiagRecordV2` to `DiagMailbox`, and drives the WS2812B status LED.

---

## 6. Finite State Machine (FSM) & Idle-Sync Rules

1. **Startup & Crash Recovery (`BOOT_RECOVERY`):** Scan for leftover `.part` files; validate trailing records via CRC-16/CCITT-FALSE, truncate any partial tail, and promote valid recordings to `.bin` for sync.
2. **Ride Logging (`RIDING_LOG`):** Wi-Fi stays OFF while riding. Telemetry writes into an active `.part` file.
3. **Sync Trigger & Anti-Split Hysteresis (`HOME_SYNC`):** Initiate a Home Wi-Fi scan when **EITHER**:
   - Within **150 m** home geofence **AND** speed `< 1.5 km/h` for **15 s** continuous dwell, **OR**
   - No GNSS fix for **30 s** after boot while unsynced files exist on storage (underground garage fallback).
4. **Atomic Ride Closure:** Close and rename `.part` -> `.bin` **only after** Home Wi-Fi SSID association succeeds (prevents premature ride splits at traffic lights near home).
5. **2-Phase Sync:** Upload `.bin` via TLS + HMAC; delete local `.bin` only after HTTP `200`/`201` server acknowledgment with matching SHA-256 receipt.

---

## 7. 3-Tier Persistent Debug & Health Telemetry

- **Tier 1 (NVS `amtis_diag` + `RTC_NOINIT_ATTR` Breadcrumb):** Persistent boot count, reset reason histogram (`poweron`, `brownout`, `task_wdt`, `int_wdt`, `panic`, `sw`), pre-crash FSM state/uptime/free SRAM, and lifetime ride/recovery/upload/HTTP/RSSI/temp/drop/storage error counters.
- **Tier 2 (Per-Ride 1-Minute `DiagRecordV2`):** Interleaved into the `.part`/`.bin` stream every 60 s via `DiagMailbox`.
- **Tier 3 (Sync-Time Health Endpoint):** `POST /api/v1/devices/health` — HMAC-signed JSON health snapshot posted on every Home Wi-Fi sync, even when 0 new rides are queued.

---

## 8. Security & Privacy Requirements

- **Device Secret Protection:** Provision Wi-Fi credentials, home geofence, and per-device HMAC key via encrypted NVS (Flash Encryption enabled for Road builds); connect tracker to an isolated Home IoT / Guest VLAN; store revocable per-device keys in PostgreSQL.
- **Transport & Request Integrity:** Never call `setInsecure()`. Pin the Root CA in firmware. Sign every ingestion/health request with per-device **HMAC-SHA256** over `(device_id || timestamp || nonce || content_length || sha256)`. Server enforces `±300 s` timestamp window and `600 s` `(device_id, nonce)` replay rejection cache/table.
- **Upload & Storage Hardening:** FastAPI streams binary uploads with a hard **50 MB** byte counter (matching NGINX `client_max_body_size 50m`) and stores raw files under server-generated **UUID** paths (ignoring untrusted `X-File-Name` for filesystem paths).
- **Dashboard & Photo Security:** All `/api/v1/*` routes (except HMAC-signed device ingestion/health) require owner session authentication (**Argon2id** + `HttpOnly`, `Secure`, `SameSite=Strict` cookie or OIDC). Optional home-zone privacy masking on exported GPX tracks. Gemini API key stored **Fernet-encrypted**. Max 5 ride photos (`CHECK display_order BETWEEN 1 AND 5`), validated by JPEG/PNG/WebP magic bytes, capped at 10 MB, and re-encoded via Pillow after bounded EXIF extraction (no SVGs).
- **Cloud Archive:** **OCI Object Storage** (20 GB Always Free, S3-compatible) as primary immutable archive; optional Google Drive backup via Fernet-encrypted User OAuth2 offline refresh token scoped strictly to `drive.file` (never GCP Service Account).

---

## 9. Cloud & Dashboard Requirements (`amtis-cloud`)

- **Backend & Database:** FastAPI + PostgreSQL 16 + PostGIS 3.4 (`LineStringZM` trajectories) behind NGINX TLS 1.3 on Oracle Cloud Ubuntu VM.
- **Frontend SPA:** React + Vite + Leaflet + Chart.js.
  - **Individual Ride View:** Route polyline, synchronized speed/altitude scrubbing, historical weather via Open-Meteo, optional Gemini 2–3 sentence ride summary, private YouTube video link, max-5 EXIF photos, and `HardwareDiagPanel`.
  - **Fleet Analytics:** `All-Time` / `YTD` / `MTD` / `30D` / `Custom` windows, virtual odometer, moving vs. idle time, heatmap, and chain/oil/tire maintenance gates.
  - **Device Health & Reset History:** Visualizes Tier 1/2/3 reset histograms, thermal curves, brownout/WDT breadcrumbs, and storage latency.
