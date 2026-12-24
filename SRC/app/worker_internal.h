#pragma once

#include "app/app_workers.h"
#include "domain/system_policy.h"
#include "platform/watchdog_service.h"

#define SYSTEM_SAMPLE_PERIOD_MS SYSTEM_POLICY_SAMPLE_PERIOD_MS
#define SYSTEM_SOUND_LOW_MS UINT32_C(180)
#define SYSTEM_SOUND_SILENCE_MS UINT32_C(80)
#define SYSTEM_SOUND_HIGH_MS UINT32_C(120)
#define SHUTDOWN_SOUND_TOTAL_MS (SYSTEM_SOUND_HIGH_MS + SYSTEM_SOUND_SILENCE_MS + SYSTEM_SOUND_LOW_MS)

/** Check the coordinated shutdown request. */
bool app_stop_requested(void);
/** Check fatal state, including missing event resources. */
bool app_fatal_state(void);
/** Queue a diagnostic with the current timestamp. */
void post_runtime_diagnostic(diagnostic_event_type_t type,
                             esp_err_t detail);
/** Register the current task or signal fatal startup failure. */
bool register_critical_watchdog(watchdog_actor_t actor,
                                const char *task_name);
/** Feed only a registered actor. */
void feed_critical_watchdog(watchdog_actor_t actor,
                            bool watchdog_registered);
/** Unregister the current actor and clear its local flag. */
void unregister_critical_watchdog(watchdog_actor_t actor,
                                  bool *watchdog_registered);
/** Acknowledge shutdown and terminate the current task. */
void acknowledge_and_delete(EventBits_t acknowledgement_bit);
/** Increment a diagnostic counter without wrapping. */
void add_saturating_u32(uint32_t *counter, uint32_t increment);
/** Render lifecycle state using the latest sensor snapshot. */
void set_lifecycle_leds(uint32_t elapsed_ms, uint32_t sw1_hold_ms,
                        bool external_power_present,
                        bool battery_valid, float battery_voltage_v);
/** Resolve the volume override or current configuration. */
audio_volume_level_t selected_volume_level(
    const system_snapshot_t *system);
/** Enter the system task safe-stop loop after the power hold is released. */
void enter_runtime_safe_stop(bool safe_sleep_enabled);
/** Coordinate worker shutdown before releasing power hold. */
void request_power_off(system_snapshot_t *snapshot);
/** Read the sensor-owned startup retry counter for diagnostics. */
uint32_t sensor_worker_startup_retries(void);
