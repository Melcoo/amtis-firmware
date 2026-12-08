# Phase 2 Plan — Platform-Independent Core Engine (`amtis-firmware`)

**Scope:** Zero-heap, zero-Arduino/ESP/FreeRTOS/LittleFS, zero-`mktime`/`localtime` C++17 core modules compiled under `-std=c++17 -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow`. Frozen `contracts/*` and `amtis-cloud/` are untouched.

## 1. Minimal Additive HAL (`include/hal/hal_interfaces.h`)
- Preserve all Phase 1 virtual signatures (`IUartBus`, `IFileVisitor`, `IBlockStorage`, `IClock`, `ITempSensor`, `INvsStore`, `INetworkClient`, `IStatusLed`) so `test/test_contracts/` compiles unmodified.
- `IBlockStorage` additive defaults (`uint64_t` avoids 32-bit overflow on >4 GB SD):
  - `virtual uint64_t free_bytes() noexcept` (default `0`), `virtual uint64_t total_bytes() noexcept` (default `0`).
  - Do NOT overload `truncate(const char*, size_t)` alongside `truncate(uint32_t)` (triggers `-Werror=overloaded-virtual` on Phase 1 `MockStorage`); recovery reuses `open_read_write(path)` -> `truncate(uint32_t)` -> `sync()` -> `close()`.
- New `ICryptoProvider` + POD `Sha256State` (`uint32_t h[8]`, `uint8_t buf[64]`, `uint64_t total_len`, `size_t buf_len`):
  - `virtual void sha256_init(Sha256State& st) noexcept = 0;`
  - `virtual void sha256_update(Sha256State& st, const uint8_t* data, size_t len) noexcept = 0;`
  - `virtual void sha256_final(Sha256State& st, uint8_t out[32]) noexcept = 0;`
  - `virtual bool hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* data, size_t data_len, uint8_t out[32]) noexcept = 0;`
  - `virtual bool random_bytes(uint8_t* dst, size_t len) noexcept = 0;`

## 2. Core Modules A–E (Pure C++17, Static Allocation Only)
### Module A — Lock-Free SPSC Ring (`include/core/spsc_ring_buffer.h`)
- Header-only `SpscRingBuffer`: `static constexpr size_t kCapacity = 1024;` (32 KB `alignas(64) TelemetryRecordV2 slots_[1024]`, `static_assert(sizeof(slots_) == 32768)`), `alignas(64) std::atomic<uint32_t> head_`, `alignas(64) std::atomic<uint32_t> tail_`, free-running `uint32_t` indices masked with `& (kCapacity - 1)` (`memory_order_acquire`/`memory_order_release`).
- Signatures: `bool try_push(const TelemetryRecordV2& rec) noexcept;`, `bool try_pop(TelemetryRecordV2& out) noexcept;`, `uint32_t size_approx() const noexcept;`, `uint16_t high_water_mark() const noexcept;`, `uint32_t dropped_count() const noexcept;`, `void reset() noexcept;`

### Module B — UBX Protocol & Civil UTC (`include/core/ubx_protocol.h`, `src/core/ubx_protocol.cpp`)
- Calendar math (Howard Hinnant integer algorithm, no `mktime`/`localtime`): `int64_t days_from_civil(int32_t y, uint8_t m, uint8_t d) noexcept;`, `bool ubx_utc_to_unix_ms(uint16_t y, uint8_t m, uint8_t d, uint8_t hh, uint8_t mm, uint8_t ss, int32_t nano, uint64_t& out_ms) noexcept;`
- Frame builder: `size_t build_m10_valset_frame(uint8_t* out, size_t cap) noexcept;` — emits exact 52 B `UBX-CFG-VALSET` (layers `0x03` RAM|BBR, never `0x04` Flash; 7 keys matching `ubx_vectors[0]`).
- `enum class UbxAckState : uint8_t { NONE, ACK, NAK };`, `struct UbxParseCallbacks { void (*on_telemetry)(void*, const TelemetryRecordV2&); void (*on_ack)(void*, uint8_t cls, uint8_t id, bool acked); void* ctx; };`
- `class UbxParser`: streaming byte FSM (`0xB5 0x62` resync incl. `0xB5 0xB5 0x62`, Fletcher-8 `CK_A/CK_B`, 92 B `UBX-NAV-PVT` `0x01/0x07` + 2 B `UBX-ACK-ACK/NAK` `0x05/0x01|0x00`, rejects oversized/corrupt frames, emits sealed `TelemetryRecordV2` via `telemetry_pack.h` when `validDate && validTime && fixType >= 2`):
  - `explicit UbxParser(const UbxParseCallbacks& cb) noexcept;`, `void reset() noexcept;`, `void feed(const uint8_t* data, size_t len) noexcept;`, `void feed_byte(uint8_t b) noexcept;`, `uint32_t uart_rx_drops() const noexcept;`, `UbxAckState last_ack() const noexcept;`

