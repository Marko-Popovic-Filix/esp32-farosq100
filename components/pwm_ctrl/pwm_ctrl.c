#include <string.h>
#include "esp_log.h"
#include "driver/ledc.h"
#include "cJSON.h"
#include "pwm_ctrl.h"

static const char *TAG = "pwm_ctrl";

/* ===== LEDC config ===== */
static int s_res_bits = CONFIG_PWM_CTRL_RES_BITS;
static int s_freq_hz  = CONFIG_PWM_CTRL_FREQ_HZ;
static gpio_num_t s_gpio = (gpio_num_t)CONFIG_PWM_CTRL_GPIO;

static ledc_channel_t s_channel = LEDC_CHANNEL_0;
static ledc_timer_t   s_timer   = LEDC_TIMER_0;
static ledc_mode_t    s_mode    = LEDC_HIGH_SPEED_MODE;
static unsigned s_max_duty;

static inline unsigned percent_to_raw(float percent) {
    if (percent < 0.f) percent = 0.f;
    if (percent > 100.f) percent = 100.f;
    return (unsigned)((percent / 100.f) * (float)s_max_duty + 0.5f);
}

static inline float brightness_to_percent(int b /*0..255*/) {
    if (b < 0) {
        b = 0;
    } else if (b > 255) {
        b = 255;
    }
    return (100.0f * (float)b) / 255.0f;
}

static esp_err_t set_percent(float percent) {
    unsigned raw = percent_to_raw(percent);
    ESP_ERROR_CHECK(ledc_set_duty(s_mode, s_channel, raw));
    ESP_ERROR_CHECK(ledc_update_duty(s_mode, s_channel));
    return ESP_OK;
}

/* ===== worker state & queue ===== */
typedef struct {
    pwm_cmd_t cmd;
    int brightness;     // 0..255
} pwm_msg_t;

static TaskHandle_t s_task = NULL;
static QueueHandle_t s_q = NULL;

esp_err_t pwm_ctrl_init(gpio_num_t gpio, int freq_hz, int res_bits)
{
    if (res_bits < 1 || res_bits > 15 || freq_hz < 1) return ESP_ERR_INVALID_ARG;
    s_gpio = gpio; s_freq_hz = freq_hz; s_res_bits = res_bits;
    s_max_duty = (1u << s_res_bits) - 1u;

    ledc_timer_config_t tcfg = {
        .speed_mode = s_mode,
        .duty_resolution = (ledc_timer_bit_t)s_res_bits,
        .timer_num = s_timer,
        .freq_hz = s_freq_hz,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {
        .gpio_num   = s_gpio,
        .speed_mode = s_mode,
        .channel    = s_channel,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = s_timer,
        .duty       = 0,
        .hpoint     = 0
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));

    ESP_LOGI(TAG, "LEDC: GPIO=%d, %d Hz, %d-bit (max_duty=%u)",
             (int)s_gpio, s_freq_hz, s_res_bits, s_max_duty);
    return ESP_OK;
}

esp_err_t pwm_ctrl_enqueue(pwm_cmd_t cmd, int brightness)
{
    if (!s_q) return ESP_ERR_INVALID_STATE;
    pwm_msg_t m = { .cmd = cmd, .brightness = brightness };
    return xQueueSend(s_q, &m, 0) == pdTRUE ? ESP_OK : ESP_FAIL;
}

static void worker(void *arg)
{
    ESP_LOGI(TAG, "worker start on core %d", xPortGetCoreID());

    pwm_msg_t cur = { .cmd = PWM_CMD_OFF, .brightness = 0 };
    (void)set_percent(0);

    float breathe_min = (float)CONFIG_PWM_CTRL_BREATHE_MIN_PERCENT;
    const int step_ms = CONFIG_PWM_CTRL_BREATHE_TICK_MS;
    const int step_pc = CONFIG_PWM_CTRL_BREATHE_STEP_PERCENT;

    float phase = breathe_min;
    int dir = +1; // +1 up, -1 down

    while (1) {
        // If in breathe, tick with timeout so we can animate & still react quickly to new messages
        TickType_t wait = (cur.cmd == PWM_CMD_BREATHE) ? pdMS_TO_TICKS(step_ms) : portMAX_DELAY;
        pwm_msg_t m;
        if (xQueueReceive(s_q, &m, wait) == pdTRUE) {
            // Got a new command; apply immediately
            cur = m;
            switch (cur.cmd) {
                case PWM_CMD_OFF:
                    ESP_LOGI(TAG, "OFF");
                    (void)set_percent(0.f);
                    break;
                case PWM_CMD_ON: {
                    float pct = brightness_to_percent(cur.brightness);
                    ESP_LOGI(TAG, "ON -> %.1f%% (b=%d)", pct, cur.brightness);
                    (void)set_percent(pct);
                    break;
                }
                case PWM_CMD_BREATHE: {
                    float maxp = brightness_to_percent(cur.brightness);
                    if (maxp < breathe_min) maxp = breathe_min;
                    if (phase > maxp) phase = breathe_min;
                    dir = +1;
                    ESP_LOGI(TAG, "BREATHE min=%.1f%% max=%.1f%% (b=%d)", breathe_min, maxp, cur.brightness);
                    break;
                }
                default: break;
            }
            continue;
        }

        if (cur.cmd == PWM_CMD_BREATHE) {
            float maxp = brightness_to_percent(cur.brightness);
            if (maxp < breathe_min) maxp = breathe_min;

            // step
            phase += dir * (float)step_pc;
            if (phase >= maxp) { phase = maxp; dir = -1; }
            if (phase <= breathe_min) { phase = breathe_min; dir = +1; }

            (void)set_percent(phase);
        }
    }
}

esp_err_t pwm_ctrl_start_on_core(BaseType_t core_id)
{
    if (!s_q) {
        s_q = xQueueCreate(8, sizeof(pwm_msg_t));
        if (!s_q) return ESP_ERR_NO_MEM;
    }
    if (s_task) return ESP_OK;
    BaseType_t ok = xTaskCreatePinnedToCore(worker, "pwm_ctrl", 3072, NULL, 5, &s_task, core_id);
    return ok == pdPASS ? ESP_OK : ESP_FAIL;
}

void pwm_ctrl_stop(void)
{
    if (s_task) {
        TaskHandle_t t = s_task; s_task = NULL;
        vTaskDelete(t);
    }
}

/* ===== JSON helper ===== */
esp_err_t pwm_ctrl_apply_json(const char *json, int len)
{
    if (!json || len < 0) return ESP_ERR_INVALID_ARG;
    cJSON *root = cJSON_ParseWithLength(json, len > 0 ? len : (int)strlen(json));
    if (!root) return ESP_ERR_INVALID_ARG;

    const cJSON *cmd = cJSON_GetObjectItem(root, "command");
    const cJSON *brightness = cJSON_GetObjectItem(root, "brightness");
    int b = cJSON_IsNumber(brightness) ? brightness->valueint : 255;

    pwm_cmd_t which = PWM_CMD_OFF;
    if (cJSON_IsString(cmd) && cmd->valuestring) {
        if      (strcasecmp(cmd->valuestring, "off")     == 0) which = PWM_CMD_OFF;
        else if (strcasecmp(cmd->valuestring, "on")      == 0) which = PWM_CMD_ON;
        else if (strcasecmp(cmd->valuestring, "breathe") == 0) which = PWM_CMD_BREATHE;
    }

    esp_err_t r = pwm_ctrl_enqueue(which, b);
    cJSON_Delete(root);
    return r;
}
