#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform/firmware_files.h"

static void check_bytes(const char *dir, const char *name, const void *bytes, size_t length) {
    char path[UPDATE_PATH_BUFFER_SIZE];
    uint8_t buffer[32];

    firmware_file_path(dir, name, path, sizeof(path));
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    assert(fread(buffer, 1, sizeof(buffer), file) == length);
    assert(feof(file) && !ferror(file));
    assert(memcmp(buffer, bytes, length) == 0);
    assert(fclose(file) == 0);
}

int main(void) {
    char dir[] = "/tmp/cbv-update-XXXXXX";
    const unsigned char marker[] = {0x31, 0, 0xFF, 0x18};
    const char *name = "UPDATE.PND";
    const char *temp = "UPDATE.PTM";
    char path[UPDATE_PATH_BUFFER_SIZE];

    assert(mkdtemp(dir) != NULL);
    assert(firmware_file_remove(dir, name) == ESP_OK);
    assert(firmware_file_write(dir, name, temp, marker, sizeof(marker)) == ESP_OK);
    assert(firmware_file_exists(dir, name));
    assert(!firmware_file_exists(dir, temp));
    check_bytes(dir, name, marker, sizeof(marker));

    // Block opening the temporary file. The original marker must survive.
    firmware_file_path(dir, temp, path, sizeof(path));
    assert(mkdir(path, 0700) == 0);
    assert(!firmware_file_exists(dir, temp));
    assert(firmware_file_write(dir, name, temp, "new", 3) == ESP_FAIL);
    check_bytes(dir, name, marker, sizeof(marker));
    assert(rmdir(path) == 0);
    assert(firmware_file_write(dir, name, temp, "new", 3) == ESP_OK);
    check_bytes(dir, name, "new", 3);
    assert(firmware_file_remove(dir, name) == ESP_OK);
    assert(!firmware_file_exists(dir, name));

    assert(firmware_file_write(dir, "UPDATE.BIN", temp, marker, sizeof(marker)) == ESP_OK);
    assert(firmware_file_move(dir, "UPDATE.BIN", "UPDATE.BAD") == ESP_OK);
    assert(!firmware_file_exists(dir, "UPDATE.BIN"));
    check_bytes(dir, "UPDATE.BAD", marker, sizeof(marker));
    assert(firmware_file_remove(dir, "UPDATE.BAD") == ESP_OK);
    assert(rmdir(dir) == 0);
    puts("firmware file tests passed");
    return 0;
}
