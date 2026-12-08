# Gate 3 Audit — Session 3D (Read-Only)

- **Repo:** `amtis-firmware`
- **HEAD:** `4b01466f86ba1fc2b1dc07a31af1ff57dc92c086` (verified, working tree clean)
- **Auditors:** `@goldfish` (deepseek-v4-pro, HAL/ERIS) + `@red-team` (deepseek-v4-pro-0813, security/races), parallel, `shared_agent_board=false`
- **Mode:** read-only. No source edits, no commit, no flash, no `pio.exe`, no recursive scans over `.pio*`.
- **Evidence:** `.pio/logs/esp32s3_wifi_cloud.log` → SUCCESS, RAM 119740/327680 (36.5%), Flash 1181706/2621440 (45.1%); `.pio/logs/native_test.log` → 6/6 suites PASSED.

## VERDICT: **PASS**

No Critical or High blockers. One Medium robustness gap (Core-0 TWDT feed) must be tracked; two Low deviations are accepted with rationale.

---

## Findings

### Critical
None.

### High
None.
> Note: `@goldfish` initially rated the UART heap allocation High; reconciled to Low below — it is a one-time boot-time allocation before real-time task start, not a steady-state Core-1 RT path.

### Medium
| ID | File:line | Finding |
|---|---|---|
| M1 | `src/hal/esp_http.cpp:666,706` | `tls_.connect()` (≤10 s `kIoTimeoutMs`) performs no `esp_task_wdt_reset()`. With the following `receive_response` deadline (`esp_http.cpp:291-311,580`, ≤10 s, also unfed), one sync step can exceed the 15 s TWDT (`task_context.h:40`) before the loop-top feed (`task_state.cpp:158`). `trigger_panic=true` ⇒ reset under a sustained stalled network. Back-to-back next-file connects widen the window. |
| M2 | `src/hal/esp_wifi.cpp:26-32` | WiFi-join poll (`delay(50)`, ≤10 s) does not feed the TWDT; runs immediately before TLS connect, compounding M1. |

### Low
| ID | File:line | Finding |
|---|---|---|
| L1 | `src/hal/esp_uart_gnss.cpp:57` | `uart_driver_install(..., kRxRingBufferSize, ...)` heap-allocates the RX ring on the Core-1 boot path. One-time, before `Task_GNSS_Rx` exists; ESP-IDF exposes no fully-static UART ring API. Accepted platform constraint. |
| L2 | `src/core/ride_recorder.cpp:372` | Recover-path header patch uses `open_read_write` (O_RDWR) without `O_CREAT`, unlike the primary path (`esp_storage.cpp:141`, O_RDWR\|O_CREAT). Safe: the file was already opened/validated at `:358`; no creation needed. |
| L3 | `src/hal/esp_http.cpp:664,704` | CA chain pinned via `setCACert(kRootCaPem)` but no hostname/fingerprint check. Defense-in-depth only; contract satisfied. |
| L4 | `include/hal/esp_nvs.h:20` | `nvs_handle_t` stored as `uint32_t` and cast back; safe on current IDF, brittle across versions. |
| L5 | `src/tasks/task_context.cpp:310` | Data ACK counting semaphore cap 16; >16 unreleased async acks ⇒ `xSemaphoreGive` `pdFAIL` (acks silently dropped). No observed path exceeds cap. |

### Info
| ID | File:line | Finding |
|---|---|---|
| I1 | `src/hal/esp_clock.cpp:76` | `sntp_set_sync_interval` unresolved in `@goldfish` static pass; resolved by build — `esp32s3_wifi_cloud` links SUCCESS. |
| I2 | `src/tasks/task_diag_led.cpp:46-68` | `parse_hex32` duplicated vs `task_context.cpp:80-93`; no correctness bug. |
| I3 | `include/board_pins.h:45-46` | Compile-time pairwise pin-conflict `static_assert`; good defense-in-depth. |
| I4 | `src/tasks/task_gnss.cpp:87` | Function-local static `UbxParser` (guard-lock on first call only; entry runs once). |

