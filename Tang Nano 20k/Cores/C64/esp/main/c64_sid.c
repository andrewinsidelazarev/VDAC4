/* SPDX-License-Identifier: GPL-3.0-or-later
 * SID C64.ELF (14.11.2026) — см. c64_sid.h.
 *
 * cRSID 1.58 (Hermit, Mihaly Horvath; лицензия автора — «WTF»: код можно брать как угодно, автора — упомянуть)
 * включается одним файлом, как у SID.ELF: от него нужны структура SID (cRSID_SIDinstance), таблицы волн и
 * фильтров и выход 6581 (cRSID_emulateSIDoutputStage). Звуковая часть — sid_synth.inc (из SID.ELF: снимок
 * отсчёта, огибающие ADSR пакетом, волны, фильтры, сведение — бит в бит как у cRSID).
 *
 * Чем отличается от SID.ELF. Там регистры SID пишет процессор cRSID, здесь — события ядра: такт записи (такт
 * C64 от начала куска), регистр и байт. Перед записью огибающие догоняются до её такта (как крючок
 * CRSID_SID_WRITE_HOOK у SID.ELF перед записью процессора), после записи в управление, AD или SR — расчёт
 * огибающей заново (adsr_run: cached = 0). В конце отсчёта — догон до его конца и снимок регистров $00…$18 с
 * огибающими; по снимку synth_sample считает отсчёт.
 * Тактов на отсчёт — из частоты C64 VDAC4 (PAL 982 800, NTSC 1 025 700: кадр C64 подстроен под HDMI), а не
 * 985 248 / 1 022 727 cRSID: высота звука — по времени машины.
 * Регистры чтения ($19…$1C: POT, OSC3, ENV3) отвечает ПЛИС (sid_rb), их запись — без последствий, как у SID.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zm_app.h"
#include "c64_sid.h"

/* Как у SID.ELF: разбору текстовой базы длин cRSID нужны strchr, strspn, strcspn, sscanf, которых прошивка
 * модулям не даёт; база не используется, функции — только чтобы модуль связался. */
static char *sid_strchr(const char *s, int c)
{
    for (;; ++s) {
        if (*s == (char)c) return (char *)s;
        if (*s == 0) return NULL;
    }
}
static size_t sid_strspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] != 0 && sid_strchr(set, s[n]) != NULL) ++n;
    return n;
}
static size_t sid_strcspn(const char *s, const char *set)
{
    size_t n = 0;
    while (s[n] != 0 && sid_strchr(set, s[n]) == NULL) ++n;
    return n;
}
static int sid_sscanf(const char *s, const char *format, ...)
{
    (void)s;
    (void)format;
    return 0;
}
#define strchr sid_strchr
#define strspn sid_strspn
#define strcspn sid_strcspn
#define sscanf sid_sscanf
#include "libcRSID.c"
#undef strchr
#undef strspn
#undef strcspn
#undef sscanf

#include "mahoney_dac.h"

#define CHIPS C64_SID_CHIPS
#define SNAP_REGS 0x19u                    /* регистры SID $00..$18, что читает звуковая часть */
#define SNAP_ENV SNAP_REGS                 /* за ними — огибающие голосов 1..3 */
#define SNAP_CHIP 0x1Cu                    /* байтов снимка на микросхему */
#define PROF_AT(v)
#define PROF_ADD(k, from)
#include "sid_synth.inc"

/* Своё состояние — во внутренней памяти (у SID.ELF поток снимков из PSRAM стоил сотни тактов на отсчёт). */
typedef struct {
    _Alignas(4) uint8_t regs[CHIPS][0x20];
    Adsr adsr[CHIPS];
    uint32_t frac;                         /* дробь тактов (CRSID_CLOCK_FRACTIONAL_BITS) */
    uint32_t ratio;                        /* тактов на отсчёт << CRSID_CLOCK_FRACTIONAL_BITS */
    unsigned chips;
    Snap snap;
    int16_t pcm[2];
} C64Sid;

static const zm_core_t *sid_core;
static C64Sid *cs;
static C64Sid cs_fallback;
static Synth *synth_alloc;
static VoiceCache *params_alloc;

/* запись в регистр: управление, AD, SR голоса — огибающую заново */
static inline void sid_write(unsigned chip, unsigned reg, unsigned data)
{
    if (chip >= cs->chips || reg > 0x18) return;
    cs->regs[chip][reg] = (uint8_t)data;
    if ((0x001C3870u >> reg) & 1u) cs->adsr[chip].cached = 0;
}

static inline void sid_adsr(uint32_t cycles)
{
    for (unsigned c = 0; c < cs->chips; c++) adsr_run(&cs->adsr[c], cs->regs[c], cycles);
}

static void sid_setup(unsigned model, unsigned chips)
{
    if (chips < 1) chips = 1;
    if (chips > CHIPS) chips = CHIPS;
    if (model != 6581) model = 8580;
    memset(cs->regs, 0, sizeof cs->regs);
    memset(cs->adsr, 0, sizeof cs->adsr);
    cs->frac = 0;
    cs->chips = chips;
    cRSID.RealSIDmode = 1;                 /* программа C64, а не PSID: цифровой звук громкостью $D418 и прочее */
    cRSID.Stereo = CRSID_CHANNELMODE_NARROW;
    cRSID.MainVolume = 255;
    cRSID_C64.FadeLevel = 0xF;
    cRSID_createSIDchip(&cRSID_C64.SID[1], model, chips > 1 ? CRSID_CHANNEL_LEFT : CRSID_CHANNEL_BOTH, 0xD400);
    if (chips > 1) cRSID_createSIDchip(&cRSID_C64.SID[2], model, CRSID_CHANNEL_RIGHT, 0xD420);
    cRSID_C64.SIDchipCount = chips;
    /* ослабление cRSID_setC64: (4 × 15 + 26) × 20 / (16 × 8) для одной SID, + 43 — для двух */
    cRSID_C64.Attenuation = chips > 1 ? ((60 + 43) * CRSID_PRESAT_ATT_NOM) / (CRSID_PRESAT_ATT_DENOM * CRSID_WAVGEN_PREDIV)
                                      : ((60 + 26) * CRSID_PRESAT_ATT_NOM) / (CRSID_PRESAT_ATT_DENOM * CRSID_WAVGEN_PREDIV);
    cRSID_C64.SampleRate = C64_SID_RATE;
    cRSID_C64.SampleClockRatio = (int)cs->ratio;
    cRSID_C64.OverSampleCycleCnt = 0;
    synth_reset(chips);
}

