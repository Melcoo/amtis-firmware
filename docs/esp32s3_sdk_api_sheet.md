# ESP32-S3 Arduino / ESP-IDF 5.x Verified API Sheet (`amtis-firmware`)

> Extracted directly from installed `framework-arduinoespressif32` and `framework-arduinoespressif32-esp32s3-libs`.
> Consult this sheet BEFORE searching SDK headers. For missing symbols, run:
> `python scripts/sdk_grep.py "<pattern>" <subdir_or_file>` (capped at 30 matches / 3 KB).

## 1. UART (`cores/esp32/HardwareSerial.h` or `driver/uart.h`)
- Arduino: `#include <HardwareSerial.h>`
  - `size_t setRxBufferSize(size_t new_size);` (call before `begin()`)
  - `void begin(unsigned long baud, uint32_t config = SERIAL_8N1, int8_t rxPin = -1, int8_t txPin = -1, bool invert = false, unsigned long timeout_ms = 20000UL, uint8_t rxfifo_full_thrhd = 120);`
  - `int available(void); int read(void); size_t write(const uint8_t *buffer, size_t size);`
- ESP-IDF UART (used by `src/hal/esp_uart_gnss.cpp`): `#include <driver/uart.h>`
  - `uart_param_config(port, &config)`, `uart_set_pin(port, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)`, `uart_driver_install(port, rx_buf, 0, 0, nullptr, 0)`, `uart_get_buffered_data_len`, `uart_read_bytes`, `uart_write_bytes`, `uart_wait_tx_done`.

## 2. Filesystems (`LittleFS` / `SD` / POSIX VFS)
- `#include <LittleFS.h>` (`libraries/LittleFS/src/LittleFS.h`):
  - `bool begin(bool formatOnFail = false, const char *basePath = "/littlefs", uint8_t maxOpenFiles = 10, const char *partitionLabel = "spiffs");`
  - `size_t totalBytes(); size_t usedBytes();` (use `"littlefs"` partition label from `partitions_4mb.csv` if custom!)
- `#include <SD.h>` & `#include <SPI.h>` (`libraries/SD/src/SD.h`):
  - `SPIClass(FSPI)` -> `spi.begin(sck, miso, mosi, cs);`
  - `bool SD.begin(uint8_t ssPin = SS, SPIClass &spi = SPI, uint32_t frequency = 4000000, const char *mountpoint = "/sd", uint8_t max_files = 5, bool format_if_empty = false);`
  - `uint64_t totalBytes(); uint64_t usedBytes();`
- POSIX VFS (`<fcntl.h>`, `<unistd.h>`, `<dirent.h>`, `<sys/stat.h>`):
  - Paths under `/littlefs/...` or `/sd/...` support POSIX `open()`, `write()`, `fsync(fd)`, `close()`, `truncate(path, len)`, `rename()`, `unlink()`, `stat()`.

## 3. Core 0 Internal Temperature Sensor (`esp_driver_tsens/include/driver/temperature_sensor.h`)
- **Rule:** Call on **Core 0 ONLY** (`xPortGetCoreID() == 0`).
- `#include <driver/temperature_sensor.h>`
  - `temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(min_c, max_c);` (auto-range bands: `[-10..80]`, `[20..100]`, `[50..125]`)
  - `esp_err_t temperature_sensor_install(const temperature_sensor_config_t *tsens_config, temperature_sensor_handle_t *ret_tsens);`
  - `esp_err_t temperature_sensor_enable(temperature_sensor_handle_t tsens);`
  - `esp_err_t temperature_sensor_get_celsius(temperature_sensor_handle_t tsens, float *out_celsius);`
  - `esp_err_t temperature_sensor_disable(temperature_sensor_handle_t tsens);`
  - `esp_err_t temperature_sensor_uninstall(temperature_sensor_handle_t tsens);`

## 4. NVS & Persistent Settings (`libraries/Preferences/src/Preferences.h`)
- `#include <Preferences.h>`
  - `bool begin(const char *name, bool readOnly = false, const char *partition_label = NULL);`
  - `void end();`
  - `size_t putString(const char *key, const char *value);`
  - `size_t getString(const char *key, char *value, size_t maxLen);`
  - `size_t getStringLength(const char *key);`
  - `size_t putBytes(const char *key, const void *value, size_t len);`
  - `size_t getBytes(const char *key, void *buf, size_t maxLen);` / `getBytesLength(const char *key);`

