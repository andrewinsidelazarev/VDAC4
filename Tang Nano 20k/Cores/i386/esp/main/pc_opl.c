// Синтезатор AdLib (YM3812). Описание — в pc_opl.h.
#include "pc_opl.h"
#include <string.h>

enum { S_REL, S_ATT, S_DEC, S_SUS };    // состояния огибающей: затухание, атака, спад, удержание
#define ENV_MAX 511

// Таблицы: ослабление синуса для четырёх форм волны (бит 15 — отрицательная половина) и перевод из логарифма.
// Обе исходные таблицы записаны готовыми: синусов и логарифмов загрузчик приложений ESP слою не даёт. Формулы (их
// сверяет tests/snd_host.c): четверть синуса — −log2(sin((i + 0,5) · π / 512)) · 256; перевод обратно —
// (2^((255 − i) / 256) · 1024) · 2.
static const uint16_t quarter[256] = {
    2137, 1731, 1543, 1419, 1326, 1252, 1190, 1137, 1091, 1050, 1013, 979, 949, 920, 894, 869,
    846, 825, 804, 785, 767, 749, 732, 717, 701, 687, 672, 659, 646, 633, 621, 609,
    598, 587, 576, 566, 556, 546, 536, 527, 518, 509, 501, 492, 484, 476, 468, 461,
    453, 446, 439, 432, 425, 418, 411, 405, 399, 392, 386, 380, 375, 369, 363, 358,
    352, 347, 341, 336, 331, 326, 321, 316, 311, 307, 302, 297, 293, 289, 284, 280,
    276, 271, 267, 263, 259, 255, 251, 248, 244, 240, 236, 233, 229, 226, 222, 219,
    215, 212, 209, 205, 202, 199, 196, 193, 190, 187, 184, 181, 178, 175, 172, 169,
    167, 164, 161, 159, 156, 153, 151, 148, 146, 143, 141, 138, 136, 134, 131, 129,
    127, 125, 122, 120, 118, 116, 114, 112, 110, 108, 106, 104, 102, 100, 98, 96,
    94, 92, 91, 89, 87, 85, 83, 82, 80, 78, 77, 75, 74, 72, 70, 69,
    67, 66, 64, 63, 62, 60, 59, 57, 56, 55, 53, 52, 51, 49, 48, 47,
    46, 45, 43, 42, 41, 40, 39, 38, 37, 36, 35, 34, 33, 32, 31, 30,
    29, 28, 27, 26, 25, 24, 23, 23, 22, 21, 20, 20, 19, 18, 17, 17,
    16, 15, 15, 14, 13, 13, 12, 12, 11, 10, 10, 9, 9, 8, 8, 7,
    7, 7, 6, 6, 5, 5, 5, 4, 4, 4, 3, 3, 3, 2, 2, 2,
    2, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0};
static const uint16_t exp_tab[256] = {
    4084, 4074, 4062, 4052, 4040, 4030, 4020, 4008, 3998, 3986, 3976, 3966, 3954, 3944, 3932, 3922,
    3912, 3902, 3890, 3880, 3870, 3860, 3848, 3838, 3828, 3818, 3808, 3796, 3786, 3776, 3766, 3756,
    3746, 3736, 3726, 3716, 3706, 3696, 3686, 3676, 3666, 3656, 3646, 3636, 3626, 3616, 3606, 3596,
    3588, 3578, 3568, 3558, 3548, 3538, 3530, 3520, 3510, 3500, 3492, 3482, 3472, 3464, 3454, 3444,
    3434, 3426, 3416, 3408, 3398, 3388, 3380, 3370, 3362, 3352, 3344, 3334, 3326, 3316, 3308, 3298,
    3290, 3280, 3272, 3262, 3254, 3246, 3236, 3228, 3218, 3210, 3202, 3192, 3184, 3176, 3168, 3158,
    3150, 3142, 3132, 3124, 3116, 3108, 3100, 3090, 3082, 3074, 3066, 3058, 3050, 3040, 3032, 3024,
    3016, 3008, 3000, 2992, 2984, 2976, 2968, 2960, 2952, 2944, 2936, 2928, 2920, 2912, 2904, 2896,
    2888, 2880, 2872, 2866, 2858, 2850, 2842, 2834, 2826, 2818, 2812, 2804, 2796, 2788, 2782, 2774,
    2766, 2758, 2752, 2744, 2736, 2728, 2722, 2714, 2706, 2700, 2692, 2684, 2678, 2670, 2664, 2656,
    2648, 2642, 2634, 2628, 2620, 2614, 2606, 2600, 2592, 2584, 2578, 2572, 2564, 2558, 2550, 2544,
    2536, 2530, 2522, 2516, 2510, 2502, 2496, 2488, 2482, 2476, 2468, 2462, 2456, 2448, 2442, 2436,
    2428, 2422, 2416, 2410, 2402, 2396, 2390, 2384, 2376, 2370, 2364, 2358, 2352, 2344, 2338, 2332,
    2326, 2320, 2314, 2308, 2300, 2294, 2288, 2282, 2276, 2270, 2264, 2258, 2252, 2246, 2240, 2234,
    2228, 2222, 2216, 2210, 2204, 2198, 2192, 2186, 2180, 2174, 2168, 2162, 2156, 2150, 2144, 2138,
    2132, 2128, 2122, 2116, 2110, 2104, 2098, 2092, 2088, 2082, 2076, 2070, 2064, 2060, 2054, 2048};
