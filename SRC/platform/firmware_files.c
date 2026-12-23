#include "platform/firmware_files.h"

#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

void firmware_file_path(const char *mount_path, const char *name,
                        char *path, size_t capacity) {
    if (mount_path == NULL || name == NULL || path == NULL || capacity == 0U) {
        return;
    }
    (void) snprintf(path, capacity, "%s/%s", mount_path, name);
}

bool firmware_file_exists(const char *mount_path, const char *name) {
    char path[UPDATE_PATH_BUFFER_SIZE];
    struct stat info;
    if (mount_path == NULL || name == NULL) {
        return false;
    }
    firmware_file_path(mount_path, name, path, sizeof(path));
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

esp_err_t firmware_file_remove(const char *mount_path, const char *name) {
    char path[UPDATE_PATH_BUFFER_SIZE];
    if (mount_path == NULL || name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    firmware_file_path(mount_path, name, path, sizeof(path));
    if (unlink(path) == 0 || errno == ENOENT) {
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t firmware_file_move(const char *mount_path, const char *from_name,
                             const char *to_name) {
    char from_path[UPDATE_PATH_BUFFER_SIZE];
    char to_path[UPDATE_PATH_BUFFER_SIZE];
    esp_err_t result = ESP_FAIL;

    if (mount_path == NULL || from_name == NULL || to_name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    firmware_file_path(mount_path, from_name, from_path, sizeof(from_path));
    firmware_file_path(mount_path, to_name, to_path, sizeof(to_path));
    (void) unlink(to_path);
    if (rename(from_path, to_path) == 0) {
        result = ESP_OK;
    }
    return result;
}

esp_err_t firmware_file_write(const char *mount_path,
                              const char *filename,
                              const char *temp_filename,
                              const void *contents,
                              size_t content_length) {
    char path[UPDATE_PATH_BUFFER_SIZE];
    char temp_path[UPDATE_PATH_BUFFER_SIZE];
    FILE *file;
    esp_err_t ret = ESP_OK;

    if (mount_path == NULL || filename == NULL || temp_filename == NULL ||
        contents == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    firmware_file_path(mount_path, filename, path, sizeof(path));
    firmware_file_path(mount_path, temp_filename, temp_path, sizeof(temp_path));
    file = fopen(temp_path, "wb");
    if (file == NULL) {
        return ESP_FAIL;
    }
    if (fwrite(contents, 1U, content_length, file) != content_length ||
        fflush(file) != 0 || fsync(fileno(file)) != 0) {
        ret = ESP_FAIL;
    }
    if (fclose(file) != 0) {
        ret = ESP_FAIL;
    }
    if (ret == ESP_OK) {
        (void) unlink(path);
        if (rename(temp_path, path) != 0) {
            ret = ESP_FAIL;
        }
    } else {
        (void) unlink(temp_path);
    }
    return ret;
}
