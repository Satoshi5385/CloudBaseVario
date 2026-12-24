#!/usr/bin/env bash

set -euo pipefail

script_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
repo_root="$(CDPATH= cd -- "${script_dir}/.." && pwd)"
build_dir="${CI_BUILD_DIR:-build}"
test_bin_dir=""

cd "${repo_root}"

section() {
    printf '\n==> %s\n' "$1"
}

run_idf() {
    # Trust the bind mount only for the build process in the CI container.
    if [[ -n "${GITHUB_WORKSPACE:-}" ]]; then
        export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0="$repo_root"
    fi
    if [[ -n "${CI_BUILD_DIR:-}" ]]; then
        /opt/esp/entrypoint.sh idf.py -B "${build_dir}" \
            -D "SDKCONFIG=${repo_root}/sdkconfig.ci" "$@"
    else
        /opt/esp/entrypoint.sh idf.py "$@"
    fi
}

run_python_tests() {
    section "Run Python tests"
    python -m unittest discover -s tests -p "test_*.py"
}

check_python_tools() {
    section "Check Python tools"
    python -m compileall -q tools tests
}

configure_target() {
    section "Configure ESP32-S3 target"
    run_idf set-target esp32s3
}

compile_and_run() {
    local name="$1"
    shift
    cc -std=c11 -Wall -Wextra -Werror -pedantic "$@" \
        -o "${test_bin_dir}/${name}"
    "${test_bin_dir}/${name}"
}

run_host_c_tests() (
    section "Build and run host C tests"
    local cjson_dir="${CJSON_DIR:-managed_components/espressif__cjson/cJSON}"
    test_bin_dir="$(mktemp -d)"
    trap 'rm -rf -- "${test_bin_dir}"' EXIT

    compile_and_run test_app_config \
        -I SRC tests/test_app_config.c SRC/domain/app_config.c -lm
    compile_and_run test_audio_controls \
        -I SRC tests/test_audio_controls.c SRC/domain/audio_controls.c
    compile_and_run test_motion_policy \
        -I SRC tests/test_motion_policy.c SRC/domain/motion_policy.c \
        SRC/domain/flight_state.c SRC/domain/auto_power_off.c -lm
    compile_and_run test_auto_power_off \
        -I SRC tests/test_auto_power_off.c SRC/domain/auto_power_off.c -lm
    compile_and_run test_gps_nmea \
        -I SRC tests/test_gps_nmea.c SRC/domain/gps_nmea.c -lm
    compile_and_run test_flight_state \
        -I SRC tests/test_flight_state.c SRC/domain/flight_state.c -lm
    compile_and_run test_imu_motion \
        -I SRC tests/test_imu_motion.c SRC/domain/imu_motion.c -lm
    compile_and_run test_imu_sample_buffer \
        -I SRC tests/test_imu_sample_buffer.c \
        SRC/domain/imu_sample_buffer.c
    compile_and_run test_firmware_files \
        -D_POSIX_C_SOURCE=200809L -I tests/host_stubs -I SRC \
        tests/test_firmware_files.c SRC/platform/firmware_files.c
    compile_and_run test_ble_battery \
        -I SRC tests/test_ble_battery.c SRC/domain/ble_battery.c SRC/domain/battery_level.c -lm
    compile_and_run test_ble_tx_power \
        -I tests/ble_stubs -I tests/host_stubs -I SRC tests/test_ble_tx_power.c \
        SRC/platform/ble_tx_power.c SRC/domain/app_config.c -lm
    compile_and_run test_firmware_update_policy \
        -I SRC tests/test_firmware_update_policy.c \
        SRC/domain/firmware_update_policy.c -lm
    compile_and_run test_firmware_pending_record \
        -I SRC tests/test_firmware_pending_record.c \
        SRC/domain/firmware_pending_record.c
    compile_and_run test_firmware_metadata \
        -I SRC tests/test_firmware_metadata.c SRC/domain/firmware_metadata.c
    compile_and_run test_board_info \
        -I SRC tests/test_board_info.c SRC/domain/board_identity.c \
        SRC/domain/board_info.c SRC/domain/firmware_metadata.c \
        SRC/domain/firmware_authentication.c
    compile_and_run test_vario_estimator \
        -I SRC tests/test_vario_estimator.c SRC/domain/vario_estimator.c -lm
    compile_and_run test_vario_audio \
        -I SRC tests/test_vario_audio.c SRC/domain/app_config.c \
        SRC/domain/vario_audio.c -lm
    compile_and_run test_audio_simulation \
        -I SRC tests/test_audio_simulation.c SRC/domain/app_config.c \
        SRC/domain/vario_audio.c SRC/domain/audio_simulation.c -lm
    compile_and_run test_console_line_reader \
        -I SRC tests/test_console_line_reader.c SRC/domain/console_line_reader.c
    compile_and_run test_system_policy \
        -I SRC tests/test_system_policy.c SRC/domain/system_policy.c SRC/domain/shutdown_policy.c
    compile_and_run test_app_power \
        -I tests/shutdown_stubs -I tests/host_stubs -I SRC \
        tests/test_app_power.c SRC/platform/app_power.c
    "${test_bin_dir}/test_app_power" early
    compile_and_run test_shutdown_service \
        -I tests/shutdown_stubs -I tests/host_stubs -I SRC \
        tests/test_shutdown_service.c SRC/app/shutdown_service.c SRC/domain/shutdown_policy.c
    compile_and_run test_shutdown_policy \
        -I SRC tests/test_shutdown_policy.c SRC/domain/shutdown_policy.c SRC/domain/battery_level.c -lm
    compile_and_run test_switch_check \
        -I SRC tests/test_switch_check.c SRC/domain/switch_check.c SRC/domain/system_policy.c
    compile_and_run test_switch_check_service \
        -I tests/switch_check_stubs -I SRC tests/test_switch_check_service.c \
        SRC/app/switch_check_service.c SRC/domain/switch_check.c SRC/domain/system_policy.c
    compile_and_run test_imu_calibration_controller \
        -I SRC tests/test_imu_calibration_controller.c \
        SRC/domain/imu_calibration_controller.c SRC/domain/imu_fusion.c \
        SRC/domain/app_config.c -lm
    compile_and_run test_battery_level \
        -I SRC tests/test_battery_level.c SRC/domain/battery_level.c -lm
    compile_and_run test_lk8ex1 \
        -I SRC tests/test_lk8ex1.c SRC/domain/lk8ex1.c \
        SRC/domain/battery_level.c -lm
    compile_and_run test_ble_nus_tx \
        -I SRC tests/test_ble_nus_tx.c SRC/domain/ble_nus_tx.c
    compile_and_run test_usb_storage_policy \
        -I SRC tests/test_usb_storage_policy.c \
        SRC/domain/usb_storage_policy.c
    compile_and_run test_msc_file_sync \
        -D_POSIX_C_SOURCE=200809L -I tests/host_stubs -I SRC \
        tests/test_msc_file_sync.c SRC/platform/msc_file_sync.c
    compile_and_run test_watchdog_recovery_policy \
        -I SRC tests/test_watchdog_recovery_policy.c \
        SRC/domain/watchdog_recovery_policy.c
    compile_and_run test_board_identity \
        -I SRC tests/test_board_identity.c SRC/domain/board_identity.c
    compile_and_run test_storage_psram_buffer \
        -I components/esp_tinyusb/include_private \
        tests/test_storage_psram_buffer.c \
        components/esp_tinyusb/storage_psram_buffer.c
    if [[ ! -f "$cjson_dir/cJSON.c" || ! -f "$cjson_dir/cJSON.h" ]]; then
        echo "Run the ESP-IDF configure stage or set CJSON_DIR to the cJSON source directory." >&2
        return 1
    fi
    compile_and_run test_ble_pairing_storage \
        -I tests/ble_stubs -I tests/host_stubs -I SRC -I "$cjson_dir" \
        tests/test_ble_pairing_storage.c SRC/platform/ble_pairing_storage.c \
        "$cjson_dir/cJSON.c" -lm
    compile_and_run test_config_json \
        -I tests/host_stubs -I SRC \
        -I "$cjson_dir" \
        tests/test_config_json.c SRC/platform/config_json.c \
        SRC/domain/app_config.c \
        "$cjson_dir/cJSON.c" -lm

)

