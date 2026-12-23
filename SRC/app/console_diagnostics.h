#pragma once

#include <stdbool.h>
#include <stdint.h>

/** Write a bounded formatted response on the console task. */
bool console_writef(const char *format, ...);
/** Report board identity on the console task. */
void console_print_board_info(void);
/** Report diagnostics including dropped monitor frames. */
void console_diag_status(uint32_t serial_monitor_drop_count);
