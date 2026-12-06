cmake_minimum_required(VERSION 3.16)
# shared components: gen4core (CAN / CANopen), gen4proto (data protocol), batrium
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../shared/components)
# one version for the firmware and the app: ../VERSION (shown by `info`, checked by OTA)
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../VERSION" PROJECT_VER LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../VERSION")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(gen4_batrium_t2link)
