# CLAUDE.md — amtis-firmware

ESP32-S3 + u-blox M10050 motorcycle telemetry firmware using PlatformIO (`Arduino` / `ESP-IDF`), FreeRTOS dual-core tasks, and frozen v2.1 binary/HMAC contracts.

## 1. Frozen Contracts (Do NOT Modify)
- `contracts/telemetry_v2_vectors.json`
- `contracts/api_ingestion_contract.md`
- `contracts/CONTRACT_SHA256.txt`

Never edit these files independently. Keep them byte-identical with `amtis-cloud/contracts/` and verify integrity before any commit:
```bash
python scripts/verify_contracts.py
```
(Uses Python 3.10+ stdlib only.)

## 2. Build & Test Commands
If PlatformIO Core is stored in a custom directory, set `PLATFORMIO_CORE_DIR` in your environment.

- **Native unit tests:**
  ```bash
  pio test -e native_test
  # or:
  python scripts/pio_build.py native_test --test
  ```
- **Breadboard build (LittleFS on `spiffs` partition):**
  ```bash
  pio run -e esp32s3_test_littlefs
  ```
  > Virgin flash requires a one-time filesystem upload (`formatOnFail=false`):
  > `pio run -e esp32s3_test_littlefs -t uploadfs`
- **Production SD card build (MicroSD `SPI2_HOST`):**
  ```bash
  pio run -e esp32s3_wifi_cloud
  ```

## 3. Hardware & Pinout (`include/board_pins.h`)
- **MCU:** ESP32-S3 SuperMini (4 MB Flash + 2 MB PSRAM)
- **GNSS:** SEQURE M10-252 (u-blox M10050) on UART1:
  - `PIN_GNSS_RX = 1` (ESP RX ← M10 TX)
  - `PIN_GNSS_TX = 2` (ESP TX → M10 RX)
  - `GNSS_UART_BAUD = 115200` (auto-baud probing order: `115200 -> 38400 -> 9600`)
- **MicroSD SPI (Rev B, `SPI2_HOST` @ 20 MHz):**
  - `PIN_SD_SCK = 4`, `PIN_SD_MOSI = 5`, `PIN_SD_MISO = 6`, `PIN_SD_CS = 7`
- **Status LED (WS2812B):** `PIN_STATUS_LED` (`AMTIS_PIN_STATUS_LED`, defaults to `GPIO 48`)
- **USB CDC JTAG:** `GPIO 19 / 20` (virgin boards require `BOOT + RST` for initial ROM upload)
- **4 MB Flash Partitions (`partitions_4mb.csv`):** `nvs` (`0x9000`), `otadata` (`0xE000`), `app0` (`0x10000`), `spiffs` (`0x290000`), `coredump` (`0x3F0000`)

## 4. Architectural Invariants
- **Pure Core (`include/core/`, `src/core/`):** Must remain 100% hardware- and RTOS-independent with zero dynamic heap allocation.
- **No `mktime`/`localtime`:** Use pure integer `days_from_civil` date math to avoid libc timezone/DST bugs.
- **Zero-malloc Core 1 tasks:** `task_gnss` and `task_storage` must not perform dynamic heap allocation in their hot loops.
- **Strict TLS:** Never call `setInsecure()`. TLS pins Let's Encrypt `ISRG Root X1` (RSA-4096) and `ISRG Root X2` (ECDSA) via `amtis::kRootCaPem` in `include/certs/root_ca.h` (update only if targeting a non-Let's Encrypt CA).
- **Wi-Fi TX Power:** Configured to `WIFI_POWER_8_5dBm` for SuperMini ceramic antenna stability.

## 5. Provisioning & Bench CLI
Connect over USB CDC serial at `115200` baud (whitespace-delimited tokens via `strtok`):
- `STATUS`, `DIAG`, `LS`
- `TEST_LED`, `LED <gpio>`
- `SET_WIFI <ssid> <psk>`
- `SET_SERVER <https://...>`
- `SET_PSK <64hex>` *(requires reboot)*
- `SET_HOME <lat> <lon> [radius_m]` *(requires reboot)*
- `FORCE_SYNC`

Compile-time fallback (local development only, never commit): copy `include/config_local.h.example` to `include/config_local.h` (gitignored).

## 6. Expected Cloud API & Binary Format
- `POST /api/v1/telemetry/upload` (`application/octet-stream`, `X-Ride-Filename` matching `^RID_[0-9]+_[0-9]+\.bin$`) → `201 ACCEPTED` or `200 DUPLICATE`
- `POST /api/v1/devices/health` (`application/json`) → `200 OK`
- Single `Content-Length` (no chunked transfer encoding)
- 6 required auth headers: `X-Device-ID`, `X-Timestamp` (±300s skew), `X-Nonce` (32 hex chars, 600s replay guard), `X-Content-SHA256`, `X-HMAC-Signature` (over 7-line LF canonical string)
- Binary payload: 32-byte Little-Endian structs (`FileHeaderV2`, `TelemetryRecordV2`, `DiagRecordV2`) protected by CRC-16/CCITT-FALSE.
