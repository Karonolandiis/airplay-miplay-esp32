cmake_minimum_required(VERSION 3.16)
set(PROJECT_VER "1.0.0")
# Default ESP-IDF flash args target factory ota_0. Never use them.
set(ENV{ESPTOOL_WRAPPER} "${CMAKE_CURRENT_SOURCE_DIR}/tools/image_only.py")
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/.tools/components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(kabu_dual)
