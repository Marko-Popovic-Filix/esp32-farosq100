#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "wifi_setup.h"
#include "net_post.h"
#include "pwm_ctrl.h"

static const char *TAG = "MAIN";

// Callback when new JSON arrives from /latest-command
static void on_cmd(const char *json, int len) {
    // Print raw payload
    ESP_LOGI("CMD", "Got payload (%d bytes): %.*s", len, len, json);

    // Forward to Core-1 PWM worker
    pwm_ctrl_apply_json(json, len);
}

static void nvs_init_once(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(err);
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "boot: init NVS");
    nvs_init_once();

    // Wi-Fi setup portal + STA connect on Core 0
    ESP_ERROR_CHECK(wifi_setup_start_on_core(0));

    // Init PWM (defaults from menuconfig) and start worker on Core 1
    ESP_ERROR_CHECK(pwm_ctrl_init(
        (gpio_num_t)CONFIG_PWM_CTRL_GPIO,
        CONFIG_PWM_CTRL_FREQ_HZ,
        CONFIG_PWM_CTRL_RES_BITS));
    ESP_ERROR_CHECK(pwm_ctrl_start_on_core(1));   // run PWM task on Core 1

    // Configure poller on Core 0
    net_post_set_callback(on_cmd);
    net_post_set_api("https://hx8jy3vf48.execute-api.eu-central-1.amazonaws.com/dev/latest-command", "");
    net_post_set_period(3);   // seconds, adjust as needed
    ESP_ERROR_CHECK(net_post_start_on_core(0));

    // GPIO0 long-press button monitor on Core 0 (clear Wi-Fi creds)
    wifi_setup_start_button_monitor_on_core(0);

    ESP_LOGI(TAG, "launched: Wi-Fi portal@C0, poller@C0, BTN@C0, PWM@C1(GPIO%d)",
             CONFIG_PWM_CTRL_GPIO);
}
