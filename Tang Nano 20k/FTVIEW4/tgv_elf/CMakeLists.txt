# TGV.ELF — приложение ESP32-S3 платы VDAC4 для видеоплеера FTVIEW4 (банк TGV): звук MP3 роликов TGV.
# Собирается ESP-IDF как модуль загрузчика ELF прошивки VDAC4: build.ps1.
cmake_minimum_required(VERSION 3.16)
set(VDAC_ROOT "E:/zx/Tang Nano 20k VDAC" CACHE PATH "VDAC4 SDK root")
set(ZM_ROOT "${VDAC_ROOT}/VDAC4/ESP32 S3 Zero N8R8/Firmware")
set(EXTRA_COMPONENT_DIRS "${ZM_ROOT}/components/elf_loader" "${ZM_ROOT}/components/cmake_utilities")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(tgv)
include(elf_loader)
project_elf(tgv)