static uint16_t wave_tab[4][1024];
static int tables_ready;

static void make_tables(void) {
    for (int i = 0; i < 1024; i++) {
        const uint16_t s = quarter[(i & 256) ? 255 - (i & 255) : (i & 255)];
        const uint16_t off = 0x1000;                                                    // тишина
        wave_tab[0][i] = (uint16_t)(s | ((i & 512) ? 0x8000 : 0));                       // синус
        wave_tab[1][i] = (i & 512) ? off : s;                                            // только верхняя половина
        wave_tab[2][i] = s;                                                              // обе половины вверх
        wave_tab[3][i] = (i & 256) ? off : s;                                            // четвертинки
    }
    tables_ready = 1;
}

// На сколько менять огибающую за шаг: восемь соседних шагов, четыре дробные скорости. Первые четыре строки —
// медленные скорости (шаг раз в 2^n отсчётов), дальше шаг каждый отсчёт и растёт сам прирост.
static const uint8_t patterns[17][8] = {
    {0,1,0,1,0,1,0,1}, {0,1,0,1,1,1,0,1}, {0,1,1,1,0,1,1,1}, {0,1,1,1,1,1,1,1},
    {1,1,1,1,1,1,1,1}, {1,1,1,2,1,1,1,2}, {1,2,1,2,1,2,1,2}, {1,2,2,2,1,2,2,2},
    {2,2,2,2,2,2,2,2}, {2,2,2,4,2,2,2,4}, {2,4,2,4,2,4,2,4}, {2,4,4,4,2,4,4,4},
    {4,4,4,4,4,4,4,4}, {4,4,4,8,4,4,4,8}, {4,8,4,8,4,8,4,8}, {4,8,8,8,4,8,8,8},
    {8,8,8,8,8,8,8,8} };
static const uint8_t mult_tab[16] = {1, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 20, 24, 24, 30, 30};   // множитель x2
static const uint8_t ksl_tab[16] = {0, 32, 40, 45, 48, 51, 53, 55, 56, 58, 59, 60, 61, 62, 63, 64};
static const uint8_t ksl_shift[4] = {8, 1, 2, 0};       // 0; 3; 1,5; 6 дБ на октаву

// Скорость огибающей с учётом высоты ноты: 0 — стоит, 60 и больше — мгновенно.
static int rate_of(const pc_opl_t *o, int i, int reg) {
    if (!reg) return 0;
    const pc_opl_ch_t *c = &o->ch[i >> 1];
    int rof = c->block << 1 | ((c->fnum >> (o->nts ? 8 : 9)) & 1);
    if (!o->op[i].ksr) rof >>= 2;
    const int r = reg * 4 + rof;
    return r > 63 ? 63 : r;
}
static void set_rate(const pc_opl_t *o, int i) {
    pc_opl_op_t *p = (pc_opl_op_t *)&o->op[i];
    const int reg = p->state == S_ATT ? p->ar : p->state == S_DEC ? p->dr : p->state == S_SUS ? (p->egt ? 0 : p->rr) : p->rr;
    const int r = rate_of(o, i, reg);
    if (!r) { p->pat = NULL; return; }
    const int hi = r >> 2;
    p->shift = (uint8_t)(hi < 12 ? 12 - hi : 0);
    p->mask = (uint16_t)((1u << p->shift) - 1);
    p->pat = patterns[hi < 12 ? (r & 3) : hi == 15 ? 16 : 4 + (hi - 12) * 4 + (r & 3)];
}
static void refresh(pc_opl_t *o, int i) {               // всё, что зависит от ноты и громкости
    pc_opl_op_t *p = &o->op[i];
    const pc_opl_ch_t *c = &o->ch[i >> 1];
    p->inc = (((uint32_t)c->fnum << c->block) >> 1) * p->mult >> 1;
    int k = (ksl_tab[c->fnum >> 6] << 2) - ((8 - c->block) << 5);
    if (k < 0) k = 0;
    p->base = (uint16_t)((p->tl << 2) + (k >> ksl_shift[p->ksl]));
    set_rate(o, i);
}
static void set_state(pc_opl_t *o, int i, int state) { o->op[i].state = (uint8_t)state; set_rate(o, i); }

