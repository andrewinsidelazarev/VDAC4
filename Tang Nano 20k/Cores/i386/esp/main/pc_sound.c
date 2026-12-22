// Звук ПК: шкала времени, динамик, сведение. Описание — в pc_sound.h.
#include "pc_sound.h"
#include <string.h>
#ifdef _MSC_VER                         // модель ядра на ПК собирается этим компилятором
#include <intrin.h>
#define __sync_synchronize() _ReadWriteBarrier()
#endif

#define PIT_PER_SAMPLE 24               // 1 193 182 / 49 716 — ровно 24: оба такта от одного кварца 14,318 МГц
#define OPL_GAIN (0.6f / 32768.0f)
#define SPK_GAIN 0.10f
#define DAC_GAIN (0.45f / 128.0f)

void pc_snd_init(pc_sound_t *s) {
    memset(s, 0, sizeof *s);
    pc_opl_reset(&s->opl);
    s->spk_reload = 65536;
    s->spk_mode = 3; s->spk_access = 3;
}

uint64_t pc_snd_sample(uint64_t t8) { return t8 * PC_SND_RATE / 125000u; }      // 125 000 единиц в секунде

void pc_snd_event(pc_sound_t *s, uint64_t t8, uint16_t port, uint8_t data) {
    if (port == 0x220 || port == 0x228) port = 0x388;           // AdLib виден и на портах Sound Blaster
    if (port == 0x221 || port == 0x229) port = 0x389;
    if (port == 0x388) { s->reg_in = data; return; }            // номер регистра пойдёт вместе с данными
    if (port != 0x389 && port != 0x42 && port != 0x43 && port != 0x61) return;
    // Порт 43h — общий для трёх каналов таймера, динамику нужен только второй. Программы отмеряют паузы опросом
    // нулевого: «покажи счётчик» тысячами раз в секунду. Такие записи забивали очередь, «выключить динамик» терялось,
    // и гудок инсталлятора Doom не кончался (плата, 22.12.2026).
    if (port == 0x43 && ((data >> 6) != 2 || !(data & 0x30))) return;
    if (port == 0x61) s->ctl_in = data & 3;
    const uint32_t w = s->ev_w, next = (w + 1) & (PC_SND_EVQ - 1);
    if (next == s->ev_r) { s->lost++; return; }
    s->ev[w].at = pc_snd_sample(t8);
    s->ev[w].port = port;
    s->ev[w].data = data;
    s->ev[w].reg = s->reg_in;
    __sync_synchronize();
    s->ev_w = next;
}
void pc_snd_dac(pc_sound_t *s, uint64_t at, int value) {
    const uint32_t w = s->dac_w, next = (w + 1) & (PC_SND_DACQ - 1);
    if (next == s->dac_r) { s->lost++; return; }
    s->dacq[w].at = at;
    s->dacq[w].value = (int8_t)value;
    __sync_synchronize();
    s->dac_w = next;
}

