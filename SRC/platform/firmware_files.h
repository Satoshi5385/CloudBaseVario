#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define UPDATE_PATH_BUFFER_SIZE 64U

/** Join the fixed update mount and filename into the caller's path buffer. */
void firmware_file_path(const char *mount_path, const char *name,
                        char *path, size_t capacity);
/** Test for a regular file on the specified update volume. */
bool firmware_file_exists(const char *mount_path, const char *name);
/** Remove a state marker, treating an absent marker as success. */
esp_err_t firmware_file_remove(const char *mount_path, const char *name);
/** Replace a file by renaming another file on the same volume. */
esp_err_t firmware_file_move(const char *mount_path, const char *from_name,
                             const char *to_name);
/** Flush and sync temporary bytes before replacing the pending marker or result. */
esp_err_t firmware_file_write(const char *mount_path, const char *filename,
                              const char *temp_filename, const void *contents,
                              size_t content_length);
