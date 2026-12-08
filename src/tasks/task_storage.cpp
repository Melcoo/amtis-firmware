#include "task_context.h"

#if defined(ESP_PLATFORM)

#include <cstdint>

#include <esp_task_wdt.h>

namespace amtis {
namespace {

constexpr uint32_t kDrainAllRecords = static_cast<uint32_t>(SpscRingBuffer::kCapacity);
constexpr uint32_t kDrainPerCycle = 64u;

bool lock_storage(AmtisRuntime& rt) noexcept {
    if (rt.storage_mutex == nullptr) {
        return false;
    }
    return xSemaphoreTake(rt.storage_mutex, pdMS_TO_TICKS(2000)) == pdTRUE;
}

void unlock_storage(AmtisRuntime& rt) noexcept {
    if (rt.storage_mutex != nullptr) {
        (void)xSemaphoreGive(rt.storage_mutex);
    }
}

void drain_diag(AmtisRuntime& rt) noexcept {
    DiagRecordV2 rec;
    while (rt.diag_mailbox != nullptr &&
           xQueueReceive(rt.diag_mailbox, &rec, 0) == pdTRUE) {
        if (rt.recorder.is_recording()) {
            (void)rt.recorder.append_diag(rec);
        }
        (void)esp_task_wdt_reset();
    }
}

void drain_ring(AmtisRuntime& rt, uint32_t max_records) noexcept {
    TelemetryRecordV2 rec;
    uint32_t count = 0u;
    while (count < max_records && rt.ring.try_pop(rec)) {
        if (rt.recorder.is_recording()) {
            (void)rt.recorder.append_telemetry(rec);
        }
        ++count;
        if ((count & 0x0Fu) == 0u) {
            (void)esp_task_wdt_reset();
        }
    }
}

bool start_ride(AmtisRuntime& rt, uint64_t start_unix_ms) noexcept {
    if (!rt.storage_ready.load()) {
        return false;
    }
    if (start_unix_ms == 0u) {
        start_unix_ms = rt.clock.wall_unix_ms();
    }
    const RuntimeSettings& s = settings();
    return rt.recorder.start_ride(s.mac, s.boot_count, start_unix_ms, s.fw_git_hash,
                                  rt.boot_temp_c.load());
}

void handle_cmd(AmtisRuntime& rt, const StorageCmd& cmd) noexcept {
    switch (static_cast<StorageCmdType>(cmd.type)) {
        case StorageCmdType::START_RIDE: {
            const bool ok = rt.recorder.is_recording() || start_ride(rt, cmd.arg);
            if (ok) {
                rt.storage_paused.store(false);
            }
            storage_ack(cmd.id, ok);
            break;
        }
        case StorageCmdType::CLOSE_AND_YIELD: {
            drain_diag(rt);
            drain_ring(rt, kDrainAllRecords);
            (void)esp_task_wdt_reset();
            const int8_t max_temp = static_cast<int8_t>(cmd.arg & 0xFFu);
            bool ok = true;
            if (rt.recorder.is_recording()) {
                ok = rt.recorder.close_ride(max_temp);
            }
            (void)esp_task_wdt_reset();
            if (ok) {
                rt.storage_paused.store(true);
            }
            storage_ack(cmd.id, ok);
            break;
        }
        case StorageCmdType::RESUME_LOGGING: {
            rt.storage_paused.store(false);
            storage_ack(cmd.id, true);
            break;
        }
        case StorageCmdType::REMOUNT_STORAGE: {
            if (rt.recorder.is_recording()) {
                drain_ring(rt, kDrainAllRecords);
                (void)esp_task_wdt_reset();
                (void)rt.recorder.close_ride(rt.max_temp_c.load());
            }
            const bool ok = rt.storage.begin();
            (void)esp_task_wdt_reset();
            rt.storage_ready.store(ok);
            if (ok) {
                const RecoveryStats recovered =
                    rt.recorder.recover_orphaned_parts("/", rt.boot_temp_c.load());
                rt.diag_state.parts_recovered += recovered.promoted;
                rt.diag_state.parts_discarded += recovered.discarded;
                (void)esp_task_wdt_reset();
                (void)rt.recorder.run_storage_gc("/");
                (void)esp_task_wdt_reset();
                rt.storage_paused.store(false);
            } else {
                rt.storage_paused.store(true);
            }
            storage_ack(cmd.id, ok);
            break;
        }
        default:
            storage_ack(cmd.id, false);
            break;
    }
}

} // namespace

void task_storage_entry(void* arg) noexcept {
    (void)arg;
    AmtisRuntime& rt = runtime();

    const bool boot_locked = lock_storage(rt);
    const bool mounted = rt.storage.begin();
    rt.storage_ready.store(mounted);
    if (mounted) {
        const RecoveryStats recovered =
            rt.recorder.recover_orphaned_parts("/", rt.boot_temp_c.load());
        rt.diag_state.parts_recovered += recovered.promoted;
        rt.diag_state.parts_discarded += recovered.discarded;
        (void)rt.recorder.run_storage_gc("/");
    }
    if (boot_locked) {
        unlock_storage(rt);
    }
    (void)esp_task_wdt_add(nullptr);

    for (;;) {
        (void)esp_task_wdt_reset();
        const bool paused = rt.storage_paused.load();

        StorageCmd cmd{};
        const TickType_t wait = paused ? pdMS_TO_TICKS(100) : 0;
        if (rt.storage_cmd_queue != nullptr &&
            xQueueReceive(rt.storage_cmd_queue, &cmd, wait) == pdTRUE) {
            if (lock_storage(rt)) {
                handle_cmd(rt, cmd);
                unlock_storage(rt);
            } else {
                storage_ack(cmd.id, false);
            }
        }

        if (!rt.storage_paused.load()) {
            if (lock_storage(rt)) {
                drain_diag(rt);
                drain_ring(rt, kDrainPerCycle);
                if (rt.recorder.is_recording()) {
                    (void)rt.recorder.poll_sync();
                }
                unlock_storage(rt);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

} // namespace amtis

#endif // ESP_PLATFORM
