#include "domain/audio_simulation.h"

#include <float.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define AUDIO_SIM_PROFILE_BITS 64U
#define AUDIO_SIM_RUNTIME_ALL UINT32_C(15)
#define AUDIO_SIM_RUNTIME_RATE UINT32_C(1)
#define AUDIO_SIM_RUNTIME_VOLUME UINT32_C(2)
#define AUDIO_SIM_RUNTIME_SINK UINT32_C(4)
#define AUDIO_SIM_RUNTIME_STATIONARY UINT32_C(8)
#define AUDIO_SIM_MAX_VOLUME UINT32_C(3)
#define AUDIO_SIM_SMALL_VOLUME UINT32_C(1)
#define AUDIO_SIM_SIGNIFICAND_DIGITS UINT32_C(17)
#define AUDIO_SIM_MAX_DECIMAL_EXPONENT UINT32_C(10000)
#define AUDIO_SIM_MILLI_PER_MPS UINT32_C(1000)

/* Parsing candidates live on the serialized console transaction's stack. */
typedef struct {
    app_config_t config;
    float rate_mps;
    bool stationary;
    uint32_t runtime_seen;
    uint32_t session;
    bool session_seen;
    uint64_t profile_seen;
} audio_sim_candidate_t;

/* Precondition: cursor points to a non-null, mutable NUL-terminated buffer. */
static char *next_token(char **cursor) {
    char *token = *cursor;

    while (*token == ' ' || *token == '\t') {
        token++;
    }
    if (*token == '\0') {
        *cursor = token;
        return NULL;
    }
    *cursor = token;
    while (**cursor != '\0' && **cursor != ' ' && **cursor != '\t') {
        (*cursor)++;
    }
    if (**cursor != '\0') {
        **cursor = '\0';
        (*cursor)++;
    }
    return token;
}

/* Precondition: text and value are non-null transaction-local pointers. */
static bool parse_uint(const char *text, uint32_t *value) {
    uint64_t parsed = 0U;

    if (*text == '\0') {
        return false;
    }
    for (const char *digit = text; *digit != '\0'; digit++) {
        if (*digit < '0' || *digit > '9') {
            return false;
        }
        parsed = parsed * UINT64_C(10) + (uint64_t) (*digit - '0');
        if (parsed > UINT32_MAX) {
            return false;
        }
    }
    *value = (uint32_t) parsed;
    return true;
}

/* Precondition: text and value are non-null transaction-local pointers. */
static bool parse_float(const char *text, float *value) {
    const char *cursor = text;
    double significand = 0.0;
    double scaled = 0.0;
    uint32_t significant_digits = 0U;
    uint32_t explicit_exponent = 0U;
    int32_t decimal_exponent = 0;
    bool negative = false;
    bool exponent_negative = false;
    bool fractional = false;
    bool digit_seen = false;

    /* newlib strtof/dtoa may allocate. Parse decimal/scientific notation here
     * with bounded arithmetic and enough precision for the float destination.
     */
    if (*cursor == '-' || *cursor == '+') {
        negative = *cursor == '-';
        cursor++;
    }
    while ((*cursor >= '0' && *cursor <= '9') || *cursor == '.') {
        if (*cursor == '.') {
            if (fractional) {
                return false;
            }
            fractional = true;
        } else {
            uint32_t digit = (uint32_t) (*cursor - '0');

            digit_seen = true;
            if (fractional) {
                decimal_exponent--;
            }
            if (significant_digits < AUDIO_SIM_SIGNIFICAND_DIGITS) {
                significand = significand * 10.0 + (double) digit;
                if (significand != 0.0) {
                    significant_digits++;
                }
            } else {
                decimal_exponent++;
            }
        }
        cursor++;
    }
    if (!digit_seen) {
        return false;
    }
    if (*cursor == 'e' || *cursor == 'E') {
        cursor++;
        if (*cursor == '-' || *cursor == '+') {
            exponent_negative = *cursor == '-';
            cursor++;
        }
        digit_seen = false;
        while (*cursor >= '0' && *cursor <= '9') {
            digit_seen = true;
            explicit_exponent = explicit_exponent * UINT32_C(10) + (uint32_t) (*cursor - '0');
            if (explicit_exponent > AUDIO_SIM_MAX_DECIMAL_EXPONENT) {
                return false;
            }
            cursor++;
        }
        if (!digit_seen) {
            return false;
        }
    }
    if (*cursor != '\0') {
        return false;
    }
    if (exponent_negative) {
        decimal_exponent -= (int32_t) explicit_exponent;
    } else {
        decimal_exponent += (int32_t) explicit_exponent;
    }
    if (significand != 0.0) {
        scaled = significand * pow(10.0, (double) decimal_exponent);
        if (!isfinite(scaled) || fabs(scaled) > FLT_MAX || fabs(scaled) < FLT_MIN) {
            return false;
        }
    }
    if (negative) {
        scaled = -scaled;
    }
    *value = (float) scaled;
    return true;
}

