/* SPDX-License-Identifier: GPL-3.0-or-later
 * Проверка звука C64.ELF на ПК (14.11.2026): c64_sid.c (cRSID в виде SID.ELF) с заглушкой прошивки.
 *   1. Нота 440 Гц треугольником (регистр частоты — по такту C64 VDAC4 982 800 Гц): частота по переходам через
 *      ноль — 440 ± 0,5 Гц, уровень.
 *   2. Три пилы на полной громкости — пиковый уровень (для громкости SND_GAIN), 6581 и 8580.
 *   3. Тот же поток событий кусками по 256 и по 37 отсчётов — отсчёты бит в бит одинаковы (события и
 *      огибающие не зависят от нарезки).
 *   4. Фильтр: пила 2 кГц через ФНЧ со срезом ~300 Гц тише пилы без фильтра (8580 и 6581).
 *   5. Огибающая: атака 2 мс (A = 0) — уровень на 4 мс от записи gate почти полный, через 20 мс после снятия
 *      gate при R = 0 (6 мс) — тишина.
 * Сборка и запуск — tests/run_snd.py; WAV примеров — в папку стадии.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../esp/main/c64_sid.c"

static void *h_alloc(size_t n, uint32_t caps) { (void)caps; return calloc(1, n); }
static void h_free(void *p) { free(p); }
static void h_log(const char *f, ...)
{
    va_list a;
    va_start(a, f);
    vprintf(f, a);
    va_end(a);
    printf("\n");
}

static int fails;
#define CHECK(x, ...) do { if (!(x)) { printf("ОШИБКА: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

#define HZ 982800u
#define SEC 44100u

static c64_sid_ev_t evs[4096];
static unsigned nev;
static void ev(uint32_t at, unsigned reg, unsigned data) { evs[nev].at = at; evs[nev].chip = 0; evs[nev].reg = (uint8_t)reg; evs[nev].data = (uint8_t)data; nev++; }

/* весь поток событий кусками по block отсчётов; out — моно (левый) float */
static void render_all(float *out, unsigned frames, unsigned block, unsigned model)
{
    c64_sid_reset(model, 1);
    static float buf[2 * 4096];
    unsigned k = 0;
    uint64_t t = 0;
    for (unsigned done = 0; done < frames;) {
        const unsigned n = frames - done < block ? frames - done : block;
        static c64_sid_ev_t blk[4096];
        unsigned m = 0;
        for (unsigned i = k; i < nev; i++) {
            blk[m] = evs[i];
            blk[m].at = evs[i].at > t ? (uint32_t)(evs[i].at - t) : 0;
            m++;
        }
        unsigned used = 0;
        const uint32_t cyc = c64_sid_render(blk, m, &used, n, buf);
        k += used;
        t += cyc;
        for (unsigned i = 0; i < n; i++) out[done + i] = buf[2 * i];
        done += n;
    }
}

static void wav(const char *dir, const char *name, const float *x, unsigned n)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const uint32_t bytes = n * 2;
    uint8_t h[44] = "RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0....\x00\0\0\0\x02\0\x10\0data....";
    uint32_t v;
    v = 36 + bytes; memcpy(h + 4, &v, 4);
    v = SEC; memcpy(h + 24, &v, 4);
    v = SEC * 2; memcpy(h + 28, &v, 4);
    memcpy(h + 40, &bytes, 4);
    fwrite(h, 1, 44, f);
    for (unsigned i = 0; i < n; i++) {
        float s = x[i] * 3.0f;
        if (s > 1) s = 1; if (s < -1) s = -1;
        const int16_t q = (int16_t)(s * 32767);
        fwrite(&q, 2, 1, f);
    }
    fclose(f);
}