### Module C — Ride Recorder, Recovery & GC (`include/core/ride_recorder.h`, `src/core/ride_recorder.cpp`)
- Fixed 4096 B staging buffer (`alignas(64) uint8_t stage_[4096]`), active filename `RID_<boot>_<epoch>.bin.part` (max 64 B), flushes on `>= 4096 B` or `>= 5000 ms` via `IBlockStorage::sync()`, measures write latency via `IClock::monotonic_ms()`.
- `struct RecoveryStats { uint32_t promoted; uint32_t discarded; uint32_t truncated_bytes; };`
- `class RideRecorder`:
  - `RideRecorder(IBlockStorage& fs, IClock& clk) noexcept;`
  - `bool start_ride(const uint8_t mac[6], uint32_t boot_count, uint64_t start_unix_ms, uint32_t fw_git_hash, int8_t boot_temp_c) noexcept;`
  - `bool append_telemetry(const TelemetryRecordV2& rec) noexcept;`, `bool append_diag(const DiagRecordV2& rec) noexcept;`, `bool poll_sync() noexcept;`
  - `bool close_ride(int8_t max_temp_c) noexcept;` — flush staging, `seek(0)` patch `max_temp_c` + `seal_file_header`, `sync()`, `close()`, atomic `rename(.bin.part -> .bin)`.
  - `RecoveryStats recover_orphaned_parts(const char* dir, int8_t fallback_max_temp_c) noexcept;` — validate header + 32 B CRCs; truncate tail & promote if `>= 1` valid record, else `remove()`; never touch `.bin`.
  - `uint32_t run_storage_gc(const char* dir) noexcept;` — if `total_bytes() > 0 && free_bytes() * 100 < total_bytes() * 15`, remove oldest `*.synced` only until `>= 15%` free; never delete `.part` or unsynced `.bin`.
  - `bool is_recording() const noexcept;`, `const char* active_path() const noexcept;`, `uint16_t max_write_ms() const noexcept;`, `uint16_t write_errors() const noexcept;`, `void reset_interval_metrics() noexcept;`

### Module D — Diagnostics, Thermal & Health JSON (`include/core/diagnostics.h`, `src/core/diagnostics.cpp`)
- `uint32_t crc32_ieee(const uint8_t* data, size_t len) noexcept;`
- POD `NvsDiagState` (`uint32_t version, boot_count, reset_hist[12], rides_started, parts_recovered, parts_discarded, uploads_ok, uploads_err, http_err, uart_drops_total, storage_err_total; uint64_t last_shutdown_unix_s; int8_t max_mcu_temp_c; uint8_t pad[3]; uint32_t crc32;`, `static_assert(std::is_trivially_copyable_v<NvsDiagState>)`).
- POD `RtcCrashBreadcrumb` (`uint32_t magic /* 0x414D5442 */, version, uptime_sec; uint16_t free_sram_kb; uint8_t fsm_state, reset_reason; int8_t max_temp_c; uint8_t pad[3]; uint32_t crc32;`, `static_assert(std::is_trivially_copyable_v<RtcCrashBreadcrumb>)`).
- `struct HealthSnapshot`: `char device_id[18]`, `uint32_t uptime_sec`, `uint8_t reset_reason`, `const char* fsm_state`, `uint16_t free_sram_kb, ring_high_water, storage_max_write_ms, uart_rx_drops, storage_write_errors`, `int8_t rssi_dbm, mcu_temp_c, housing_temp_c`.
- `class DiagnosticsEngine`:
  - `bool load_nvs(INvsStore& nvs, NvsDiagState& out) noexcept;`, `bool save_nvs(INvsStore& nvs, NvsDiagState& st) noexcept;`
  - `bool validate_breadcrumb(const RtcCrashBreadcrumb& bc) noexcept;`, `void seal_breadcrumb(RtcCrashBreadcrumb& bc) noexcept;`
  - `void init_boot_thermal(ResetReason reason, uint64_t now_unix_s, uint64_t last_shutdown_unix_s, int8_t self_heat_offset_c) noexcept;` — sets `hot_boot_flag` (`kDiagHotBootMask = 0x01`) and forces `housing_temp_c = kTempUncalibrated (-128)` if `reason != ResetReason::POWERON` OR `(now_unix_s - last_shutdown_unix_s) < 1800`.
  - `int8_t estimate_housing_temp_c(int8_t mcu_temp_c) const noexcept;`, `bool is_hot_boot() const noexcept;`
  - `DiagRecordV2 build_diag_record(uint64_t unix_ms, int8_t mcu_temp_c, ResetReason reason, uint16_t free_sram_kb, uint16_t rb_hw, uint16_t max_wr_ms, uint16_t rx_drops, uint16_t wr_errs, uint32_t uptime_sec) const noexcept;`
