cmake_minimum_required(VERSION 3.16)
# Корень репозитория VDAC4: demo/WALL-E лежит в нём, на две папки ниже.
set(VDAC_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." CACHE PATH "VDAC4 repository root")
set(ZM_ROOT "${VDAC_ROOT}/ESP32 S3 Zero N8R8/Firmware")
set(EXTRA_COMPONENT_DIRS "${ZM_ROOT}/components/elf_loader" "${ZM_ROOT}/components/cmake_utilities")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(roomtest)
include(elf_loader)
project_elf(roomtest)
