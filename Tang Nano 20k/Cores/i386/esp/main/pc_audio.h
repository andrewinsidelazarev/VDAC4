/* SPDX-License-Identifier: GPL-3.0-or-later
 * Вывод звука ПК в прошивку ESP (22.12.2026): pc_sound (49 716 Гц) → pc_level.h (громкость — штатный
 * нормализатор прошивки) → pc_resample.h (48 000 Гц, ограничитель — тот же, что у Mega Drive и C64) → pcm_write. Устроено как c64_audio.h ядра C64.
 *
 * Время машины и записи портов приносит рабочая задача (worker в app.c). Звук считается на SND_LAT_MS позже
 * времени машины: к этому моменту все записи куска уже пришли. Очередь вывода держится около SND_Q_TARGET мс
 * подстройкой шага пересчёта (не больше ±0,3 %): кварцы ПЛИС и ESP чуть разные.
 */
#include "pc_resample.h"
#include "pc_level.h"

#define SND_BLOCK     256u
#define SND_LAT_MS    30u
#define SND_SKIP_MS   120u          /* отстали больше (ESP была занята) — догоняем без звука */
#define SND_Q_TARGET  100.0f
#define SND_PREFILL   100u          /* мс тишины на старте: DMA и своя очередь прошивки — сразу полные */
#define SND_TRIM_K    5.0e-5f
#define SND_TRIM_MAX  3.0e-3f

static pc_sound_t snd;
static volatile int snd_restart;    /* ПК перезапущен: синтезаторы — в начальное состояние */
static volatile int audio_done = 1;
static uint64_t snd_now;            /* время машины в отсчётах; под lock */

static void snd_set_now(uint64_t sample)
{
    core->mutex_lock(lock);
    snd_now = sample;
    core->mutex_unlock(lock);
}
static uint64_t snd_get_now(void)
{
    core->mutex_lock(lock);
    const uint64_t t = snd_now;
    core->mutex_unlock(lock);
    return t;
}

static void audio_session(void)
{
    static float mono[SND_BLOCK], spk[SND_BLOCK], out[(SND_BLOCK + 64) * 2];
    static md_rs_t rs;
    static pc_level_t loud;
    zm_pcm_format_t fmt = {MD_RS_OUT_RATE, 2};
    if (core->pcm_open(&fmt) != ZM_OK) {
        core->log("i386: no sound output");
        while (running && state == 2) core->delay(100);
        return;
    }
    memset(out, 0, sizeof out);
    for (unsigned k = 0; k < SND_PREFILL * 48u / 240u; k++) core->pcm_write(out, 240);
    md_rs_reset(&rs);
    pc_level_reset(&loud);
    md_rs_set_step(&rs, PC_SND_RATE, 0.0f);
    const uint64_t lat = PC_SND_RATE * SND_LAT_MS / 1000u, skip = PC_SND_RATE * SND_SKIP_MS / 1000u;
    float level = SND_Q_TARGET;
    uint32_t blocks = 0, skips = 0, empty = 0, work_ms = 0, busy = core->millis();
    core->log("i386: sound: AdLib, PC speaker, Sound Blaster (A220 I5 D1)");
    while (running && state == 2) {
        if (snd_restart) {
            snd_restart = 0;
            snd.ev_r = snd.ev_w; snd.dac_r = snd.dac_w;
            pc_opl_reset(&snd.opl);
            snd.spk_ctl = 0; snd.dac = 0;
            pc_level_reset(&loud);          /* после перезапуска играет другая программа — мерим заново */
        }
        const uint64_t now = snd_get_now(), target = now > lat ? now - lat : 0;
        if (target > snd.pos + skip) { pc_snd_skip(&snd, target - SND_BLOCK); skips++; }
        if (snd.pos + SND_BLOCK > target) { core->delay(2); busy = core->millis(); continue; }
        const uint32_t t0 = core->millis();
        pc_snd_render(&snd, mono, spk, SND_BLOCK);
        pc_level_block(&loud, mono, spk, SND_BLOCK);
        const uint32_t q = core->pcm_queued_ms();
        if (q < 5u) empty++;
        level += ((float)q - level) * 0.0625f;
        float eps = (level - SND_Q_TARGET) * SND_TRIM_K;
        if (eps > SND_TRIM_MAX) eps = SND_TRIM_MAX;
        if (eps < -SND_TRIM_MAX) eps = -SND_TRIM_MAX;
        md_rs_set_step(&rs, PC_SND_RATE, eps);
        const unsigned n = pc_rs_process(&rs, mono, SND_BLOCK, out, SND_BLOCK + 64);
        work_ms += core->millis() - t0;
        for (unsigned done = 0; done < n && running;) {
            const int w = core->pcm_write(out + 2 * done, n - done);
            if (w <= 0) break;
            done += (unsigned)w;
        }
        blocks++;
        if (core->millis() - busy >= 40u) { core->delay(1); busy = core->millis(); }
    }
    core->pcm_close();
    core->log("i386: level %d LUFS before gain, gain %d dB (target -12 LUFS)", (int)loud.lv.song_lufs, (int)loud.lv.gain_db);
    core->log("i386: sound end: %u blocks, %u ms of work, skips %u, empty %u, lost %u, SB blocks %u, bytes %u",
              (unsigned)blocks, (unsigned)work_ms, (unsigned)skips, (unsigned)empty, (unsigned)snd.lost,
              (unsigned)machine.sb.irqs, (unsigned)machine.sb.bytes);
}

static void audio_task(void *arg)
{
    (void)arg;
    while (running) {
        while (running && state != 2) core->delay(20);
        if (running) audio_session();
    }
    audio_done = 1;
}
