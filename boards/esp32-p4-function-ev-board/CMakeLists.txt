# espbrew-node — ESP32-P4 FUNCTION EV BOARD (Espressif official dev kit;
# RMII Ethernet with IP101GRI PHY, no Wi-Fi on the P4).
#
# Each board folder is a complete ESP-IDF project; the shared components live
# in the repo-root components/ directory and are referenced through
# EXTRA_COMPONENT_DIRS.  Build with:
#
#     idf.py -C boards/esp32-p4-function-ev-board build
#
# (or tools/build.sh esp32-p4-function-ev-board).  CONFIG_IDF_TARGET is pinned in
# sdkconfig.defaults, so no `idf.py set-target` step is needed.
cmake_minimum_required(VERSION 3.22)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espbrew_node_esp32_p4_function_ev_board)