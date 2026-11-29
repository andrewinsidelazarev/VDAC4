idf_component_register(SRCS "app.c" "../src/scene.c"
    PRIV_INCLUDE_DIRS "../src" "${VDAC_ROOT}/Tang Nano 20k/BL616/copro" "${ZM_ROOT}/modules/sdk/include")
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wall -Wextra -Wframe-larger-than=2048)
