#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "platform/app_power.h"
#include "esp_clk_tree.h"
#include "esp_pm.h"

static bool sensor, usb, normal, fail_release, fallback;

esp_err_t esp_clk_tree_src_get_freq_hz(int source, int precision, uint32_t *hz) {
    (void)source;
    (void)precision;
    *hz = 80000000U;
    return ESP_OK;
}
esp_err_t esp_pm_configure(const esp_pm_config_t *config) {
    fallback = !config->light_sleep_enable;
    assert(config->max_freq_mhz == 80 && config->min_freq_mhz == (fallback ? 80 : 20));
    return ESP_OK;
}
esp_err_t esp_pm_lock_create(int type, int arg, const char *name, esp_pm_lock_handle_t *lock) {
    assert(arg == 0);
    if (strcmp(name, "usb_vbus") == 0) *lock = &usb;
    else if (strcmp(name, "sensor") == 0) *lock = &sensor;
    else *lock = &normal;
    assert(type == (*lock == &normal ? ESP_PM_NO_LIGHT_SLEEP : ESP_PM_CPU_FREQ_MAX));
    return ESP_OK;
}
esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t lock) {
    assert(!*lock);
    *lock = true;
    return ESP_OK;
}
esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t lock) {
    assert(*lock);
    if (lock == &normal) assert(!usb && !sensor);
    if (fail_release) return ESP_FAIL;
    *lock = false;
    return ESP_OK;
}
esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t lock) {
    assert(!*lock);
    return ESP_OK;
}
int main(int argc, char **argv) {
    (void)argv;
    if (argc == 1) {
        assert(app_power_init(true) == ESP_OK && usb && normal);
        assert(app_power_sensor_work_begin() == ESP_OK && sensor);
        assert(app_power_prepare_safe_stop() == ESP_ERR_INVALID_STATE);
        assert(!usb && sensor && normal);
        assert(app_power_sensor_work_end() == ESP_OK);
        assert(app_power_set_usb_power_present(true) == ESP_OK && usb);
    }
    assert(app_power_prepare_safe_stop() == ESP_OK);
    assert(!usb && !sensor && !normal);
    assert(app_power_prepare_safe_stop() == ESP_OK);
    assert(app_power_safe_stop_interaction_begin() == ESP_OK && normal);
    assert(app_power_safe_stop_interaction_begin() == ESP_OK);
    assert(app_power_safe_stop_interaction_end() == ESP_OK && !normal);
    assert(app_power_safe_stop_interaction_end() == ESP_OK);
    assert(app_power_safe_stop_interaction_begin() == ESP_OK);
    fail_release = true;
    assert(app_power_prepare_safe_stop() == ESP_FAIL && normal && fallback);
    assert(app_power_prepare_safe_stop() == ESP_ERR_NOT_SUPPORTED);
    puts("app power tests passed");
    return 0;
}