/* Precondition: text and value are non-null transaction-local pointers. */
static bool parse_bool(const char *text, bool *value) {
    if (strcmp(text, "true") == 0) {
        *value = true;
    } else if (strcmp(text, "false") == 0) {
        *value = false;
    } else {
        return false;
    }
    return true;
}

static uint64_t profile_mask(void) {
    uint64_t mask = 0U;

    for (size_t index = 0U; index < app_config_parameter_count(); index++) {
        app_parameter_info_t info = {0};

        if (index >= AUDIO_SIM_PROFILE_BITS) {
            return 0U;
        }
        if (app_config_parameter_info(index, &info) && info.scope == APP_PARAMETER_SCOPE_PROFILE) {
            mask |= UINT64_C(1) << index;
        }
    }
    return mask;
}

/* Precondition: candidate, key, and text are non-null transaction-local values. */
static bool assign_profile(audio_sim_candidate_t *candidate, const char *key, const char *text) {
    for (size_t index = 0U; index < app_config_parameter_count(); index++) {
        app_parameter_info_t info = {0};
        app_parameter_value_t value = {0};

        if (index >= AUDIO_SIM_PROFILE_BITS || !app_config_parameter_info(index, &info) ||
            info.scope != APP_PARAMETER_SCOPE_PROFILE || strcmp(info.name, key) != 0) {
            continue;
        }
        if ((candidate->profile_seen & (UINT64_C(1) << index)) != 0U) {
            return false;
        }
        if (info.type == APP_PARAMETER_BOOL) {
            if (!parse_bool(text, &value.boolean)) {
                return false;
            }
        } else if (info.type == APP_PARAMETER_UINT32) {
            if (!parse_uint(text, &value.uint32)) {
                return false;
            }
        } else if (info.type == APP_PARAMETER_FLOAT) {
            if (!parse_float(text, &value.real)) {
                return false;
            }
        } else {
            return false;
        }
        if (!app_config_assign_value(&candidate->config, key, info.type, value)) {
            return false;
        }
        candidate->profile_seen |= UINT64_C(1) << index;
        return true;
    }
    return false;
}

/* Precondition: candidate and mutable token are non-null transaction-local values. */
static bool assign_field(audio_sim_candidate_t *candidate, char *token, bool complete) {
    char *value = strchr(token, '=');
    uint32_t bit = 0U;

    if (value == NULL) {
        return false;
    }
    *value = '\0';
    value++;
    if (strcmp(token, "session") == 0) {
        if (candidate->session_seen || !parse_uint(value, &candidate->session)) {
            return false;
        }
        candidate->session_seen = true;
        return true;
    }
    if (strcmp(token, "climb_rate_mps") == 0) {
        bit = AUDIO_SIM_RUNTIME_RATE;
        if (!parse_float(value, &candidate->rate_mps) ||
            fabsf(candidate->rate_mps) > AUDIO_SIM_RATE_LIMIT_MPS) {
            return false;
        }
    } else if (complete && strcmp(token, "volume") == 0) {
        uint32_t volume = 0U;

        bit = AUDIO_SIM_RUNTIME_VOLUME;
        if (!parse_uint(value, &volume) || volume > AUDIO_SIM_MAX_VOLUME) {
            return false;
        }
        candidate->config.audio_enabled = volume != 0U;
        candidate->config.audio_amp_mode = volume;
        if (volume == 0U) {
            candidate->config.audio_amp_mode = AUDIO_SIM_SMALL_VOLUME;
        }
    } else if (complete && strcmp(token, "sink_enabled") == 0) {
        bit = AUDIO_SIM_RUNTIME_SINK;
        if (!parse_bool(value, &candidate->config.sink_enabled)) {
            return false;
        }
    } else if (complete && strcmp(token, "stationary") == 0) {
        bit = AUDIO_SIM_RUNTIME_STATIONARY;
        if (!parse_bool(value, &candidate->stationary)) {
            return false;
        }
    } else if (complete) {
        return assign_profile(candidate, token, value);
    } else {
        return false;
    }
    if ((candidate->runtime_seen & bit) != 0U) {
        return false;
    }
    candidate->runtime_seen |= bit;
    return true;
}

