/* Проверка DEMO3D на ПК: сцена (main/scene.c) → кольцо → ядро сопроцессора BL616
 * (bl616/copro: ft_copro.c, ft_3d.c) поверх памяти FT812 в массиве, как в bl616/copro/test.
 * Кадры идут подряд с шагом 33 мс; у выбранных — RAM_G и показываемый RAM_DL в файлы для модели
 * растеризатора Tang (fpga/vdac2/scripts/ft_render_model.py).
 *
 *   frames OUT_DIR N1 [N2 …]    → OUT_DIR/frameN.ramg, frameN.dl
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ft_copro.h"
#include "scene.h"

static uint8_t mem[0x400000];
static uint8_t dl_front[8192];
static int swap_left;
static unsigned long long bus_words;

static uint32_t peek32(uint32_t a)
{
    return (uint32_t)mem[a] | ((uint32_t)mem[a + 1] << 8) | ((uint32_t)mem[a + 2] << 16) | ((uint32_t)mem[a + 3] << 24);
}

static void poke32(uint32_t a, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        mem[a + (uint32_t)i] = (uint8_t)(v >> (8 * i));
}

static void b_rd(void *ctx, uint32_t a, uint32_t *w, uint32_t n)
{
    (void)ctx;
    for (uint32_t i = 0; i < n; i++)
        w[i] = peek32((a + 4 * i) & 0x3FFFFFu);
    bus_words += n;
}

static void b_wr(void *ctx, uint32_t a, const uint32_t *w, uint32_t n)
{
    (void)ctx;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ad = (a + 4 * i) & 0x3FFFFFu;
        if (ad == FTC_REG_DLSWAP) {
            poke32(ad, w[i] & 3u);
            swap_left = 2;
        } else {
            poke32(ad, w[i]);
        }
    }
    bus_words += n;
}

static void b_status(void *ctx, ftc_status_t *st)
{
    (void)ctx;
    st->cmd_write = peek32(FTC_REG_CMD_WRITE);
    st->cmd_read = peek32(FTC_REG_CMD_READ);
    st->cmd_dl = peek32(FTC_REG_CMD_DL);
    st->dlswap = peek32(FTC_REG_DLSWAP);
    st->cpureset = peek32(FTC_REG_CPURESET);
    st->resets = 0;
}

static void frame_tick(void)
{
    if (peek32(FTC_REG_DLSWAP) && --swap_left <= 0) {
        uint8_t t[8192];
        memcpy(t, dl_front, sizeof t);
        memcpy(dl_front, mem + FTC_RAM_DL, sizeof t);
        memcpy(mem + FTC_RAM_DL, t, sizeof t);
        poke32(FTC_REG_DLSWAP, 0);
    }
}

static ftc_t cop;
static uint32_t wp;

/* как demo3d.c: слова в кольцо, REG_CMD_WRITE, ждать REG_CMD_READ == wp */
static int put_wait(const uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        poke32(FTC_RAM_CMD + wp, w[i]);
        wp = (wp + 4) & 0xFFF;
    }
    poke32(FTC_REG_CMD_WRITE, wp);
    for (long guard = 0; guard < 1000000; guard++) {
        ftc_poll(&cop);
        frame_tick();
        uint32_t rp = peek32(FTC_REG_CMD_READ);
        if (rp == 0xFFF) {
            fprintf(stderr, "сопроцессор: ошибка %d (команда %08x)\n", cop.fault, cop.cmd);
            return 1;
        }
        if (rp == wp)
            return 0;
    }
    fprintf(stderr, "сопроцессор не закончил\n");
    return 1;
}

static int save(const char *dir, uint32_t frame)
{
    char p[1024];
    snprintf(p, sizeof p, "%s/frame%u.ramg", dir, frame);
    FILE *f = fopen(p, "wb");
    if (!f || fwrite(mem, 1, 0x300000, f) != 0x300000)
        return 1;
    fclose(f);
    snprintf(p, sizeof p, "%s/frame%u.dl", dir, frame);
    f = fopen(p, "wb");
    if (!f || fwrite(dl_front, 1, sizeof dl_front, f) != sizeof dl_front)
        return 1;
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "frames OUT_DIR N1 [N2 ...]\n");
        return 2;
    }
    ftc_bus_t bus = {NULL, b_rd, b_wr, b_status, NULL, NULL, NULL, NULL, NULL};
    ftc_init(&cop, &bus);
    sc_ssaa = getenv("SC_SSAA") != NULL;      /* SC_SSAA=1 — 3D-цель со сглаживанием SSAA 2×2 */
    sc_blob_t blobs[16];
    int nb = sc_assets(blobs, 16);
    for (int i = 0; i < nb; i++)
        for (uint32_t k = 0; k < blobs[i].n; k++)
            poke32(blobs[i].addr + 4 * k, blobs[i].words[k]);
    uint32_t last = 0;
    for (int i = 2; i < argc; i++) {
        uint32_t f = (uint32_t)atoi(argv[i]);
        if (f > last)
            last = f;
    }
    static uint32_t ring[SC_MAX_WORDS];
    uint32_t max_words = 0;
    int err = 0;
    for (uint32_t frame = 0; frame <= last && !err; frame++) {
        uint32_t n = sc_frame(ring, frame, frame * 33);
        if (n > max_words)
            max_words = n;
        unsigned long long before = bus_words;
        err = put_wait(ring, n);
        for (int k = 0; k < 4; k++)       /* смена листа этого кадра */
            frame_tick();
        for (int i = 2; i < argc && !err; i++)
            if ((uint32_t)atoi(argv[i]) == frame) {
                err = save(argv[1], frame);
                uint32_t dl_words = peek32(FTC_REG_CMD_DL) / 4;
                printf("кадр %u: слов кольца %u, листа %u, треугольников %u (отброшено %u), слов по шине "
                       "%llu (~%.1f мс SPI 26,7 МГц)\n",
                       frame, n, dl_words, cop.g3d.last_tris, cop.g3d.dropped, bus_words - before,
                       (double)(bus_words - before) * 32 / 26.67e6 * 1e3);
            }
    }
    printf("кадров %u, слов кольца до %u из %u: %s\n", last + 1, max_words, SC_MAX_WORDS, err ? "ОШИБКА" : "да");
    return err;
}
