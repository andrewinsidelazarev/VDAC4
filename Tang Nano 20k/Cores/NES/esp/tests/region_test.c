/* SPDX-License-Identifier: Apache-2.0 */
/* Приставка картриджа — AUTO / NTSC / PAL (NES.ELF 0.12, region.h) на модели ядра NES 0.12: регистр 0x88 (смена
 * сбрасывает машину и на миг снимает паузу), шина снимка и мост SDRAM, загрузка картриджа. Проверяются:
 *  - AUTO: пометки в имени файла и заголовки iNES / NES 2.0; картриджи для США и Японии остаются NTSC;
 *  - режим записан в ядро до запуска игры (до команды 2 в 0x44);
 *  - F9 в меню: AUTO → NTSC → PAL → AUTO, выбор хранится в nes.cfg для каждой игры отдельно и действует при
 *    следующей загрузке; без игры — отказ; строка меню говорит, что выбрано и что сейчас в ядре;
 *  - снимок F5/F6 помнит приставку: загрузка снимка PAL в режиме NTSC сначала переключает ядро и снова берёт паузу;
 *  - ядро 0.11: только NTSC, F9 в меню нет, снимок PAL — отказ. Ожидается: «PASS». */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#define NES_APP_HOST_TEST
#include "app.c"
#include "cartridge.h"

static unsigned checks, allocated, freed;
static uint32_t now;
#define CHECK(x) do { ++checks; if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
static void *mem_alloc(size_t n, uint32_t caps) { (void)caps; ++allocated; return malloc(n); }
static void mem_free(void *p) { if (p) { ++freed; free(p); } }
static void no_lock(void *p) { (void)p; }
static int reply(uint8_t cmd, const void *p, uint16_t n) { (void)cmd; (void)p; (void)n; return ZM_OK; }
static char last_log[200];
static void log_keep(const char *format, ...) { va_list a; va_start(a, format); vsnprintf(last_log, sizeof last_log, format, a); va_end(a); if (strstr(last_log, "Hz")) strcpy(last_log + 100, "."); }
static uint32_t millis(void) { return now; }

/* ---- ядро 0.12 ---- */
static uint32_t hw_version = 0x0401000C, region_reg, resets, osd[512], osd_ctrl, pause_reg, pause_drops;
static int loading, region_at_start = -1;
static uint32_t seq, received, crc = 0xffffffffu, packet_words[64];
static uint32_t ss_words[0x400], ss_addr, br_offset, br_seq, br_crc, br_buf[64];
static int ss_mem, bridge_during_reset;
static uint8_t sdram[0x400000];
static uint32_t crc_byte(uint32_t c, uint8_t b) { c ^= b; for (int i = 0; i < 8; i++) c = (c >> 1) ^ (c & 1 ? 0xedb88320u : 0); return c; }
static void delay(uint32_t n) { now += n; pause_drops = 0; }     /* сброс (12 мкс) кончился — пауза снова взята */
static int wr(uint32_t a, const uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++, a += 4) {
        const uint32_t v = w[i];
        if (a >= W_OSD && a < W_OSD + 2048) osd[(a - W_OSD) / 4] = v;
        else if (a == R_OSD_CTRL) osd_ctrl = v;
        else if (a == R_PAUSE) { pause_reg = v & 1; if (!pause_reg) ss_mem = 0; }
        else if (a == R_REGION && hw_version >= 0x0401000C && (v >> 16) == 0x5247) {
            if ((v & 1) != region_reg) { resets++; pause_drops = 1; ss_mem = 0; ss_words[SS_TOP] = 0; }
            region_reg = v & 1;
            ss_words[SS_TOP] = (ss_words[SS_TOP] & ~(3u << 17)) | region_reg << 17;
        }
        else if (a == R_SS_ADDR) ss_addr = v & 0x3ff;
        else if (a == R_SS_DATA) {
            if (pause_reg && !pause_drops) { ss_words[ss_addr] = v; ss_addr = (ss_addr + 1) & 0x3ff; }
            else bridge_during_reset++;
        } else if (a == R_SS_MEM) ss_mem = (v & 1) && pause_reg && !pause_drops;
        else if (a >= 0x5000 && a < 0x5100) br_buf[(a - 0x5000) / 4] = v;
        else if (a == 0x5c) br_offset = v & 0x3fffff;
        else if (a == 0x60) {
            const uint32_t s = v >> 16, write = (v >> 15) & 1;
            if (s == br_seq) continue;
            CHECK(ss_mem && s == br_seq + 1 && (v & 0x1ff) == 256);
            uint32_t c = 0xffffffffu;
            for (uint32_t k = 0; k < 256; k++) {
                uint8_t *m = &sdram[br_offset + k];
                if (write) *m = (uint8_t)(br_buf[k / 4] >> (8 * (k & 3)));
                else br_buf[k / 4] = (br_buf[k / 4] & ~(0xffu << (8 * (k & 3)))) | (uint32_t)*m << (8 * (k & 3));
                c = crc_byte(c, *m);
            }
            br_crc = ~c; br_seq = s;
        }
        else if (a >= 0x4000 && a < 0x4100) packet_words[(a - 0x4000) / 4] = v;
        else if (a == 0x44) {
            if (v == 1) { loading = 1; seq = received = 0; crc = 0xffffffffu; region_at_start = -1; }
            else if (v == 2) { loading = 0; region_at_start = (int)region_reg; }
        } else if (a == 0x48) {
            for (uint32_t k = 0; k < (v & 0xffff); k++, received++) crc = crc_byte(crc, (uint8_t)(packet_words[k / 4] >> (8 * (k & 3))));
            seq = v >> 16;
        }
    }
    return ZM_OK;
}
static int rd(uint32_t a, uint32_t *w, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++, a += 4) {
        uint32_t v = 0;
        if (a == 4) v = hw_version;
        else if (a == R_REGION && hw_version >= 0x0401000C) v = 0x52470000u | region_reg;
        else if (a == R_PAUSE) v = pause_reg && !pause_drops;
        else if (a == R_SS_DATA) v = ss_addr == SS_CART ? 0x53530001u : ss_words[ss_addr];
        else if (a == R_SS_MEM) v = (uint32_t)ss_mem;
        else if (a >= 0x5000 && a < 0x5100) v = br_buf[(a - 0x5000) / 4];
        else if (a == 0x5c) v = br_offset;
        else if (a == 0x60) v = br_seq;
        else if (a == 0x64) v = br_crc;
        else if (a == 0x68) v = (uint32_t)ss_mem << 3;
        else if (a == 0x44) v = (uint32_t)loading | (received ? 4u : 0u);
        else if (a == 0x48) v = seq;
        else if (a == 0x4c) v = received;
        else if (a == 0x50) v = ~crc;
        w[i] = v;
    }
    return ZM_OK;
}

