#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "domain/audio_simulation.h"
#include "domain/console_line_reader.h"

static char line[AUDIO_SIM_LINE_BYTES + 1U];
static char reply[AUDIO_SIM_REPLY_BYTES];
static char last_configuration[AUDIO_SIM_LINE_BYTES + 1U];

static void request(audio_simulation_t *simulation, const char *text, int64_t now_us) {
    assert(strlen(text) <= AUDIO_SIM_LINE_BYTES);
    strcpy(line, text);
    audio_simulation_request(simulation, line, now_us, true, AUDIO_SIM_END_NONE,
                              reply, sizeof(reply));
}

static void configuration_when(audio_simulation_t *simulation, const app_config_t *config,
                               const char *command, uint32_t session, int64_t now_us,
                               bool connected, audio_sim_end_t inhibition) {
    size_t used = (size_t) snprintf(line, sizeof(line), "AUDIO_SIM 7 %s", command);
    if (session != 0U) {
        used += (size_t) snprintf(line + used, sizeof(line) - used, " session=%u", session);
    }
    for (size_t index = 0; index < app_config_parameter_count(); index++) {
        app_parameter_info_t info = {0};
        char value[64] = {0};
        assert(app_config_parameter_info(index, &info));
        if (info.scope == APP_PARAMETER_SCOPE_PROFILE) {
            assert(app_config_format_value(config, index, value, sizeof(value)));
            used += (size_t) snprintf(line + used, sizeof(line) - used, " %s=%s", info.name, value);
        }
    }
    used += (size_t) snprintf(line + used, sizeof(line) - used,
                             " climb_rate_mps=1 volume=1 sink_enabled=true stationary=false");
    assert(used <= AUDIO_SIM_LINE_BYTES);
    strcpy(last_configuration, line);
    audio_simulation_request(simulation, line, now_us, connected, inhibition,
                              reply, sizeof(reply));
}

static void configuration(audio_simulation_t *simulation, const app_config_t *config,
                          const char *command, uint32_t session, int64_t now_us) {
    configuration_when(simulation, config, command, session, now_us, true, AUDIO_SIM_END_NONE);
}

static void test_atomic_configuration_and_lease(void) {
    audio_simulation_t simulation;
    app_config_t config;
    uint32_t session;
    uint32_t revision;
    int64_t last_contact;

    audio_simulation_init(&simulation);
    app_config_set_defaults(&config);
    request(&simulation, "AUDIO_SIM 1 HELLO version=1", 1);
    assert(strstr(reply, "AUDIO_SIM 1 OK version=1") != NULL);
    request(&simulation, "AUDIO_SIM 1 HELLO version=2", 1);
    assert(strstr(reply, "ERR error=VERSION") != NULL);
    configuration(&simulation, &config, "START", 0, 10000);
    assert(strstr(reply, " OK ") != NULL && simulation.active);
    session = simulation.session;
    revision = simulation.revision;
    last_contact = simulation.last_contact_us;
    request(&simulation, "AUDIO_SIM 8 INPUT session=999 climb_rate_mps=2", 20000);
    assert(strstr(reply, "ERR error=SESSION") != NULL);
    assert(simulation.climb_rate_mps == 1.0f && simulation.last_contact_us == last_contact);
    request(&simulation, "AUDIO_SIM 8 INPUT session=1 climb_rate_mps=NaN", 20000);
    assert(strstr(reply, " ERR ") != NULL);
    request(&simulation, "AUDIO_SIM 8 INPUT session=1 climb_rate_mps=16", 20000);
    assert(strstr(reply, " ERR ") != NULL);
    request(&simulation, "AUDIO_SIM 8 INPUT session=1 climb_rate_mps=2 climb_rate_mps=3", 20000);
    assert(strstr(reply, " ERR ") != NULL);
    strcat(last_configuration, " lift_start_mps=0.2");
    request(&simulation, last_configuration, 20000);
    assert(strstr(reply, "ERR error=INVALID_FIELD") != NULL);
    request(&simulation, "AUDIO_SIM 8 CONFIG session=1 lift_start_mps=5", 20000);
    assert(strstr(reply, "ERR error=INVALID_CONFIG") != NULL);
    config.lift_end_mps = config.lift_start_mps + 1.0f;
    configuration(&simulation, &config, "CONFIG", session, 20000);
    assert(strstr(reply, "ERR error=INVALID_CONFIG") != NULL);
    assert(simulation.revision == revision && simulation.last_contact_us == last_contact);
    request(&simulation, "AUDIO_SIM 8 PING session=1 stationary=true", 20000);
    assert(strstr(reply, " ERR ") != NULL);
    audio_simulation_check(&simulation, 10000 + AUDIO_SIM_LEASE_US - 1, true, AUDIO_SIM_END_NONE);
    assert(simulation.active);
    audio_simulation_check(&simulation, 10000 + AUDIO_SIM_LEASE_US, true, AUDIO_SIM_END_NONE);
    assert(!simulation.active && simulation.end_reason == AUDIO_SIM_END_TIMEOUT);
    request(&simulation, "AUDIO_SIM 9 PING session=1", 2000000);
    assert(strstr(reply, "ERR error=SESSION") != NULL && !simulation.active);
    app_config_set_defaults(&config);
    configuration(&simulation, &config, "START", 0, 2000000);
    assert(simulation.session != session);
    audio_simulation_check(&simulation, 2010000, false, AUDIO_SIM_END_NONE);
    assert(!simulation.active && simulation.end_reason == AUDIO_SIM_END_DISCONNECTED);
    assert(simulation.config.lift_freq_base_hz == 0);
    configuration(&simulation, &config, "START", 0, 3000000);
    audio_simulation_check(&simulation, 3010000, true, AUDIO_SIM_END_STORAGE);
    assert(!simulation.active && simulation.end_reason == AUDIO_SIM_END_STORAGE);
    configuration_when(&simulation, &config, "START", 0, 4000000, true, AUDIO_SIM_END_STARTUP);
    assert(!simulation.active && strstr(reply, "ERR error=STARTUP") != NULL);
    configuration_when(&simulation, &config, "START", 0, 4000000, false, AUDIO_SIM_END_NONE);
    assert(!simulation.active && strstr(reply, "ERR error=DISCONNECTED") != NULL);
}

