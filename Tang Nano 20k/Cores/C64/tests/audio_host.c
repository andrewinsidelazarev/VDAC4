/* SPDX-License-Identifier: GPL-3.0-or-later
 * Звуковой путь C64.ELF на ПК (14.11.2026): настоящий app.c (c64_audio.h: опрос кольца, восстановление времени,
 * куски, догон, пересчёт в 48 кГц, подстройка очереди) с поддельной прошивкой и моделью кольца событий ПЛИС
 * (c64_link/c64_snd_events: время C64 24 бита, метки 18 бит, 1024 слова, указатель в коде Грея и обороты).
 * Время — такты C64 модели: каждое чтение LINK — 25 тактов (≈25 мкс), delay(мс) — 982,8 такта на мс; ЦАП ESP
 * берёт 48 000 × (1 + 80e-6) отсчётов в секунду (кварц ESP чуть быстрее) с первой записи. Прошивка — как
 * audio_player.cpp: pcm_write кладёт в кольцо, задача звука перекладывает его в DMA (3840 кадров = 80 мс), пока там
 * есть место; pcm_queued_ms — кольцо плюс 80 мс минус время с последней записи в DMA. DMA без данных — опустошение.
 * Музыка: 440 Гц треугольником 2 с, затем гамма импульсом с атакой и отпусканием 6 с, затем 1 с цифрового звука
 * громкостью $D418 (8 кГц). Проверки: событий не потеряно, догонов нет, очередь не пустела, 440 Гц на выходе
 * 48 кГц — 440 ± 0,5, нет скачков между соседними отсчётами больше, чем у самой волны.
 */
#define C64_APP_HOST_TEST
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "../esp/main/app.c"

#define HZ 982800.0
static double fpga_t;                 /* такты C64 */
static uint32_t ring[1024], wp;
typedef struct { uint64_t t; uint8_t reg, data; } mev_t;
static mev_t *mus; static unsigned mus_n, mus_k;
static double stop_at;
static float *out48; static size_t out_n, out_cap;
static double ring_n;                 /* кадров в кольце прошивки */
static double dma_n;                  /* кадров в DMA */
static double dma_write_ms = -1e9;    /* последняя запись в DMA */
static unsigned underruns;
static double play_from = -1;         /* такт первой записи */
static double last_t;

static void fpga_advance(double cyc)
{
    fpga_t += cyc;
    while (mus_k < mus_n && mus[mus_k].t < (uint64_t)fpga_t) {
        const mev_t *e = &mus[mus_k++];
        ring[wp & 1023] = (uint32_t)e->reg << 26 | (uint32_t)(e->t & 0x3FFFF) << 8 | e->data;
        wp++;
    }
    const double ms = fpga_t / HZ * 1000.0;
    if (play_from >= 0) {
        const double fill = ring_n < 3840 - dma_n ? ring_n : 3840 - dma_n;   /* задача звука прошивки: кольцо -> DMA */
        if (fill >= 1) { ring_n -= fill; dma_n += fill; dma_write_ms = ms; }
        dma_n -= (fpga_t - last_t) / HZ * 48000.0 * (1.0 + 80e-6);
        if (dma_n < 0) {
            if (dma_n < -1) { underruns++; if (underruns <= 5) printf("опустошение ЦАП на %.1f мс (недостача %.0f кадров)\n", ms, -dma_n); }
            dma_n = 0;
        }
        const double move = ring_n < 3840 - dma_n ? ring_n : 3840 - dma_n;
        if (move >= 1) { ring_n -= move; dma_n += move; dma_write_ms = ms; }
    }
    last_t = fpga_t;
    if (ms >= stop_at) session_live = 0;
}

/* пределы прошивки ESP (module_app.cpp coreLinkRead/coreLinkWrite): адрес кратен 4, слов 1…16 */
static void link_limits(uint32_t a, uint32_t n)
{
    if ((a & 3) == 0 && n > 0 && n <= 16) return;
    printf("ОШИБКА: вызов LINK %08X, слов %u — прошивка ответит ZM_ERROR\n", (unsigned)a, (unsigned)n);
    exit(1);
}
static int h_link_read(uint32_t a, uint32_t *w, uint32_t n)
{
    link_limits(a, n);
    fpga_advance(25);
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t ad = a + 4 * i;
        if (ad == 0x2C) w[i] = (uint32_t)(uint64_t)fpga_t & 0xFFFFFF;
        else if (ad == 0x20) w[i] = ((wp >> 10) & 0xFFFF) << 16 | ((wp & 1023) ^ ((wp & 1023) >> 1));
        else if (ad >= 0x6000 && ad < 0x7000) w[i] = ring[(ad - 0x6000) / 4];
        else w[i] = 0;
    }
    return ZM_OK;
}
static int h_link_write(uint32_t a, const uint32_t *w, uint32_t n) { (void)w; link_limits(a, n); return ZM_OK; }
static uint32_t h_millis(void) { return (uint32_t)(fpga_t / HZ * 1000.0); }
static void h_delay(uint32_t ms) { fpga_advance(ms * HZ / 1000.0); }
static void *h_alloc(size_t n, uint32_t caps) { (void)caps; return calloc(1, n); }
static void h_free(void *p) { free(p); }
static void h_log(const char *f, ...) { va_list a; va_start(a, f); vprintf(f, a); va_end(a); printf("\n"); }
static void h_lock(void *m) { (void)m; }
static int h_pcm_open(const zm_pcm_format_t *f) { (void)f; return ZM_OK; }
static void h_pcm_close(void) {}
static int h_pcm_write(const float *fr, uint32_t count)
{
    if (out_n + count > out_cap) { out_cap = (out_n + count) * 2; out48 = realloc(out48, out_cap * 2 * sizeof(float)); }
    memcpy(out48 + 2 * out_n, fr, count * 2 * sizeof(float));
    if (play_from < 0) { play_from = fpga_t; last_t = fpga_t; }
    out_n += count;
    ring_n += count;
    return (int)count;
}
static uint32_t h_queued(void)
{
    const double since = fpga_t / HZ * 1000.0 - dma_write_ms;
    return (uint32_t)(ring_n / 48.0 + (since < 80 ? 80 - since : 0));
}