## 5. Reset Reason, RTC Memory & Hardware TRNG
- `#include <esp_system.h>` & `#include <esp_attr.h>`:
  - `esp_reset_reason_t esp_reset_reason(void);` (`ESP_RST_POWERON`, `ESP_RST_SW`, `ESP_RST_PANIC`, `ESP_RST_INT_WDT`, `ESP_RST_TASK_WDT`, `ESP_RST_WDT`, `ESP_RST_BROWNOUT`, `ESP_RST_USB`, ...)
  - `RTC_NOINIT_ATTR` persists struct across software/WDT resets (validate magic + CRC32).
- `#include <esp_random.h>`:
  - `void esp_fill_random(void *buf, size_t len);` (hardware TRNG — mandatory for 16-byte HTTP replay nonces).

## 6. Wi-Fi, TLS (`NetworkClientSecure`) & SNTP Time Sync
- `#include <WiFi.h>`:
  - `WiFi.mode(WIFI_STA); WiFi.setSleep(false); WiFi.begin(ssid, psk); WiFi.status() == WL_CONNECTED; WiFi.RSSI(); WiFi.macAddress(mac6);`
- `#include <NetworkClientSecure.h>` (`libraries/NetworkClientSecure/src/NetworkClientSecure.h`):
  - `void setCACert(const char *rootCA);` (pass combined `kRootCaPem` with **ISRG Root X1 + ISRG Root X2**; NEVER `setInsecure()`)
  - `int setTimeout(uint32_t seconds);` / `int connect(const char *host, uint16_t port);` (1 = ok)
  - `size_t write(const uint8_t *buf, size_t size); int available(); int read(uint8_t *buf, size_t size); uint8_t connected(); void stop();`
- `#include <Arduino.h>` / `#include <lwip/apps/esp_sntp.h>`:
  - `configTime(0, 0, "pool.ntp.org", "time.google.com");`
  - `bool getLocalTime(struct tm *info, uint32_t ms = 5000);`
  - Low-level IDF SNTP: `esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL); esp_sntp_setservername(0, "pool.ntp.org"); esp_sntp_init(); esp_sntp_get_sync_status();`

## 7. Task Watchdog Timer (`esp_system/include/esp_task_wdt.h`)
- `#include <esp_task_wdt.h>`:
  - Note: Arduino-ESP32 initializes TWDT on boot; to reconfigure timeout/panic safely check `esp_task_wdt_reconfigure(&cfg)` vs `esp_task_wdt_init(&cfg)` (`ESP_ERR_INVALID_STATE` if already initialized).
  - `esp_err_t esp_task_wdt_add(TaskHandle_t task_handle);` (`nullptr` subscribes current task)
  - `esp_err_t esp_task_wdt_reset(void);`
  - `esp_err_t esp_task_wdt_delete(TaskHandle_t task_handle);`

## 8. Static FreeRTOS Tasks & Queues (`freertos/FreeRTOS.h`, `task.h`, `queue.h`)
- `TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t pxTaskCode, const char * const pcName, const uint32_t ulStackDepth, void * const pvParameters, UBaseType_t uxPriority, StackType_t * const pxStackBuffer, StaticTask_t * const pxTaskBuffer, const BaseType_t xCoreID);`
  - **Note:** `ulStackDepth` in ESP-IDF FreeRTOS (`StackType_t` = `uint8_t` / bytes on xtensa? Wait: verify `sizeof(StackType_t) == 1` -> `ulStackDepth` is **bytes** on ESP-IDF FreeRTOS `StackType_t = uint8_t`!).
- `QueueHandle_t xQueueCreateStatic(UBaseType_t uxQueueLength, UBaseType_t uxItemSize, uint8_t *pucQueueStorageBuffer, StaticQueue_t *pxQueueBuffer);`
- `xQueueSend(q, &item, ticks)` / `xQueueReceive(q, &item, ticks)` / `vTaskDelay(pdMS_TO_TICKS(ms))`

## 9. Onboard RGB LED (`cores/esp32/esp32-hal-rgb-led.h`) & USB CDC
- `#include <Arduino.h>` / `#include <esp32-hal-rgb-led.h>`:
  - `void rgbLedWrite(uint8_t pin, uint8_t red_val, uint8_t green_val, uint8_t blue_val);`
- USB CDC (`ARDUINO_USB_MODE=1`, `ARDUINO_USB_CDC_ON_BOOT=1`):
  - `Serial.begin(115200);`, `Serial.available()`, `Serial.read()`, `Serial.write(buf, n)` / `Serial.printf(...)`.
