#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "domain/vario_audio.h"

#define AUDIO_SIM_LINE_BYTES 2048U
#define AUDIO_SIM_REPLY_BYTES 512U
#define AUDIO_SIM_LEASE_US INT64_C(1500000)
#define AUDIO_SIM_RATE_LIMIT_MPS 15.0f
#define AUDIO_SIM_PROTOCOL_VERSION UINT32_C(1)

typedef enum {
    AUDIO_SIM_END_NONE = 0,
    AUDIO_SIM_END_STOP,
    AUDIO_SIM_END_DISCONNECTED,
    AUDIO_SIM_END_TIMEOUT,
    AUDIO_SIM_END_SWITCH,
    AUDIO_SIM_END_STORAGE,
    AUDIO_SIM_END_SHUTDOWN,
    AUDIO_SIM_END_FATAL,
    AUDIO_SIM_END_STARTUP,
    AUDIO_SIM_END_OUTPUT_ERROR,
} audio_sim_end_t;

typedef struct {
    app_config_t config;
    float climb_rate_mps;
    bool stationary;
    bool active;
    bool paused;
    uint32_t session;
    uint32_t next_session;
    uint32_t revision;
    uint32_t applied_revision;
    int64_t last_contact_us;
    audio_sim_end_t end_reason;
    vario_audio_command_t output;
    float averaged_climb_rate_mps;
} audio_simulation_t;

/** Initialize a caller-owned, allocation-free controller; NULL is ignored. */
void audio_simulation_init(audio_simulation_t *simulation);

/** End a session and discard its private settings; NULL is ignored. */
void audio_simulation_end(audio_simulation_t *simulation, audio_sim_end_t reason);

/** Enforce connection, application inhibition, and the communication lease. */
void audio_simulation_check(audio_simulation_t *simulation, int64_t now_us, bool connected,
                            audio_sim_end_t inhibition);

/** Parse a mutable complete line, apply it atomically, and format its reply.
 * All pointers are required. now_us is monotonic microseconds. The caller
 * serializes access; no heap allocation or I/O occurs here.
 */
void audio_simulation_request(audio_simulation_t *simulation, char *line, int64_t now_us,
                              bool connected, audio_sim_end_t inhibition, char *reply,
                              size_t reply_size);

/** Render one virtual sample using the shared audio state owned by audio_task.
 * Returns true while simulation owns audio, including a paused/silent session.
 * Required pointers are checked; caller serializes access and checks the lease.
 */
bool audio_simulation_render(audio_simulation_t *simulation, vario_audio_state_t *audio_state,
                             int64_t now_us, vario_audio_command_t *command);

/** Format actual audio feedback and the last end reason; all pointers required. */
void audio_simulation_status(const audio_simulation_t *simulation, char *text, size_t text_size);

/** Return a stable protocol/diagnostic label for an end reason. */
const char *audio_simulation_end_name(audio_sim_end_t reason);
