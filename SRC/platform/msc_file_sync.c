#include "platform/msc_file_sync.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MSC_SYNC_PATH_BYTES 96U
#define MSC_SYNC_CHUNK_BYTES 512U

static bool make_path(char path[MSC_SYNC_PATH_BYTES], const char *directory,
                      const char *name, const char *suffix) {
    int written = snprintf(path, MSC_SYNC_PATH_BYTES, "%s/%s%s", directory,
                           name, suffix);
    return written > 0 && (size_t) written < MSC_SYNC_PATH_BYTES;
}

static bool make_sidecar_path(char path[MSC_SYNC_PATH_BYTES],
                              const char *directory, const char *name,
                              const char *suffix) {
    const char *dot = strrchr(name, '.');
    int written;

    if (dot == NULL || dot == name) {
        return make_path(path, directory, name, suffix);
    }
    written = snprintf(path, MSC_SYNC_PATH_BYTES, "%s/%.*s%s", directory,
                       (int) (dot - name), name, suffix);
    return written > 0 && (size_t) written < MSC_SYNC_PATH_BYTES;
}

static esp_err_t file_size(const char *path, size_t limit, bool *exists,
                           size_t *size) {
    struct stat state;

    if (stat(path, &state) != 0) {
        if (errno == ENOENT) {
            *exists = false;
            *size = 0U;
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    if (!S_ISREG(state.st_mode) || state.st_size < 0 ||
        (uint64_t) state.st_size > limit) {
        return ESP_ERR_INVALID_SIZE;
    }
    *exists = true;
    *size = (size_t) state.st_size;
    return ESP_OK;
}

static esp_err_t same_contents(const char *left_path, const char *right_path,
                               size_t size, bool *same) {
    uint8_t left[MSC_SYNC_CHUNK_BYTES];
    uint8_t right[MSC_SYNC_CHUNK_BYTES];
    FILE *left_file = fopen(left_path, "rb");
    FILE *right_file = fopen(right_path, "rb");
    esp_err_t result = ESP_OK;

    *same = false;
    if (left_file == NULL || right_file == NULL) {
        result = ESP_FAIL;
        goto out;
    }
    *same = true;
    for (size_t offset = 0U; offset < size;) {
        size_t count = size - offset;
        if (count > sizeof(left)) {
            count = sizeof(left);
        }
        if (fread(left, 1U, count, left_file) != count ||
            fread(right, 1U, count, right_file) != count) {
            result = ESP_FAIL;
            *same = false;
            break;
        }
        if (memcmp(left, right, count) != 0) {
            *same = false;
            break;
        }
        offset += count;
    }
    if (result == ESP_OK && *same &&
        (fgetc(left_file) != EOF || fgetc(right_file) != EOF ||
         ferror(left_file) || ferror(right_file))) {
        result = ESP_FAIL;
        *same = false;
    }
out:
    if (left_file != NULL && fclose(left_file) != 0) {
        result = ESP_FAIL;
    }
    if (right_file != NULL && fclose(right_file) != 0) {
        result = ESP_FAIL;
    }
    return result;
}

esp_err_t msc_file_sync(const char *source_dir, const char *destination_dir,
                        const char *name, size_t max_bytes, bool *changed) {
    char source[MSC_SYNC_PATH_BYTES];
    char destination[MSC_SYNC_PATH_BYTES];
    char temporary[MSC_SYNC_PATH_BYTES];
    char backup[MSC_SYNC_PATH_BYTES];
    uint8_t buffer[MSC_SYNC_CHUNK_BYTES];
    FILE *input = NULL;
    FILE *output = NULL;
    size_t source_size = 0U;
    size_t destination_size = 0U;
    bool source_exists = false;
    bool destination_exists = false;
    bool same = false;
    esp_err_t result;

    if (source_dir == NULL || destination_dir == NULL || name == NULL ||
        name[0] == '\0' || max_bytes == 0U || changed == NULL ||
        !make_path(source, source_dir, name, "") ||
        !make_path(destination, destination_dir, name, "") ||
        !make_sidecar_path(temporary, destination_dir, name, ".tmp") ||
        !make_sidecar_path(backup, destination_dir, name, ".bak")) {
        return ESP_ERR_INVALID_ARG;
    }
    *changed = false;
    result = file_size(source, max_bytes, &source_exists, &source_size);
    if (result != ESP_OK) {
        return result;
    }
    result = file_size(destination, SIZE_MAX, &destination_exists,
                       &destination_size);
    if (result != ESP_OK) {
        return result;
    }
    if (!source_exists) {
        if (!destination_exists) {
            return ESP_OK;
        }
        if (unlink(destination) != 0 ||
            (unlink(backup) != 0 && errno != ENOENT)) {
            return ESP_FAIL;
        }
        *changed = true;
        return ESP_OK;
    }
    if (destination_exists && source_size == destination_size) {
        result = same_contents(source, destination, source_size, &same);
        if (result != ESP_OK || same) {
            return result;
        }
    }

    input = fopen(source, "rb");
    output = fopen(temporary, "wb");
    if (input == NULL || output == NULL) {
        result = ESP_FAIL;
        goto cleanup;
    }
    for (size_t offset = 0U; offset < source_size;) {
        size_t count = source_size - offset;
        if (count > sizeof(buffer)) {
            count = sizeof(buffer);
        }
        if (fread(buffer, 1U, count, input) != count ||
            fwrite(buffer, 1U, count, output) != count) {
            result = ESP_FAIL;
            goto cleanup;
        }
        offset += count;
    }
    if (fflush(output) != 0 || fsync(fileno(output)) != 0) {
        result = ESP_FAIL;
        goto cleanup;
    }
    if (fclose(output) != 0) {
        output = NULL;
        result = ESP_FAIL;
        goto cleanup;
    }
    output = NULL;
    if (fclose(input) != 0) {
        input = NULL;
        result = ESP_FAIL;
        goto cleanup;
    }
    input = NULL;
    result = same_contents(source, temporary, source_size, &same);
    if (result != ESP_OK || !same) {
        if (result == ESP_OK) {
            result = ESP_ERR_INVALID_RESPONSE;
        }
        goto cleanup;
    }
    if (destination_exists) {
        if (unlink(backup) != 0 && errno != ENOENT) {
            result = ESP_FAIL;
            goto cleanup;
        }
        if (rename(destination, backup) != 0) {
            result = ESP_FAIL;
            goto cleanup;
        }
    }
    if (rename(temporary, destination) != 0) {
        if (destination_exists) {
            (void) rename(backup, destination);
        }
        result = ESP_FAIL;
        goto cleanup;
    }
    if (destination_exists) {
        (void) unlink(backup);
    }
    *changed = true;
    return ESP_OK;

cleanup:
    if (input != NULL) {
        (void) fclose(input);
    }
    if (output != NULL) {
        (void) fclose(output);
    }
    (void) unlink(temporary);
    return result;
}
