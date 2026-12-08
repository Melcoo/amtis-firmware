# AMTIS Firmware — Phase 1 Design Draft (ERIS v6.0)

**Status:** Draft for approval. Baseline: `docs/ERIS_v6.0.md`, `docs/hw_m10_valset_ref.md`.
**Codebase map:** `docs/CODEBASE_MAP.md` (all paths below must exist there before implementation).

---

## 1. Scope and Phase Gates

This repository is the ESP32-S3 headless logger only. No display code, no cloud code.

| Phase | Deliverable | Gate |
| :--- | :--- | :--- |
| 1 — Architecture | This draft, `docs/CODEBASE_MAP.md`, frozen `contracts/*` | Contract SHA-256 verified in both repos; review approved |
| 2 — Core | Records/CRC, SPSC ring, UBX parser, HAL, recorder, recovery | `pio test -e native_test` green; LittleFS bench soak passes |
| 3 — Behavior | FSM, Wi-Fi, TLS/HMAC upload, diagnostics, LED | End-to-end bench sync + power-cut drill |
| 4 — Road | SD Rev B, thermal/brownout soak, deployment hardening | 8 h road soak; zero WDT resets; recovery drill |

Phase 1 exits only when `contracts/telemetry_v2_vectors.json`, `contracts/api_ingestion_contract.md`, and `contracts/CONTRACT_SHA256.txt` are frozen and copied verbatim to `amtis-cloud`.

---

## 2. Runtime Architecture

### 2.1 Core allocation

| Task | Path | Core | Prio | Stack | Role |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `Task_GNSS_Rx` | `src/tasks_gnss.cpp` | 1 | 5 | 4 KB | UART1 -> parser -> SPSC producer |
| `Task_Storage` | `src/tasks_storage.cpp` | 1 | 4 | 6 KB | SPSC consumer + DiagMailbox -> recorder; TWDT |
| `Task_State_Mgr` | `src/tasks_state.cpp` | 0 | 3 | 8 KB | FSM, Wi-Fi, TLS, sync, SNTP |
| `Task_Diag_LED` | `src/tasks_diag.cpp` | 0 | 2 | 4 KB | Thermal, diag record, breadcrumbs, LED |

All tasks use `xTaskCreateStaticPinnedToCore` via `include/core/static_task.h`. `setup()` in `src/main.cpp` validates provisioning, runs recovery, creates static primitives, starts tasks, then `loop()` only delays. No task is created dynamically after boot.

### 2.2 Memory budget

- SPSC ring: 1024 slots × 32 B = 32 KB static, cache-line aligned (`include/core/spsc_ring.h`).
- Recorder staging: 4096 B static, 4 KB cluster aligned (`include/storage/recorder.h`).
- Diag queue: 4 × 32 B static (`include/core/diag_mailbox.h`).
- Task stacks/TCBs: static arrays.
- No `new`, `malloc`, `std::vector`, or Arduino `String` in `Task_GNSS_Rx` or `Task_Storage`. Networking (Core 0) may use ESP-IDF/Arduino heap, but upload buffers are bounded and freed before returning to `RIDING_LOG`.

### 2.3 Backpressure

If the ring is full, the producer drops the newest telemetry record and increments `uart_rx_drops`; it never blocks Core 1. If the diag queue is full, the producer drops the diag record and increments a lifetime counter. Storage latency is measured per flush; a full ring is a diagnostic event, not a crash.

---

## 3. Binary Contract v2.1

### 3.1 Records

Defined only in `include/telemetry_types.h`:

- `FileHeaderV2` `<4sBB6sIQIbbH>` = 32 B.
- `TelemetryRecordV2` `<QiiiHHHHBBH>` = 32 B.
- `DiagRecordV2` `<QbBHHHHHIb3sBBH>` = 32 B.

Rules:

- `#pragma pack(1)` (or `__attribute__((packed))`) plus `static_assert(sizeof(T) == 32)`.
- `static_assert(offsetof(...))` for every field boundary listed in ERIS §4.
- Little-endian only. Native tests assert host is little-endian.
- CRC-16/CCITT-FALSE over bytes `0..29`, stored LE in bytes `30..31`.
- Telemetry discriminator: byte `28` bit 7 = `0`; diag: byte `28` bit 7 = `1`.
- File magic `"AMTS"`, `schema_ver = 2`, `record_size = 32`.
- Header `max_temp_c` is patched at atomic close; `.part` keeps `0`.

### 3.2 Saturating conversions (no modulo wrap)

| Input | Transform | Clamp |
| :--- | :--- | :--- |
| `hAcc` mm | `/10` | `[0, UINT16_MAX]` |
| `pDOP` ×0.01 | store raw | `[0, UINT16_MAX]` |
| `gSpeed` mm/s | `max(0)` then `/10` | `[0, UINT16_MAX]` |
| `headMot` deg×1e5 | normalize to `[0, 360)` | `[0, 35999]` cdeg |

Conversion helpers live in `include/telemetry_pack.h` + `src/core/telemetry_pack.cpp` and are unit-tested with negative, overflow, and boundary inputs.

### 3.3 File format

A ride file is: one `FileHeaderV2`, then a stream of 32 B records (telemetry interleaved with one diag per 60 s). A truncated tail that fails size/CRC checks is discarded during recovery. No file-level footer in v2.1.

### 3.4 Frozen vectors

`contracts/telemetry_v2_vectors.json` will contain, per case: `name`, `kind` (`header|telemetry|diag`), field values, expected hex bytes, expected CRC, and expected decoded values. Mandatory cases: nominal telemetry, negative altitude, speed clamp, heading wrap (`359.99999`), hAcc saturation, no-fix record, diag hot boot, header `.part`, corrupt CRC. The contract test in `test/test_contracts/` verifies both the vectors and `CONTRACT_SHA256.txt` (via `scripts/verify_contracts.py`).

---

## 4. GNSS Ingestion

`include/gnss/ubx_parser.h` is a byte-oriented state machine with a fixed 92-byte NAV-PVT buffer: sync (`0xB5 0x62`), class, id, length, payload, Fletcher CK_A/CK_B. It accepts arbitrary UART fragmentation and rejects malformed/oversized frames without allocation.

- UART1: 115200, RX `GPIO 1`, TX `GPIO 2`, per `include/board_pins.h`.
- `src/gnss/gnss_reader.cpp` sends the `UBX-CFG-VALSET` table from `docs/hw_m10_valset_ref.md` at boot with layers `0x03` (RAM|BBR). Never set the Flash bit, never use legacy `CFG-PRT/RATE/NAV5/MSG`.
- Only NAV-PVT is requested. NMEA output is disabled.
- A record is emitted only when `validDate && validTime` and `fixType >= 2`; otherwise the fix-drop counter increments. This guarantees a real UTC epoch in `unix_ms`.
- `iTOW` is not used as UTC; date/time plus `nano` produce Unix ms via `include/core/time_utils.h`.
- `fix_flags`: bits 0..2 = `gnssFixOK` (0x01) / `diffSoln` (0x02) / `headVehValid` (0x04); bits 3..5 = `fixType` (`(fixType << 3) & 0x38`); bit 7 forced `0`. Timisoara nominal 3D example: `0x1D`.
- Satellite count is `numSV` clamp to `uint8_t`.

SNTP is used only while Wi-Fi is associated; GNSS time remains authoritative for logged records.

---

## 5. Storage HAL, Recording, Recovery

### 5.1 HAL

The single unified `include/hal/hal_interfaces.h` exposes no-throw, allocation-free interfaces (`IUartBus`, `IBlockStorage` + `IFileVisitor`, `IClock`, `ITempSensor`, `INvsStore`, `INetworkClient`, `IStatusLed`). `IBlockStorage`:

```
bool begin();
bool open_append(const char* path);
bool open_read(const char* path);
bool open_read_write(const char* path);
bool seek(uint32_t offset);
size_t write(const uint8_t* data, size_t len);
size_t read(uint8_t* dst, size_t len);
bool truncate(uint32_t size);
bool sync();
void close();
bool exists(const char* path);
bool rename(const char* from, const char* to);
bool remove(const char* path);
size_t file_size(const char* path);
bool list_dir(const char* dir, IFileVisitor& visitor);
```

Implementations: `include/hal/storage_littlefs.h` (Rev A) and `include/hal/storage_sd.h` (Rev B, `SPI2_HOST`, 20 MHz, `GPIO 4–7`). Both are selected at compile time by `AMTIS_STORAGE_LITTLEFS` / `AMTIS_STORAGE_SD`; exactly one must be defined.

### 5.2 Recorder

`include/storage/recorder.h` owns the 4 KB staging buffer:

1. Write `FileHeaderV2` immediately on open.
2. Append 32 B records into staging; flush at 4 KB or when the 5 s sync timer fires.
3. `sync()` every 5 s while riding and before close.
4. On atomic close: flush, patch `max_temp_c`, `sync()`, close, rename `.part` -> `.bin`.
5. Record write latency with `esp_timer`; expose maxima for the diag record.

Drain order per cycle: diag mailbox first (low rate), then telemetry until empty or a 64-record batch cap. Records carry UTC timestamps, so consumers may reorder by time.

### 5.3 Recovery (`BOOT_RECOVERY`)

`include/storage/recovery.h`:

1. Enumerate `rides/*.part`.
2. Read 32 B header; require magic, `schema_ver == 2`, `record_size == 32`, valid header CRC.
3. Walk 32 B records; validate discriminator and CRC. Stop at first invalid/partial record.
4. If at least one valid record exists, truncate to the last valid boundary, patch `max_temp_c` from RTC/NVS if available, `sync()`, and rename to `.bin`.
5. If zero valid records, delete the file and increment the recovery-failure counter.
6. Never modify `.bin` files here; they are upload candidates.

The recovery routine is fully unit-tested with a mock HAL (`test/test_recovery/`).

---

## 6. State Machine and Sync

`include/state/state_machine.h` states: `BOOT_RECOVERY`, `ACQUIRE_FIX`, `RIDING_LOG`, `HOME_SYNC`.

### 6.1 Transitions

- `BOOT_RECOVERY -> ACQUIRE_FIX` when recovery completes.
- `ACQUIRE_FIX -> RIDING_LOG` on the first valid 3D fix (`fixType == 3`, `gnssFixOK`); open `RID_<boot>_<unixms>.part`.
- `ACQUIRE_FIX -> HOME_SYNC` when no fix for 30 s after boot and unsynced `.bin`/`.part` files exist (garage fallback).
- `RIDING_LOG -> HOME_SYNC` when within 150 m of home **and** speed `< 1.5 km/h` continuously for 15 s.
- `HOME_SYNC -> RIDING_LOG` if the association attempt fails and motion resumes; logging continues into the same `.part`.
- `HOME_SYNC -> ACQUIRE_FIX` after a successful close + upload cycle, or when the bike leaves the geofence after sync. A new ride file starts on the next valid fix.

Atomic closure rule: do **not** close/rename `.part` until Wi-Fi association succeeds. This prevents ride splits at nearby traffic lights. If association fails, the file stays open and logging continues.

### 6.2 Sync sequence

1. Wi-Fi scan/associate to a provisioned SSID (`include/net/wifi_manager.h`), bounded timeout with backoff.
2. SNTP best-effort sync.
3. On association: recorder atomic close (`.part` -> `.bin`).
4. For each `.bin`, oldest first: compute SHA-256, then upload with HMAC headers (`include/net/http_uploader.h`).
5. Accept only HTTP `200`/`201` with a matching SHA-256 receipt; then delete the local `.bin`.
6. POST the Tier 3 health snapshot even when no rides are queued.
7. On any failure: retain the `.bin`, increment counters, back off, return to `ACQUIRE_FIX`/idle; retry on the next trigger.

Uploads stream from storage through a bounded buffer; the file is read twice (hash pass, upload pass) to avoid holding it in RAM. The state task feeds the TWDT inside the upload loop.