const char *audio_simulation_end_name(audio_sim_end_t reason) {
    switch (reason) {
    case AUDIO_SIM_END_NONE:
        return "NONE";
    case AUDIO_SIM_END_STOP:
        return "STOP";
    case AUDIO_SIM_END_DISCONNECTED:
        return "DISCONNECTED";
    case AUDIO_SIM_END_TIMEOUT:
        return "TIMEOUT";
    case AUDIO_SIM_END_SWITCH:
        return "SWITCH";
    case AUDIO_SIM_END_STORAGE:
        return "STORAGE";
    case AUDIO_SIM_END_SHUTDOWN:
        return "SHUTDOWN";
    case AUDIO_SIM_END_FATAL:
        return "FATAL";
    case AUDIO_SIM_END_STARTUP:
        return "STARTUP";
    case AUDIO_SIM_END_OUTPUT_ERROR:
        return "OUTPUT_ERROR";
    default:
        return "UNKNOWN";
    }
}

void audio_simulation_init(audio_simulation_t *simulation) {
    if (simulation != NULL) {
        memset(simulation, 0, sizeof(*simulation));
    }
}

void audio_simulation_end(audio_simulation_t *simulation, audio_sim_end_t reason) {
    if (simulation != NULL && simulation->active) {
        uint32_t next_session = simulation->next_session;

        memset(simulation, 0, sizeof(*simulation));
        simulation->next_session = next_session;
        simulation->end_reason = reason;
    }
}

void audio_simulation_check(audio_simulation_t *simulation, int64_t now_us, bool connected,
                            audio_sim_end_t inhibition) {
    if (simulation == NULL || !simulation->active) {
        return;
    }
    if (inhibition != AUDIO_SIM_END_NONE) {
        audio_simulation_end(simulation, inhibition);
    } else if (!connected) {
        audio_simulation_end(simulation, AUDIO_SIM_END_DISCONNECTED);
    } else if (now_us < simulation->last_contact_us ||
               now_us - simulation->last_contact_us >= AUDIO_SIM_LEASE_US) {
        audio_simulation_end(simulation, AUDIO_SIM_END_TIMEOUT);
    }
}

void audio_simulation_status(const audio_simulation_t *simulation, char *text, size_t text_size) {
    const char *state = "IDLE";
    const char *average_sign = "";
    int32_t average_milli_mps = 0;
    uint32_t magnitude_milli_mps = 0U;

    if (simulation == NULL || text == NULL || text_size == 0U) {
        return;
    }
    if (simulation->active) {
        state = "PLAYING";
        if (simulation->paused) {
            state = "PAUSED";
        }
    }
    /* Virtual samples are bounded to +/-15 m/s, so this conversion fits int32.
     * Integer formatting avoids newlib's allocating floating-point formatter.
     */
    average_milli_mps =
        (int32_t) lroundf(simulation->averaged_climb_rate_mps * (float) AUDIO_SIM_MILLI_PER_MPS);
    if (average_milli_mps < 0) {
        average_sign = "-";
        average_milli_mps = -average_milli_mps;
    }
    magnitude_milli_mps = (uint32_t) average_milli_mps;
    (void) snprintf(
        text, text_size,
        "state=%s session=%" PRIu32 " reason=%s revision=%" PRIu32 " applied_revision=%" PRIu32
        " mode=%u frequency_hz=%" PRIu32 " sounding=%u average_mps=%s%" PRIu32 ".%03" PRIu32,
        state, simulation->session, audio_simulation_end_name(simulation->end_reason),
        simulation->revision, simulation->applied_revision, (unsigned int) simulation->output.mode,
        simulation->output.frequency_hz, (unsigned int) simulation->output.sounding, average_sign,
        magnitude_milli_mps / AUDIO_SIM_MILLI_PER_MPS,
        magnitude_milli_mps % AUDIO_SIM_MILLI_PER_MPS);
}

