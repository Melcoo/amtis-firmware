# AMTIS Phase 4 + Phase C4B — HIL Bench & Live Cloud Cutover Report (Rev A)

**Date:** 2026-12-07  
**Hardware Under Test:** ESP32-S3 SuperMini (`ESP32-S3FH4R2`, 4 MB Flash + 2 MB PSRAM, `COM5`, MAC `90:DA:72:4A:E3:10`) + SEQURE M10-252 (u-blox M10050, 4-wire breadboard, no MicroSD, no TFT)  
**Firmware Target:** `[env:esp32s3_test_littlefs]` (`amtis-firmware` `main` @ `1c93e79`)  
**Cloud Target:** `https://amtis.example.com` (`amtis-cloud` `main` @ `766aefa`, ARM64 VM)

---

## 1. Real-World Hardware Catches Fixed During Phase 4 Bring-Up
1. **4 MB Flash Image Header (`4e79287`):** `board = esp32-s3-devkitc-1` defaulted `board_upload.flash_size` to `8MB`, causing `spi_flash: Detected size(4096k) smaller than the size in the binary image header(8192k)` on first boot. Added `board_upload.flash_size = 4MB` and `board_upload.maximum_size = 4194304` to both ESP32-S3 envs in `platformio.ini`.
2. **ESP32-S3 SuperMini Ceramic Antenna TX Power (`2532f11`):** Default 20 dBm TX power prevented 2.4 GHz WPA2 association on the compact SuperMini ceramic antenna. Setting `WiFi.setTxPower(WIFI_POWER_8_5dBm)` in `EspWifi::begin()` and `EspWifi::connect()` resolved association immediately (`WIFI ok rssi=-77` / `-70` dBm).
3. **M10050 Auto-Baud Fallback (`1c93e79`):** Added `115200 -> 38400 -> 9600 -> 115200` fallback probing in `src/tasks/task_gnss.cpp` plus boot `GNSS cfg ACK` / `no-ACK` diagnostics. After fixing swapped TX/RX breadboard jumpers (`Green -> GPIO 1`, `Blue -> GPIO 2`), the M10-252 immediately returned the exact 10-byte `UBX-ACK-ACK` at `115200` baud (`GNSS cfg ACK (from 115200 baud, rx=10)`).

---

## 2. Desk HIL Verification (Step 4.3 — PASS)
- **Active USB CDC Port:** `COM5` (`USB VID:PID=303A:1001 SER=90:DA:72:4A:E3:10`), zero reset loops.
- **Confirmed Onboard RGB LED Pin:** `PIN_STATUS_LED = GPIO 48` (blinking blue `ACQUIRE_FIX`, blinking yellow `HOME_DWELL_WIFI_SCAN`, pulsing green `RIDING_LOG`, solid green `IDLE_SYNCED`).
- **Storage Backend:** `LittleFsStorage` mounted `/littlefs` on `spiffs` partition (`0x290000`, `1,441,792 B`) cleanly with `st_err=0`.
- **NVS Secret Hygiene:** `SET_SERVER`, `SET_PSK`, `SET_WIFI`, and `SET_HOME` persisted to NVS with masked output (`*** saved`) and zero secret echo over Serial.
- **Live Indoors Sync (`FORCE_SYNC` with Zero GNSS Fix):**
  - Wi-Fi 2.4 GHz WPA2 associated (`rssi = -77 dBm`).
  - SNTP UTC fallback synced wall clock indoors.
  - Dual-Root Let's Encrypt TLS 1.3 (`ISRG Root X1 + X2`, zero `setInsecure()`) + HMAC-SHA256 `POST /api/v1/devices/health` returned **`HTTP 200 OK`**, transitioning FSM to `IDLE_SYNCED`.

---

## 3. Outdoor Capture, Abrupt Power-Pull Recovery & Auto-Sync (Step 4.4 — PASS)
- Powered via USB power bank outdoors; M10-252 achieved 3D lock (`PPS` 1 Hz) and firmware transitioned to `RIDING_LOG` (pulsing green).
- Executed abrupt USB power-pull mid-`RIDING_LOG` and returned indoors within Home Wi-Fi range.
- Upon re-powering on PC USB, boot recovery cleanly promoted orphaned `.part` files to `.bin` and the **30-second garage zero-fix auto-sync** automatically uploaded both rides over TLS 1.3 + HMAC-SHA256 (`HTTP 201 Created` × 2), posted updated health (`HTTP 200 OK`, `rssi = -70 dBm`, `last_reset_reason = poweron`), renamed both files to `.synced` on LittleFS, and entered `IDLE_SYNCED`.

### Captured Real Ride Metrics (Sanitized — No Coordinates)
| File | Size | GNSS Points (10 Hz) | Distance | Moving / Idle | Avg / Max Speed | Interleaved `DiagRecordV2` | Peak Ring | Max Write | UART Drops / FS Errs |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | ---: | --- |
| `RID_10_1796642618500.bin` | 146,496 B | 4,569 | 0.73 km | 151s / 303s | 17.3 / 37.3 km/h | 8 blocks (`22–38°C`, `2216 KB` min SRAM) | `1 / 1024` | 70 ms | `0 / 0` |
| `RID_11_1796643226600.bin` | 88,576 B | 2,763 | 1.42 km | 194s / 80s | 26.3 / 50.4 km/h | 4 blocks (`16–19°C`, `2277 KB` min SRAM) | `1 / 1024` | 81 ms | `0 / 0` |

---

## 4. Live Cloud Verification (`https://amtis.example.com`, Step 4.5 — PASS)
- **Console / CSP / Network:** `0` console errors, `0` CSP violations, `0` failed HTTP requests across `/`, `/rides/:id`, and `/devices`.
- **Dashboard (`/`):** Virtual Odometer updated to `2.1 km` (`2 rides logged`), Peak Speed `50.4 km/h`, Global Trajectory Heatmap rendered both real routes on light OpenStreetMap (`8/8` tiles HTTP 200).
- **Ride Detail (`/rides/2a56865e-5e79-4725-8522-9f3290e904f1`):** Real GPS polyline snapped accurately to roads on light OpenStreetMap; Speed & Elevation Chart.js profiles rendered cleanly; `HardwareDiagPanel` rendered all real `DiagRecordV2` metrics and thermal chart; GPX export returned HTTP `200` (`application/gpx+xml`, `45,232 B`).
- **Devices (`/devices`):** Confirmed `90:DA:72:4A:E3:10` active, Reset Reason Histogram, and Garage Wi-Fi RSSI trend (`-77` → `-70 dBm`).
- **Responsive Mobile (`390x844`):** Verified zero horizontal overflow on Ride Detail.

## 5. Minor Non-Blocking Polish Follow-Ups Noted for Rev B
1. Cloud `/devices` card displays `null B / null B` and empty `Boot #` when optional health JSON fields are omitted by firmware's compact `post_health()` payload — align optional fields in a Rev B patch.
2. `Home Privacy Masking` lat/lon in Cloud `/settings` was not yet populated (only firmware `SET_HOME` was set), so `include_home=false` and `include_home=true` returned identical GPX bytes until the owner enters home lat/lon in `/settings`.
3. `RideRouteMap` currently uses light OpenStreetMap without the OpenTopoMap switcher (switcher is on Dashboard `HeatmapMap`); can add switcher to `RideRouteMap` in Rev B if desired.
