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

// Текст файла FDAUTO.BAT из корня диска (FAT16, файл в одном кластере); возвращает длину, 0 — файла нет.
static int auto_text(const img_t *i, char *text) {
    const uint8_t *d = i->d;
    const uint32_t part = d[454] | (uint32_t)d[455] << 8 | (uint32_t)d[456] << 16;
    const uint8_t *b = d + (size_t)part * 512;
    const uint32_t spc = b[13], fat = part + (b[14] | b[15] << 8), root = fat + b[16] * (uint32_t)(b[22] | b[23] << 8);
    const uint32_t data = root + (uint32_t)(b[17] | b[18] << 8) * 32 / 512;
    for (uint32_t e = 0; e < 512; e++) {
        const uint8_t *p = d + (size_t)root * 512 + e * 32;
        if (p[0] == 0) break;
        if (memcmp(p, "FDAUTO  BAT", 11) != 0) continue;
        const uint32_t cluster = p[26] | p[27] << 8, size = p[28] | p[29] << 8;
        if (size >= 8192 || size > spc * 512) return 0;
        memcpy(text, d + (size_t)(data + (cluster - 2) * spc) * 512, size);
        text[size] = 0;
        return (int)size;
    }
    return 0;
}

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
    static const uint32_t cyl[] = {136, 508, 1015, 2048};        // 70, 250, 500 МБ и 1 ГБ — размеры из меню
    for (int k = 0; k < 4; k++) {
        img_t out = {malloc((size_t)cyl[k] * 1008 * 512), cyl[k] * 1008};
        memset(out.d, 0xA5, (size_t)out.sectors * 512);          // файл на карте создаётся неочищенным — мусор внутри
        const pc_blk_t to = {&out, out.sectors, i_read, i_write};
        shown = 0; stop_at = 0;
        const int n = pc_fat_create(&to, &from, PC_FAT_LANG_KEEP, show, NULL);
        printf("%u цилиндров: файлов %d, показано имён %d\n", (unsigned)cyl[k], n, shown);
        CHECK("скопированы файлы DOS", n > 50);
        snprintf(path, sizeof path, "%s/new%d.img", argv[2], k);
        f = fopen(path, "wb");
        CHECK("результат записан", f && fwrite(out.d, 512, out.sectors, f) == out.sectors);
        if (f) fclose(f);
        if (k == 0) {
            const pc_blk_t empty = {&out, out.sectors, i_read, i_write};
            CHECK("без исходного диска — чистый диск", pc_fat_create(&empty, NULL, PC_FAT_LANG_KEEP, show, NULL) == 0 && out.d[510] == 0x55);
            stop_at = shown + 5;
            CHECK("прерывание копирования", pc_fat_create(&to, &from, PC_FAT_LANG_KEEP, show, NULL) == PC_FAT_STOPPED);
            const pc_blk_t small = {&out, 1000, i_read, i_write};
            CHECK("слишком маленький диск — отказ", pc_fat_create(&small, &from, PC_FAT_LANG_KEEP, show, NULL) == PC_FAT_ERROR);
        }
        free(out.d);
    }
    // Язык нового диска: файл запуска FDAUTO.BAT. Русский — три строки после первой строки файла; английский — без них;
    // диск, сделанный с русского диска, не получает строки второй раз, а английский с русского — теряет их.
    {
        img_t ru = {malloc((size_t)136 * 1008 * 512), 136 * 1008}, en = {malloc((size_t)136 * 1008 * 512), 136 * 1008};
        img_t ru2 = {malloc((size_t)136 * 1008 * 512), 136 * 1008};
        const pc_blk_t to_ru = {&ru, ru.sectors, i_read, i_write}, to_en = {&en, en.sectors, i_read, i_write}, to_ru2 = {&ru2, ru2.sectors, i_read, i_write};
        static char t_src[8192], t_ru[8192], t_en[8192], t_ru2[8192];
        stop_at = 0;
        CHECK("русский диск создан", pc_fat_create(&to_ru, &from, PC_FAT_LANG_RU, show, NULL) > 50);
        const int n_src = auto_text(&src, t_src), n_ru = auto_text(&ru, t_ru);
        CHECK("исходный файл запуска читается", n_src > 20);
        CHECK("русский: строка DN", strstr(t_ru, "SET DNLNG=RUS\r\n") != NULL);
        CHECK("русский: строка сообщений", strstr(t_ru, "SET LANG=RU\r\n") != NULL);
        CHECK("русский: раскладка", strstr(t_ru, "KEYB.EXE RU,866,\\FREEDOS\\BIN\\KEYBRU.SYS\r\n") != NULL);
        CHECK("русский: строки — сразу после первой строки файла", strstr(t_ru, "\r\nSET LANG=RU") == strchr(t_ru, '\r'));
        CHECK("русский: длина = прежняя + три строки", n_ru > n_src && n_ru - n_src < 160);
        const char *tail = strstr(t_src, "\r\n");
        CHECK("русский: остальной текст тот же", tail && strstr(t_ru, tail + 2) != NULL);
        CHECK("английский диск с русского", pc_fat_create(&to_en, &to_ru, PC_FAT_LANG_EN, show, NULL) > 50);
        const int n_en = auto_text(&en, t_en);
        CHECK("английский: строк языка нет", !strstr(t_en, "DNLNG") && !strstr(t_en, "LANG=") && !strstr(t_en, "KEYB"));
        CHECK("английский: текст равен исходному", n_en == n_src && memcmp(t_en, t_src, (size_t)n_src) == 0);
        CHECK("русский диск с русского", pc_fat_create(&to_ru2, &to_ru, PC_FAT_LANG_RU, show, NULL) > 50);
        const int n_ru2 = auto_text(&ru2, t_ru2);
        CHECK("русский с русского: строки не повторяются", n_ru2 == n_ru && memcmp(t_ru2, t_ru, (size_t)n_ru) == 0);
        snprintf(path, sizeof path, "%s/new_ru.img", argv[2]);
        f = fopen(path, "wb");
        CHECK("русский диск записан", f && fwrite(ru.d, 512, ru.sectors, f) == ru.sectors);
        if (f) fclose(f);
        free(ru.d); free(en.d); free(ru2.d);
    }
    // Установочный компакт-диск I386.ISO (его собирает tools/make_iso.py; путь — третий ключ): диск на 70 МБ и на
    // 1 ГБ без правки языка (их сверяет с образом fat_check.py), русский диск и отказ на обрезанном образе.
    if (argc > 3) {
        f = fopen(argv[3], "rb");
        CHECK("установочный диск открыт", f != NULL);
        if (f) {
            fseek(f, 0, SEEK_END); img_t cd = {0, (uint32_t)(ftell(f) / 512)}; fseek(f, 0, SEEK_SET);
            cd.d = malloc((size_t)cd.sectors * 512);
            CHECK("установочный диск читается", fread(cd.d, 512, cd.sectors, f) == cd.sectors);
            fclose(f);
            const pc_blk_t disc = {&cd, cd.sectors, i_read, NULL};
            static const uint32_t tracks[] = {136, 2048};
            static char t_cd[8192];
            for (int k = 0; k < 2; k++) {
                img_t out = {malloc((size_t)tracks[k] * 1008 * 512), tracks[k] * 1008};
                memset(out.d, 0x5A, (size_t)out.sectors * 512);
                const pc_blk_t to = {&out, out.sectors, i_read, i_write};
                shown = 0; stop_at = 0;
                const int n = pc_fat_create(&to, &disc, PC_FAT_LANG_KEEP, show, NULL);
                printf("с компакт-диска, %u дорожек: файлов %d\n", (unsigned)tracks[k], n);
                CHECK("с компакт-диска: файлы DOS и DN", n > 200);
                CHECK("с компакт-диска: загрузочные секторы", out.d[510] == 0x55 && out.d[63 * 512 + 510] == 0x55 && out.d[63 * 512] == 0xEB);
                snprintf(path, sizeof path, "%s/cd%d.img", argv[2], k);
                f = fopen(path, "wb");
                CHECK("диск с компакт-диска записан", f && fwrite(out.d, 512, out.sectors, f) == out.sectors);
                if (f) fclose(f);
                if (k == 0) {
                    CHECK("русский диск с компакт-диска", pc_fat_create(&to, &disc, PC_FAT_LANG_RU, show, NULL) > 200);
                    auto_text(&out, t_cd);
                    CHECK("с компакт-диска, русский: строки языка", strstr(t_cd, "SET DNLNG=RUS\r\n") && strstr(t_cd, "KEYBRU.SYS\r\n"));
                    snprintf(path, sizeof path, "%s/cd_ru.img", argv[2]);
                    f = fopen(path, "wb");
                    CHECK("русский диск записан", f && fwrite(out.d, 512, out.sectors, f) == out.sectors);
                    if (f) fclose(f);
                    img_t half = {cd.d, cd.sectors / 2};             // тот же образ, но чтение дальше середины — отказ
                    const pc_blk_t cut = {&half, half.sectors, i_read, NULL};
                    CHECK("обрезанный компакт-диск — отказ, а не мусор", pc_fat_create(&to, &cut, PC_FAT_LANG_KEEP, show, NULL) == PC_FAT_ERROR);
                }
                free(out.d);
            }
            free(cd.d);
        }
    }
    if (errors) printf("FAIL fat_host: ошибок %d из %d\n", errors, checks); else printf("PASS fat_host: %d проверок\n", checks);
    return errors ? 1 : 0;
}
