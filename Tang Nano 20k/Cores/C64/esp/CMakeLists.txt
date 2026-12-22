# C64.ELF — слой ESP ядра Commodore 64 на VDAC4: приложение ESP (ABI 1.9+). Звук — cRSID 1.58 (Hermit) в виде SID.ELF.
# Сборка — tools/build.ps1 (idf.py, цель elf; итог build/c64_vdac4.app.elf → dist/C64.ELF).
cmake_minimum_required(VERSION 3.16)
set(VDAC4_ROOT "E:/zx/Tang Nano 20k VDAC/VDAC4" CACHE PATH "VDAC4 source tree")
set(ZM_ROOT "${VDAC4_ROOT}/ESP32 S3 Zero N8R8/Firmware")
set(ZM_SDK_INCLUDE "${ZM_ROOT}/modules/sdk/include" CACHE PATH "zm_app.h — ABI приложений ESP")
set(CRSID_DIR "${VDAC4_ROOT}/ESP32 S3 Zero N8R8/Sound/components/crsid" CACHE PATH "cRSID 1.58")
set(EXTRA_COMPONENT_DIRS "${ZM_ROOT}/components/elf_loader" "${ZM_ROOT}/components/cmake_utilities")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(c64_vdac4)
include("${ZM_ROOT}/components/elf_loader/elf_loader.cmake")
project_elf(c64_vdac4)