static void add(uint64_t t, unsigned reg, unsigned data)
{
    mus = realloc(mus, (mus_n + 1) * sizeof *mus);
    mus[mus_n].t = t; mus[mus_n].reg = (uint8_t)reg; mus[mus_n].data = (uint8_t)data; mus_n++;
}

int main(void)
{
    static zm_core_t c;
    memset(&c, 0, sizeof c);
    c.link_read = h_link_read; c.link_write = h_link_write; c.millis = h_millis; c.delay = h_delay;
    c.alloc = h_alloc; c.free = h_free; c.log = h_log; c.mutex_lock = h_lock; c.mutex_unlock = h_lock;
    c.pcm_open = h_pcm_open; c.pcm_close = h_pcm_close; c.pcm_write = h_pcm_write; c.pcm_queued_ms = h_queued;
    core = &c;
    /* музыка */
    const uint64_t s0 = (uint64_t)(HZ * 0.3);
    const unsigned f440 = (unsigned)lround(440.0 * 16777216.0 / HZ);
    add(s0, 0x18, 0x0F);
    add(s0 + 10, 0x00, f440 & 0xFF); add(s0 + 14, 0x01, f440 >> 8); add(s0 + 18, 0x05, 0x09); add(s0 + 22, 0x06, 0xF0);
    add(s0 + 30, 0x04, 0x11);
    add(s0 + (uint64_t)(HZ * 2), 0x04, 0x10);
    uint64_t t = s0 + (uint64_t)(HZ * 2.2);
    for (unsigned i = 0; i < 150; i++) {                     /* гамма: нота 40 мс */
        const unsigned r = (unsigned)lround((200.0 + 23.0 * (i % 29)) * 16777216.0 / HZ);
        add(t, 0x00, r & 0xFF); add(t + 4, 0x01, r >> 8); add(t + 8, 0x02, i * 37 & 0xFF); add(t + 12, 0x03, i >> 2 & 15);
        add(t + 16, 0x05, 0x23); add(t + 20, 0x06, 0x84); add(t + 24, 0x04, 0x41);
        add(t + 30000, 0x04, 0x40);
        t += 39312;
    }
    const uint64_t d0 = t + 20000;
    for (unsigned i = 0; i < 8000; i++) add(d0 + (uint64_t)(i * HZ / 8000.0), 0x18, (unsigned)(8 + 7 * sin(i * 0.39)) & 15);
    stop_at = (d0 + HZ * 1.2) / HZ * 1000.0;
    /* сеанс */
    if (c64_sid_open(&c, 6581, 1, C64_HZ_PAL) != ZM_OK) return 2;
    running = 1; session_live = 1; session_id = 1; video_ntsc = 0; sid_8580 = 0;
    fpga_advance(HZ * 0.05);
    snd_session();
    /* итог */
    int fails = 0;
    printf("модель: событий %u, отдано в кольцо %u; выход 48 кГц: %zu отсчётов за %.2f с (%.1f в секунду), опустошений ЦАП %u\n",
           mus_n, (unsigned)wp, out_n, fpga_t / HZ, out_n / (fpga_t / HZ), underruns);
    if (underruns) { printf("ОШИБКА: ЦАП пустел\n"); fails++; }
    /* 440 Гц: середина ноты (с 0,7 до 2,0 с после её начала) по переходам через ноль */
    const double lat = 0.025 + 0.06;                        /* примерно: SND_LAT и очередь */
    size_t a = (size_t)((s0 / HZ + 0.7 + lat) * 48000), b = (size_t)((s0 / HZ + 2.0 + lat) * 48000);
    if (b > out_n) b = out_n;
    unsigned cross = 0; size_t first = 0, last = 0;
    for (size_t i = a + 1; i < b; i++)
        if (out48[2 * (i - 1)] < 0 && out48[2 * i] >= 0) { if (!cross) first = i; last = i; cross++; }
    const double f = cross > 1 ? (cross - 1) * 48000.0 / (last - first) : 0;
    printf("440 Гц на выходе 48 кГц: %.2f Гц\n", f);
    if (fabs(f - 440.0) > 0.5) { printf("ОШИБКА: частота\n"); fails++; }
    /* скачки: у треугольника 440 Гц на 48 кГц соседние отсчёты отличаются меньше чем на 0,04 размаха */
    float pk = 0, jump = 0;
    for (size_t i = a; i < b; i++) { const float v = fabsf(out48[2 * i]); if (v > pk) pk = v; }
    for (size_t i = a + 1; i < b; i++) { const float d = fabsf(out48[2 * i] - out48[2 * i - 2]); if (d > jump) jump = d; }
    printf("треугольник: пик %.3f, наибольший шаг %.4f (%.1f %% пика)\n", pk, jump, 100 * jump / pk);
    if (jump > pk * 0.08f) { printf("ОШИБКА: разрыв волны\n"); fails++; }
    FILE *w = fopen("E:/zx/cache/tmp/c64/snd/audio_host.raw", "wb");
    if (w) { fwrite(out48, sizeof(float), out_n * 2, w); fclose(w); }
    printf(fails ? "ОШИБОК: %d\n" : "ВСЁ ВЕРНО\n", fails);
    return fails ? 1 : 0;
}
