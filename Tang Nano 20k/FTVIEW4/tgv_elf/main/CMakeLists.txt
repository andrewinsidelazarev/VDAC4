# Декодер MP3 — тот же, что MP3.ELF музыкального плеера VDAC4 (Sound/modules/mp3, Helix), вкомпилирован
# сюда, как в VIDEO.ELF: его main переименован в mp3_main (сборка ELF задаёт всем main=app_main).
set(TGV_MP3_DIR "${VDAC_ROOT}/VDAC4/ESP32 S3 Zero N8R8/Sound/modules/mp3/main" CACHE PATH "mp3_source.c")
set(TGV_HELIX_DIR "${ZM_ROOT}/managed_components/chmorgan__esp-libhelix-mp3/libhelix-mp3" CACHE PATH "Helix MP3")
file(GLOB TGV_HELIX_SRCS "${TGV_HELIX_DIR}/*.c" "${TGV_HELIX_DIR}/real/*.c")
idf_component_register(SRCS "app.c" "${TGV_MP3_DIR}/mp3_source.c" ${TGV_HELIX_SRCS}
    PRIV_INCLUDE_DIRS "${ZM_ROOT}/modules/sdk/include" "${TGV_HELIX_DIR}/pub" "${TGV_HELIX_DIR}/real")
set_source_files_properties("${TGV_MP3_DIR}/mp3_source.c" PROPERTIES COMPILE_DEFINITIONS "app_main=mp3_main")
set_source_files_properties(${TGV_HELIX_SRCS} PROPERTIES COMPILE_OPTIONS "-w")
# -fno-ivopts: без него компилятор может сохранить в коде «адрес минус смещение», а загрузчик ELF
# прошивки переведёт такое число по чужой секции (так падал AMIGA.ELF 0.8, см. VDAC4).
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-ivopts)
set_source_files_properties("app.c" PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra")
target_compile_definitions(${COMPONENT_LIB} PRIVATE NDEBUG)
