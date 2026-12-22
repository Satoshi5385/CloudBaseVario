#include <assert.h>
#include <stdio.h>

#include "domain/audio_controls.h"

static void test_volume_cycle_and_mute(void) {
    system_snapshot_t snapshot = {
        .volume_override_active = true,
        .volume_level = AUDIO_VOLUME_SMALL,
    };
    app_config_t config = {.audio_enabled = false};
    const audio_volume_level_t levels[] = {
        AUDIO_VOLUME_MEDIUM, AUDIO_VOLUME_LARGE, AUDIO_VOLUME_MUTE, AUDIO_VOLUME_SMALL,
    };
    const uint32_t notification_modes[] = {2U, 3U, 1U, 1U};

    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        snapshot.volume_level = audio_controls_next_volume(snapshot.volume_level);
        assert(snapshot.volume_level == levels[i]);
        assert(audio_controls_volume(&snapshot, NULL) == levels[i]);
        assert(audio_controls_notification_mode(levels[i]) == notification_modes[i]);
        audio_controls_apply(&config, &snapshot);
        assert(config.audio_enabled == (levels[i] != AUDIO_VOLUME_MUTE));
        if (config.audio_enabled) {
            assert(config.audio_amp_mode == notification_modes[i]);
        }
    }
}

static void test_config_fallback_and_override(void) {
    system_snapshot_t snapshot = {0};
    app_config_t config = {.audio_enabled = true, .audio_amp_mode = 3U, .sink_enabled = true};

    assert(audio_controls_volume(&snapshot, &config) == AUDIO_VOLUME_LARGE);
    audio_controls_apply(&config, &snapshot);
    assert(config.audio_enabled && config.audio_amp_mode == 3U && config.sink_enabled);
    config.audio_enabled = false;
    assert(audio_controls_volume(&snapshot, &config) == AUDIO_VOLUME_MUTE);
    snapshot.volume_override_active = true;
    snapshot.volume_level = AUDIO_VOLUME_MEDIUM;
    assert(audio_controls_volume(&snapshot, &config) == AUDIO_VOLUME_MEDIUM);
    snapshot.volume_level = (audio_volume_level_t) 99;
    assert(audio_controls_volume(&snapshot, &config) == AUDIO_VOLUME_MUTE);
    assert(audio_controls_notification_mode(snapshot.volume_level) == 0U);
}

static void test_sink_toggle_uses_config_only_until_first_override(void) {
    system_snapshot_t snapshot = {0};
    app_config_t config = {.sink_enabled = true};

    audio_controls_toggle_sink(&snapshot, true);
    audio_controls_apply(&config, &snapshot);
    assert(!config.sink_enabled);
    audio_controls_toggle_sink(&snapshot, true);
    audio_controls_apply(&config, &snapshot);
    assert(config.sink_enabled);
}

int main(void) {
    test_volume_cycle_and_mute();
    test_config_fallback_and_override();
    test_sink_toggle_uses_config_only_until_first_override();
    puts("audio controls tests passed");
    return 0;
}