- `bool format_health_json(const HealthSnapshot& s, char* out, size_t cap, size_t& out_len) noexcept;` — single static `snprintf` matching `hmac_sha256_vectors[1]` exact key order; returns `false` on `n < 0 || static_cast<size_t>(n) >= cap`.

### Module E — Sync Protocol & 7-State FSM (`include/core/sync_protocol.h/.cpp`, `include/core/amtis_fsm.h/.cpp`)
- `sync_protocol.h/.cpp`:
  - `class SoftwareCryptoProvider final : public ICryptoProvider` — pure C++17 FIPS 180-4 SHA-256 + RFC 2104 HMAC-SHA256 + injectable PRNG/CSPRNG hook for tests.
  - `bool format_device_id(const uint8_t mac[6], char out[18]) noexcept;`, `bool is_valid_ride_filename(const char* name) noexcept;` (`^RID_[0-9]+_[0-9]+\.bin$`, `<= 64` B).
  - `bool build_canonical_string(const char* method, const char* path, const char* device_id, uint64_t timestamp_s, const char nonce_hex[33], size_t content_len, const char sha256_hex[65], char* out, size_t cap, size_t& out_len) noexcept;`
  - `struct SignedHeaders { char device_id[18]; char timestamp[24]; char nonce[33]; char content_sha256[65]; char hmac_sig[65]; };`
  - `bool sign_request(ICryptoProvider& crypto, const uint8_t key[32], const char* method, const char* path, const char* device_id, uint64_t timestamp_s, size_t content_len, const char sha256_hex[65], SignedHeaders& out) noexcept;` — fresh 16 B CSPRNG nonce per call.
  - `bool verify_upload_ack(int32_t http_status, const uint8_t* resp, size_t len, const char expected_sha256[65], uint32_t expected_record_count) noexcept;` — zero-heap scanner requiring (`201` + `"ACCEPTED"`) OR (`200` + `"DUPLICATE"`), exact `file_sha256`, and exact `record_count`.
  - `bool upload_ride_file(IBlockStorage& fs, INetworkClient& net, ICryptoProvider& crypto, const UploadConfig& cfg, const char* path, const char* ride_filename, uint64_t now_unix_s) noexcept;` — 2-pass stream (`<= 52428800` B cap, pinned `root_ca_pem`, never `setInsecure()`); promotes `.bin -> .synced` (or removes) ONLY after `verify_upload_ack` returns `true`.
  - `bool post_health_snapshot(INetworkClient& net, ICryptoProvider& crypto, const UploadConfig& cfg, const HealthSnapshot& snap, uint64_t now_unix_s) noexcept;` (`<= 16384` B cap).
- `amtis_fsm.h/.cpp`:
  - `enum class FsmState : uint8_t { BOOT_RECOVERY, ACQUIRE_FIX, RIDING_LOG, HOME_DWELL_WIFI_SCAN, SYNCING_CLOUD, IDLE_SYNCED, FAULT };`
  - `const char* fsm_state_to_str(FsmState s) noexcept;` (maps `SYNCING_CLOUD` -> `"HOME_SYNC"` for Tier 3 contract parity), `IStatusLed::LedState fsm_to_led(FsmState s) noexcept;`, `double haversine_distance_m(int32_t lat1_e7, int32_t lon1_e7, int32_t lat2_e7, int32_t lon2_e7) noexcept;`
  - `struct FsmConfig`: home `lat_e7/lon_e7`, `geofence_m` (150), `dwell_speed_cms` (42), `dwell_ms` (15000), `garage_nofix_ms` (30000), `abort_speed_cms` (140), `wifi_ssid/psk`, `wifi_timeout_ms`, `UploadConfig`.
  - `class AmtisFsm`: `AmtisFsm(IBlockStorage&, IClock&, INetworkClient&, ICryptoProvider&, IStatusLed&, RideRecorder&, DiagnosticsEngine&, const FsmConfig&) noexcept;`, `void begin() noexcept;`, `void on_telemetry(const TelemetryRecordV2& rec) noexcept;`, `void tick() noexcept;`, `FsmState state() const noexcept;`
  - Invariants: enter `HOME_DWELL_WIFI_SCAN` when (`dist <= 150 m && speed_cms < 42` for `>= 15000 ms`) OR (`>= 30000 ms` no-fix since boot && unsynced `.bin` exists); NEVER call `close_ride()` until `net.connect()` succeeds; `speed_cms >= 140` during scan/sync/idle immediately aborts Wi-Fi and transitions to `RIDING_LOG` (continuing open `.part` if still open).

