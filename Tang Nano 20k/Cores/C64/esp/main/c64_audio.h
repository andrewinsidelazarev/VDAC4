/* SPDX-License-Identifier: GPL-3.0-or-later
 * Звук C64 (C64.ELF 0.1, 14.11.2026): кольцо событий ядра (LINK 1800…, c64_snd_events) + время C64 (LINK 0b) →
 * c64_sid (cRSID в ускоренном виде SID.ELF) → 44 100 Гц → md_resample.h (48 000 Гц, громкость, ограничитель —
 * как у MD.ELF 1.7) → pcm_write. Устроено как md_audio.h MD.ELF.
 *
 * Время ядра — такты C64 (24 бита, LINK 0b; на стоянке машины под развёртку HDMI стоит вместе с ней). Событие —
 * {[31] SID 2, [30:26] регистр, [25:8] такт [17:0], [7:0] байт}: метка — младшие 18 бит времени, полное время
 * ESP восстанавливает по последнему прочитанному (кольцо 18 бит — 266 мс PAL, опрос — не реже 8 мс).
 * Звук отстаёт от ядра на SND_LAT мс: так все события куска уже прочитаны. Кусок — SND_BLOCK отсчётов 44,1 кГц
 * (5,8 мс). Отстали больше чем на SND_SKIP (ESP была занята) — события применяются без звука, звук догоняет.
 * Очередь вывода держится у SND_Q_TARGET подстройкой шага пересчёта в 48 кГц (не больше ±0,3 %): кварцы ПЛИС и
 * ESP разные. pcm_queued_ms прошивки (audio_player.cpp) — её кольцо плюс хвост DMA (8 × 480 кадров = 80 мс на
 * 48 кГц) от последней записи в DMA: пока данные идут, она не меньше ~80 мс, хотя бы своего запаса и не было.
 * Поэтому цель — 100 мс: 80 мс DMA и ~20 мс своей очереди. На старте — 100 мс тишины: после первой же записи
 * прошивка считает DMA полным, и меньшая тишина выглядела бы целью, а настоящий запас набирался бы одной
 * подстройкой (0,3 % — 3 мс в секунду), с высотой звука ниже на ту же долю (стенд tests/audio_host.c, 14.11.2026:
 * с целью 60 мс — 12 опустошений ЦАП за 9 с; с тишиной 20 мс — очередь «74 мс» и подстройка −0,13 %).
 * Частота C64 — по кадрам HDMI: PAL 312 × 63 × 50 = 982 800 тактов в секунду, NTSC 263 × 65 × 60 = 1 025 700.
 */
#include "c64_sid.h"
#include "md_resample.h"

#define R_SND_WP   0x20u          /* {обороты[31:16], указатель в коде Грея[9:0]} */
#define R_SND_TIME 0x2Cu          /* время C64 [23:0] */
#define W_SND      0x6000u        /* кольцо событий, 1024 слова */
#define SND_CELLS  1024u
#define SND_EVQ    8192u
#define SND_BLOCK  256u
#define SND_EVMAX  512u           /* событий за кусок (за 5,8 мс C64 столько не пишет) */
#define SND_Q_TARGET 100.0f       /* мс в очереди вывода: хвост DMA 80 + своя ~20 */
#define SND_PREFILL_MS 100u       /* тишина на старте: DMA и своя очередь — сразу */
#define SND_TRIM_K   5.0e-5f
#define SND_TRIM_MAX 3.0e-3f
#define SND_POLL_MS  8u
#define SND_GAIN     1.0f         /* к выходу cRSID (int16 / 32768) до x3 md_resample — см. README */
#define C64_HZ_PAL  982800u
#define C64_HZ_NTSC 1025700u