### 6.3 Geofence inputs

Home latitude/longitude/radius are provisioned in NVS (`include/net/provisioning.h`). If unprovisioned, geofence sync is disabled; only the no-fix garage fallback may run. Distance uses `include/core/geo.h` (haversine, double or fixed-point per native test accuracy).

---

## 7. Security

- **Provisioning:** Wi-Fi SSID/PSK, home coordinates, and a 32 B per-device HMAC key live in NVS. Road builds enable ESP32 flash encryption; secrets are never compiled in or logged.
- **Device ID:** factory base MAC as raw 6 bytes `90 DA 72 4A E3 10` (header bytes `6..11`); canonical API/HMAC form is uppercase colon-separated `90:DA:72:4A:E3:10` (regex `^[0-9A-F]{2}(:[0-9A-F]{2}){5}$`).
- **TLS:** pinned Root CA from `include/certs/root_ca.h`; `setInsecure()` is forbidden. The default pin is the production CA used by `amtis-cloud`; the exact CA and hostname are frozen in `contracts/api_ingestion_contract.md`.
- **Canonical HMAC string (v1):** exactly 7 LF-separated lines, no trailing newline:
  `method + "\n" + path + "\n" + device_id + "\n" + timestamp + "\n" + nonce_hex + "\n" + str(content_length) + "\n" + sha256_hex`
  signed with HMAC-SHA256 (per-device 32-byte key), hex lowercase. Headers: `X-Device-ID`, `X-Timestamp`, `X-Nonce`, `X-Content-SHA256`, `X-HMAC-Signature`, `X-Ride-Filename` (ride-file uploads only).
- **Replay:** 16 B nonce from the hardware RNG, hex-encoded; server enforces ±300 s and a 600 s nonce cache.
- **Upload limits:** 50 MB (`52428800` B) hard cap per ride upload, `16384` B per in-request batch, raw octet-stream, server-generated UUID storage path; firmware never sends a filesystem path. Ride filename: `RID_<boot>_<unixms>.bin` (decimal fields, regex `^RID_[0-9]+_[0-9]+\.bin$`, max 64 chars), sent as metadata in `X-Ride-Filename`.
- **Provisioning UI/tool is out of scope for firmware Phase 1**; the NVS schema is defined in `include/net/provisioning.h`.

---

## 8. Diagnostics

### Tier 1 — persistent breadcrumbs

`include/diag/boot_crumbs.h` keeps an `RTC_NOINIT_ATTR` struct (magic/version, FSM state, uptime, free SRAM, reset reason) and NVS `amtis_diag` lifetime counters. NVS is written on state changes and at most every 5 minutes, never every second, to limit flash wear. Reset reasons are mapped from `esp_reset_reason_t`.

### Tier 2 — 1-minute records

`Task_Diag_LED` samples die temperature on Core 0 only, auto-ranging above 75 °C up to 125 °C through `include/diag/thermal.h`. It builds `DiagRecordV2` with `record_type` bit 7 set and `hot_boot_flag` in bit 0, then posts it to `DiagMailbox`. `Task_Storage` drains and writes it.

### Tier 3 — health snapshot

On every sync, `include/net/http_uploader.h` posts HMAC-signed JSON to the health endpoint: uptime, reset histogram, FSM state, free SRAM, ring high-water, storage latency, drops, write errors, RSSI, temperatures. JSON is built into a fixed buffer, never `String`.

---

## 9. Interface Sketches

These are contracts for implementation; library calls will be verified against `.pio/libdeps/` headers before coding.

```cpp
// include/telemetry_types.h
struct __attribute__((packed)) TelemetryRecordV2 {
  uint64_t unix_ms;
  int32_t  lat_e7, lon_e7, alt_mm;
  uint16_t speed_cms, heading_cdeg, hacc_cm, pdop_c;
  uint8_t  fix_flags, sats;
  uint16_t crc16;
};
static_assert(sizeof(TelemetryRecordV2) == 32);
```

