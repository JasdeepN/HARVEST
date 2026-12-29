# Harvest sensor gateway, ESP-IDF 5.4, ESP32-C6.
# It shares the radio report (hv_link) with the nodes, and the pairing and
# sequence check (hv_nodes) and the strict JSON reader (hv_jr) with the
# garden controller.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components" "${CMAKE_CURRENT_LIST_DIR}/../controller/components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(harvest_gateway)