void audio_simulation_request(audio_simulation_t *simulation, char *line, int64_t now_us,
                              bool connected, audio_sim_end_t inhibition, char *reply,
                              size_t reply_size) {
    char *cursor = line;
    char *prefix = NULL;
    char *id_text = NULL;
    char *command = NULL;
    char *token = NULL;
    uint32_t request_id = 0U;
    const char *error = NULL;
    bool complete = false;
    audio_sim_candidate_t candidate = {0};
    char status[AUDIO_SIM_REPLY_BYTES / 2U] = {0};

    if (simulation == NULL || line == NULL || reply == NULL || reply_size == 0U) {
        return;
    }
    audio_simulation_check(simulation, now_us, connected, inhibition);
    app_config_set_defaults(&candidate.config);
    prefix = next_token(&cursor);
    id_text = next_token(&cursor);
    command = next_token(&cursor);
    if (prefix == NULL || strcmp(prefix, "AUDIO_SIM") != 0 || id_text == NULL ||
        !parse_uint(id_text, &request_id) || command == NULL) {
        error = "INVALID_REQUEST";
    } else if (strcmp(command, "HELLO") == 0) {
        token = next_token(&cursor);
        if (token == NULL || strcmp(token, "version=1") != 0 || next_token(&cursor) != NULL) {
            error = "VERSION";
        }
    } else {
        complete = strcmp(command, "START") == 0 || strcmp(command, "CONFIG") == 0;
        token = next_token(&cursor);
        while (token != NULL && error == NULL) {
            if (!assign_field(&candidate, token, complete)) {
                error = "INVALID_FIELD";
            }
            token = next_token(&cursor);
        }
        if (error == NULL && complete &&
            (candidate.runtime_seen != AUDIO_SIM_RUNTIME_ALL || candidate.profile_seen == 0U ||
             candidate.profile_seen != profile_mask() || !app_config_validate(&candidate.config))) {
            error = "INVALID_CONFIG";
        }
        if (error == NULL && strcmp(command, "START") == 0) {
            if (candidate.session_seen) {
                error = "INVALID_FIELD";
            } else if (!connected) {
                error = "DISCONNECTED";
            } else if (inhibition != AUDIO_SIM_END_NONE) {
                error = audio_simulation_end_name(inhibition);
            } else if (simulation->active) {
                error = "BUSY";
            } else if (simulation->next_session == UINT32_MAX) {
                error = "SESSION_EXHAUSTED";
            } else {
                simulation->next_session++;
                simulation->session = simulation->next_session;
                simulation->active = true;
                simulation->revision = 1U;
                simulation->end_reason = AUDIO_SIM_END_NONE;
            }
        } else if (error == NULL && (!candidate.session_seen || !simulation->active ||
                                     candidate.session != simulation->session)) {
            error = "SESSION";
        }
        if (error == NULL) {
            if (complete) {
                simulation->config = candidate.config;
                simulation->stationary = candidate.stationary;
                simulation->climb_rate_mps = candidate.rate_mps;
                simulation->paused = false;
                simulation->revision++;
            } else if (strcmp(command, "INPUT") == 0 &&
                       candidate.runtime_seen == AUDIO_SIM_RUNTIME_RATE) {
                simulation->climb_rate_mps = candidate.rate_mps;
            } else if (candidate.runtime_seen != 0U) {
                error = "INVALID_FIELD";
            } else if (strcmp(command, "PAUSE") == 0) {
                simulation->paused = true;
                simulation->revision++;
                memset(&simulation->output, 0, sizeof(simulation->output));
                simulation->averaged_climb_rate_mps = 0.0f;
            } else if (strcmp(command, "STOP") == 0) {
                audio_simulation_end(simulation, AUDIO_SIM_END_STOP);
            } else if (strcmp(command, "PING") != 0) {
                error = "COMMAND";
            }
            if (error == NULL && simulation->active) {
                simulation->last_contact_us = now_us;
            }
        }
    }
    audio_simulation_status(simulation, status, sizeof(status));
    if (error != NULL) {
        (void) snprintf(reply, reply_size, "AUDIO_SIM %" PRIu32 " ERR error=%s %s\r\n", request_id,
                        error, status);
    } else {
        (void) snprintf(reply, reply_size, "AUDIO_SIM %" PRIu32 " OK version=%" PRIu32 " %s\r\n",
                        request_id, AUDIO_SIM_PROTOCOL_VERSION, status);
    }
}

bool audio_simulation_render(audio_simulation_t *simulation, vario_audio_state_t *audio_state,
                             int64_t now_us, vario_audio_command_t *command) {
    vario_result_t sample = {0};

    if (simulation == NULL || audio_state == NULL || command == NULL || !simulation->active) {
        return false;
    }
    if (simulation->applied_revision != simulation->revision) {
        vario_audio_reset(audio_state);
        simulation->applied_revision = simulation->revision;
    }
    memset(command, 0, sizeof(*command));
    if (!simulation->paused) {
        sample.timestamp_us = now_us;
        sample.climb_rate_mps = simulation->climb_rate_mps;
        sample.climb_rate_valid = true;
        sample.estimate_valid = true;
        vario_audio_step(audio_state, &simulation->config, &sample, now_us, simulation->stationary,
                         command);
    }
    simulation->output = *command;
    simulation->averaged_climb_rate_mps = audio_state->averaged_climb_rate_mps;
    return true;
}
