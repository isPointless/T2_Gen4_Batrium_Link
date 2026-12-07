# Battery CAN bus decoders. Plain C, no dependencies (uses can_if.h's frame type from gen4core):
#   batrium.c     Batrium WatchMon (CAN v1.4 and Native 2.0), base address detection
#   tc_charger.c  TC HK-M (Elcon) charger, standard protocol 1000
#   chgctl.c      charger control (the charger on CAN B, the T2 link commands it)
idf_component_register(
    SRCS "batrium.c" "tc_charger.c" "chgctl.c"
    INCLUDE_DIRS "include"
    REQUIRES gen4core
)
