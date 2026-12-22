/* SPDX-License-Identifier: GPL-3.0-or-later
 * SID C64.ELF (14.11.2026): синтез звука C64 по записям в регистры SID, которые ядро кладёт в кольцо событий.
 * Звуковая часть — cRSID 1.58 (Hermit) в ускоренном виде SID.ELF (sid_synth.inc): огибающие ADSR, волны с
 * передискретизацией ×5, фильтр 6581/8580, громкость. Процессор C64 cRSID здесь не работает — регистры пишет
 * настоящая машина в ПЛИС, а здесь только их значения и такт записи.
 * Отсчёты — на C64_SID_RATE (44 100 Гц, как у SID.ELF: под неё таблицы фильтров cRSID), в 48 кГц их переводит
 * md_resample.h.
 */
#ifndef C64_SID_H
#define C64_SID_H
#include <stdint.h>
#include "zm_app.h"

#define C64_SID_RATE 44100u
#define C64_SID_CHIPS 2u

typedef struct {
    uint32_t at;        /* такт C64 от начала куска */
    uint8_t chip;       /* 0 — SID 1, 1 — SID 2 */
    uint8_t reg;        /* 0x00…0x1F */
    uint8_t data;
} c64_sid_ev_t;

/* Память (внутренняя, если есть) и cRSID: модель 6581 или 8580, микросхем 1 или 2, тактов C64 в секунду.
   ZM_OK / ZM_NO_MEMORY. */
int c64_sid_open(const zm_core_t *core, unsigned model, unsigned chips, uint32_t c64_hz);
void c64_sid_close(void);
/* Сброс SID (регистры, огибающие, фильтры) — как RESET микросхемы; модель и число — заново. */
void c64_sid_reset(unsigned model, unsigned chips);
/* Тактов C64 в секунду (PAL 982 800, NTSC 1 025 700 у VDAC4: кадр C64 подстроен под 50 / 60 Гц HDMI). */
void c64_sid_set_clock(uint32_t c64_hz);
/* Настоящая частота отсчётов: тактов на отсчёт cRSID считает с 4 битами дроби (PAL: 356/16 = 22,25 вместо 22,286),
   и отсчётов на секунду времени C64 чуть больше C64_SID_RATE (PAL 44 172). Её и ждёт пересчёт в 48 кГц. */
uint32_t c64_sid_rate(void);
/* frames отсчётов: события ev[0…n) по возрастанию at применяются в свой такт (огибающие догоняются до него).
   out — стерео float (±1). Ответ — тактов C64, которые покрыл кусок; *used — сколько событий взято (события
   с at не меньше ответа остаются вызывающему на следующий кусок). */
uint32_t c64_sid_render(const c64_sid_ev_t *ev, unsigned n, unsigned *used, unsigned frames, float *out);
/* Только применить события (догон без звука): регистры и огибающие до такта cycles. */
void c64_sid_skip(const c64_sid_ev_t *ev, unsigned n, uint32_t cycles);
#endif