```cpp
// include/core/spsc_ring.h
class SpscRing {
 public:
  bool push(const TelemetryRecordV2& r) noexcept;  // producer only
  bool pop(TelemetryRecordV2& out) noexcept;       // consumer only
  uint16_t high_water() const noexcept;
  uint32_t drops() const noexcept;
 private:
  alignas(64) TelemetryRecordV2 slots_[1024];
  std::atomic<uint32_t> head_{0}, tail_{0};
  std::atomic<uint32_t> drops_{0}, high_water_{0};
};
```

```cpp
// include/storage/recorder.h
class Recorder {
 public:
  bool begin_ride(uint64_t start_unix_ms, int8_t boot_temp_c);
  bool append(const uint8_t* record32);
  bool sync_if_due(uint32_t now_ms);
  bool close_ride(int8_t max_temp_c);  // flush, patch header, rename .part -> .bin
  uint16_t max_write_ms() const noexcept;
};
```

The HAL methods in `include/hal/hal_interfaces.h` are the only storage dependency; native tests inject a mock. `Task_GNSS_Rx` sees only `SpscRing::push`; `Task_Storage` sees only `pop` + `Recorder`.

---

## 10. Test Strategy

### Native (`pio test -e native_test`)

Contract suite `test/test_contracts/` (frozen vectors parsed from `contracts/telemetry_v2_vectors.json`; independent Python gate `scripts/verify_contracts.py`):

- Record size/offset/CRC/discriminator/clamp vectors.
- UBX parser fragmentation, bad Fletcher, length overflow, valid NAV-PVT mapping.
- SPSC full/empty/wrap and concurrent single-producer/single-consumer stress with a host thread.
- Time conversion across leap day/year boundaries; haversine vs. reference values; dwell hysteresis.
- Recovery with mock storage: valid tail, partial tail, bad CRC, zero-record file.
- HMAC known-answer vectors; contract SHA-256 manifest.
- FSM transition matrix with a fake clock and synthetic fixes.

### Hardware

- `esp32s3_test_littlefs`: 10 Hz logging soak, 5 s sync cadence, power-cut recovery, GNSS VALSET verification via UBX-ACK/monitor.
- `esp32s3_wifi_cloud`: TLS pinning, HMAC replay rejection, 50 MB limit behavior, upload receipt deletion.
- Later Rev B SD: SPI2 concurrency, cluster alignment, 8 h thermal/brownout soak, zero WDT resets.

Every build uses `-Wall -Wextra -Werror`. No warnings are waived.

---

## 11. Risks and Open Decisions

| Risk / decision | Default proposal | Owner |
| :--- | :--- | :--- |
| Root CA and ingestion hostname | Freeze the production `amtis-cloud` CA + hostname in the contract; no dual-pin | Cloud + firmware |
| Ride start threshold | `fixType == 3` + `gnssFixOK`; 2D starts only as fallback after approval | Product |
| Provisioning mechanism | NVS schema now; USB-serial provisioning tool in a later phase | Firmware |
| NVS wear | Write-on-change + 5 min floor; monitor `storage_write_errors` | Firmware |
| TLS RAM on Core 0 | Bounded single upload; verify heap headroom under 10 Hz load | Firmware |
| M10 VALSET ACK timing | Send after UART init, tolerate no-ACK with retry, verify NAV-PVT rate | Firmware |
| LittleFS retention | 1.375 MB partition; cap ride files, delete only after receipt | Firmware |
| Power-cut during rename | Recovery treats `.part` as authoritative; rename is atomic on LittleFS | Firmware |

---

## 12. Immediate Next Actions

1. Author and freeze `contracts/telemetry_v2_vectors.json`, `contracts/api_ingestion_contract.md`, `contracts/CONTRACT_SHA256.txt`; copy verbatim to `amtis-cloud` and verify in both test suites.
2. Implement `include/contracts/records_v2.h`, `include/contracts/crc16.h`, `include/core/spsc_ring.h`, and `include/gnss/ubx_parser.h` with native tests first.
3. Only then start HAL/recorder and task wiring in Phase 2.