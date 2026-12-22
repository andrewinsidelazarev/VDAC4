// Проверка создания диска (22.12.2026): pc_fat.c делает новый диск из release/PC/HDD.IMG, как это делает меню
// ядра. Содержимое потом сверяет независимая программа на Python (tests/run_host.py, fat_check).
// Ключи: корень ядра, папка для результата.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_fat.h"

static int checks = 0, errors = 0;
#define CHECK(what, ok) do { checks++; if (!(ok)) { errors++; printf("ОШИБКА: %s\n", what); } } while (0)
typedef struct { uint8_t *d; uint32_t sectors; } img_t;
static int i_read(void *c, uint32_t at, uint32_t n, uint8_t *b) { img_t *i = c; if (at + n > i->sectors) return -1; memcpy(b, i->d + (size_t)at * 512, (size_t)n * 512); return 0; }
static int i_write(void *c, uint32_t at, uint32_t n, const uint8_t *b) { img_t *i = c; if (at + n > i->sectors) return -1; memcpy(i->d + (size_t)at * 512, b, (size_t)n * 512); return 0; }
static int shown, stop_at;
static int show(void *c, const char *name) { (void)c; (void)name; return ++shown == stop_at; }

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    char path[600];
    snprintf(path, sizeof path, "%s/release/PC/HDD.IMG", argv[1]);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("PASS fat_host: пропущено — нет %s\n", path); return 0; }
    fseek(f, 0, SEEK_END); img_t src = {0, (uint32_t)(ftell(f) / 512)}; fseek(f, 0, SEEK_SET);
    src.d = malloc((size_t)src.sectors * 512);
    CHECK("исходный образ читается", fread(src.d, 512, src.sectors, f) == src.sectors);
    fclose(f);
    const pc_blk_t from = {&src, src.sectors, i_read, i_write};
    static const uint32_t cyl[] = {136, 508, 1015};              // 70, 250 и 500 МБ — размеры из меню
    for (int k = 0; k < 3; k++) {
        img_t out = {malloc((size_t)cyl[k] * 1008 * 512), cyl[k] * 1008};
        memset(out.d, 0xA5, (size_t)out.sectors * 512);          // файл на карте создаётся неочищенным — мусор внутри
        const pc_blk_t to = {&out, out.sectors, i_read, i_write};
        shown = 0; stop_at = 0;
        const int n = pc_fat_create(&to, &from, show, NULL);
        printf("%u цилиндров: файлов %d, показано имён %d\n", (unsigned)cyl[k], n, shown);
        CHECK("скопированы файлы DOS", n > 50);
        snprintf(path, sizeof path, "%s/new%d.img", argv[2], k);
        f = fopen(path, "wb");
        CHECK("результат записан", f && fwrite(out.d, 512, out.sectors, f) == out.sectors);
        if (f) fclose(f);
        if (k == 0) {
            const pc_blk_t empty = {&out, out.sectors, i_read, i_write};
            CHECK("без исходного диска — чистый диск", pc_fat_create(&empty, NULL, show, NULL) == 0 && out.d[510] == 0x55);
            stop_at = shown + 5;
            CHECK("прерывание копирования", pc_fat_create(&to, &from, show, NULL) == PC_FAT_STOPPED);
            const pc_blk_t small = {&out, 1000, i_read, i_write};
            CHECK("слишком маленький диск — отказ", pc_fat_create(&small, &from, show, NULL) == PC_FAT_ERROR);
        }
        free(out.d);
    }
    if (errors) printf("FAIL fat_host: ошибок %d из %d\n", errors, checks); else printf("PASS fat_host: %d проверок\n", checks);
    return errors ? 1 : 0;
}
