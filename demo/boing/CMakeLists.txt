# BOING.ELF — дема «прыгающий шарик» (по мотивам Boing Ball Amiga): приложение ESP,
# хост FT812 эмулятора Tang (zm_core_t::ft_*, ABI 1.3), звук — в ЦАП I2S.
# Сборка: build.bat (ELF — build/BOING.ELF, запускатель для карты — _SD/BOING.SPG).
cmake_minimum_required(VERSION 3.16)
set(ZM_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../ESP32 S3 Zero N8R8/Firmware")
set(EXTRA_COMPONENT_DIRS "${ZM_ROOT}/components/elf_loader"
                         "${ZM_ROOT}/components/cmake_utilities")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(boing)
include(elf_loader)
project_elf(boing)