static void key(pc_opl_t *o, int i, int bit, int on) {
    pc_opl_op_t *p = &o->op[i];
    const uint8_t was = p->key;
    p->key = (uint8_t)(on ? p->key | bit : p->key & ~bit);
    if (!was && p->key) {
        p->phase = 0;
        set_state(o, i, S_ATT);
        if (rate_of(o, i, p->ar) >= 60) { p->env = 0; set_state(o, i, S_DEC); }
    } else if (was && !p->key) set_state(o, i, S_REL);
}

const uint16_t *pc_opl_table(int which) { return which ? exp_tab : quarter; }

void pc_opl_reset(pc_opl_t *o) {
    if (!tables_ready) make_tables();
    memset(o, 0, sizeof *o);
    o->noise = 1;
    for (int i = 0; i < 18; i++) { o->op[i].env = ENV_MAX; o->op[i].mult = 1; refresh(o, i); }
}

void pc_opl_write(pc_opl_t *o, uint8_t reg, uint8_t v) {
    static const int8_t slot[32] = {0, 2, 4, 1, 3, 5, -1, -1, 6, 8, 10, 7, 9, 11, -1, -1, 12, 14, 16, 13, 15, 17,
                                    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};      // порядок регистров → наш номер
    const int group = reg & 0xE0, i = slot[reg & 31];
    if (reg == 0x01) { o->wse = v >> 5 & 1; return; }
    if (reg == 0x08) { o->nts = v >> 6 & 1; for (int k = 0; k < 18; k++) refresh(o, k); return; }
    if (reg == 0xBD) {
        o->bd = v;
        const int on = v >> 5 & 1;
        key(o, 12, 2, on && (v & 0x10)); key(o, 13, 2, on && (v & 0x10));       // большой барабан — оба оператора
        key(o, 14, 2, on && (v & 0x01)); key(o, 15, 2, on && (v & 0x08));       // закрытая тарелка, малый барабан
        key(o, 16, 2, on && (v & 0x04)); key(o, 17, 2, on && (v & 0x02));       // том, тарелка
        return;
    }
    if (reg >= 0xA0 && reg <= 0xC8 && (reg & 0x0F) <= 8) {
        const int c = reg & 0x0F;
        pc_opl_ch_t *h = &o->ch[c];
        if (reg < 0xB0) h->fnum = (uint16_t)((h->fnum & 0x300) | v);
        else if (reg < 0xC0) { h->fnum = (uint16_t)((h->fnum & 0xFF) | (v & 3) << 8); h->block = v >> 2 & 7; }
        else { h->fb = v >> 1 & 7; h->add = v & 1; return; }
        refresh(o, c * 2); refresh(o, c * 2 + 1);
        if (reg >= 0xB0) { key(o, c * 2, 1, v & 0x20); key(o, c * 2 + 1, 1, v & 0x20); }
        return;
    }
    if (i < 0) return;
    pc_opl_op_t *p = &o->op[i];
    switch (group) {
    case 0x20: p->am = v >> 7; p->vib = v >> 6 & 1; p->egt = v >> 5 & 1; p->ksr = v >> 4 & 1; p->mult = mult_tab[v & 15]; break;
    case 0x40: p->ksl = v >> 6; p->tl = v & 63; break;
    case 0x60: p->ar = v >> 4; p->dr = v & 15; break;
    case 0x80: p->slr = v >> 4; p->sl = (uint16_t)((p->slr == 15 ? 31 : p->slr) << 4); p->rr = v & 15; break;
    case 0xE0: p->wave = v & 3; return;
    default: return;
    }
    refresh(o, i);
}

// Один шаг огибающей (cnt — номер отсчёта).
static inline void env_step(pc_opl_t *o, int i, uint32_t cnt) {
    pc_opl_op_t *p = &o->op[i];
    if (!p->pat || (cnt & p->mask)) return;
    const int inc = p->pat[(cnt >> p->shift) & 7];
    if (p->state == S_ATT) {                                    // атака: чем громче, тем медленнее
        const int e = p->env + ((~(int)p->env * inc) >> 3);
        if (e <= 0) { p->env = 0; set_state(o, i, S_DEC); } else p->env = (uint16_t)e;
        return;
    }
    if (p->state == S_DEC && p->env >= p->sl) { set_state(o, i, S_SUS); return; }
    const int e = p->env + inc;
    p->env = (uint16_t)(e > ENV_MAX ? ENV_MAX : e);
}
// Отсчёт оператора: фаза 10 бит, ослабление, форма волны.
static inline int op_out(const uint16_t *wave, uint32_t phase, uint32_t att) {
    const uint16_t w = wave[phase & 1023];
    const uint32_t level = (w & 0x7FFFu) + (att << 3);
    if (level >= 0x0D00) return 0;
    const int v = exp_tab[level & 255] >> (level >> 8);
    return (w & 0x8000) ? -v : v;
}
static inline uint32_t att_of(const pc_opl_op_t *p, uint32_t trem) {
    const uint32_t a = (uint32_t)p->env + p->base + (p->am ? trem : 0);
    return a > ENV_MAX ? ENV_MAX : a;
}

