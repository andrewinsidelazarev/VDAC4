// Проверка звука ПК на ПК (22.12.2026): AdLib, динамик, шкала времени, Sound Blaster с DMA.
// Запуск — python tests/run_host.py snd
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_sb.h"
#include "pc_resample.h"
#include "pc_level.h"

static int checks = 0, errors = 0;
#define CHECK(what, got, want) do { checks++; if ((long long)(got) != (long long)(want)) { errors++; \
    printf("ОШИБКА: %s: получено %lld, ждали %lld\n", what, (long long)(got), (long long)(want)); } } while (0)
#define NEAR(what, got, want, tol) do { const double g_ = (got), w_ = (want); checks++; if (fabs(g_ - w_) > (tol)) { errors++; \
    printf("ОШИБКА: %s: получено %.3f, ждали %.3f ± %.3f\n", what, g_, w_, (double)(tol)); } } while (0)

static int32_t mix[PC_OPL_RATE * 3];
static pc_opl_t opl;
static void w(int r, int v) { pc_opl_write(&opl, (uint8_t)r, (uint8_t)v); }
static void gen(int n) { memset(mix, 0, sizeof mix); pc_opl_render(&opl, mix, n); }
static double freq_of(const int32_t *x, int n) {        // частота по переходам через ноль вверх
    int first = -1, last = -1, count = 0;
    for (int i = 1; i < n; i++) if (x[i - 1] < 0 && x[i] >= 0) { if (first < 0) first = i; else count++; last = i; }
    return count ? (double)count * PC_OPL_RATE / (last - first) : 0;
}
static int peak(const int32_t *x, int n) { int p = 0; for (int i = 0; i < n; i++) if (abs(x[i]) > p) p = abs(x[i]); return p; }
// голос 0: чистый синус (первый оператор заглушен), мгновенная атака, без спада
static void voice0(int fnum, int block, int tl) {
    pc_opl_reset(&opl);
    w(0x20, 0x21); w(0x23, 0x21); w(0x40, 0x3F); w(0x43, tl);
    w(0x60, 0xF0); w(0x63, 0xF0); w(0x80, 0x0F); w(0x83, 0x0F); w(0xC0, 0x00);
    w(0xA0, fnum & 255); w(0xB0, 0x20 | block << 2 | fnum >> 8);
}

// ---- подставная машина для Sound Blaster
static uint8_t ram[0x40000], tab[1024];
static int irq5;
static void h_tab(void *c, uint16_t port, uint8_t v) { (void)c; tab[port & 1023] = v; }
static void h_irq(void *c, int line) { (void)c; if (line == 5) irq5++; }
static int h_mem(void *c, uint32_t at, uint8_t *d, uint32_t n) {
    (void)c;
    if (at + n > sizeof ram) return -1;
    memcpy(d, ram + at, n);
    return 0;
}
static pc_sound_t snd;
static pc_sb_t sb;
static void out8(uint64_t t, int port, int v) { pc_sb_write(&sb, t, (uint16_t)port, (uint8_t)v); }
static void dsp(uint64_t t, int v) { out8(t, 0x22C, v); }
// канал 1: адрес, счётчик, режим — как это делают игры
static void dma1(uint32_t at, int len, int mode) {
    out8(0, 0x0A, 5); out8(0, 0x0C, 0); out8(0, 0x0B, mode);
    out8(0, 0x02, at & 255); out8(0, 0x02, at >> 8 & 255); out8(0, 0x83, at >> 16);
    out8(0, 0x03, (len - 1) & 255); out8(0, 0x03, (len - 1) >> 8); out8(0, 0x0A, 1);
}
static float wav[PC_SND_RATE * 2];

