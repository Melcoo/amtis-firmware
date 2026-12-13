#include "task_context.h"

#if defined(ESP_PLATFORM)

#include <atomic>
#include <cstddef>

#include <Arduino.h>

#include "board_pins.h"
#include "core/ubx_protocol.h"

namespace amtis {
namespace {

constexpr uint64_t kMinValidUnixS = 1700000000ull;
constexpr uint8_t kCfgValsetClass = 0x06u;
constexpr uint8_t kCfgValsetId = 0x8Au;
constexpr size_t kUartChunk = 128u;

std::atomic<uint8_t> g_cfg_ack{0};

void on_telemetry(void* ctx, const TelemetryRecordV2& rec) {
    (void)ctx;
    AmtisRuntime& rt = runtime();
    (void)rt.ring.try_push(rec);
    rt.fixes.publish(rec, static_cast<uint32_t>(millis()));
    if (rec.sats > rt.max_sats.load(std::memory_order_relaxed)) {
        rt.max_sats.store(rec.sats, std::memory_order_relaxed);
    }
    const uint64_t wall_s = rt.clock.wall_unix_ms() / 1000ull;
    if (rec.unix_ms != 0ull && wall_s < kMinValidUnixS) {
        (void)rt.clock.set_wall_unix_ms(rec.unix_ms);
    }
    const uint64_t rec_s = rec.unix_ms / 1000ull;
    if (rec_s >= kMinValidUnixS && rec_s <= 0xFFFFFFFFull &&
        rt.first_utc_s.load(std::memory_order_relaxed) == 0u) {
        rt.first_utc_s.store(static_cast<uint32_t>(rec_s), std::memory_order_relaxed);
    }
}

void on_ack(void* ctx, uint8_t cls, uint8_t id, bool acked) {
    (void)ctx;
    if (cls == kCfgValsetClass && id == kCfgValsetId) {
        g_cfg_ack.store(acked ? 1u : 2u);
    }
}

void configure_gnss(AmtisRuntime& rt, UbxParser& parser, uint8_t* frame, size_t frame_len,
                    uint8_t rate_hz) {
    static constexpr uint32_t kProbeBauds[] = {pins::GNSS_UART_BAUD, 38400u, 9600u};
    uint32_t total_rx = 0u;

    for (size_t b = 0u; b < sizeof(kProbeBauds) / sizeof(kProbeBauds[0]); ++b) {
        const uint32_t probe = kProbeBauds[b];
        if (probe != pins::GNSS_UART_BAUD) {
            (void)rt.uart.set_baud(probe);
            rt.uart.flush();
            (void)rt.uart.write(frame, frame_len);
            vTaskDelay(pdMS_TO_TICKS(200));
            (void)rt.uart.set_baud(pins::GNSS_UART_BAUD);
            rt.uart.flush();
        }
        g_cfg_ack.store(0u);
        const size_t written = rt.uart.write(frame, frame_len);
        if (written != frame_len) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        const uint32_t start = static_cast<uint32_t>(millis());
        while ((static_cast<uint32_t>(millis()) - start) < 1000u) {
            uint8_t chunk[kUartChunk];
            const size_t got = rt.uart.read(chunk, sizeof(chunk));
            if (got > 0u) {
                total_rx += static_cast<uint32_t>(got);
                parser.feed(chunk, got);
                rt.uart_rx_drops.store(parser.uart_rx_drops());
            }
            if (g_cfg_ack.load() != 0u) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (g_cfg_ack.load() == 1u) {
            Serial.printf("GNSS cfg ACK (%uHz, from %lu baud, rx=%lu)\n",
                          static_cast<unsigned>(rate_hz),
                          static_cast<unsigned long>(probe),
                          static_cast<unsigned long>(total_rx));
            return;
        }
    }
    Serial.printf("GNSS cfg no-ACK (%uHz, rx=%lu)\n",
                  static_cast<unsigned>(rate_hz),
                  static_cast<unsigned long>(total_rx));
}

} // namespace

void task_gnss_rx_entry(void* arg) noexcept {
    (void)arg;
    AmtisRuntime& rt = runtime();

    bool uart_ready = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (rt.uart.begin(pins::GNSS_UART_BAUD, pins::PIN_GNSS_RX, pins::PIN_GNSS_TX)) {
            uart_ready = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    UbxParseCallbacks callbacks{};
    callbacks.on_telemetry = on_telemetry;
    callbacks.on_ack = on_ack;
    callbacks.ctx = nullptr;
    static UbxParser parser(callbacks);

    const uint16_t raw_ms = gnss_rate_hz_to_meas_ms(settings().gnss_rate_hz);
    const uint16_t meas_ms = (raw_ms != 0u) ? raw_ms : 200u;
    const uint8_t rate_hz = gnss_meas_ms_to_rate_hz(meas_ms);
    uint8_t frame[64];
    const size_t frame_len = build_m10_valset_frame(frame, sizeof(frame), meas_ms);
    if (uart_ready && frame_len > 0u) {
        configure_gnss(rt, parser, frame, frame_len, rate_hz);
    }

    for (;;) {
        uint8_t chunk[kUartChunk];
        const size_t got = uart_ready ? rt.uart.read(chunk, sizeof(chunk)) : 0u;
        if (got > 0u) {
            parser.feed(chunk, got);
            rt.uart_rx_drops.store(parser.uart_rx_drops());
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

} // namespace amtis

#endif // ESP_PLATFORM