# The main component depends on all components by default (driver, esp_timer,
# console, freertos, gen4core), so no REQUIRES list is needed.
idf_component_register(
    SRCS "app_main.c" "can_twai.c" "power.c" "ble_link.c" "remote.c" "spican.c" "bms.c" "ota.c" "store.c" "wifi_link.c"
    INCLUDE_DIRS "."
)