build_firmware() {
    section "Build firmware"
    run_idf build
}

verify_configuration() {
    section "Verify effective CPU, power, watchdog and Bluetooth configuration"
    grep -Fx '#define CONFIG_FREERTOS_UNICORE 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_FREERTOS_NUMBER_OF_CORES 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ 80' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_PM_ENABLE 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_FREERTOS_USE_TICKLESS_IDLE 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_BOOTLOADER_WDT_TIME_MS 9000' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_INT_WDT_TIMEOUT_MS 300' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_TASK_WDT_PANIC 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_TASK_WDT_TIMEOUT_S 5' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0 1' "${build_dir}/config/sdkconfig.h"
    if grep -Eq '^#define CONFIG_(ESP_INT_WDT_CHECK_CPU1|ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1) 1$' "${build_dir}/config/sdkconfig.h"; then
        printf 'CPU1 watchdog must be disabled in the product build\n' >&2
        return 1
    fi
    grep -Fx '#define CONFIG_ESP_SYSTEM_PANIC_PRINT_REBOOT 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_COREDUMP_MAX_TASKS_NUM 16' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_ESP_COREDUMP_STACK_SIZE 2048' "${build_dir}/config/sdkconfig.h"
    if grep -Eq '^#define CONFIG_ESP_COREDUMP_(FLASH_NO_OVERWRITE|CAPTURE_DRAM) 1$' "${build_dir}/config/sdkconfig.h"; then
        printf 'Core Dump must overwrite the previous image without DRAM capture\n' >&2
        return 1
    fi
    python "${IDF_PATH}/components/partition_table/gen_esp32part.py" \
        "${build_dir}/partition_table/partition-table.bin" | \
        grep -Fx 'coredump,data,coredump,0xf30000,256K,'
    grep -Fx '#define CONFIG_BT_NIMBLE_MAX_CONNECTIONS 1' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_BT_NIMBLE_MAX_CCCDS 3' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU 247' "${build_dir}/config/sdkconfig.h"
    grep -Fx '#define CONFIG_BT_NIMBLE_PINNED_TO_CORE 0' "${build_dir}/config/sdkconfig.h"
}

run_all() {
    run_python_tests
    check_python_tools
    configure_target
    run_host_c_tests
    build_firmware
    verify_configuration
}

case "${1:-all}" in
    python-tests) run_python_tests ;;
    python-compile) check_python_tools ;;
    configure) configure_target ;;
    host-c) run_host_c_tests ;;
    firmware) build_firmware ;;
    configuration) verify_configuration ;;
    all) run_all ;;
    *)
        printf 'Usage: %s {python-tests|python-compile|configure|host-c|firmware|configuration|all}\n' "$0" >&2
        exit 2
        ;;
esac
