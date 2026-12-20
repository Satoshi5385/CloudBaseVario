import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
TASK_SOURCE = "\n".join(
    (ROOT / path).read_text(encoding="utf-8")
    for path in ("SRC/app/app_workers.c", "SRC/domain/system_policy.c")
)
POLICY_SOURCE = (ROOT / "SRC/domain/system_policy.c").read_text(
    encoding="utf-8"
)
POLICY_HEADER = (ROOT / "SRC/domain/system_policy.h").read_text(
    encoding="utf-8"
)
RESOURCE_SOURCE = (ROOT / "SRC/app/app_resources.c").read_text(
    encoding="utf-8"
)
RESOURCE_HEADER = (ROOT / "SRC/app/app_resources.h").read_text(
    encoding="utf-8"
)
class SystemSoundPolicyTests(unittest.TestCase):
    def test_switch_debounce_waits_thirty_ms_after_the_edge_sample(self) -> None:
        self.assertIn("SYSTEM_POLICY_SAMPLE_PERIOD_MS UINT32_C(10)", POLICY_HEADER)
        self.assertIn("SYSTEM_POLICY_SWITCH_DEBOUNCE_MS UINT32_C(30)", POLICY_HEADER)
        self.assertIn("button->stable_time_ms = 0U;", POLICY_SOURCE)
        self.assertNotIn(
            "button->stable_time_ms = SYSTEM_POLICY_SAMPLE_PERIOD_MS;",
            POLICY_SOURCE,
        )
        self.assertIn(
            "system_policy_increment_ms(\n            button->stable_time_ms)",
            POLICY_SOURCE,
        )

    def test_button_sound_contract(self) -> None:
        self.assertIn("#define BUTTON_SOUND_HZ UINT32_C(1000)", TASK_SOURCE)
        self.assertIn("#define BUTTON_SOUND_MS UINT32_C(80)", TASK_SOURCE)
        self.assertIn(
            "#define SYSTEM_SOUND_DUTY_PERCENT UINT32_C(50)", TASK_SOURCE
        )
        self.assertIn("{BUTTON_SOUND_HZ, BUTTON_SOUND_MS}", TASK_SOURCE)

    def test_sink_status_sounds_use_one_long_or_two_short_tones(self) -> None:
        request = TASK_SOURCE[
            TASK_SOURCE.index("static void request_sink_status_sound(") :
            TASK_SOURCE.index("static void apply_audio_overrides(")
        ]
        playback = TASK_SOURCE[
            TASK_SOURCE.index("static void play_latest_button_notification(") :
            TASK_SOURCE.index("void app_audio_worker_task(")
        ]
        self.assertIn(".kind = AUDIO_NOTIFICATION_SINK_DISABLED,", request)
        self.assertIn(".frequency_hz = frequency_hz,", request)
        self.assertIn(".repeat_count = 2U,", request)
        self.assertIn(
            "if (sink_enabled) {\n"
            "        request.kind = AUDIO_NOTIFICATION_SINK_ENABLED;\n"
            "        request.repeat_count = 1U;",
            request,
        )
        self.assertIn("#define SINK_ENABLED_SOUND_MS UINT32_C(300)", TASK_SOURCE)
        self.assertIn("{request.frequency_hz, BUTTON_SOUND_MS}", playback)
        self.assertRegex(
            playback,
            r"if \(request.kind == AUDIO_NOTIFICATION_SINK_ENABLED\) \{\s*"
            r"sink_sound_step.duration_ms = SINK_ENABLED_SOUND_MS;\s*\}\s*"
            r"steps = &sink_sound_step;",
        )
        self.assertIn("system_sound_delay(BUTTON_SOUND_SILENCE_MS,", playback)

    def test_notifications_use_a_nonblocking_latest_value_queue(self) -> None:
        self.assertIn(
            "#define BUTTON_SOUND_QUEUE_LENGTH ((UBaseType_t) 1U)",
            RESOURCE_SOURCE,
        )
        self.assertIn(
            "sizeof(audio_notification_request_t)", RESOURCE_SOURCE
        )
        self.assertIn(
            "QueueHandle_t app_resources_button_sound_queue(void);",
            RESOURCE_HEADER,
        )
        self.assertIn("xQueueOverwrite(queue, &request)", TASK_SOURCE)
        self.assertIn("BUTTON_SOUND_SILENCE_MS", TASK_SOURCE)

    def test_selected_volume_prefers_runtime_override(self) -> None:
        function = TASK_SOURCE[
            TASK_SOURCE.index("static audio_volume_level_t selected_volume_level(") :
            TASK_SOURCE.index("static void request_button_sound(")
        ]
        override = function.index("system->volume_override_active")
        config = function.index("app_resources_copy_config(&config)")
        self.assertLess(override, config)
        self.assertIn("return system->volume_level;", function)
        self.assertIn("return config_volume_level(&config);", function)

    def test_system_sound_mute_uses_the_smallest_amplifier_mode(self) -> None:
        function = TASK_SOURCE[
            TASK_SOURCE.index("static uint32_t system_sound_amplifier_mode(") :
            TASK_SOURCE.index("static system_sound_result_t play_system_sound(")
        ]
        self.assertIn(
            "return (uint32_t) volume_level + UINT32_C(1);", function
        )
        self.assertIn(
            "case AUDIO_VOLUME_MUTE:\n"
            "        return (uint32_t) AUDIO_VOLUME_SMALL + UINT32_C(1);",
            function,
        )

    def test_mute_queues_notifications_and_disables_vario_audio(self) -> None:
        requests = TASK_SOURCE[
            TASK_SOURCE.index("static void request_button_sound(") :
            TASK_SOURCE.index("static void apply_audio_overrides(")
        ]
        overrides = TASK_SOURCE[
            TASK_SOURCE.index("static void apply_audio_overrides(") :
            TASK_SOURCE.index("static void toggle_sink_override(")
        ]
        self.assertNotIn("AUDIO_VOLUME_MUTE", requests)
        self.assertEqual(requests.count("xQueueOverwrite(queue, &request)"), 2)
        self.assertIn(
            "if (system->volume_level == AUDIO_VOLUME_MUTE) {\n"
            "            config->audio_enabled = false;",
            overrides,
        )

    def test_sw1_short_release_changes_volume_but_long_hold_does_not(self) -> None:
        self.assertIn("actions->advance_volume = true;", POLICY_SOURCE)
        self.assertIn("!state->sw1_power_off_issued", POLICY_SOURCE)
        self.assertIn("SYSTEM_POLICY_POWER_OFF_HOLD_MS", POLICY_SOURCE)
        self.assertIn("if (switch_actions.advance_volume)", TASK_SOURCE)
        self.assertIn("next_volume_level(snapshot.volume_level)", TASK_SOURCE)

    def test_sw1_switching_to_mute_uses_a_lower_confirmation_tone(self) -> None:
        start = TASK_SOURCE.index("if (switch_actions.advance_volume)")
        end = TASK_SOURCE.index("if (switch_actions.toggle_sink)", start)
        block = TASK_SOURCE[start:end]
        self.assertIn("kind = AUDIO_NOTIFICATION_BUTTON;", block)
        self.assertRegex(
            block,
            r"(?s)next_volume_level\(snapshot.volume_level\).*?"
            r"if \(snapshot.volume_level == AUDIO_VOLUME_MUTE\) \{\s*"
            r"kind = AUDIO_NOTIFICATION_VOLUME_MUTED;\s*\}\s*"
            r"request_button_sound\(kind, snapshot.volume_level, 1U\);",
        )
        self.assertIn("#define SYSTEM_SOUND_LOW_HZ UINT32_C(700)", TASK_SOURCE)
        self.assertRegex(
            TASK_SOURCE,
            r"volume_muted_sound_steps\[\] = \{\s*"
            r"\{SYSTEM_SOUND_LOW_HZ, BUTTON_SOUND_MS\},\s*\};",
        )
        self.assertIn(
            "request.kind == AUDIO_NOTIFICATION_VOLUME_MUTED) {\n"
            "            steps = volume_muted_sound_steps;",
            TASK_SOURCE,
        )

    def test_sw2_toggles_sink_and_requests_the_resulting_status_sound(self) -> None:
        self.assertIn("actions->toggle_sink = true;", POLICY_SOURCE)
        start = TASK_SOURCE.index("if (switch_actions.toggle_sink)")
        end = TASK_SOURCE.index("if (switch_actions.select_next_profile", start)
        block = TASK_SOURCE[start:end]
        toggle = block.index("toggle_sink_override(&snapshot, sink_config.sink_enabled);")
        request = block.index("request_sink_status_sound(")
        self.assertLess(toggle, request)
        self.assertIn("app_resources_copy_config(&sink_config)", block)
        self.assertRegex(
            block,
            r"request_sink_status_sound\(selected_volume_level\(&snapshot\),\s*"
            r"snapshot.sink_enabled_override,\s*sink_config.sink_freq_start_hz\);",
        )

    def test_sw3_selects_profile_and_preserves_calibration_hold(self) -> None:
        self.assertGreaterEqual(
            POLICY_SOURCE.count("actions->select_next_profile = true;"), 2
        )
        self.assertIn("SYSTEM_POLICY_IMU_SKIP_HOLD_MS", POLICY_SOURCE)
        self.assertIn("if (switch_actions.request_calibration_skip)", TASK_SOURCE)
        self.assertIn("APP_EVENT_IMU_ACCEL_CALIBRATION_SKIP_REQUEST", TASK_SOURCE)
        self.assertRegex(
            TASK_SOURCE,
            r"request_button_sound\(AUDIO_NOTIFICATION_BUTTON,\s*"
            r"selected_volume_level\(snapshot\),\s*snapshot->parameter_number\);",
        )

    def test_audio_task_prioritizes_system_and_button_sounds(self) -> None:
        audio_task = TASK_SOURCE[
            TASK_SOURCE.index("void app_audio_worker_task(void *context)") :
            TASK_SOURCE.index("static uint32_t shutdown_remaining_ms")
        ]
        stop = audio_task.index("if (app_stop_requested())")
        fatal = audio_task.index("if (app_fatal_state())")
        button = audio_task.index("xQueueReceive(button_sound_queue", fatal)
        vario = audio_task.index("vario_audio_step(", button)
        self.assertLess(stop, fatal)
        self.assertLess(fatal, button)
        self.assertLess(button, vario)
        self.assertIn("play_latest_button_notification(", audio_task)
        self.assertIn("APP_EVENT_FATAL_STATE", TASK_SOURCE)
        self.assertIn("vario_audio_reset(&audio_state);", audio_task)
        self.assertNotIn("APP_EVENT_STARTUP_SOUND_", TASK_SOURCE)
        self.assertNotIn("APP_EVENT_STARTUP_SOUND_", RESOURCE_HEADER)

    def test_playback_uses_the_shared_system_sound_volume_mapping(self) -> None:
        playback = TASK_SOURCE[
            TASK_SOURCE.index("static system_sound_result_t play_system_sound(") :
            TASK_SOURCE.index("static uint32_t shutdown_remaining_ms(")
        ]
        self.assertIn("system_sound_amplifier_mode(volume_level)", playback)
        self.assertIn("0U, false, volume_level, &output_error);", playback)
        self.assertIn("request.volume_level, NULL)", playback)
        self.assertIn("selected_volume_level(&system), NULL);", playback)

if __name__ == "__main__":
    unittest.main()