// Канал 2 таймера: новый делитель. Режим 3 — меандр, режим 0 — один перепад через заданное время.
static void spk_load(pc_sound_t *s, uint32_t v) {
    s->spk_reload = v ? v : 65536;
    if (s->spk_mode == 0) { s->spk_out = 0; s->spk_left = s->spk_reload; }
    else if (!s->spk_left) s->spk_left = (s->spk_reload + 1) / 2;
}
static void apply(pc_sound_t *s, uint32_t r) {
    const uint16_t port = s->ev[r].port;
    const uint8_t v = s->ev[r].data;
    if (port == 0x389) pc_opl_write(&s->opl, s->ev[r].reg, v);
    else if (port == 0x61) {
        if ((v & 1) && !(s->spk_ctl & 1) && s->spk_mode != 0) { s->spk_out = 1; s->spk_left = (s->spk_reload + 1) / 2; }
        s->spk_ctl = v & 3;
    } else if (port == 0x43) {
        s->spk_access = v >> 4 & 3;
        s->spk_mode = (v >> 1 & 3) == 0 ? 0 : 3;                // прочие режимы звучат как меандр
        s->spk_high_next = 0;
        s->spk_out = s->spk_mode != 0;
        s->spk_left = 0;
    } else if (port == 0x42) {
        if (s->spk_access == 1) spk_load(s, v);
        else if (s->spk_access == 2) spk_load(s, (uint32_t)v << 8);
        else if (!s->spk_high_next) { s->spk_low = v; s->spk_high_next = 1; }
        else { s->spk_high_next = 0; spk_load(s, (uint32_t)v << 8 | s->spk_low); }
    }
}
// Один отсчёт динамика: какую долю отсчёта мембрана выдвинута (0…1). Перепады — точно на своих тактах.
static float spk_sample(pc_sound_t *s) {
    if (!(s->spk_ctl & 2)) return 0;                            // бит 1 порта 61h: динамик отключён
    if (!(s->spk_ctl & 1) || !s->spk_left) return s->spk_out ? 1.0f : 0.0f;      // счёт стоит
    int left = PIT_PER_SAMPLE, high = 0;
    while (left) {
        const int k = s->spk_left < (uint32_t)left ? (int)s->spk_left : left;
        if (s->spk_out) high += k;
        left -= k;
        s->spk_left -= (uint32_t)k;
        if (s->spk_left) break;
        if (s->spk_mode == 0) { s->spk_out = 1; if (left) high += left; break; }     // отсчитал — остался вверху
        s->spk_out ^= 1;
        s->spk_left = s->spk_out ? (s->spk_reload + 1) / 2 : s->spk_reload / 2;
        if (!s->spk_left) s->spk_left = 1;
    }
    return (float)high / PIT_PER_SAMPLE;
}

static void run(pc_sound_t *s, float *card, float *out, int n) {             // кусок без записей портов, не больше 256
    memset(s->mix, 0, (size_t)n * sizeof s->mix[0]);
    pc_opl_render(&s->opl, s->mix, n);
    for (int i = 0; i < n; i++) {
        while (s->dac_r != s->dac_w && s->dacq[s->dac_r].at <= s->pos + (uint64_t)i) {
            s->dac = s->dacq[s->dac_r].value;
            s->dac_r = (s->dac_r + 1) & (PC_SND_DACQ - 1);
        }
        s->dac_lp += ((float)s->dac - s->dac_lp) * 0.55f;       // два звена, срез около 6 кГц — как фильтр карты
        s->dac_lp2 += (s->dac_lp - s->dac_lp2) * 0.55f;
        const float spk = spk_sample(s);
        s->spk_dc += (spk - s->spk_dc) * 0.002f;
        if (!card) continue;                                    // пропуск: время идёт, звук не нужен
        card[i] = (float)s->mix[i] * OPL_GAIN + s->dac_lp2 * DAC_GAIN;
        out[i] = (spk - s->spk_dc) * SPK_GAIN;
    }
    s->pos += (uint64_t)n;
}
void pc_snd_render(pc_sound_t *s, float *card, float *spk, int n) {
    while (n > 0) {
        while (s->ev_r != s->ev_w && s->ev[s->ev_r].at <= s->pos) {
            const uint32_t r = s->ev_r;
            apply(s, r);
            s->ev_r = (r + 1) & (PC_SND_EVQ - 1);
        }
        if (s->lost != s->lost_seen && s->ev_r == s->ev_w) {   // записи терялись: динамик — как велела последняя
            s->lost_seen = s->lost;
            s->spk_ctl = s->ctl_in;
        }
        int k = n > 256 ? 256 : n;
        if (s->ev_r != s->ev_w) {                               // до следующей записи
            const uint64_t d = s->ev[s->ev_r].at - s->pos;
            if (d < (uint64_t)k) k = (int)d;
        }
        run(s, card, spk, k);
        if (card) { card += k; spk += k; }
        n -= k;
    }
}
void pc_snd_skip(pc_sound_t *s, uint64_t to) {
    // записи применяются все, но огибающие проигрываем только за последние 50 мс: дальше ноты всё равно сменятся
    if (to > s->pos + PC_SND_RATE / 20) {
        const uint64_t from = to - PC_SND_RATE / 20;
        while (s->ev_r != s->ev_w && s->ev[s->ev_r].at < from) {
            apply(s, s->ev_r);
            s->ev_r = (s->ev_r + 1) & (PC_SND_EVQ - 1);
        }
        s->pos = from;
    }
    if (to > s->pos) pc_snd_render(s, 0, 0, (int)(to - s->pos));
}
