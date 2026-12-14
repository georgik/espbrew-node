# espbrew-node — M5Stack UNIT POE-P4 (ESP32-P4; PoE Ethernet, no Wi-Fi).
#
# Each board folder is a complete ESP-IDF project; the shared components live
# in the repo-root components/ directory and are referenced through
# EXTRA_COMPONENT_DIRS.  Build with:
#
#     idf.py -C boards/p4-unit-poe build
#
# (or tools/build.sh p4-unit-poe).  CONFIG_IDF_TARGET is pinned in
# sdkconfig.defaults, so no `idf.py set-target` step is needed.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espbrew_node_p4_unit_poe)