int main(void) {
    // ---------------------------------------------------------------- AdLib
    int wrong = 0;
    for (int i = 0; i < 256; i++) {
        if (pc_opl_table(0)[i] != lround(-log2(sin((i + 0.5) * 3.14159265358979323846 / 512.0)) * 256.0)) wrong++;
        if (pc_opl_table(1)[i] != (lround((exp2((255 - i) / 256.0) - 1.0) * 1024.0) + 1024) * 2) wrong++;
    }
    CHECK("таблицы синтезатора — по формуле", wrong, 0);
    voice0(580, 4, 0); gen(PC_OPL_RATE);
    NEAR("нота ля: 440 Гц", freq_of(mix, PC_OPL_RATE), 440.0, 0.5);
    CHECK("полная громкость голоса", peak(mix, PC_OPL_RATE), 4084);
    voice0(580, 5, 0); gen(PC_OPL_RATE);
    NEAR("октавой выше", freq_of(mix, PC_OPL_RATE), 880.0, 1.0);
    voice0(580, 4, 8); gen(PC_OPL_RATE);
    NEAR("громкость TL 8 — минус 6 дБ", 20 * log10(peak(mix, PC_OPL_RATE) / 4084.0), -6.0, 0.1);
    voice0(580, 4, 0); w(0x23, 0x22); gen(PC_OPL_RATE);
    NEAR("множитель 2 — вдвое выше", freq_of(mix, PC_OPL_RATE), 880.0, 1.0);
    // формы волны: без разрешения (регистр 01h) форма всегда синус
    voice0(580, 4, 0); w(0xE3, 1); gen(5000);
    int neg = 0; for (int i = 0; i < 5000; i++) if (mix[i] < 0) neg++;
    CHECK("форма без разрешения не действует", neg > 1000, 1);
    voice0(580, 4, 0); w(0x01, 0x20); w(0xE3, 1); gen(5000);
    neg = 0; for (int i = 0; i < 5000; i++) if (mix[i] < 0) neg++;
    CHECK("полусинус: отрицательной половины нет", neg, 0);
    // модуляция: первый оператор включён — тембр другой, высота та же
    voice0(580, 4, 0); gen(5000); const int pure = mix[1234];
    voice0(580, 4, 0); w(0x40, 0x10); gen(5000);
    CHECK("модуляция меняет форму", mix[1234] != pure, 1);
    // затухание: клавиша отпущена, RR 8. По описанию микросхемы: скорость 8*4 + 2 (поправка на высоту) = 34 — шаг раз
    // в 16 отсчётов, в среднем 0,75 единицы; звук тоньше одной ступени после 384 единиц: 384 / 0,75 * 16 = 8192 отсчёта
    voice0(580, 4, 0); w(0x83, 0x08); gen(1000); w(0xB0, 4 << 2 | 580 >> 8); gen(PC_OPL_RATE);
    int silent = PC_OPL_RATE; while (silent && !mix[silent - 1]) silent--;
    NEAR("затухание RR 8, с", (double)silent / PC_OPL_RATE, 8192.0 / PC_OPL_RATE, 0.003);
    // атака AR 4 короче, чем AR 2, и обе не мгновенные
    double rise[2];
    for (int k = 0; k < 2; k++) {
        voice0(580, 4, 0); w(0xB0, 0); gen(PC_OPL_RATE); w(0x63, (k ? 4 : 2) << 4); w(0xB0, 0x20 | 4 << 2 | 580 >> 8); gen(PC_OPL_RATE * 3);
        int i = 0; while (i < PC_OPL_RATE * 3 && abs(mix[i]) < 2000) i++;
        rise[k] = (double)i / PC_OPL_RATE;
    }
    CHECK("атака: AR 4 быстрее AR 2", rise[1] < rise[0] * 0.4 && rise[1] > 0.02, 1);
    // тремоло: глубина 4,8 дБ, частота 3,7 Гц
    voice0(580, 4, 0); w(0x23, 0xA1); w(0xBD, 0x80); gen(PC_OPL_RATE);
    int lo = 9999, hi = 0;
    for (int i = 0; i + 200 < PC_OPL_RATE; i += 200) { const int p = peak(mix + i, 200); if (p < lo) lo = p; if (p > hi) hi = p; }
    NEAR("тремоло: глубина, дБ", 20 * log10((double)hi / lo), 4.8, 0.4);
    // ударные: каждый из пяти звучит
    for (int d = 0; d < 5; d++) {
        pc_opl_reset(&opl);
        for (int s = 0x10; s < 0x16; s++) { w(0x20 + s, 0x01); w(0x40 + s, 0); w(0x60 + s, 0xF6); w(0x80 + s, 0x05); }
        for (int c = 6; c < 9; c++) { w(0xA0 + c, 0x80); w(0xB0 + c, 3 << 2 | 1); }
        w(0xBD, 0x20 | 1 << d); gen(4000);
        CHECK("ударный инструмент звучит", peak(mix, 4000) > 1000, 1);
    }

    // ---------------------------------------------------------------- шкала времени и динамик
    pc_snd_init(&snd);
    pc_snd_event(&snd, 0, 0x43, 0xB6); pc_snd_event(&snd, 0, 0x42, 1193 & 255); pc_snd_event(&snd, 0, 0x42, 1193 >> 8);
    pc_snd_event(&snd, 12500, 0x61, 3);                 // включить через 0,1 с
    pc_snd_event(&snd, 75000, 0x61, 0);                 // выключить через 0,6 с
    static float card[PC_SND_RATE], none[5000];
    pc_snd_render(&snd, card, wav, PC_SND_RATE);
    int first = 0; while (first < PC_SND_RATE && fabsf(wav[first]) < 0.01f) first++;
    CHECK("динамик зазвучал в свой отсчёт", first, (int)pc_snd_sample(12500));
    int up = 0; for (int i = 6000; i < 28000; i++) if (wav[i - 1] < 0 && wav[i] >= 0) up++;
    NEAR("динамик: 1000 Гц", up * (double)PC_SND_RATE / 22000, 1000.0, 3.0);
    CHECK("динамик замолчал", fabsf(wav[PC_SND_RATE - 1]) < 0.01f, 1);
    // AdLib через порты: запись звучит, повтор портов 228h/229h
    pc_snd_init(&snd);
    static const uint8_t regs[][2] = {{0x23, 0x21}, {0x43, 0}, {0x63, 0xF0}, {0x83, 0x0F}, {0x40, 0x3F}, {0xA0, 0x44}, {0xB0, 0x32}};
    for (unsigned i = 0; i < sizeof regs / 2; i++) { pc_snd_event(&snd, 1000, 0x228, regs[i][0]); pc_snd_event(&snd, 1000, 0x229, regs[i][1]); }
    pc_snd_render(&snd, wav, none, 5000);
    float m1 = 0, m2 = 0;
    for (int i = 0; i < 397; i++) if (fabsf(wav[i]) > m1) m1 = fabsf(wav[i]);
    for (int i = 397; i < 5000; i++) if (fabsf(wav[i]) > m2) m2 = fabsf(wav[i]);
    CHECK("до записи — тишина", m1 < 0.0001f, 1); CHECK("после записи — нота", m2 > 0.05f, 1);
    // пропуск: записи применяются, время доходит до места
    pc_snd_event(&snd, 100000, 0x388, 0xB0); pc_snd_event(&snd, 100000, 0x389, 0x12);
    pc_snd_skip(&snd, 60000);
    CHECK("пропуск: место", snd.pos, 60000); CHECK("пропуск: очередь пуста", snd.ev_r == snd.ev_w, 1);
    CHECK("пропуск: нота отпущена", snd.opl.op[1].key, 0);

    // ---------------------------------------------------------------- Sound Blaster
    pc_hw_t hw; memset(&hw, 0, sizeof hw); hw.tab_set = h_tab; hw.irq = h_irq;
    pc_snd_init(&snd); pc_sb_init(&sb, &hw, &snd, h_mem, NULL); pc_sb_reset(&sb);
    CHECK("ответа нет", tab[0x22E] & 0x80, 0);
    out8(0, 0x226, 1); out8(0, 0x226, 0);
    CHECK("сброс: ответ готов", tab[0x22E] & 0x80, 0x80); CHECK("сброс: AAh", pc_sb_read(&sb, 0x22A), 0xAA);
    CHECK("ответ забран", tab[0x22E] & 0x80, 0);
    dsp(0, 0xE1); CHECK("версия 2", pc_sb_read(&sb, 0x22A), 2); CHECK("версия .01", pc_sb_read(&sb, 0x22A), 1);
    dsp(0, 0xE0); dsp(0, 0x5A); CHECK("проверка связи", pc_sb_read(&sb, 0x22A), 0xA5);
    dsp(0, 0xF2); CHECK("прерывание по команде", irq5, 1);
    // один блок 1000 байт на 10 000 Гц (tc = 156): 0,1 с
    irq5 = 0;
    for (int i = 0; i < 0x20000; i++) ram[i] = (uint8_t)(i * 7);
    dma1(0x12340, 1000, 0x49);
    dsp(100, 0x40); dsp(100, 156); dsp(100, 0x14); dsp(100, 999 & 255); dsp(100, 999 >> 8);
    uint64_t t = 100; int done = -1;
    for (; t < 40000; t += 125) { pc_sb_run(&sb, t); if (irq5 && done < 0) done = (int)(t - 100); }     // раз в миллисекунду
    CHECK("блок: одно прерывание", irq5, 1); NEAR("блок: длился, мс", done * 0.008, 100.0, 1.5);
    CHECK("блок: байтов", sb.bytes, 1000);
    CHECK("DMA: канал закрылся", sb.dma.mask >> 1 & 1, 1); CHECK("DMA: флаг конца", pc_sb_read(&sb, 0x08) & 2, 2);
    int bad = 0; for (int i = 0; i < 1000; i++) if (snd.dacq[(snd.dac_w - 1000 + i) & (PC_SND_DACQ - 1)].value != (int8_t)(ram[0x12340 + i] - 128)) bad++;
    CHECK("блок: байты те же и по порядку", bad, 0);
    // блок за блоком, как в Doom: буфер 512 байт по кругу, прерывание каждые 128, 11 111 Гц
    out8(0, 0x226, 1); out8(0, 0x226, 0); (void)pc_sb_read(&sb, 0x22A);
    irq5 = 0; sb.bytes = 0; snd.dac_r = snd.dac_w;
    dma1(0x08000, 512, 0x59);
    dsp(50000, 0x40); dsp(50000, 166); dsp(50000, 0x48); dsp(50000, 127); dsp(50000, 0); dsp(50000, 0x1C);
    for (t = 50000; t < 50000 + 125000; t += 250) { pc_sb_run(&sb, t); snd.dac_r = snd.dac_w; }          // секунда, раз в 2 мс
    NEAR("по кругу: прерываний за секунду", irq5, 11111.0 / 128, 2.0);
    NEAR("по кругу: байтов за секунду", sb.bytes, 11111.0, 140.0);
    out8(0, 0x0C, 0); const int c0 = pc_sb_read(&sb, 0x03) | pc_sb_read(&sb, 0x03) << 8;
    CHECK("DMA: счётчик внутри буфера", c0 >= 0 && c0 < 512, 1);
    // ESP задержалась на 40 мс: за вызов — не больше одного прерывания, звук догоняет, отсчёты идут без дыр
    int before = irq5; const uint32_t w0 = snd.dac_w;
    pc_sb_run(&sb, t += 5000); CHECK("после заминки — не больше одного прерывания", irq5 <= before + 1, 1);
    CHECK("отстали: звук готов не до конца", pc_sb_ready(&sb, t) < pc_snd_sample(t), 1);
    for (int i = 0; i < 80; i++) pc_sb_run(&sb, t += 125);
    CHECK("догнали", pc_sb_ready(&sb, t), pc_snd_sample(t));
    int holes = 0;
    for (uint32_t i = w0; ((i + 1) & (PC_SND_DACQ - 1)) != snd.dac_w; i = (i + 1) & (PC_SND_DACQ - 1)) {
        const uint64_t step = snd.dacq[(i + 1) & (PC_SND_DACQ - 1)].at - snd.dacq[i].at;
        if (step < 4 || step > 5) holes++;                  // 49 716 / 11 111 — 4,47 отсчёта на байт
    }
    CHECK("в звуке нет дыр", holes, 0);
    // задержка на 200 мс: догонять поздно, время карты переносится на «сейчас», прерывания не сыплются пачкой
    before = irq5; for (int i = 0; i < 8; i++) pc_sb_run(&sb, i ? (t += 125) : (t += 25000));
    CHECK("долгая задержка: прерываний почти нет", irq5 <= before + 1, 1); CHECK("и отставания нет", pc_sb_ready(&sb, t), pc_snd_sample(t));
    dsp(t, 0xD0); const uint32_t b0 = sb.bytes; pc_sb_run(&sb, t + 5000); CHECK("пауза: стоит", sb.bytes, b0);
    dsp(t + 5000, 0xD4); pc_sb_run(&sb, t + 5250); CHECK("продолжить: идёт", sb.bytes > b0, 1);
    dsp(t + 5250, 0xDA); for (int i = 0; i < 40; i++) pc_sb_run(&sb, t + 5500 + (uint64_t)i * 250);
    CHECK("доиграть и остановиться", sb.playing, 0);
    // одиночные блоки подряд: программа начала второй через 1,5 мс после конца первого — в звуке стыка не видно
    out8(0, 0x226, 1); out8(0, 0x226, 0); (void)pc_sb_read(&sb, 0x22A);
    uint64_t t2 = t + 100000; dma1(0x08000, 200, 0x49);
    dsp(t2, 0x40); dsp(t2, 156); dsp(t2, 0x14); dsp(t2, 199); dsp(t2, 0);
    while (sb.playing) pc_sb_run(&sb, t2 += 125);
    dma1(0x08000, 200, 0x49); t2 += 187; const uint32_t w1 = snd.dac_w;
    dsp(t2, 0x14); dsp(t2, 199); dsp(t2, 0); pc_sb_run(&sb, t2 + 1);
    const uint64_t seam = snd.dacq[w1].at - snd.dacq[(w1 - 1) & (PC_SND_DACQ - 1)].at;
    CHECK("стык блоков без паузы", seam == 4 || seam == 5, 1);
    // а блок, начатый через 0,1 с, — новый звук, он начинается в своё время
    while (sb.playing) pc_sb_run(&sb, t2 += 125);
    dma1(0x08000, 200, 0x49); t2 += 12500; const uint32_t w2 = snd.dac_w;
    dsp(t2, 0x14); dsp(t2, 199); dsp(t2, 0); pc_sb_run(&sb, t2);
    CHECK("новый звук — в своё время", snd.dacq[w2].at, pc_snd_sample(t2));

    // ---------------------------------------------------------------- гудок инсталлятора Doom (DEICE.EXE)
    // Щелчок на нажатие: 2000 Гц 25 мс, 1000 Гц 25 мс, выключить. Пауза — опрос таймера: каждые 3 мкс «покажи счётчик»
    // (запись 00h в порт 43h). Раньше эти записи забивали очередь, «выключить» терялось, и динамик гудел без конца.
    // Звук, как на плате, считается с отставанием 30 мс, кусками по 256.
    {
        static float c1[256], s1[256];
        pc_snd_init(&snd);
        const double start = 12500;                                 // 0,1 с в единицах 8 мкс
        double t = 0; int step = 0; double last = 0; const uint64_t lat = PC_SND_RATE * 30 / 1000;
        for (; t < start * 4; t += 3.0 / 8) {
            const uint64_t t8 = (uint64_t)t; const double ms = (t - start) * 0.008;
            if (step == 0 && ms >= 0) { step = 1; pc_snd_event(&snd, t8, 0x61, 3); pc_snd_event(&snd, t8, 0x43, 0xB6);
                pc_snd_event(&snd, t8, 0x42, 596 & 255); pc_snd_event(&snd, t8, 0x42, 596 >> 8); }
            if (step == 1 && ms >= 25) { step = 2; pc_snd_event(&snd, t8, 0x42, 1193 & 255); pc_snd_event(&snd, t8, 0x42, 1193 >> 8); }
            if (step == 2 && ms >= 50) { step = 3; pc_snd_event(&snd, t8, 0x61, 0x20); }
            if (step == 1 || step == 2) pc_snd_event(&snd, t8, 0x43, 0);
            while (snd.pos + 256 + lat <= pc_snd_sample(t8)) {
                pc_snd_render(&snd, c1, s1, 256);
                for (int i = 0; i < 256; i++) if (fabsf(s1[i]) > 0.02f) last = (double)(snd.pos - 256 + (uint64_t)i) / PC_SND_RATE;
            }
        }
        // динамик выключен на 150-й мс; ещё около 9 мс спадает постоянная составляющая
        NEAR("гудок инсталлятора кончился вовремя, мс", last * 1000, 155.0, 7.0);
        CHECK("записи звука не потерялись", snd.lost, 0);
        // очередь всё же переполнилась (программа пишет в динамик быстрее, чем слой забирает) — последнее слово за последней записью
        pc_snd_init(&snd);
        for (int i = 0; i < 3 * PC_SND_EVQ; i++) pc_snd_event(&snd, 100, 0x61, i & 1 ? 3 : 1);
        pc_snd_event(&snd, 200, 0x61, 0);
        CHECK("переполнение было", snd.lost > 0, 1);
        for (int k = 0; k < 20; k++) pc_snd_render(&snd, c1, s1, 256);
        CHECK("после переполнения динамик выключен", snd.spk_ctl, 0);
    }

    // ---------------------------------------------------------------- пересчёт частоты: моно равно стерео бит в бит
    static md_rs_t r1, r2; static float in1[256], in2[512], o1[640], o2[640]; int diff = 0; unsigned frames = 0;
    md_rs_reset(&r1); md_rs_reset(&r2);
    for (int b = 0; b < 400; b++) {
        const float eps = ((b * 37) % 61 - 30) * 1.0e-4f;
        md_rs_set_step(&r1, PC_SND_RATE, eps); md_rs_set_step(&r2, PC_SND_RATE, eps);
        for (int i = 0; i < 256; i++) in2[2 * i] = in2[2 * i + 1] = in1[i] = ((float)rand() / RAND_MAX - 0.5f) * (b % 7 ? 0.3f : 1.6f);
        const unsigned n1 = pc_rs_process(&r1, in1, 256, o1, 320), n2 = md_rs_process(&r2, in2, 256, o2, 320);
        if (n1 != n2 || memcmp(o1, o2, n1 * 8)) diff++;
        frames += n1;
    }
    CHECK("пересчёт моно совпал со стерео", diff, 0); NEAR("кадров на выходе", frames, 400 * 256 * 48000.0 / PC_SND_RATE, 40);

    // ---------------------------------------------------------------- громкость: тихое и громкое выходят одинаково, динамик — как есть
    static pc_level_t lev; static zm_level_t ref; static float mix1[256], spk1[256];
    static const float amp[3] = {0.007f, 0.05f, 0.25f};            // карта: Doom, обычная игра, очень громкая
    for (int a = 0; a < 3; a++) {
        pc_level_reset(&lev);
        zm_level_init(&ref, PC_SND_RATE, 0.0f, -18.0f);            // ref мерит то, что вышло
        double t = 0; int at3 = 0; float spk_err = 0;
        for (int b = 0; b < 194 * 8; b++) {
            for (int i = 0; i < 256; i++, t += 1) { mix1[i] = amp[a] * (float)sin(t * 2 * 3.14159265358979 * 1000 / PC_SND_RATE); spk1[i] = 0; }
            pc_level_block(&lev, mix1, spk1, 256);
            if (b == 194 * 3) { at3 = 1; zm_level_init(&ref, PC_SND_RATE, 0.0f, -18.0f); }
            if (at3) for (int i = 0; i < 256; i++) zm_level_measure(&ref, mix1[i] * MD_RS_GAIN, mix1[i] * MD_RS_GAIN);
        }
        printf("громкость: вход %.3f — после трёх секунд %.1f LUFS, усиление %.1f дБ\n", amp[a], zm_level_song(&ref), lev.lv.gain_db);
        NEAR("громкость через 3 с: −12 LUFS", zm_level_song(&ref), -12.0, 0.6);
        for (int i = 0; i < 256; i++) { mix1[i] = 0; spk1[i] = i & 32 ? 0.05f : -0.05f; }
        lev.dc = 0; pc_level_block(&lev, mix1, spk1, 256);
        for (int i = 0; i < 256; i++) { const float d = fabsf(mix1[i] - spk1[i]); if (d > spk_err) spk_err = d; }
        CHECK("динамик идёт мимо усиления", spk_err < 1e-6f, 1);
    }

    if (errors) printf("FAIL snd_host: ошибок %d из %d проверок\n", errors, checks);
    else printf("PASS snd_host: %d проверок\n", checks);
    return errors ? 1 : 0;
}