static void test_runtime_options(void) {
    audio_simulation_t simulation;
    app_config_t config;
    static vario_audio_state_t state;
    vario_audio_command_t command = {0};
    char *stationary;

    audio_simulation_init(&simulation);
    app_config_set_defaults(&config);
    config.audio_mute_when_stationary = true;
    configuration(&simulation, &config, "START", 0, 10000);
    request(&simulation, "AUDIO_SIM 1 INPUT session=1 climb_rate_mps=1.25e0", 11000);
    assert(strstr(reply, " OK ") != NULL && simulation.climb_rate_mps == 1.25f);
    request(&simulation, "AUDIO_SIM 1 INPUT session=1 climb_rate_mps=1e-9999", 11500);
    assert(strstr(reply, " ERR ") != NULL && simulation.climb_rate_mps == 1.25f);
    request(&simulation, "AUDIO_SIM 1 INPUT session=1 climb_rate_mps=0x1p0", 11600);
    assert(strstr(reply, " ERR ") != NULL && simulation.climb_rate_mps == 1.25f);
    stationary = strstr(last_configuration, "stationary=false");
    assert(stationary != NULL);
    strcpy(stationary, "stationary=true");
    request(&simulation, "AUDIO_SIM 1 STOP session=1", 11700);
    request(&simulation, last_configuration, 12000);
    assert(simulation.active && simulation.stationary);
    assert(audio_simulation_render(&simulation, &state, 20000, &command));
    assert(!command.sounding && state.history_count == 0);
    request(&simulation, "AUDIO_SIM 1 STOP session=2", 30000);
    configuration(&simulation, &config, "START", 0, 40000);
    char *volume = strstr(last_configuration, "volume=1");
    assert(volume != NULL);
    volume[7] = '0';
    request(&simulation, "AUDIO_SIM 1 STOP session=3", 41000);
    request(&simulation, last_configuration, 42000);
    assert(simulation.active && !simulation.config.audio_enabled);
    assert(audio_simulation_render(&simulation, &state, 50000, &command));
    assert(!command.sounding);
}