/* ---- карта Tang: / — четыре игры; .sst и nes.cfg хранятся ---- */
static const char *names[] = {"Alpha (Europe).nes", "Beta (USA).nes", "Gamma (E) [!].nes", "Tom & Jerry.nes"};
static uint8_t *sst, *cfg; static size_t sst_size, cfg_size;
static uint8_t games[4][sizeof cartridge];
static int sd_list(const char *path, const char *suffix, uint32_t skip, zm_sd_entry_t *out, uint32_t cap,
                   uint32_t *count, int *more, const volatile int *active)
{
    (void)path; (void)suffix; (void)active;
    *count = 0; *more = 0;
    for (uint32_t i = skip; i < 4 && *count < cap; i++) {
        zm_sd_entry_t *e = &out[(*count)++]; memset(e, 0, sizeof *e); strcpy(e->name, names[i]); e->size = sizeof cartridge;
    }
    *more = skip + *count < 4;
    return ZM_OK;
}
static int sd_read(const char *path, uint8_t **out, size_t *size, size_t max, const volatile int *active)
{
    (void)max; (void)active;
    const uint8_t *from = NULL; size_t n = 0;
    *out = NULL; *size = 0;
    for (int i = 0; i < 4; i++) if (!strcmp(path + 1, names[i])) { from = games[i]; n = sizeof cartridge; }
    if (strstr(path, ".sst")) { from = sst; n = sst_size; }
    if (!strcmp(path, "/CORES/nes.cfg")) { from = cfg; n = cfg_size; }
    if (!from) return ZM_NOT_FOUND;
    *out = mem_alloc(n, 0); memcpy(*out, from, n); *size = n;
    return ZM_OK;
}
static int sd_write(const char *path, const uint8_t *data, size_t n, const volatile int *active)
{
    (void)active;
    uint8_t **to = strstr(path, ".sst") ? &sst : &cfg; free(*to); *to = malloc(n); memcpy(*to, data, n);
    if (to == &sst) sst_size = n; else cfg_size = n;
    return ZM_OK;
}
static const char *row_text(unsigned r)
{
    static char s[OSD_COLS + 1];
    for (unsigned c = 0; c < OSD_COLS; c++) s[c] = (char)(((osd[r * 16 + c / 4] >> (8 * (c & 3))) & 63) + 0x20);
    s[OSD_COLS] = 0;
    for (int c = OSD_COLS - 1; c >= 0 && s[c] == ' '; c--) s[c] = 0;
    return s;
}
static int press(unsigned code) { const int a = menu_key((uint16_t)code); return a && menu_key((uint16_t)(code | 0x80)); }
static void play(const char *name)                          /* выбрать игру в меню, как пользователь */
{
    if (!menu_open) CHECK(menu_key(HID_F1));
    CHECK(press(HID_HOME));
    while (strcmp(menu_items[menu_cursor].name, name)) CHECK(menu_cursor + 1 < menu_item_n && press(HID_DOWN));
    CHECK(menu_key(HID_ENTER) && !menu_open && !loading);
}
#define HELP (ROW_HELP + 1)