// Кусок, внутри которого тремоло и вибрато постоянны.
static void chunk(pc_opl_t *o, int32_t *out, int n) {
    const uint32_t tp = (o->cnt >> 6) % 210, vp = o->cnt >> 10 & 7;
    const uint32_t trem = (tp < 105 ? tp : 210 - tp) >> ((o->bd & 0x80) ? 2 : 4);        // глубина 4,8 или 1 дБ
    const int drums = o->bd >> 5 & 1;
    uint32_t inc[18];
    const uint16_t *wave[18];
    for (int i = 0; i < 18; i++) {
        const pc_opl_op_t *p = &o->op[i];
        inc[i] = p->inc;
        if (p->vib && (vp & 3)) {                               // вибрато: чуть сдвинуть частоту вверх или вниз
            const pc_opl_ch_t *c = &o->ch[i >> 1];
            int d = c->fnum >> 7 & 7;
            if (vp & 1) d >>= 1;
            if (!(o->bd & 0x40)) d >>= 1;
            const int f = c->fnum + ((vp & 4) ? -d : d);
            inc[i] = (((uint32_t)f << c->block) >> 1) * p->mult >> 1;
        }
        wave[i] = wave_tab[o->wse ? p->wave : 0];
    }
    for (int c = 0; c < (drums ? 7 : 9); c++) {
        pc_opl_op_t *m = &o->op[c * 2], *k = m + 1;
        pc_opl_ch_t *h = &o->ch[c];
        // голос молчит и сам не зазвучит — считать нечего
        if (m->env == ENV_MAX && k->env == ENV_MAX && m->state == S_REL && k->state == S_REL) { h->prev0 = h->prev1 = 0; continue; }
        const int gain = drums && c == 6 ? 2 : 1;               // ударные вдвое громче
        for (int s = 0; s < n; s++) {
            const uint32_t cnt = o->cnt + (uint32_t)s;
            env_step(o, c * 2, cnt); env_step(o, c * 2 + 1, cnt);
            const int fb = h->fb ? (h->prev0 + h->prev1) >> (9 - h->fb) : 0;
            const int a = op_out(wave[c * 2], (m->phase >> 9) + (uint32_t)fb, att_of(m, trem));
            h->prev1 = h->prev0; h->prev0 = (int16_t)a;
            const int b = op_out(wave[c * 2 + 1], (k->phase >> 9) + (uint32_t)(h->add ? 0 : a), att_of(k, trem));
            out[s] += (h->add && gain == 1 ? a + b : b) * gain;
            m->phase += inc[c * 2]; k->phase += inc[c * 2 + 1];
        }
    }
    if (drums) for (int s = 0; s < n; s++) {                    // тарелки и малый барабан: общая хитрая фаза и шум
        pc_opl_op_t *hh = &o->op[14], *sd = &o->op[15], *tt = &o->op[16], *cy = &o->op[17];
        const uint32_t cnt = o->cnt + (uint32_t)s;
        for (int i = 14; i < 18; i++) env_step(o, i, cnt);
        const uint32_t h = hh->phase >> 9, t = cy->phase >> 9, bit = o->noise & 1;
        const uint32_t x = ((h >> 2 ^ h >> 7) | (h >> 3 ^ t >> 5) | (t >> 3 ^ t >> 5)) & 1;
        o->noise = o->noise >> 1 | (((o->noise >> 14) ^ o->noise) & 1) << 22;
        int sum = op_out(wave[14], x << 9 | ((x ^ bit) ? 0xD0u : 0x34u), att_of(hh, trem));
        sum += op_out(wave[15], (h >> 8 & 1) << 9 | ((h >> 8 & 1) ^ bit) << 8, att_of(sd, trem));
        sum += op_out(wave[16], tt->phase >> 9, att_of(tt, trem));
        sum += op_out(wave[17], x << 9 | 0x80u, att_of(cy, trem));
        out[s] += sum * 2;
        for (int i = 14; i < 18; i++) o->op[i].phase += inc[i];
    }
    o->cnt += (uint32_t)n;
}

void pc_opl_render(pc_opl_t *o, int32_t *out, int n) {
    while (n > 0) {
        int k = 64 - (int)(o->cnt & 63);                        // тремоло меняется раз в 64 отсчёта
        if (k > n) k = n;
        chunk(o, out, k);
        out += k; n -= k;
    }
}
