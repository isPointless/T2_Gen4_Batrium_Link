cmake_minimum_required(VERSION 3.16)
# the client component and the shared protocol, from this repository
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../gen4link_client
                         ${CMAKE_CURRENT_LIST_DIR}/../../../components/gen4proto)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(gen4link_client_example)
