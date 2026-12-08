#include <unity.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>

#include "core/spsc_ring_buffer.h"
#include "telemetry_types.h"

#include "mocks/mock_block_storage.h"
#include "mocks/mock_clock.h"
#include "mocks/mock_crypto_provider.h"
#include "mocks/mock_network_client.h"
#include "mocks/mock_nvs_store.h"
#include "mocks/mock_status_led.h"
#include "mocks/mock_temp_sensor.h"
#include "mocks/mock_uart.h"

namespace {

amtis::TelemetryRecordV2 make_record(uint64_t seq) {
    amtis::TelemetryRecordV2 r{};
    r.unix_ms = 1000000ULL + seq;
    r.lat_e7 = static_cast<int32_t>(seq & 0x7FFFFFFFULL);
    r.lon_e7 = -static_cast<int32_t>(seq & 0x7FFFFFFFULL);
    r.alt_mm = static_cast<int32_t>(seq % 1000ULL);
    r.speed_cms = static_cast<uint16_t>(seq & 0xFFFFULL);
    r.heading_cdeg = static_cast<uint16_t>((seq * 7ULL) & 0xFFFFULL);
    r.hacc_cm = static_cast<uint16_t>(seq & 0xFFULL);
    r.pdop_c = static_cast<uint16_t>((seq * 3ULL) & 0xFFFFULL);
    r.fix_flags = 0x1Du;
    r.sats = static_cast<uint8_t>(seq & 0x0FULL);
    r.crc16 = 0u;
    return r;
}

void test_empty_boundaries() {
    amtis::SpscRingBuffer ring;
    TEST_ASSERT_EQUAL_UINT32(0u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(0u, ring.high_water_mark());
    TEST_ASSERT_EQUAL_UINT32(0u, ring.dropped_count());

    amtis::TelemetryRecordV2 out{};
    TEST_ASSERT_FALSE(ring.try_pop(out));
    TEST_ASSERT_EQUAL_UINT32(0u, ring.size_approx());
}

void test_fill_full_and_drop_accounting() {
    amtis::SpscRingBuffer ring;
    for (uint32_t i = 0; i < static_cast<uint32_t>(amtis::SpscRingBuffer::kCapacity); ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(1024u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(1024u, ring.high_water_mark());
    TEST_ASSERT_EQUAL_UINT32(0u, ring.dropped_count());

    for (uint32_t i = 0; i < 5u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(9000u + i);
        TEST_ASSERT_FALSE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(5u, ring.dropped_count());
    TEST_ASSERT_EQUAL_UINT32(1024u, ring.size_approx());

    for (uint32_t i = 0; i < static_cast<uint32_t>(amtis::SpscRingBuffer::kCapacity); ++i) {
        amtis::TelemetryRecordV2 out{};
        TEST_ASSERT_TRUE(ring.try_pop(out));
        TEST_ASSERT_EQUAL_UINT64(1000000ULL + static_cast<uint64_t>(i), out.unix_ms);
    }
    amtis::TelemetryRecordV2 out{};
    TEST_ASSERT_FALSE(ring.try_pop(out));
    TEST_ASSERT_EQUAL_UINT32(0u, ring.size_approx());
}

void test_wraparound_over_5000_ops() {
    amtis::SpscRingBuffer ring;
    const uint32_t prefill = 700u;
    for (uint32_t i = 0; i < prefill; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(prefill, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(prefill), ring.high_water_mark());

    uint64_t expected = 0u;
    const uint32_t ops = 6000u;
    for (uint32_t k = 0; k < ops; ++k) {
        amtis::TelemetryRecordV2 out{};
        TEST_ASSERT_TRUE(ring.try_pop(out));
        TEST_ASSERT_EQUAL_UINT64(1000000ULL + expected, out.unix_ms);
        ++expected;

        const amtis::TelemetryRecordV2 rec =
            make_record(static_cast<uint64_t>(prefill) + static_cast<uint64_t>(k));
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(prefill, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT32(0u, ring.dropped_count());
    TEST_ASSERT_EQUAL_UINT16(static_cast<uint16_t>(prefill), ring.high_water_mark());
}

void test_high_water_and_size_approx() {
    amtis::SpscRingBuffer ring;
    for (uint32_t i = 0; i < 100u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(100u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(100u, ring.high_water_mark());

    for (uint32_t i = 0; i < 50u; ++i) {
        amtis::TelemetryRecordV2 out{};
        TEST_ASSERT_TRUE(ring.try_pop(out));
    }
    TEST_ASSERT_EQUAL_UINT32(50u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(100u, ring.high_water_mark());

    for (uint32_t i = 100u; i < 130u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(80u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(100u, ring.high_water_mark());

    for (uint32_t i = 130u; i < 160u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    TEST_ASSERT_EQUAL_UINT32(110u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(110u, ring.high_water_mark());
}

void test_reset_clears_state() {
    amtis::SpscRingBuffer ring;
    for (uint32_t i = 0; i < 200u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(i);
        TEST_ASSERT_TRUE(ring.try_push(rec));
    }
    while (ring.size_approx() != 0u) {
        amtis::TelemetryRecordV2 out{};
        TEST_ASSERT_TRUE(ring.try_pop(out));
    }
    const amtis::TelemetryRecordV2 extra = make_record(200u);
    TEST_ASSERT_TRUE(ring.try_push(extra));
    for (uint32_t i = 0; i < 1024u; ++i) {
        const amtis::TelemetryRecordV2 rec = make_record(300u + i);
        (void)ring.try_push(rec);
    }
    TEST_ASSERT_TRUE(ring.dropped_count() > 0u);

    ring.reset();
    TEST_ASSERT_EQUAL_UINT32(0u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(0u, ring.high_water_mark());
    TEST_ASSERT_EQUAL_UINT32(0u, ring.dropped_count());

    amtis::TelemetryRecordV2 out{};
    TEST_ASSERT_FALSE(ring.try_pop(out));
    TEST_ASSERT_TRUE(ring.try_push(make_record(0u)));
    TEST_ASSERT_EQUAL_UINT32(1u, ring.size_approx());
    TEST_ASSERT_EQUAL_UINT16(1u, ring.high_water_mark());
}

void test_two_thread_producer_consumer_stress() {
    amtis::SpscRingBuffer ring;
    ring.reset();

    const uint32_t total = 50000u;
    std::atomic<bool> producer_done{false};
    std::atomic<bool> sequence_ok{true};
    std::atomic<uint64_t> consumed{0u};

    std::thread producer([&ring, &producer_done, total]() {
        for (uint32_t i = 0; i < total; ++i) {
            const amtis::TelemetryRecordV2 rec = make_record(i);
            while (!ring.try_push(rec)) {
                std::this_thread::yield();
            }
        }
        producer_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&ring, &producer_done, &sequence_ok, &consumed]() {
        uint64_t expected = 0u;
        bool local_ok = true;
        for (;;) {
            amtis::TelemetryRecordV2 out{};
            if (ring.try_pop(out)) {
                if (out.unix_ms != 1000000ULL + expected) {
                    local_ok = false;
                }
                ++expected;
            } else if (producer_done.load(std::memory_order_acquire) &&
                       ring.size_approx() == 0u) {
                break;
            } else {
                std::this_thread::yield();
            }
        }
        sequence_ok.store(local_ok, std::memory_order_release);
        consumed.store(expected, std::memory_order_release);
    });

    producer.join();
    consumer.join();

    TEST_ASSERT_TRUE(sequence_ok.load());
    TEST_ASSERT_EQUAL_UINT64(static_cast<uint64_t>(total), consumed.load());
    TEST_ASSERT_EQUAL_UINT32(0u, ring.size_approx());
}

void test_mocks_smoke() {
    amtis::test::MockBlockStorage fs;
    TEST_ASSERT_TRUE(fs.begin());

    const uint8_t payload[4] = {1u, 2u, 3u, 4u};
    TEST_ASSERT_TRUE(fs.open_append("rides/a.bin.part"));
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(fs.write(payload, sizeof(payload))));
    TEST_ASSERT_TRUE(fs.sync());
    fs.close();
    TEST_ASSERT_TRUE(fs.exists("rides/a.bin.part"));
    TEST_ASSERT_EQUAL_UINT32(4u,
                             static_cast<uint32_t>(fs.file_size("rides/a.bin.part")));
    TEST_ASSERT_TRUE(fs.rename("rides/a.bin.part", "rides/a.bin"));
    TEST_ASSERT_FALSE(fs.exists("rides/a.bin.part"));
    TEST_ASSERT_TRUE(fs.remove("rides/a.bin"));
    TEST_ASSERT_FALSE(fs.exists("rides/a.bin"));
    fs.set_quota(1024u, 2048u);
    TEST_ASSERT_EQUAL_UINT64(2048u, fs.total_bytes());
    TEST_ASSERT_EQUAL_UINT64(2048u, fs.free_bytes());

    amtis::test::MockClock clk;
    TEST_ASSERT_TRUE(clk.set_wall_unix_ms(1767225600000ULL));
    TEST_ASSERT_EQUAL_UINT64(1767225600000ULL, clk.wall_unix_ms());
    clk.advance_ms(500u);
    TEST_ASSERT_EQUAL_UINT32(500u, clk.monotonic_ms());

    amtis::test::MockUart uart;
    TEST_ASSERT_TRUE(uart.begin(115200u, 1, 2));
    const uint8_t rx[3] = {0xB5u, 0x62u, 0x01u};
    uart.inject_rx(rx, sizeof(rx));
    TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(uart.available()));
    uint8_t rx_back[3] = {};
    TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(uart.read(rx_back, sizeof(rx_back))));
    TEST_ASSERT_EQUAL_MEMORY(rx, rx_back, sizeof(rx));
    TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(uart.write(payload, 3u)));
    TEST_ASSERT_EQUAL_UINT32(3u, static_cast<uint32_t>(uart.tx().size()));

    amtis::test::MockNvsStore nvs;
    TEST_ASSERT_TRUE(nvs.begin());
    TEST_ASSERT_TRUE(nvs.set_u32("boot_count", 7u));
    uint32_t boot = 0u;
    TEST_ASSERT_TRUE(nvs.get_u32("boot_count", boot));
    TEST_ASSERT_EQUAL_UINT32(7u, boot);
    const uint8_t key[4] = {9u, 8u, 7u, 6u};
    TEST_ASSERT_TRUE(nvs.set_blob("hmac_key", key, sizeof(key)));
    uint8_t key_back[8] = {};
    size_t key_len = 0u;
    TEST_ASSERT_TRUE(nvs.get_blob("hmac_key", key_back, sizeof(key_back), key_len));
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(key_len));
    TEST_ASSERT_EQUAL_MEMORY(key, key_back, sizeof(key));
    TEST_ASSERT_TRUE(nvs.commit());

    amtis::test::MockNetworkClient net;
    net.set_canned_response(201, "ACCEPTED");
    TEST_ASSERT_TRUE(net.begin());
    TEST_ASSERT_TRUE(net.connect("home-iot", "psk", 15000u));
    TEST_ASSERT_TRUE(net.is_connected());
    int8_t rssi = 0;
    TEST_ASSERT_TRUE(net.rssi_dbm(rssi));
    TEST_ASSERT_EQUAL_INT8(-57, rssi);
    const amtis::INetworkClient::Header headers[2] = {
        {"X-Device-ID", "90:DA:72:4A:E3:10"},
        {"Content-Type", "application/octet-stream"},
    };
    const uint8_t body[4] = {'A', 'M', 'T', 'S'};
    int32_t status = 0;
    uint8_t resp[32] = {};
    size_t resp_len = 0u;
    TEST_ASSERT_FALSE(net.http_post("https://ingest.invalid/x", nullptr, headers, 2u, body, 4u,
                                    status, resp, sizeof(resp), resp_len));
    TEST_ASSERT_TRUE(net.http_post("https://ingest.invalid/x", "-----BEGIN CERTIFICATE-----",
                                   headers, 2u, body, 4u, status, resp, sizeof(resp),
                                   resp_len));
    TEST_ASSERT_EQUAL_INT32(201, status);
    TEST_ASSERT_EQUAL_UINT32(8u, static_cast<uint32_t>(resp_len));
    TEST_ASSERT_EQUAL_MEMORY("ACCEPTED", resp, 8u);
    TEST_ASSERT_EQUAL_UINT32(2u, static_cast<uint32_t>(net.captured_headers().size()));
    TEST_ASSERT_EQUAL_UINT32(4u, static_cast<uint32_t>(net.captured_body().size()));

    amtis::test::MockTempSensor temp;
    TEST_ASSERT_TRUE(temp.begin());
    temp.set_temp_c(42);
    int8_t celsius = 0;
    TEST_ASSERT_TRUE(temp.read_celsius(celsius));
    TEST_ASSERT_EQUAL_INT8(42, celsius);

    amtis::test::MockStatusLed led;
    TEST_ASSERT_TRUE(led.begin());
    led.set_state(amtis::IStatusLed::LedState::LOGGING);
    led.tick();
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(amtis::IStatusLed::LedState::LOGGING),
                            static_cast<uint8_t>(led.current()));
    TEST_ASSERT_EQUAL_UINT32(1u, led.ticks());

    amtis::test::MockCryptoProvider crypto;
    uint8_t rnd_a[16] = {};
    uint8_t rnd_b[16] = {};
    TEST_ASSERT_TRUE(crypto.random_bytes(rnd_a, sizeof(rnd_a)));
    TEST_ASSERT_TRUE(crypto.random_bytes(rnd_b, sizeof(rnd_b)));
    TEST_ASSERT_TRUE(std::memcmp(rnd_a, rnd_b, sizeof(rnd_a)) != 0);
    amtis::Sha256State st{};
    uint8_t digest[32] = {};
    crypto.sha256_init(st);
    crypto.sha256_update(st, body, sizeof(body));
    crypto.sha256_final(st, digest);
}

} // namespace

void setUp() {}
void tearDown() {}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_empty_boundaries);
    RUN_TEST(test_fill_full_and_drop_accounting);
    RUN_TEST(test_wraparound_over_5000_ops);
    RUN_TEST(test_high_water_and_size_approx);
    RUN_TEST(test_reset_clears_state);
    RUN_TEST(test_two_thread_producer_consumer_stress);
    RUN_TEST(test_mocks_smoke);
    return UNITY_END();
}