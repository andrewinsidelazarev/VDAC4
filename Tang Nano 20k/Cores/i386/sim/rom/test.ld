/* Тестовое ПЗУ модели ПК: код с адреса E000h сегмента F000h, вектор сброса — FFF0h. */
SECTIONS {
    . = 0xE000;
    .text : { *(.text) }
    . = 0xFFF0;
    .reset : { *(.reset) }
    /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame) }
}
