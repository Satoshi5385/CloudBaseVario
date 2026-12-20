import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[1] / "SRC" / "platform" / "ble_pairing.c"


class BlePairingStorageTests(unittest.TestCase):
    def test_public_file_and_reset_request_follow_exported_bond(self) -> None:
        source = SOURCE.read_text(encoding="utf-8")
        start = source.index("static bool write_name(")
        code = r'''
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#define unlink _unlink
#else
#include <unistd.h>
#endif

#define portENTER_CRITICAL(lock) ((void)0)
#define portEXIT_CRITICAL(lock) ((void)0)
#define ESP_OK 0
#define ESP_FAIL 1
#define ESP_ERR_INVALID_ARG 2
#define BLE_ADDR_RANDOM 1U
#define PAIRING_RESET_KEY "reset_peer"
typedef int esp_err_t;
typedef struct { uint8_t type; uint8_t val[6]; } ble_addr_t;
typedef struct { ble_addr_t address; bool present; } ble_pairing_peer_t;
typedef struct { ble_addr_t address; char name[249]; } pairing_name_t;
static ble_pairing_peer_t bonded_peer;
static pairing_name_t public_name;
static bool reset_pending;
static bool fail_save;
static unsigned int reset_writes;

static ble_pairing_peer_t copy_peer(void) {
    return bonded_peer;
}

static int ble_addr_cmp(const ble_addr_t *left, const ble_addr_t *right) {
    return left->type != right->type || memcmp(left->val, right->val, 6) != 0;
}

static esp_err_t update_value(const char *key, const void *value, size_t length) {
    assert(strcmp(key, PAIRING_RESET_KEY) == 0);
    assert(length == sizeof(ble_addr_t));
    assert(ble_addr_cmp(value, &bonded_peer.address) == 0);
    ++reset_writes;
    return fail_save ? ESP_FAIL : ESP_OK;
}
''' + source[start:] + r'''

int main(int argc, char **argv) {
    assert(argc == 2);
    const char *path = argv[1];
    struct stat status;
    ble_pairing_peer_t exported;
    assert(ble_pairing_export_file(path, &exported) == ESP_OK);
    assert(!exported.present && stat(path, &status) != 0);

    bonded_peer = (ble_pairing_peer_t){{BLE_ADDR_RANDOM, {6, 5, 4, 3, 2, 1}}, true};
    strcpy(public_name.name, "A \"phone\" \\ \xe9\x9b\xbb\xe8\xa9\xb1");
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_OK);
    assert(reset_writes == 0);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK && exported.present);
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_OK);
    assert(reset_writes == 0);
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    int byte = 0;
    while ((byte = fgetc(file)) != EOF) {
        putchar(byte);
    }
    assert(fclose(file) == 0);

    assert(unlink(path) == 0);
    fail_save = true;
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_FAIL);
    assert(!reset_pending && reset_writes == 1);
    fail_save = false;
    assert(ble_pairing_commit_deletion(path, &exported) == ESP_OK);
    assert(reset_pending && reset_writes == 2);
    assert(ble_pairing_export_file(path, &exported) == ESP_OK);
    assert(!exported.present && stat(path, &status) != 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            temporary = Path(directory)
            driver = temporary / "pairing.c"
            binary = temporary / "pairing.exe"
            driver.write_text(code, encoding="utf-8")
            subprocess.run(
                [
                    os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                    "-Werror", str(driver), "-o", str(binary),
                ],
                check=True,
            )
            run = subprocess.run(
                [str(binary), str(temporary / "ble_pairing.json")],
                capture_output=True,
                check=True,
            )
        self.assertEqual(
            json.loads(run.stdout),
            {
                "peer_identity_mac": "01:02:03:04:05:06",
                "address_type": "random",
                "device_name": 'A "phone" \\ 電話',
            },
        )


if __name__ == "__main__":
    unittest.main()
