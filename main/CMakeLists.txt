idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES wifi_setup net_post app_cfg nvs_flash esp_timer driver esp_netif esp_event esp_wifi esp_http_server pwm_ctrl
)