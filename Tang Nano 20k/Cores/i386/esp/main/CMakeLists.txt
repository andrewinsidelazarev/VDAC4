idf_component_register(SRCS app.c pc_machine.c pc_ide.c pc_kbc.c pc_cmos.c pc_menu.c pc_opl.c pc_sound.c pc_sb.c pc_fat.c pc_cache.c
                            pc_net.c pc_nat.c
                       INCLUDE_DIRS "." "${ZM_SDK_INCLUDE}")
# Без ivopts: литерал «адрес минус смещение» загрузчик ESP переводит неверно (Cores/MD/tests/check_elf_pointers.py).
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-ivopts $<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
target_compile_definitions(${COMPONENT_LIB} PRIVATE NDEBUG)
