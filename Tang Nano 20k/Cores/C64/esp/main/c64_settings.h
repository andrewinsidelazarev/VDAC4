/* SPDX-License-Identifier: GPL-3.0-or-later
 * Настройки C64 (C64.ELF 0.1, 14.11.2026) — /CORES/c64.cfg на карте Tang (core_cfg.h, как у NES и MD):
 *   picture_size — размер картинки против вылета за край на старых HDMI-приёмниках: 0 — AUTO (как SIZE TS-Config,
 *                  слот 0), 1 — 100 %, 2 — 95 %, 3 — 90 %;
 *   aspect_wide  — 1: картинка 16:9 на всю ширину, 0: 4:3;
 *   video_ntsc   — 1: NTSC (VIC 6567R8, 263 строки по 65 тактов, HDMI 720p60), 0: PAL (6569, 312 по 63, 720p50);
 *   sid_8580     — 1: SID 8580 (C64C), 0: 6581 (первые C64, под него писалась почти вся музыка);
 *   joy_port     — Kempston Evo и клавиатурный джойстик — джойстик порта 2 (0) или порта 1 (1);
 *   joy_keys     — 1: клавиатура как джойстик (C64.ELF 0.8, 22.11.2026, как KEYS.CFG у AMIGA.ELF);
 *   joy_up, joy_down, joy_left, joy_right, joy_fire — назначенные клавиши, коды USB HID (модификаторы — 104…111).
 * В ядро: размер и пропорции — LINK 21 {535A, [2] 16:9, [1:0] размер}; остальное — LINK 50 (c64_ctrl).
 */
#include "core_cfg.h"
static core_cfg_t c64_cfg;
#define R_TS_CTRL   0x40u         /* CTRL TS-Config / FT812 слота 0: SIZE — биты 16:15 */
#define R_PICTURE   0x84u         /* LINK 21: {535A, 16:9, size[1:0]} */
#define R_CTRL      0x140u        /* LINK 50: [0] работа, [1] NTSC, [2] 8580 (чтение OSC3/ENV3 в ПЛИС), [6:4] SID 2 */
static unsigned size_cfg;         /* 0 — AUTO, 1…3 — 100 / 95 / 90 % */
static unsigned aspect_wide, video_ntsc, sid_8580, joy_port;
static unsigned slot0_size;
static int slot0_size_known;

/* --- клавиатура как джойстик (вкладка JOYSTICK меню F11, как у AMIGA.ELF) ---
 * В режиме назначенные клавиши не доходят до C64, а идут в джойстик порта joy_port (вместе с Kempston); остальные —
 * как обычно. Номер строки вкладки равен номеру действия, строка 0 — включение. Индекс без вычитаний: адрес «таблица
 * минус 1» лёг бы вне секций модуля, загрузчик ELF обнулил бы его (check_elf_pointers). */
enum { JA_SWITCH, JA_UP, JA_DOWN, JA_LEFT, JA_RIGHT, JA_FIRE, JA_COUNT };
static const uint8_t ja_bit[JA_COUNT] = {0, 1, 2, 4, 8, 16};     /* LINK 52: [0] вверх [1] вниз [2] влево [3] вправо [4] огонь */
static const char ja_name[JA_COUNT][21] = {"KEYBOARD AS JOYSTICK", "UP", "DOWN", "LEFT", "RIGHT", "FIRE"};
static const char ja_cfg_name[JA_COUNT][10] = {"joy_keys", "joy_up", "joy_down", "joy_left", "joy_right", "joy_fire"};
static const uint8_t ja_default[JA_COUNT] = {0, 82, 81, 80, 79, 104};   /* стрелки и левый Ctrl */
static uint8_t ja_key[JA_COUNT] = {0, 82, 81, 80, 79, 104};
static uint8_t ja_held[128], ja_mask;
static unsigned ja_on;

/* клавишу можно назначить: не F11 (меню), не F12 (выход в WC), не Esc (закрывает меню) */
static int ja_key_allowed(unsigned code) { return code && code < 128 && code != 68 && code != 69 && code != 41; }
static int ja_action(unsigned code)
{
    for (int a = JA_UP; a < JA_COUNT; a++)
        if (ja_key[a] == code) return a;
    return -1;
}
/* что держали нажатым, больше не держат: меню открылось, очередь клавиш сброшена, режим выключен */
static void ja_release_all(void) { memset(ja_held, 0, sizeof ja_held); ja_mask = 0; }
/* клавиша режима: 1 — съедена, C64 её не получит */
static int ja_input(uint16_t ev)
{
    const int a = ja_on ? ja_action(ev & 0x7Fu) : -1;
    if (a < 0) return 0;
    if (ev & 0x80u) { ja_held[ev & 0x7Fu] = 0; ja_mask &= (uint8_t)~ja_bit[a]; }
    else { ja_held[ev & 0x7Fu] = 1; ja_mask |= ja_bit[a]; }
    return 1;
}

