idf_component_register(SRCS app.c ps2_hid.c c64_sid.c
                       INCLUDE_DIRS "." "${ZM_SDK_INCLUDE}" "${CRSID_DIR}")
# Без ivopts: литерал «адрес минус смещение» загрузчик ESP переводит неверно (Cores/MD/tests/check_elf_pointers.py).
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-ivopts $<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
target_compile_definitions(${COMPONENT_LIB} PRIVATE NDEBUG)
# cRSID написан под gnu99; его предупреждения (register, static в inline, знаковые сравнения) — не ошибки, как у SID.ELF.
set_source_files_properties(c64_sid.c PROPERTIES COMPILE_OPTIONS
    "-Wno-error;-Wno-unused;-Wno-unused-parameter;-Wno-implicit-fallthrough;-Wno-sign-compare;-Wno-missing-field-initializers")
