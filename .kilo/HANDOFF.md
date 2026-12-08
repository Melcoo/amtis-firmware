# AMTIS Firmware - Session Handoff (Session 3C Step 4)

## Completed
- **Step 4 implementation:** Static FreeRTOS runtime, four pinned tasks, critical-section fix snapshot, correlated StorageCmd/ACK handshake, boot recovery/GC, SNTP fallback, 15 s TWDT, and zero-heap Bench CLI.
- **Files added:** `src/tasks/task_context.h`, `src/tasks/task_context.cpp`, `src/tasks/task_gnss.cpp`, `src/tasks/task_storage.cpp`, `src/tasks/task_state.cpp`, `src/tasks/task_diag_led.cpp`, `src/main.cpp`.
- **Scheduling:** `Task_GNSS_Rx` Core 1 / Prio 5 / 4 KB; `Task_Storage` Core 1 / Prio 4 / 6 KB; `Task_State_Mgr` Core 0 / Prio 3 / 8 KB; `Task_Diag_LED` Core 0 / Prio 2 / 4 KB. All via `xTaskCreateStaticPinnedToCore()`.
- **Zero heap:** static `SpscRingBuffer`, static `DiagMailbox` depth 4, static `StorageCmdQueue` depth 4, static counting ACK semaphore and mutex.
- **Storage ownership:** GNSS is sole SPSC producer; storage is sole consumer/writer. `START_RIDE`, `CLOSE_AND_YIELD`, `RESUME_LOGGING`, `REMOUNT_STORAGE` carry per-command IDs and only accept matching ACKs; 5 s timeout. All storage FS access is serialized with `storage_mutex`, shared with the `LS` CLI.
- **State task:** `AmtisFsm` external recorder pipeline, 30 s -> 300 s sync backoff, 60 s FAULT remount, SNTP fallback via `configTime(0, 0, "pool.ntp.org", "time.google.com")` when wall time < 1700000000.
- **Diag task:** Core 0 temperature sampling every 60 s, `DiagRecordV2` mailbox every 60 s, RTC breadcrumb every 10 s, NVS state at boot/5 min, LED tick, 128 B USB CDC CLI. CLI never echoes PSK/key.
- **TLS:** fixed `Content-Length`, pinned `kRootCaPem` (ISRG Root X1 + X2), no `setInsecure()`. Socket read timeout is 10 s; upload write loop resets TWDT per chunk.
- **Docs updated:** `docs/CODEBASE_MAP.md` and `docs/traceability_matrix.md`.

## Verification
- `python scripts/pio_build.py esp32s3_test_littlefs` -> PASS, 0 warnings; RAM 119,740 / 327,680 B (36.5%); Flash 1,181,706 / 2,621,440 B (45.1%).
- `python scripts/pio_build.py esp32s3_wifi_cloud` -> PASS, 0 warnings; RAM 119,740 / 327,680 B (36.5%); Flash 1,181,706 / 2,621,440 B (45.1%).
- `python scripts/pio_build.py native_test --test` -> **70/70 passed**.
- `python scripts/verify_contracts.py` -> **ALL PASS (9 groups)**.
- `cppcheck --enable=warning,performance,portability` on `src/core` -> 0 findings, exit 0.
- Policy greps: no `setInsecure`; no heap/STL/String patterns in `src/tasks` or `src/main.cpp`; no TFT libraries in source.
- `Transfer-Encoding|chunked` appears only in the HTTP response parser (`src/hal/esp_http.cpp`), not outbound request construction.

## Current State & Blockers
- No build blockers. Firmware has NOT been flashed to `COM5`.
- No git commit was created (per Session 3C instruction).
- Generated artifacts/logs: `.pio/logs/esp32s3_test_littlefs.log`, `.pio/logs/esp32s3_wifi_cloud.log`, `.pio/logs/native_test.log`.

## Next Immediate Action
- After user approval: commit Session 3C, then proceed to Phase 4 bench flashing on `COM5`. Fresh-context `@goldfish` and `@red-team` audits completed; reported HIGH/MEDIUM items were fixed and rebuilt.
