#include "domain/audio_controls.h"

#include <stddef.h>

static audio_volume_level_t config_volume_level(
    const app_config_t *config) {
    if (config == NULL || !config->audio_enabled) {
        return AUDIO_VOLUME_MUTE;
    }
    switch (config->audio_amp_mode) {
    case 2U:
        return AUDIO_VOLUME_MEDIUM;
    case 3U:
        return AUDIO_VOLUME_LARGE;
    case 1U:
    default:
        return AUDIO_VOLUME_SMALL;
    }
}

audio_volume_level_t audio_controls_volume(const system_snapshot_t *system,
                                           const app_config_t *config) {
    if (system != NULL && system->volume_override_active) {
        switch (system->volume_level) {
        case AUDIO_VOLUME_SMALL:
        case AUDIO_VOLUME_MEDIUM:
        case AUDIO_VOLUME_LARGE:
        case AUDIO_VOLUME_MUTE:
            return system->volume_level;
        default:
            return AUDIO_VOLUME_MUTE;
        }
    }
    return config_volume_level(config);
}

audio_volume_level_t audio_controls_next_volume(audio_volume_level_t current) {
    switch (current) {
    case AUDIO_VOLUME_SMALL:
        return AUDIO_VOLUME_MEDIUM;
    case AUDIO_VOLUME_MEDIUM:
        return AUDIO_VOLUME_LARGE;
    case AUDIO_VOLUME_LARGE:
        return AUDIO_VOLUME_MUTE;
    case AUDIO_VOLUME_MUTE:
    default:
        return AUDIO_VOLUME_SMALL;
    }
}

uint32_t audio_controls_notification_mode(audio_volume_level_t volume_level) {
    switch (volume_level) {
    case AUDIO_VOLUME_MUTE:
        return (uint32_t) AUDIO_VOLUME_SMALL + UINT32_C(1);
    case AUDIO_VOLUME_SMALL:
    case AUDIO_VOLUME_MEDIUM:
    case AUDIO_VOLUME_LARGE:
        return (uint32_t) volume_level + UINT32_C(1);
    default:
        return 0U;
    }
}

void audio_controls_apply(app_config_t *config, const system_snapshot_t *system) {
    if (config == NULL || system == NULL) {
        return;
    }
    if (system->volume_override_active) {
        if (system->volume_level == AUDIO_VOLUME_MUTE) {
            config->audio_enabled = false;
        } else {
            config->audio_enabled = true;
            config->audio_amp_mode =
                (uint32_t) system->volume_level + UINT32_C(1);
        }
    }
    if (system->sink_override_active) {
        config->sink_enabled = system->sink_enabled_override;
    }
}

void audio_controls_toggle_sink(system_snapshot_t *snapshot, bool configured_sink_enabled) {
    bool current;

    if (snapshot == NULL) {
        return;
    }
    current = snapshot->sink_enabled_override;
    if (!snapshot->sink_override_active) {
        current = configured_sink_enabled;
    }
    snapshot->sink_enabled_override = !current;
    snapshot->sink_override_active = true;
}
