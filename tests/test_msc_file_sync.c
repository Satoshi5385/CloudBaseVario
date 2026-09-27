#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform/msc_file_sync.h"

static void path(char *buffer, size_t capacity, const char *directory,
                 const char *name) {
    int written = snprintf(buffer, capacity, "%s/%s", directory, name);
    assert(written > 0 && (size_t) written < capacity);
}

static void write_file(const char *filename, const void *data, size_t size) {
    FILE *file = fopen(filename, "wb");
    assert(file != NULL);
    assert(fwrite(data, 1U, size, file) == size);
    assert(fclose(file) == 0);
}

static void check_file(const char *filename, const void *data, size_t size) {
    char buffer[32768];
    FILE *file = fopen(filename, "rb");
    assert(file != NULL && size <= sizeof(buffer));
    assert(fread(buffer, 1U, size, file) == size);
    assert(fgetc(file) == EOF);
    assert(memcmp(buffer, data, size) == 0);
    assert(fclose(file) == 0);
}

int main(void) {
    char root[] = "/tmp/cbv-msc-sync-XXXXXX";
    char source_dir[96];
    char destination_dir[96];
    char source[128];
    char destination[128];
    char temporary[128];
    char backup[128];
    char other[128];
    char oversized[2049];
    bool changed;

    assert(mkdtemp(root) != NULL);
    path(source_dir, sizeof(source_dir), root, "source");
    path(destination_dir, sizeof(destination_dir), root, "destination");
    assert(mkdir(source_dir, 0700) == 0);
    assert(mkdir(destination_dir, 0700) == 0);
    path(source, sizeof(source), source_dir, "mc_data.json");
    path(destination, sizeof(destination), destination_dir, "mc_data.json");
    path(temporary, sizeof(temporary), destination_dir, "mc_data.tmp");
    path(backup, sizeof(backup), destination_dir, "mc_data.bak");
    path(other, sizeof(other), destination_dir, "UNEXPECTED.TXT");

    /* Preserve raw invalid JSON; only the named file is synchronized. */
    write_file(source, "{invalid", 8U);
    write_file(other, "keep", 4U);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_OK && changed);
    check_file(destination, "{invalid", 8U);
    check_file(other, "keep", 4U);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_OK && !changed);

    write_file(source, "changed", 7U);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_OK && changed);
    check_file(destination, "changed", 7U);
    assert(access(temporary, F_OK) != 0);
    assert(access(backup, F_OK) != 0);

    memset(oversized, 'x', sizeof(oversized));
    write_file(source, oversized, sizeof(oversized));
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_ERR_INVALID_SIZE && !changed);
    check_file(destination, "changed", 7U);

    /* An unwritable temporary name leaves the previous destination intact. */
    write_file(source, "new", 3U);
    assert(mkdir(temporary, 0700) == 0);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) != ESP_OK && !changed);
    check_file(destination, "changed", 7U);
    assert(rmdir(temporary) == 0);

    assert(unlink(source) == 0);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_OK && changed);
    assert(access(destination, F_OK) != 0);
    assert(msc_file_sync(source_dir, destination_dir, "mc_data.json", 2048U,
                         &changed) == ESP_OK && !changed);

    assert(unlink(other) == 0);
    assert(rmdir(source_dir) == 0);
    assert(rmdir(destination_dir) == 0);
    assert(rmdir(root) == 0);
    return 0;
}
