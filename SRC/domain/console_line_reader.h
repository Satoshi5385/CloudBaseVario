#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "domain/audio_simulation.h"

#define CONSOLE_LEGACY_LINE_BYTES 128U

typedef struct {
    char line[AUDIO_SIM_LINE_BYTES + 1U];
    size_t length;
    bool overflow;
    bool previous_was_cr;
} console_line_reader_t;

typedef enum {
    CONSOLE_LINE_NONE = 0,
    CONSOLE_LINE_READY,
    CONSOLE_LINE_TOO_LONG,
} console_line_result_t;

/** Clear all buffered bytes, including CR/LF state; NULL is ignored. */
void console_line_reader_reset(console_line_reader_t *reader);

/** Consume one byte. A returned line remains valid until the next feed/reset.
 * Complete lines distinguish the 2048-byte simulation and 128-byte legacy
 * limits. The required reader pointer is checked.
 */
console_line_result_t console_line_reader_feed(console_line_reader_t *reader, char character);

/** Determine whether a complete line uses the dedicated simulation prefix. */
bool console_line_is_audio_sim(const char *line);
