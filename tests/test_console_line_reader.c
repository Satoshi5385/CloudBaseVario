#include <assert.h>
#include <string.h>
#include <stdio.h>

#include "domain/console_line_reader.h"

static void feed_bytes(console_line_reader_t *reader, const char *bytes, size_t count) {
    for (size_t i = 0; i < count; i++) {
        assert(console_line_reader_feed(reader, bytes[i]) == CONSOLE_LINE_NONE);
    }
}

static void test_framing(void) {
    console_line_reader_t reader = {0};
    const char hello[] = "AUDIO_SIM 1 HELLO version=1";

    feed_bytes(&reader, hello, strlen(hello));
    assert(console_line_reader_feed(&reader, '\r') == CONSOLE_LINE_READY);
    assert(strcmp(reader.line, hello) == 0);
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_NONE);

    // A new USB connection must not inherit a partial command.
    feed_bytes(&reader, hello, 10);
    console_line_reader_reset(&reader);
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_NONE);
}

static void test_console_recovers_at_next_line(void) {
    console_line_reader_t reader = {0};
    const char invalid[] = "BAD\0SET volume 5";
    const char command[] = "STATUS";

    feed_bytes(&reader, invalid, sizeof(invalid) - 1U);
    assert(console_line_reader_feed(&reader, '\r') == CONSOLE_LINE_TOO_LONG);
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_NONE);
    feed_bytes(&reader, command, strlen(command));
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_READY);
    assert(strcmp(reader.line, command) == 0);
}

static void check_limit(const char *prefix, size_t limit) {
    console_line_reader_t reader = {0};
    char bytes[2049];

    memset(bytes, 'x', sizeof(bytes));
    memcpy(bytes, prefix, strlen(prefix));
    feed_bytes(&reader, bytes, limit + 1U);
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_TOO_LONG);
    feed_bytes(&reader, bytes, limit);
    assert(console_line_reader_feed(&reader, '\n') == CONSOLE_LINE_READY);
    assert(strlen(reader.line) == limit);
    assert(memcmp(reader.line, bytes, limit) == 0);
}

int main(void) {
    test_framing();
    test_console_recovers_at_next_line();
    check_limit("PARAM ", 128U);
    check_limit("AUDIO_SIMX ", 128U);
    check_limit("AUDIO_SIM ", 2048U);
    puts("console_line_reader tests passed");
    return 0;
}