static volatile int snd_restart;              /* app.c: машина сброшена (SID тоже) — синтез заново */
static uint32_t snd_evq_t[SND_EVQ];           /* младшие 32 бита полного времени события */
static uint32_t snd_evq_w[SND_EVQ];
static unsigned snd_evq_head, snd_evq_tail;
static unsigned snd_evq_fill(void) { return (snd_evq_head - snd_evq_tail) & (SND_EVQ - 1); }
static c64_sid_ev_t snd_blk[SND_EVMAX];

static inline uint32_t esp_cycles(void)
{
#if defined(__XTENSA__)
    uint32_t c;
    __asm__ volatile("rsr.ccount %0" : "=a"(c));
    return c;
#else
    return 0;
#endif
}

typedef struct {
    uint64_t now;                 /* полное время ядра */
    uint32_t last24, rd;          /* rd — прочитано событий всего (по модулю 2^26, как запись) */
    uint64_t t_render;            /* начало следующего куска */
    uint32_t lost, skips, blocks, events, evq_max;
    uint32_t q_min, q_max, q_empty;
    int32_t trim_min, trim_max;
    uint64_t cyc_sum; uint32_t cyc_max;   /* такты ESP на кусок */
} snd_pos_t;

/* время ядра и новые события; 0 — LINK не ответил */
static int snd_poll(snd_pos_t *s)
{
    uint32_t t = 0, v = 0, v2 = 1, words[16];
    if (live_read(R_SND_TIME, &t, 1) != ZM_OK) return 0;
    for (int i = 0; i < 4 && v != v2; i++)
        if (live_read(R_SND_WP, &v, 1) != ZM_OK || live_read(R_SND_WP, &v2, 1) != ZM_OK) return 0;
    if (v != v2) return 0;
    t &= 0xFFFFFFu;
    s->now += (t - s->last24) & 0xFFFFFFu;
    s->last24 = t;
    const uint32_t written = ((v >> 16) << 10 | gray_dec(v & 0x3FFu)) & 0x3FFFFFFu;
    uint32_t have = (written - s->rd) & 0x3FFFFFFu;
    if (have > SND_CELLS) { s->lost++; s->rd = written; have = 0; }
    while (have) {
        const uint32_t rp = s->rd & (SND_CELLS - 1);
        uint32_t n = have > 16 ? 16 : have;
        if (n > SND_CELLS - rp) n = SND_CELLS - rp;
        if (live_read(W_SND + 4 * rp, words, n) != ZM_OK) return 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t w = words[i], stamp = (w >> 8) & 0x3FFFFu;
            /* время читается раньше указателя: событие, записанное между ними, — чуть позже t */
            const uint32_t age = (t - stamp) & 0x3FFFFu;
            const uint64_t full = age < 0x20000u ? s->now - age : s->now + (0x40000u - age);
            const unsigned next = (snd_evq_head + 1) & (SND_EVQ - 1);
            if (next == snd_evq_tail) { s->lost++; continue; }
            snd_evq_t[snd_evq_head] = (uint32_t)full;
            snd_evq_w[snd_evq_head] = w;
            snd_evq_head = next;
            s->events++;
            const unsigned fill = snd_evq_fill();
            if (fill > s->evq_max) s->evq_max = fill;
        }
        s->rd = (s->rd + n) & 0x3FFFFFFu;
        have -= n;
    }
    return 1;
}

/* события очереди раньше end — в snd_blk (такты от start); не больше SND_EVMAX */
static unsigned snd_gather(uint64_t start, uint64_t end)
{
    unsigned k = 0, i = snd_evq_tail;
    const uint32_t s32 = (uint32_t)start, e32 = (uint32_t)end;
    while (i != snd_evq_head && k < SND_EVMAX) {
        const uint32_t et = snd_evq_t[i];
        if ((int32_t)(et - e32) >= 0) break;
        const int32_t d = (int32_t)(et - s32);
        const uint32_t w = snd_evq_w[i];
        snd_blk[k].at = d <= 0 ? 0u : (uint32_t)d;
        snd_blk[k].chip = (uint8_t)(w >> 31);
        snd_blk[k].reg = (uint8_t)((w >> 26) & 0x1F);
        snd_blk[k].data = (uint8_t)w;
        k++;
        i = (i + 1) & (SND_EVQ - 1);
    }
    return k;
}