## 3. Mocks (`test/mocks/`) & 5 Native Unity Suites
- Header-only mocks (`test/mocks/`): `mock_clock.h`, `mock_block_storage.h` (in-memory files, `free_bytes`/`total_bytes` quota, injectable write failures & latency), `mock_uart.h`, `mock_nvs_store.h`, `mock_network_client.h` (connect/fail toggles, captures headers/streamed body, canned status/JSON), `mock_temp_sensor.h`, `mock_status_led.h`, `mock_crypto_provider.h` (wraps `SoftwareCryptoProvider` + deterministic nonce sequence). Each suite links Unity transport (`unity_config.h` + `unity_transport.c`).
- `test/test_spsc_ring_buffer/`: empty/full boundaries, 1024-slot fill + drop accounting, wraparound across >5000 ops, `high_water_mark`, `size_approx`, `reset`, 2-thread producer/consumer stress test.
- `test/test_ubx_protocol/`: `build_m10_valset_frame` byte-exact match vs `ubx_vectors[0]` (layers `0x03`, no Flash bit), `nav_pvt_timisoara_nominal` vs `ubx_vectors[1]` & `telemetry_record_v2[0]`, 1-byte fragmentation, `0xB5 0xB5 0x62` noise resync, bad Fletcher CK + oversized drop counts, `ACK-ACK`/`ACK-NAK`, `days_from_civil` leap years (1970, 2000, 2024, 2100) + negative `nano` borrow.
- `test/test_ride_recorder/`: `RID_<boot>_<epoch>.bin.part` header + 4096 B flush + 5 s `sync()` cadence, `close_ride` `max_temp_c` re-seal & atomic rename, `recover_orphaned_parts` (valid tail, partial/corrupt tail truncation, zero-record deletion, untouched `.bin`), `<15%` GC removes oldest `.synced` only and spares `.part`/unsynced `.bin`.
- `test/test_diagnostics/`: `NvsDiagState` + `RtcCrashBreadcrumb` (`0x414D5442`) CRC-32 valid/corrupt, cold boot vs `<1800s` & warm-reset `-128` + `hot_boot_flag` Bit 0, `DiagRecordV2` bit 7/CRC parity vs golden vectors, `format_health_json` byte-exact match vs `hmac_sha256_vectors[1]` + small-buffer truncation rejection.
- `test/test_amtis_fsm/`: SHA-256 + HMAC-SHA256 + canonical string byte-exact match vs `hmac_sha256_vectors[0..1]`, fresh nonce on retry, `verify_upload_ack` (`201 ACCEPTED`, `200 DUPLICATE`, bad SHA/count/`500`/`401` retains `.bin`), all 7 FSM states + LED mapping, 150 m / `<42 cm/s` / 15 s dwell, 30 s no-fix garage trigger, Wi-Fi fail keeps `.part` open (no split), `>=140 cm/s` abort -> `RIDING_LOG`, 0-ride health POST.

## 4. EGM Execution Split & Gate 2
1. **`@glm-coder`**: `ICryptoProvider` in `hal_interfaces.h`, Module A (`spsc_ring_buffer.h`), Module B (`ubx_protocol.h/.cpp`), and Module E crypto/signing/ACK (`sync_protocol.h/.cpp`).
2. **`Code` / `@swe-qwen4`**: `IBlockStorage` additive defaults, Module C (`ride_recorder.h/.cpp`), Module D (`diagnostics.h/.cpp`), Module E FSM (`amtis_fsm.h/.cpp`), `test/mocks/*`, all 5 Unity suites, and `docs/CODEBASE_MAP.md` + `docs/traceability_matrix.md` updates.
3. **`@debug`**: Run `pio.exe test -e native_test 2>&1 | Select-Object -Last 60` (all 6 suites green: Phase 1 `test_contracts` + 5 Phase 2 suites) and `cppcheck` (0 warnings).
4. **Gate 2 (stateless, `"shared_agent_board": false`)**: `@goldfish` (spec/contract/zero-heap/isolation audit) + `@red-team` (SPSC atomics, UBX fuzzing, recovery/GC safety, HMAC/nonce/ACK spoofing, `snprintf` bounds). Write `.kilo/HANDOFF.md` (`<= 80` lines) and stop before Phase 3.
