/* SPDX-License-Identifier: GPL-3.0-or-later
 * Пересчёт частоты для звука ПК (22.12.2026): то же, что md_rs_process из md_resample.h, но для одного канала.
 *
 * Звук ПК — моно, а общий с Mega Drive пересчёт ведёт левый и правый каналы отдельно: на двух одинаковых каналах
 * половина работы лишняя. Свёртка — 32 умножения на канал для каждого из 48 000 отсчётов в секунду, и на ESP это
 * заметная доля ядра, которое нужно ещё синтезатору и обслуживанию ПК. Выход совпадает с md_rs_process бит в бит
 * (сверяет tests/snd_host.c). */
#ifndef PC_RESAMPLE_H
#define PC_RESAMPLE_H
#include "md_resample.h"

/* n входных отсчётов моно -> кадры стерео в out (не больше max), оба канала одинаковые; ответ — сколько кадров. */
static unsigned pc_rs_process(md_rs_t *s, const float *in, unsigned n, float *out, unsigned max)
{
    unsigned k = 0;
    float lim = s->lim, lim_min = s->lim_min;
    for (unsigned i = 0; i < n; i++) {
        s->l[s->w & (MD_RS_RING - 1u)] = in[i];
        s->w++;
        while ((int32_t)(s->w - (s->ti + 17u)) >= 0 && k < max) {
            const uint32_t p = s->tf >> 26;
            const float a = (float)((s->tf >> 10) & 0xFFFFu) * (1.0f / 65536.0f);
            const float *k0 = md_rs_kernel[p], *k1 = md_rs_kernel[p + 1];
            const uint32_t base = s->ti - 15u;
            float y = 0.0f;
            for (unsigned j = 0; j < MD_RS_TAPS; j++) y += s->l[(base + j) & (MD_RS_RING - 1u)] * (k0[j] + a * (k1[j] - k0[j]));
            y *= MD_RS_GAIN;
            const float peak = y < 0.0f ? -y : y;
            lim += (1.0f - lim) * MD_RS_RELEASE;
            if (peak * lim > MD_RS_CEILING) lim = MD_RS_CEILING / peak;
            if (lim < lim_min) lim_min = lim;
            out[2 * k] = out[2 * k + 1] = y * lim;
            k++;
            const uint32_t f = s->tf + s->sf;
            s->ti += s->si + (f < s->tf ? 1u : 0u);
            s->tf = f;
        }
    }
    s->lim = lim;
    s->lim_min = lim_min;
    return k;
}
#endif