int c64_sid_open(const zm_core_t *core, unsigned model, unsigned chips, uint32_t c64_hz)
{
    sid_core = core;
    cs = (C64Sid *)core->alloc(sizeof(C64Sid), ZM_MEM_INTERNAL);
    if (!cs) cs = &cs_fallback;
    memset(cs, 0, sizeof *cs);
    synth_alloc = (Synth *)core->alloc(sizeof(Synth), ZM_MEM_INTERNAL);
    if (synth_alloc) { *synth_alloc = synth_fallback; synth_state = synth_alloc; }
    params_alloc = (VoiceCache *)core->alloc((CHIPS + 1) * sizeof(VoiceCache), ZM_MEM_INTERNAL);
    if (params_alloc) synth_params = params_alloc;
    cRSID_init(C64_SID_RATE, 0);
    cs->ratio = (c64_hz << CRSID_CLOCK_FRACTIONAL_BITS) / C64_SID_RATE;
    cRSID_C64.CPUfrequency = c64_hz;
    sid_setup(model, chips);
    core->log("c64: SID %u x%u, %u Hz C64, state %s", model, chips, (unsigned)c64_hz,
              cs != &cs_fallback && synth_alloc && params_alloc ? "internal" : "partly PSRAM");
    return ZM_OK;
}

void c64_sid_close(void)
{
    synth_state = &synth_fallback;
    synth_params = params_fallback;
    if (sid_core) {
        if (synth_alloc) sid_core->free(synth_alloc);
        if (params_alloc) sid_core->free(params_alloc);
        if (cs && cs != &cs_fallback) sid_core->free(cs);
    }
    synth_alloc = NULL;
    params_alloc = NULL;
    cs = NULL;
}

void c64_sid_reset(unsigned model, unsigned chips)
{
    if (cs) sid_setup(model, chips);
}

void c64_sid_set_clock(uint32_t c64_hz)
{
    if (!cs) return;
    cs->ratio = (c64_hz << CRSID_CLOCK_FRACTIONAL_BITS) / C64_SID_RATE;
    cRSID_C64.CPUfrequency = c64_hz;
    cRSID_C64.SampleClockRatio = (int)cs->ratio;
    synth.sample_clock_ratio = (int)cs->ratio;
}

uint32_t c64_sid_rate(void)
{
    if (!cs || !cs->ratio) return C64_SID_RATE;
    return (uint32_t)(((uint64_t)cRSID_C64.CPUfrequency << CRSID_CLOCK_FRACTIONAL_BITS) / cs->ratio);
}

uint32_t c64_sid_render(const c64_sid_ev_t *ev, unsigned n, unsigned *used, unsigned frames, float *out)
{
    uint32_t pos = 0;
    unsigned k = 0;
    const uint32_t mask = (1u << CRSID_CLOCK_FRACTIONAL_BITS) - 1u;
    for (unsigned f = 0; f < frames; f++) {
        const uint32_t acc = cs->frac + cs->ratio;
        const uint32_t end = pos + (acc >> CRSID_CLOCK_FRACTIONAL_BITS);
        cs->frac = acc & mask;
        uint32_t cur = pos;
        while (k < n && ev[k].at < end) {
            const uint32_t at = ev[k].at < cur ? cur : ev[k].at;
            if (at > cur) { sid_adsr(at - cur); cur = at; }
            sid_write(ev[k].chip, ev[k].reg, ev[k].data);
            k++;
        }
        if (end > cur) sid_adsr(end - cur);
        pos = end;
        Snap *s = &cs->snap;
        s->digi = 0;
        for (unsigned c = 0; c < cs->chips; c++) {
            uint8_t *chip = s->chip[c];
            memcpy(chip, cs->regs[c], SNAP_CHIP);
            chip[SNAP_ENV] = cs->adsr[c].env[0];
            chip[SNAP_ENV + 1] = cs->adsr[c].env[1];
            chip[SNAP_ENV + 2] = cs->adsr[c].env[2];
        }
        synth_sample(s, cs->pcm);
        out[2 * f] = (float)cs->pcm[0] * (1.0f / 32768.0f);
        out[2 * f + 1] = (float)cs->pcm[1] * (1.0f / 32768.0f);
    }
    *used = k;
    return pos;
}

void c64_sid_skip(const c64_sid_ev_t *ev, unsigned n, uint32_t cycles)
{
    uint32_t cur = 0;
    for (unsigned k = 0; k < n; k++) {
        const uint32_t at = ev[k].at < cur ? cur : ev[k].at;
        if (at > cur) { sid_adsr(at - cur); cur = at; }
        sid_write(ev[k].chip, ev[k].reg, ev[k].data);
    }
    if (cycles > cur) sid_adsr(cycles - cur);
}
