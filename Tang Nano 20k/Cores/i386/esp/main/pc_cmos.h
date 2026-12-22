// Часы и память настроек ПК (CMOS, микросхема MC146818) (22.12.2026).
// Порт 70h — номер ячейки (запись приходит событием кольца), порт 71h — ячейка: чтение «с ожиданием»,
// запись — событием. Время берётся у хозяина (в слое ESP — часы Evo или сети) в момент чтения.
#ifndef PC_CMOS_H
#define PC_CMOS_H
#include <stdint.h>

typedef struct pc_time { int year, month, day, hour, minute, second, weekday; } pc_time_t;   // weekday: 1 — воскресенье

typedef struct pc_cmos {
    uint8_t index;
    uint8_t ram[128];
    void (*now)(void *ctx, pc_time_t *t);       // текущее время
    void *ctx;
} pc_cmos_t;

// ram_kb — память ПК в килобайтах (вместе с первым мегабайтом); hdd — есть ли жёсткий диск.
void pc_cmos_init(pc_cmos_t *cmos, void (*now)(void *, pc_time_t *), void *ctx, uint32_t ram_kb, int hdd);
void pc_cmos_reset(pc_cmos_t *cmos);                    // кнопка RESET: забыть «куда вернуться после сброса» (байт 0Fh)
void pc_cmos_index(pc_cmos_t *cmos, uint8_t value);     // запись в порт 70h
uint8_t pc_cmos_read(pc_cmos_t *cmos);                  // чтение порта 71h
void pc_cmos_write(pc_cmos_t *cmos, uint8_t value);     // запись в порт 71h

#endif