static md_rs_t snd_rs;
static float snd_qs;
static float snd_in[SND_BLOCK * 2];
static float snd_out48[(SND_BLOCK * 2 + 64) * 2];

static void snd_write(const float *in, unsigned n)
{
    const unsigned k = md_rs_process(&snd_rs, in, n, snd_out48, SND_BLOCK * 2 + 64);
    for (unsigned done = 0; done < k && running;) {
        const int w = core->pcm_write(snd_out48 + 2 * done, k - done);
        if (w <= 0) break;
        done += (unsigned)w;
    }
}

static uint32_t snd_hz(void) { return video_ntsc ? C64_HZ_NTSC : C64_HZ_PAL; }

static void snd_session(void)
{
    const uint32_t id = session_id;
    zm_pcm_format_t fmt = {MD_RS_OUT_RATE, 2};
    if (core->pcm_open(&fmt) != ZM_OK) {
        while (running && session_live && session_id == id) core->delay(50);
        return;
    }
    {
        static float zero[2 * 240];
        for (unsigned k = 0; k < SND_PREFILL_MS * 48u / 240u; k++) core->pcm_write(zero, 240);
    }
    uint32_t hz = snd_hz();
    c64_sid_set_clock(hz);
    c64_sid_reset(sid_8580 ? 8580 : 6581, 1);
    md_rs_reset(&snd_rs);
    uint32_t sid_rate = c64_sid_rate();
    md_rs_set_step(&snd_rs, sid_rate, 0.0f);
    snd_qs = SND_Q_TARGET;
    snd_evq_head = snd_evq_tail = 0;
    snd_pos_t s;
    memset(&s, 0, sizeof s);
    s.q_min = 0xFFFFFFFFu;
    uint32_t t = 0, v = 0;
    if (live_read(R_SND_TIME, &t, 1) == ZM_OK) s.last24 = t & 0xFFFFFFu;
    if (live_read(R_SND_WP, &v, 1) == ZM_OK) s.rd = ((v >> 16) << 10 | gray_dec(v & 0x3FFu)) & 0x3FFFFFFu;
    s.now = 1ull << 32;
    uint64_t lat = hz / 40u, skip = hz / 10u;             /* 25 и 100 мс */
    s.t_render = s.now - lat;
    core->log("c64: audio %u Hz from SID %u Hz, C64 %u Hz, SID %s", (unsigned)fmt.rate, (unsigned)sid_rate,
              (unsigned)hz, sid_8580 ? "8580" : "6581");
    uint32_t last_poll = core->millis(), busy_ms = last_poll;
    while (running && session_live && session_id == id) {
        if (!snd_poll(&s)) { core->delay(5); busy_ms = core->millis(); continue; }
        last_poll = core->millis();
        if (snd_restart) {                                  /* машина сброшена: SID тоже, события прежней — прочь */
            snd_restart = 0;
            hz = snd_hz();
            lat = hz / 40u; skip = hz / 10u;
            c64_sid_set_clock(hz);
            c64_sid_reset(sid_8580 ? 8580 : 6581, 1);
            sid_rate = c64_sid_rate();
            snd_evq_tail = snd_evq_head;
            s.t_render = s.now - lat;
        }
        const uint64_t target = s.now - lat;
        const uint64_t block_cyc = (uint64_t)hz * SND_BLOCK / C64_SID_RATE + 2u;
        if (target > s.t_render + block_cyc && (target > s.t_render + skip || snd_evq_fill() > SND_EVQ / 4u * 3u)) {
            const uint64_t to = target - block_cyc;          /* отстали: события — без звука */
            unsigned k;
            do {                                             /* огибающие — до последнего события пачки, от него — дальше */
                k = snd_gather(s.t_render, to);
                const uint32_t last = k ? snd_blk[k - 1].at : 0u;
                c64_sid_skip(snd_blk, k, last);
                snd_evq_tail = (snd_evq_tail + k) & (SND_EVQ - 1);
                s.t_render += last;
            } while (k == SND_EVMAX);
            c64_sid_skip(NULL, 0, (uint32_t)(to - s.t_render));
            s.t_render = to;
            s.skips++;
        }
        int worked = 0;
        while (running && session_live && !snd_restart && s.t_render + block_cyc <= target) {
            if (core->millis() - busy_ms >= 40u) { core->delay(1); busy_ms = core->millis(); }
            if (core->millis() - last_poll >= SND_POLL_MS) {
                if (!snd_poll(&s)) break;
                last_poll = core->millis();
                if (snd_evq_fill() > SND_EVQ / 4u * 3u) break;
            }
            const unsigned k = snd_gather(s.t_render, s.t_render + block_cyc + 64u);
            unsigned used = 0;
            const uint32_t c0 = esp_cycles();
            const uint32_t cyc = c64_sid_render(snd_blk, k, &used, SND_BLOCK, snd_in);
            const uint32_t dc = esp_cycles() - c0;
            s.cyc_sum += dc;
            if (dc > s.cyc_max) s.cyc_max = dc;
            snd_evq_tail = (snd_evq_tail + used) & (SND_EVQ - 1);
            s.t_render += cyc;
            s.blocks++;
            for (unsigned i = 0; i < SND_BLOCK * 2; i++) snd_in[i] *= SND_GAIN;
            const uint32_t q = core->pcm_queued_ms();
            if (q < s.q_min) s.q_min = q;
            if (q > s.q_max) s.q_max = q;
            if (q < 5u) s.q_empty++;
            snd_qs += ((float)q - snd_qs) * 0.0625f;
            float eps = (snd_qs - SND_Q_TARGET) * SND_TRIM_K;
            if (eps > SND_TRIM_MAX) eps = SND_TRIM_MAX;
            if (eps < -SND_TRIM_MAX) eps = -SND_TRIM_MAX;
            {
                const int32_t ppm = (int32_t)(eps * 1e6f);
                if (s.blocks == 1 || ppm < s.trim_min) s.trim_min = ppm;
                if (s.blocks == 1 || ppm > s.trim_max) s.trim_max = ppm;
            }
            md_rs_set_step(&snd_rs, sid_rate, eps);
            snd_write(snd_in, SND_BLOCK);
            worked = 1;
        }
        if (!worked) { core->delay(2); busy_ms = core->millis(); }
    }
    core->pcm_close();
    /* итог — после игры: журнал прошивки во флэше, его запись во время игры останавливает кэш (рывок звука) */
    const uint64_t nb = s.blocks ? s.blocks : 1;
    core->log("c64: audio end: blocks %u, events %u, lost %u, skips %u, evq max %u, queue %u..%u ms, empty %u, trim %d..%d ppm",
              (unsigned)s.blocks, (unsigned)s.events, (unsigned)s.lost, (unsigned)s.skips, (unsigned)s.evq_max,
              (unsigned)(s.q_min == 0xFFFFFFFFu ? 0u : s.q_min), (unsigned)s.q_max, (unsigned)s.q_empty,
              (int)s.trim_min, (int)s.trim_max);
    core->log("c64: SID kcyc/block of %u: avg %u, max %u, lim %u/1000", (unsigned)(240000000ull * SND_BLOCK / C64_SID_RATE / 1000u),
              (unsigned)(s.cyc_sum / nb / 1000u), (unsigned)(s.cyc_max / 1000u), (unsigned)(snd_rs.lim_min * 1000.0f));
}

static void audio_task(void *arg)
{
    (void)arg;
    while (running) {
        while (running && !session_live) core->delay(20);
        if (running) snd_session();
    }
    audio_done = 1;
}
