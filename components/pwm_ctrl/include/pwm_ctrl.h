#pragma once
#include "esp_err.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PWM_CMD_OFF = 0,
    PWM_CMD_ON,
    PWM_CMD_BREATHE,
} pwm_cmd_t;

/** Initialize LEDC on the given GPIO/frequency/resolution. */
esp_err_t pwm_ctrl_init(gpio_num_t gpio, int freq_hz, int res_bits);

/** Start the PWM worker task pinned to the given core. */
esp_err_t pwm_ctrl_start_on_core(BaseType_t core_id);

/** Stop the PWM worker task. */
void pwm_ctrl_stop(void);

/** Enqueue a command for the worker (non-blocking). brightness: 0..255 */
esp_err_t pwm_ctrl_enqueue(pwm_cmd_t cmd, int brightness);

/** Parse your JSON and enqueue the appropriate command. */
esp_err_t pwm_ctrl_apply_json(const char *json, int len);

#ifdef __cplusplus
}
#endif