int main(void)
{
    /* имена */
    static const char *pal[] = {"Tom & Jerry (Europe).nes", "Tom & Jerry (E).nes", "Tom & Jerry (E) [!].nes", "X (Europe) (En,Fr,De) (Rev A).nes",
        "X (Germany).nes", "X (G).nes", "X (UK).nes", "x (europe).nes", "Tom and Jerry PAL.nes", "X (France).nes", "X (Australia).nes"};
    static const char *ntsc[] = {"Tom & Jerry.nes", "X (USA).nes", "X (U) [!].nes", "X (USA, Europe).nes", "X (Japan).nes", "X (J).nes", "X (UE).nes",
        "X (World).nes", "X (Rev A).nes", "X (Rev E).nes", "E.nes", "Palace (USA).nes", "Principal.nes", "X (En,Fr,De).nes", "(", "X (", ")E(", ""};
    for (unsigned i = 0; i < sizeof pal / sizeof pal[0]; i++) if (!region_name_pal(pal[i])) { printf("FAIL PAL %s\n", pal[i]); return 1; } else checks++;
    for (unsigned i = 0; i < sizeof ntsc / sizeof ntsc[0]; i++) if (region_name_pal(ntsc[i])) { printf("FAIL NTSC %s\n", ntsc[i]); return 1; } else checks++;
    /* заголовки: iNES, мусор в хвосте, NES 2.0 (0 — NTSC, 1 — PAL, 2 — оба, 3 — Dendy) */
    uint8_t h[16] = {'N', 'E', 'S', 0x1a, 1, 1};
    CHECK(!region_header_pal(h)); h[9] = 1; CHECK(region_header_pal(h));
    h[13] = 'x'; CHECK(!region_header_pal(h)); h[13] = h[9] = 0;
    h[7] = 8; for (unsigned r = 0; r < 4; r++) { h[12] = (uint8_t)r; CHECK(region_header_pal(h) == (r == 1)); }

    zm_core_t api = {0};
    api.size = sizeof api; api.abi_major = 1; api.abi_minor = 9;
    api.alloc = mem_alloc; api.free = mem_free; api.reply = reply; api.log = log_keep; api.delay = delay;
    api.millis = millis; api.mutex_lock = api.mutex_unlock = api.signal_give = no_lock;
    api.link_read = rd; api.link_write = wr; api.sd_list = sd_list; api.sd_read = sd_read; api.sd_write = sd_write;
    core = &api; running = 1; state = 2; core_version = hw_version;
    for (int i = 0; i < 4; i++) { memcpy(games[i], cartridge, sizeof cartridge); games[i][100] ^= (uint8_t)(i + 1); }
    CHECK(core_cfg_load(&nes_cfg, core, "NES", &running) == ZM_OK);

    /* игры нет: F9 — отказ, ядро не тронуто */
    menu_show_forced();
    CHECK(!strcmp(row_text(HELP), " F7 4:3/16:9  F8 SIZE AUTO  F9 REGION AUTO"));
    CHECK(press(HID_F9) && !resets && strstr(row_text(ROW_STATUS), "LOAD A GAME FIRST"));

    /* AUTO по имени; режим в ядре — до запуска игры */
    play("Alpha (Europe).nes"); CHECK(region_at_start == 1 && region_is_pal && region_reg == 1 && resets == 1);
    play("Beta (USA).nes");     CHECK(region_at_start == 0 && !region_is_pal && resets == 2);
    play("Gamma (E) [!].nes");  CHECK(region_at_start == 1 && resets == 3);
    CHECK(menu_key(HID_F1) && strstr(row_text(HELP), "F9 REGION AUTO PAL"));
    play("Tom & Jerry.nes");    CHECK(region_at_start == 0 && resets == 4);

    /* F9: в имени пометки нет — выбираем сами; игра перезапускается только при смене режима, меню и пауза остаются */
    CHECK(menu_key(HID_F1) && strstr(row_text(HELP), "F9 REGION AUTO NTSC"));
    CHECK(press(HID_F9) && resets == 4 && region_choice == REGION_NTSC && strstr(row_text(HELP), "F9 REGION NTSC"));
    CHECK(press(HID_F9) && resets == 5 && region_reg == 1 && region_choice == REGION_PAL && menu_open && pause_reg);
    CHECK(strstr(row_text(HELP), "F9 REGION PAL") && strstr(row_text(ROW_STATUS), "THE GAME WILL RESTART"));
    CHECK(strlen(row_text(HELP)) <= OSD_COLS - 1);
    /* выбор помнится для этой игры, другие — по-прежнему */
    play("Beta (USA).nes");  CHECK(region_at_start == 0);
    play("Tom & Jerry.nes"); CHECK(region_at_start == 1 && region_choice == REGION_PAL);
    /* и после выхода: nes.cfg записан и прочитан заново */
    CHECK(core_cfg_save(&nes_cfg, core, &running) == ZM_OK && core_cfg_load(&nes_cfg, core, "NES", &running) == ZM_OK);
    play("Alpha (Europe).nes"); play("Tom & Jerry.nes"); CHECK(region_at_start == 1 && region_choice == REGION_PAL);

    /* снимок в режиме PAL, затем игра переведена в NTSC; F6 возвращает PAL и всю машину */

    for (unsigned a = 0; a < 0x400; a++) if (a != SS_TOP) ss_words[a] = a * 2654435761u;
    for (unsigned a = 0; a < sizeof sdram; a++) sdram[a] = (uint8_t)(a * 7 ^ a >> 8);
    ss_words[SS_TOP] = 1u << 17 | 0x155;
    uint32_t *keep = malloc(sizeof ss_words); uint8_t *mem = malloc(sizeof sdram);
    memcpy(keep, ss_words, sizeof ss_words); memcpy(mem, sdram, sizeof sdram);
    CHECK(press(HID_F5) && sst && !pause_reg);
    CHECK(menu_key(HID_F1) && press(HID_F9) && press(HID_F9) && region_reg == 0 && menu_key(HID_ESC) && !menu_open);
    memset(sdram + 0x300000, 0x55, 0x100000);
    for (unsigned a = 0; a < 0x400; a++) if (a != SS_TOP) ss_words[a] = 0;
    CHECK(press(HID_F6) && region_reg == 1 && region_is_pal && !bridge_during_reset && !pause_reg);
    for (unsigned k = 0; k < sizeof ss_ranges / sizeof ss_ranges[0]; k++)
        for (uint32_t a = ss_ranges[k][0]; a <= ss_ranges[k][1]; a++) if (a != SS_CART) CHECK(ss_words[a] == keep[a]);
    CHECK(!memcmp(sdram + 0x380000, mem + 0x380000, 0x800) && !memcmp(sdram + 0x3C0000, mem + 0x3C0000, 0x2000));

    /* полный nes.cfg: отказ запомнить — словами, режим всё равно переключён */
    while (nes_cfg.size < CORE_CFG_MAX - 8) { strcat(nes_cfg.text, "#\n"); nes_cfg.size += 2; }
    play("Beta (USA).nes");
    CHECK(menu_key(HID_F1) && press(HID_F9) && strstr(row_text(ROW_STATUS), "NOT REMEMBERED"));
    CHECK(press(HID_F9) && region_reg == 1 && menu_key(HID_ESC));

    /* ядро 0.11: только NTSC, F9 нет, снимок PAL — отказ с объяснением */
    hw_version = core_version = 0x0401000B; region_reg = 0;
    play("Tom & Jerry.nes"); CHECK(!region_is_pal);
    CHECK(menu_key(HID_F1) && !strstr(row_text(HELP), "F9") && press(HID_F9) && !region_is_pal);
    CHECK(press(HID_F6) && strstr(row_text(ROW_STATUS), "THIS SNAPSHOT NEEDS NES CORE 0.12"));
    menu_close(); menu_items_free(); free(keep); free(mem);
    CHECK(allocated == freed);
    printf("PASS %u checks: region by name and header, F9 per game in nes.cfg, set before start, PAL snapshots, core 0.11\n", checks);
    return 0;
}
