# DEMO3D.ELF — 3D-дема: тор и кубы считает сопроцессор BL616 (свои 3D-команды), приложение ESP,
# хост FT812 эмулятора Tang (zm_core_t::ft_*, ABI 1.3).
# Сборка: build.bat (ELF — build/DEMO3D.ELF, запускатель для карты — _SD/DEMO3D.SPG).
cmake_minimum_required(VERSION 3.16)
set(ZM_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../ESP32 S3 Zero N8R8/Firmware")
set(EXTRA_COMPONENT_DIRS "${ZM_ROOT}/components/elf_loader"
                         "${ZM_ROOT}/components/cmake_utilities")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(demo3d)
include(elf_loader)
project_elf(demo3d)
