# AMTIS Firmware Roadmap

## Rev A.1 (Current — Breadboard 2 Hz Default + Runtime Rate Control)
- **Default Measurement Rate:**
  - `esp32s3_test_littlefs` (breadboard LittleFS on internal flash): **2 Hz (`AMTIS_GNSS_MEAS_RATE_MS=500`)** for minimal LittleFS wear during bench and early road testing (configurable at runtime via `SET_RATE <1|2|5|10>`).
  - `esp32s3_wifi_cloud` (production MicroSD): **10 Hz (`AMTIS_GNSS_MEAS_RATE_MS=100`)**.
- **Runtime Rate Selection:**
  - `build_m10_valset_frame(out, cap, meas_rate_ms)` supports `{100, 200, 500, 1000}` ms (`10, 5, 2, 1` Hz) with default `100` ms preserving frozen contract vector parity.
  - NVS key `gnss_rate` and Bench CLI `SET_RATE <1|2|5|10>` allow switching GNSS output rate without recompiling (`STATUS` reports `rate=<N>Hz`).
- **Monotonic Timing Audit (Completed):**
  - `AmtisFsm`, `RideRecorder`, `task_storage`, and `task_state` derive dwell timers, flush windows, sync backoff, and sample freshness strictly from monotonic millisecond timestamps (`clk_.monotonic_ms()` / `millis()`), with zero fixed 10 Hz sample-count assumptions.

## Rev B (Planned Hardware Evolution)
- External SPI MicroSD storage (`SPI2_HOST`: `SCK=4, MOSI=5, MISO=6, CS=7`) as default runtime environment (`esp32s3_wifi_cloud` @ 10 Hz).
- Automotive-grade buck power stage with controlled ignition-off brownout hold-up.
- Optional 6-axis IMU companion stream in future `v3` binary framing (Rev A.x stays strictly locked on frozen `v2.1` contracts).
