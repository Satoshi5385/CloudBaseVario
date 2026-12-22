#pragma once

#include "domain/app_config.h"
#include "domain/app_types.h"

/** Advance through small, medium, large and mute. */
audio_volume_level_t audio_controls_next_volume(audio_volume_level_t current);

/** Prefer an active override. The fallback config may be NULL. */
audio_volume_level_t audio_controls_volume(const system_snapshot_t *system,
                                           const app_config_t *config);

/** Use a quiet notification even when the vario is muted. */
uint32_t audio_controls_notification_mode(audio_volume_level_t volume_level);

/** Apply volume and sink overrides to a local copy of the vario configuration. */
void audio_controls_apply(app_config_t *config, const system_snapshot_t *system);

/** Toggle the effective sink setting, starting from the configured default. */
void audio_controls_toggle_sink(system_snapshot_t *snapshot, bool configured_sink_enabled);