/* пик и СКЗ без постоянной составляющей (у cRSID она есть: сглаживание громкости $D418 в RealSIDmode) */
static void stats(const float *x, unsigned a, unsigned b, float *peak, float *rms)
{
    double s = 0, m = 0, mean = 0;
    for (unsigned i = a; i < b; i++) mean += x[i];
    mean /= (b - a);
    for (unsigned i = a; i < b; i++) { const double d = x[i] - mean; s += d * d; if (fabs(d) > m) m = fabs(d); }
    *peak = (float)m;
    *rms = (float)sqrt(s / (b - a));
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : ".";
    static zm_core_t core;
    memset(&core, 0, sizeof core);
    core.alloc = h_alloc;
    core.free = h_free;
    core.log = h_log;
    c64_sid_open(&core, 6581, 1, HZ);
    static float a[SEC * 2], b[SEC * 2];
    float peak, rms;

    /* 1. 440 Гц треугольником */
    const unsigned f440 = (unsigned)lround(440.0 * 16777216.0 / HZ);
    nev = 0;
    ev(100, 0x18, 0x0F);
    ev(200, 0x00, f440 & 0xFF); ev(204, 0x01, f440 >> 8);
    ev(208, 0x05, 0x09); ev(212, 0x06, 0xF0);
    ev(1000, 0x04, 0x11);
    for (unsigned model = 6581; model <= 8580; model += 1999) {
        render_all(a, SEC, 256, model);
        unsigned cross = 0, first = 0, last = 0;
        for (unsigned i = SEC / 10; i < SEC; i++)
            if (a[i - 1] < 0 && a[i] >= 0) { if (!cross) first = i; last = i; cross++; }
        /* отсчётов на секунду времени C64 — c64_sid_rate (44 172 у PAL), так их и играет пересчёт в 48 кГц */
        const double hz = cross > 1 ? (cross - 1) * (double)c64_sid_rate() / (last - first) : 0;
        stats(a, SEC / 10, SEC, &peak, &rms);
        printf("%u: отсчётов в секунду C64 %u; треугольник 440 Гц: %.2f Гц, пик %.3f, СКЗ %.3f (%.1f дБFS)\n", model, (unsigned)c64_sid_rate(), hz, peak, rms, 20 * log10(rms));
        CHECK(fabs(hz - 440.0) < 0.5, "%u: частота %.2f вместо 440", model, hz);
        if (model == 6581) wav(dir, "tri440_6581.wav", a, SEC);
    }

    /* 2. три пилы на полной громкости */
    nev = 0;
    ev(100, 0x18, 0x0F);
    const unsigned fr[3] = {220, 277, 330};
    for (unsigned v = 0; v < 3; v++) {
        const unsigned r = (unsigned)lround(fr[v] * 16777216.0 / HZ);
        ev(200 + 40 * v, 7 * v + 0, r & 0xFF); ev(204 + 40 * v, 7 * v + 1, r >> 8);
        ev(208 + 40 * v, 7 * v + 5, 0x00); ev(212 + 40 * v, 7 * v + 6, 0xF0);
        ev(1000 + 8 * v, 7 * v + 4, 0x21);
    }
    for (unsigned model = 6581; model <= 8580; model += 1999) {
        render_all(a, SEC, 256, model);
        stats(a, SEC / 10, SEC, &peak, &rms);
        printf("%u: три пилы: пик %.3f, СКЗ %.3f (%.1f дБFS); с x3 md_resample — пик %.2f\n", model, peak, rms,
               20 * log10(rms), peak * 3);
        if (model == 8580) wav(dir, "saw3_8580.wav", a, SEC);
    }

    /* 3. нарезка кусков: 256 против 37 (и события посреди куска) */
    nev = 0;
    ev(100, 0x18, 0x0F);
    unsigned at = 300;
    for (unsigned i = 0; i < 400; i++) {                     /* гамма с атакой и отпусканием, пульс с шириной */
        const unsigned r = (unsigned)lround((200.0 + 13.0 * (i % 37)) * 16777216.0 / HZ);
        ev(at, 0x00, r & 0xFF); ev(at + 4, 0x01, r >> 8);
        ev(at + 8, 0x02, (i * 37) & 0xFF); ev(at + 12, 0x03, (i >> 3) & 0x0F);
        ev(at + 16, 0x05, 0x23); ev(at + 20, 0x06, 0x84);
        ev(at + 24, 0x04, 0x41);
        ev(at + 2000 + (i * 97) % 400, 0x04, 0x40);       /* до следующей ноты: события ядра — по времени */
        at += 2453;
    }
    render_all(a, SEC, 256, 6581);
    render_all(b, SEC, 37, 6581);
    /* шум дизеринга cRSID (±2 младших разряда) идёт дальше между прогонами (synth_reset хранит его LFSR, как
       static в cRSID) — разница больше 4 разрядов значит другое время событий или огибающих */
    unsigned diff = 0;
    float dmax = 0;
    for (unsigned i = 0; i < SEC; i++) {
        const float d = fabsf(a[i] - b[i]);
        if (d > dmax) dmax = d;
        if (d > 4.5f / 32768.0f) diff++;
    }
    printf("наибольшая разница %.1f разряда (дизеринг — до 4)\n", dmax * 32768.0f);
    printf("нарезка 256 / 37: разных отсчётов %u из %u\n", diff, SEC);
    CHECK(diff == 0, "нарезка меняет звук: %u отсчётов", diff);
    wav(dir, "scale_6581.wav", a, SEC);

    /* 4. фильтр: пила 2 кГц, ФНЧ ~300 Гц против без фильтра */
    for (unsigned model = 6581; model <= 8580; model += 1999) {
        float rms_dry, rms_lp;
        const unsigned r = (unsigned)lround(2000.0 * 16777216.0 / HZ);
        nev = 0;
        ev(100, 0x18, 0x0F);
        ev(200, 0x00, r & 0xFF); ev(204, 0x01, r >> 8); ev(208, 0x05, 0x00); ev(212, 0x06, 0xF0);
        ev(1000, 0x04, 0x21);
        render_all(a, SEC / 2, 256, model);
        stats(a, SEC / 10, SEC / 2, &peak, &rms_dry);
        nev = 0;
        ev(100, 0x18, 0x1F);                                 /* ФНЧ, громкость 15 */
        ev(104, 0x15, 0x00); ev(108, 0x16, 0x10); ev(112, 0x17, 0x01);   /* срез низкий, голос 1 — в фильтр */
        ev(200, 0x00, r & 0xFF); ev(204, 0x01, r >> 8); ev(208, 0x05, 0x00); ev(212, 0x06, 0xF0);
        ev(1000, 0x04, 0x21);
        render_all(a, SEC / 2, 256, model);
        stats(a, SEC / 10, SEC / 2, &peak, &rms_lp);
        printf("%u: пила 2 кГц: без фильтра СКЗ %.4f, ФНЧ %.4f (%.1f дБ)\n", model, rms_dry, rms_lp, 20 * log10(rms_lp / rms_dry));
        CHECK(rms_lp < rms_dry * 0.5f, "%u: ФНЧ не убавил пилу", model);
    }

    /* 5. огибающая: A = 0 (2 мс), R = 0 (6 мс) */
    nev = 0;
    ev(100, 0x18, 0x0F);
    {
        const unsigned r = (unsigned)lround(1000.0 * 16777216.0 / HZ);
        ev(200, 0x00, r & 0xFF); ev(204, 0x01, r >> 8); ev(208, 0x05, 0x00); ev(212, 0x06, 0xF0);
    }
    ev(HZ / 10, 0x04, 0x11);                                 /* gate на 100 мс */
    ev(HZ / 5, 0x04, 0x10);                                  /* снят на 200 мс */
    render_all(a, SEC / 2, 256, 8580);
    float p_full, p_att, p_rel;
    stats(a, SEC * 15 / 100, SEC * 19 / 100, &p_full, &rms);
    stats(a, SEC / 10 + SEC * 4 / 1000, SEC / 10 + SEC * 6 / 1000, &p_att, &rms);
    stats(a, SEC / 5 + SEC * 20 / 1000, SEC / 5 + SEC * 40 / 1000, &p_rel, &rms);
    printf("огибающая: полный %.3f, через 4–6 мс атаки %.3f, через 20–40 мс отпускания %.4f\n", p_full, p_att, p_rel);
    CHECK(p_att > p_full * 0.8f, "атака медленнее 4 мс");
    CHECK(p_rel < p_full * 0.02f, "отпускание не кончилось за 20 мс");

    c64_sid_close();
    printf(fails ? "ОШИБОК: %d\n" : "ВСЁ ВЕРНО\n", fails);
    return fails ? 1 : 0;
}