static void test_same_audio_engine_and_history(void) {
    audio_simulation_t simulation;
    app_config_t config;
    static vario_audio_state_t simulated;
    static vario_audio_state_t normal;
    const float rates[] = {-3.0f, -0.5f, 0.0f, 0.15f, 0.25f, 2.5f, 0.18f, -3.0f};

    audio_simulation_init(&simulation);
    app_config_set_defaults(&config);
    config.predictive_buzzer_enabled = true;
    config.audio_climb_rate_average_s = 0.3f;
    configuration(&simulation, &config, "START", 0, 10000);
    vario_audio_reset(&simulated);
    vario_audio_reset(&normal);
    for (size_t index = 0; index < 800; index++) {
        int64_t now = 10000 + (int64_t) index * 10000;
        float rate = rates[index / 100];
        vario_result_t sample = {0};
        vario_audio_command_t expected = {0};
        vario_audio_command_t actual = {0};
        char input[100];

        if (index % 100 == 0) {
            snprintf(input, sizeof(input), "AUDIO_SIM 2 INPUT session=1 climb_rate_mps=%.3f", (double) rate);
            request(&simulation, input, now);
        } else if (index % 25 == 0) {
            request(&simulation, "AUDIO_SIM 3 PING session=1", now);
        }
        audio_simulation_check(&simulation, now, true, AUDIO_SIM_END_NONE);
        assert(audio_simulation_render(&simulation, &simulated, now, &actual));
        sample.timestamp_us = now;
        sample.climb_rate_mps = rate;
        sample.climb_rate_valid = true;
        sample.estimate_valid = true;
        vario_audio_step(&normal, &simulation.config, &sample, now, false, &expected);
        assert(actual.mode == expected.mode);
        assert(actual.frequency_hz == expected.frequency_hz);
        assert(actual.duty_percent == expected.duty_percent);
        assert(actual.amplifier_mode == expected.amplifier_mode);
        assert(actual.sounding == expected.sounding);
        assert(fabsf(simulated.averaged_climb_rate_mps - normal.averaged_climb_rate_mps) < 0.00001f);
    }
    request(&simulation, "AUDIO_SIM 4 PAUSE session=1", 8010000);
    {
        vario_audio_command_t actual = {0};
        assert(audio_simulation_render(&simulation, &simulated, 8020000, &actual));
        assert(!actual.sounding && simulated.history_count == 0);
        configuration(&simulation, &config, "CONFIG", 1, 8030000);
        assert(audio_simulation_render(&simulation, &simulated, 8040000, &actual));
        assert(simulated.history_count == 1);
        request(&simulation, "AUDIO_SIM 4 STOP session=1", 8050000);
        assert(!audio_simulation_render(&simulation, &simulated, 8060000, &actual));
        assert(simulation.end_reason == AUDIO_SIM_END_STOP);
    }
    // All terminal causes discard the session and cannot revive it via CONFIG.
    for (audio_sim_end_t reason = AUDIO_SIM_END_SWITCH; reason <= AUDIO_SIM_END_OUTPUT_ERROR; reason++) {
        configuration(&simulation, &config, "START", 0, 9000000);
        assert(simulation.active);
        audio_simulation_end(&simulation, reason);
        configuration(&simulation, &config, "CONFIG", simulation.next_session, 9010000);
        assert(!simulation.active && simulation.end_reason == reason);
    }
}

static void test_framing(void) {
    console_line_reader_t reader;
    console_line_result_t result;
    console_line_reader_reset(&reader);
    const char *part = "AUDIO_SIM 1 HELLO version=1\r\n";
    unsigned int ready = 0;
    for (size_t index = 0; index < strlen(part); index++) {
        result = console_line_reader_feed(&reader, part[index]);
        if (result == CONSOLE_LINE_READY) ready++;
    }
    assert(ready == 1 && strcmp(reader.line, "AUDIO_SIM 1 HELLO version=1") == 0);
    for (size_t index = 0; index < 129; index++) console_line_reader_feed(&reader, 'x');
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_TOO_LONG);
    for (size_t index = 0; index < 10; index++) console_line_reader_feed(&reader, "AUDIO_SIM "[index]);
    for (size_t index = 10; index < AUDIO_SIM_LINE_BYTES; index++) console_line_reader_feed(&reader, 'x');
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_READY);
    for (size_t index = 0; index <= AUDIO_SIM_LINE_BYTES; index++) console_line_reader_feed(&reader, 'x');
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_TOO_LONG);
    for (size_t index = 0; index < 10; index++) console_line_reader_feed(&reader, part[index]);
    console_line_reader_reset(&reader); // USB connection epoch change.
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_NONE);
    console_line_reader_feed(&reader, '\0');
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_TOO_LONG);
}

int main(void) {
    test_atomic_configuration_and_lease();
    test_same_audio_engine_and_history();
    test_runtime_options();
    test_framing();
    puts("audio simulation tests passed");
    return 0;
}
