/* SPDX-License-Identifier: GPL-3.0-or-later
 * Громкость звука ПК (22.12.2026): штатный нормализатор прошивки — zm_level.h, тот же, что в плеерах MIDI, SID, OPL.
 *
 * Зачем. Программы ПК играют на очень разной громкости: Doom сам просит у AdLib ноты на 18…46 дБ тише полной, а
 * другая игра бьёт на полную. Нормализатор всё время мерит громкость, как её слышит ухо (стандарт EBU R128), и
 * подводит звук к −12 LUFS. Ограничитель — наш, в пересчёте частоты (pc_resample.h); так же сделано в MIDI.ELF.
 *
 * Два отличия от плееров:
 *   Динамик ПК идёт мимо: гудок, усиленный вместе с тихой музыкой, оглушил бы в наушниках.
 *   Быстрый старт: штатный шаг — 0,5 дБ в секунду, и Doom набирал бы громкость полминуты. Первые 10 секунд звука
 *   усиление идёт к цели по 10 дБ в секунду, дальше — штатно, без рывков. */
#ifndef PC_LEVEL_H
#define PC_LEVEL_H
#include "zm_level.h"
#include "md_resample.h"
#include "pc_sound.h"

#define PC_LEVEL_PRE    7.5f        /* карта до замера: с ним Doom попадает в пределы усиления нормализатора (±18 дБ) */
#define PC_LEVEL_MIN_DB (-18.0f)    /* как у MIDI, SID и OPL */
#define PC_LEVEL_FROM   5u          /* быстрый старт: с пятого замера (0,8 с звука)… */
#define PC_LEVEL_TO     100u        /* …по сотый; замер — каждые 100 мс, тишина не считается */
#define PC_LEVEL_FAST   1.0f        /* дБ за замер */
#define PC_LEVEL_DC     0.0007f     /* срез постоянной составляющей, около 5,5 Гц: у настоящей карты на выходе конденсатор */

typedef struct {
    zm_level_t lv;
    float dc;
    uint32_t blocks;                /* сколько замеров уже учёл быстрый старт */
} pc_level_t;

static void pc_level_reset(pc_level_t *q)
{
    (void)zm_level_process;         /* своё усиление — в pc_level_block */
    zm_level_init(&q->lv, PC_SND_RATE, 0.0f, PC_LEVEL_MIN_DB);
    q->dc = 0.0f;
    q->blocks = 0;
}

/* Быстрый старт: после нового замера — шаг к цели, посчитанной по тому, что уже прозвучало. */
static void pc_level_fast(pc_level_t *q)
{
    zm_level_t *lv = &q->lv;
    if (lv->blocks == q->blocks) return;
    q->blocks = lv->blocks;
    if (q->blocks < PC_LEVEL_FROM || q->blocks > PC_LEVEL_TO) return;
    float to = ZM_LEVEL_TARGET - zm_level_song(lv);
    if (to < lv->min_db) to = lv->min_db;
    if (to > ZM_LEVEL_MAX_DB) to = ZM_LEVEL_MAX_DB;
    const float d = to - lv->gain_db;
    lv->gain_db += d > PC_LEVEL_FAST ? PC_LEVEL_FAST : d < -PC_LEVEL_FAST ? -PC_LEVEL_FAST : d;
}

/* Кусок звука: card — AdLib и Sound Blaster, spk — динамик. Ответ — в card: карта с усилением плюс динамик; громкость
 * MD_RS_GAIN добавит пересчёт частоты. Звук моно, поэтому фильтр замера считается один раз, а энергия — за два канала. */
static void pc_level_block(pc_level_t *q, float *card, const float *spk, unsigned n)
{
    zm_level_t *lv = &q->lv;
    float dc = q->dc;
    for (unsigned i = 0; i < n; i++) {
        float x = card[i] * PC_LEVEL_PRE;
        dc += (x - dc) * PC_LEVEL_DC;
        x -= dc;
        card[i] = x;
        const float y = zm_level_biquad(&lv->highpass, 0, zm_level_biquad(&lv->shelf, 0, x));
        lv->step_sum += 2.0f * y * y;
        if (++lv->step_count == lv->step_len) { zm_level_step(lv); pc_level_fast(q); }
    }
    q->dc = dc;
    const float to = zm_level_gain_to(lv), delta = (to - lv->gain) / (float)n;
    float gain = lv->gain;
    for (unsigned i = 0; i < n; i++) {
        gain += delta;
        card[i] = card[i] * gain * (1.0f / MD_RS_GAIN) + spk[i];
    }
    lv->gain = to;
}
#endif
