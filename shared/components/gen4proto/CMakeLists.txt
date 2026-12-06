# Gen4 link data protocol: plain C, no dependencies. Shared by the device and C clients.
idf_component_register(
    SRCS "gen4_proto.c"
    INCLUDE_DIRS "include"
)