/* SIZE ядра слота 0 — пока оно на LINK (до core_load): TS-Config (личность 01) или FT812 (02) */
static void slot0_size_read(void)
{
    uint32_t v = 0, w = 0, ctrl = 0;
    slot0_size_known = 0;
    if (link_rd(4, &v) != ZM_OK || link_rd(4, &w) != ZM_OK || v != w) return;
    if ((v >> 24) != 0x01 && (v >> 24) != 0x02) return;
    if (link_rd(R_TS_CTRL, &ctrl) != ZM_OK) return;
    slot0_size = (ctrl >> 15) & 3;
    if (slot0_size == 3) slot0_size = 0;
    slot0_size_known = 1;
}

static unsigned size_effective(void) { return size_cfg ? size_cfg - 1 : slot0_size; }
static unsigned size_percent(unsigned s) { return s == 1 ? 95 : s == 2 ? 90 : 100; }

static int picture_apply(void)
{
    const unsigned s = size_effective() | (aspect_wide ? 4u : 0u);
    uint32_t r = 0;
    return link_wr(R_PICTURE, 0x535A0000u | s) == ZM_OK && link_rd(R_PICTURE, &r) == ZM_OK &&
           (r >> 16) == 0x535A && (r & 7) == s;
}

/* управление машиной: run — 1 работает, 0 — сброс */
static uint32_t c64_ctrl(int run) { return (run ? 1u : 0u) | (video_ntsc ? 2u : 0u) | (sid_8580 ? 4u : 0u); }

static int cfg_prepare(void)
{
    unsigned v = 0;
    if (core_cfg_load(&c64_cfg, core, core_name, &running) != ZM_OK) {
        fail("Cannot read core .cfg; file kept intact");
        return 0;
    }
    size_cfg = core_cfg_integer(&c64_cfg, "picture_size", 3, &v, NULL, NULL) == 1 ? v : 0;
    aspect_wide = core_cfg_integer(&c64_cfg, "aspect_wide", 1, &v, NULL, NULL) == 1 ? v : 0;
    video_ntsc = core_cfg_integer(&c64_cfg, "video_ntsc", 1, &v, NULL, NULL) == 1 ? v : 0;
    sid_8580 = core_cfg_integer(&c64_cfg, "sid_8580", 1, &v, NULL, NULL) == 1 ? v : 0;
    joy_port = core_cfg_integer(&c64_cfg, "joy_port", 1, &v, NULL, NULL) == 1 ? v : 0;
    /* клавиатурный джойстик: клавиши — все пять, разные и допустимые, иначе — по умолчанию */
    ja_on = core_cfg_integer(&c64_cfg, ja_cfg_name[JA_SWITCH], 1, &v, NULL, NULL) == 1 ? v : 0;
    memcpy(ja_key, ja_default, sizeof ja_key);
    uint8_t keys[JA_COUNT] = {0};
    int ok = 1;
    for (unsigned a = JA_UP; a < JA_COUNT && ok; a++) {
        if (core_cfg_integer(&c64_cfg, ja_cfg_name[a], 127, &v, NULL, NULL) != 1 || !ja_key_allowed(v)) ok = 0;
        else keys[a] = (uint8_t)v;
        for (unsigned k = JA_UP; k < a && ok; k++)
            if (keys[k] == keys[a]) ok = 0;
    }
    if (ok) memcpy(ja_key, keys, sizeof ja_key);
    ja_release_all();
    return 1;
}

static void cfg_apply_picture(void)
{
    const unsigned s = size_effective();
    if (picture_apply())
        core->log("c64: picture %u%% (%s), %s", size_percent(s),
                  size_cfg ? "c64.cfg" : slot0_size_known ? "AUTO: slot 0" : "AUTO: slot 0 unknown",
                  aspect_wide ? "16:9" : "4:3");
    else core->log("c64: picture size was not applied");
}

/* при выходе: настройки — в c64.cfg, если меняли (ошибка записи — только в журнал) */
static void cfg_save(void)
{
    if (!core_cfg_set(&c64_cfg, "picture_size", size_cfg, 3) || !core_cfg_set(&c64_cfg, "aspect_wide", aspect_wide, 1) ||
        !core_cfg_set(&c64_cfg, "video_ntsc", video_ntsc, 1) || !core_cfg_set(&c64_cfg, "sid_8580", sid_8580, 1) ||
        !core_cfg_set(&c64_cfg, "joy_port", joy_port, 1) || !core_cfg_set(&c64_cfg, ja_cfg_name[JA_SWITCH], ja_on, 1)) return;
    for (unsigned a = JA_UP; a < JA_COUNT; a++)
        if (!core_cfg_set(&c64_cfg, ja_cfg_name[a], ja_key[a], 127)) return;
    if (c64_cfg.dirty && core_cfg_save(&c64_cfg, core, &running) != ZM_OK)
        core->log("c64: c64.cfg was not written");
}