---

## Scope Checklist

| Area | Verdict | Evidence |
|---|---|---|
| 9 HAL drivers (h/cpp) | **PASS** | Interfaces consistent; HTTP CRLF/token injection guards; temp auto-range correct; L1 noted. |
| `include/certs/root_ca.h` | **PASS** | `kRootCaPem` holds two PEM blocks: ISRG Root X1 (`:7-37`) + X2 (`:41-54`), concatenated at `:58-102`. |
| `src/tasks/*`, `src/main.cpp`, `config_local.h.example` | **PASS** | Core pinning correct (GNSS/Storage core 1; State/Diag core 0); CLI validated. |
| `partitions_4mb.csv` | **PASS** | 0x9000→0xE000→0x10000→0x290000→0x3F0000→0x400000: contiguous, zero gaps/overlap, ends exactly 4 MiB. |
| RAM/Flash margins | **PASS** | 119740 B RAM (36.5%), 1181706 B Flash (45.1%) — matches expected figures. |
| Core-1 zero-heap + static RTOS | **PASS** | `xTaskCreateStaticPinnedToCore` (`main.cpp:52`), `xQueueCreateStatic` DiagMailbox(depth 4)+StorageCmd (`task_context.cpp:304,307`), static sem/mutex (`:310-311`). No `malloc/new/vector/String` in GNSS/Storage/Diag loops. |
| ERIS v6.0 compliance | **PASS** | All 3 structs `static_assert(sizeof==32)`; SPSC 1024×32 B in-order atomics; DiagMailbox depth 4; saturating clamps (hacc/speed/heading/pdop); byte-28 bit-7 discriminator; Core-0-only temp sampling; CRC-16/CCITT-FALSE seals. |
| TLS trust anchors | **PASS** | **0** `setInsecure()` in `src/`; all clients `setCACert(kRootCaPem)` (`esp_http.cpp:664,704`). |
| TRNG nonces | **PASS** | `esp_fill_random()` path (`esp_http.cpp:922`), 16-byte nonce; no `rand()/esp_random()/time` nonce; `fallback_random` is `#if UNIT_TEST` only (`sync_protocol.cpp:410,445`), production fails closed. |
| Fixed Content-Length | **PASS** | Always emits `Content-Length` + `Connection: close` (`esp_http.cpp:240-244`); **0** outbound chunked (chunked refs are response parsing only). |
| Secret redaction | **PASS** | `SET_WIFI`/`SET_PSK` mask `***` (`task_diag_led.cpp:259,285`); no credential echoed from NVS or CDC CLI. |
| Core0/Core1 races | **PARTIAL** | `LatestFixSnapshot` uses paired `portENTER/EXIT_CRITICAL(&mux)` (`task_context.cpp:269-282`); `storage_mutex` single-level, no inversion; StorageCmd ACK correlation release-ordered (`task_context.cpp:366-373`). Only M1/M2 TWDT gaps remain. |
| Phase-2 Medium closure | **CLOSED ×4** | (a) 512 B health body `sync_protocol.cpp:739-742`; (b) 1024 B SHA buf `:642`; (c) `fallback_random` UNIT_TEST guard `:410,445`; (d) primary header patch O_RDWR\|O_CREAT `esp_storage.cpp:141` (L2 recover path is O_RDWR-only, safe). |

---

## Required Follow-Ups (pre-deploy, non-blocking)
1. **M1/M2:** Feed `esp_task_wdt_reset()` inside the TLS-connect and `HttpReader::next` spin loops, or bound their sum below the 15 s TWDT.
2. **L1:** Accept as platform constraint or migrate to a statically provisioned UART RX ring if IDF allows.
3. **L3:** Optionally add public-key fingerprint/hostname verification for defense-in-depth.