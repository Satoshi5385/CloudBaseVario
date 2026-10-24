#pragma once

#include "domain/audio_simulation.h"

/** Initialize the static session mutex once, before application tasks start. */
void app_audio_sim_init(void);

/** Cancel simulation before a switch action or application lifecycle change. */
void app_audio_sim_end(audio_sim_end_t reason);

/** Return whether a session owns audio, enforcing its lease and USB state. */
bool app_audio_sim_active(void);

/** Process one mutable dedicated protocol line; required output is bounded. */
void app_audio_sim_request(char *line, char *reply, size_t reply_size);

/** Render a virtual sample into audio_task-owned state and output pointers. */
bool app_audio_sim_render(vario_audio_state_t *state, vario_audio_command_t *command);

/** Copy actual session feedback into a required bounded diagnostic buffer. */
void app_audio_sim_status(char *text, size_t text_size);
