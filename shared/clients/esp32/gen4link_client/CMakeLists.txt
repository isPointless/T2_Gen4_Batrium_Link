# ESP32 BLE client of the Gen4 link data protocol (NimBLE central).
idf_component_register(
    SRCS "gen4link_client.c"
    INCLUDE_DIRS "include"
    REQUIRES bt gen4proto freertos
)
