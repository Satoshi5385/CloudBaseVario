#include "domain/console_line_reader.h"

#include <string.h>

#define AUDIO_SIM_PREFIX "AUDIO_SIM"
#define AUDIO_SIM_PREFIX_BYTES (sizeof(AUDIO_SIM_PREFIX) - 1U)

void console_line_reader_reset(console_line_reader_t *reader) {
    if (reader != NULL) {
        memset(reader, 0, sizeof(*reader));
    }
}

bool console_line_is_audio_sim(const char *line) {
    if (line == NULL) {
        return false;
    }
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    return strncmp(line, AUDIO_SIM_PREFIX, AUDIO_SIM_PREFIX_BYTES) == 0 &&
           (line[AUDIO_SIM_PREFIX_BYTES] == ' ' || line[AUDIO_SIM_PREFIX_BYTES] == '\t' ||
            line[AUDIO_SIM_PREFIX_BYTES] == '\0');
}

console_line_result_t console_line_reader_feed(console_line_reader_t *reader, char character) {
    bool terminator = character == '\r' || character == '\n';

    if (reader == NULL) {
        return CONSOLE_LINE_NONE;
    }
    if (character == '\n' && reader->previous_was_cr) {
        reader->previous_was_cr = false;
        return CONSOLE_LINE_NONE;
    }
    reader->previous_was_cr = character == '\r';
    if (terminator) {
        bool overflow = reader->overflow;
        size_t length = reader->length;

        reader->line[length] = '\0';
        reader->length = 0U;
        reader->overflow = false;
        if (overflow ||
            (length > CONSOLE_LEGACY_LINE_BYTES && !console_line_is_audio_sim(reader->line))) {
            return CONSOLE_LINE_TOO_LONG;
        }
        if (length > 0U) {
            return CONSOLE_LINE_READY;
        }
    } else if (!reader->overflow) {
        if (character == '\0' || reader->length == AUDIO_SIM_LINE_BYTES) {
            reader->overflow = true;
        } else {
            reader->line[reader->length] = character;
            reader->length++;
        }
    }
    return CONSOLE_LINE_NONE;
}
