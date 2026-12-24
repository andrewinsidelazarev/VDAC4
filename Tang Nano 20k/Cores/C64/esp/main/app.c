/* SPDX-License-Identifier: GPL-3.0-or-later
 * C64.ELF 0.2 (14.11.2026): слой ESP ядра Commodore 64 VDAC4 (Cores/C64, личность 07). Всё, что можно, делает
 * ESP: программы .prg/.t64/.d64 с карт Tang и Evo — в память C64 и запуск (c64_files.h, меню F11), клавиатура
 * Evo и Kempston — в C64, меню F11 поверх картинки (программы, пропорции, размер, PAL/NTSC, модель SID, порт
 * джойстика, сброс), звук SID (c64_audio.h, c64_sid.c).
 * Команды плагина WC VDAC4 Cores — как у MD.ELF: START 0x70, INPUT 0x71 (в ответе — запрос карты Evo, если
 * меню его ждёт), STATUS 0x72, EXIT 0x73, карта Evo 0x6E/0x6F, приём файла 0x77…0x79; 0x7A — «возьми образ у
 * экрана ядер»: ответ «не умею» (файл с панели WC — следующий шаг).
 * 0.1 (14.11.2026): ядро, звук, меню настроек — без загрузки программ.
 *
 * Клавиатура Evo (PS/2 → коды USB HID, ps2_hid.c) идёт в ядро как есть: раскладку на матрицу C64 делает
 * fpga64_keyboard C64Nano (Esc — RUN/STOP, Tab и Alt — C=, F1…F8 — функциональные клавиши C64, модификаторы
 * E0–E7 — коды 68–6F). Свои у слоя: F11 — меню (у C64 свои F1–F8, как у Amiga), Page Up — RESTORE (как у
 * VICE; ядро ждёт RESTORE на коде F11), F12 — назад в WC (плагин).
 * Kempston (#1F): 0 вправо, 1 влево, 2 вниз, 3 вверх, 4 огонь — джойстик C64 порта 2 (или 1 — меню);
 * в ядро — LINK 52: [0] вверх, [1] вниз, [2] влево, [3] вправо, [4] огонь.
 * Клавиатура как джойстик (0.8, 22.11.2026; вкладка JOYSTICK меню, как у AMIGA.ELF): назначенные клавиши в режиме
 * идут в тот же порт, что Kempston (биты складываются), и в C64 клавишами не уходят.
 * Записи дисковода — на карту (0.9, 22.11.2026; c64_save.h, ядро 0.5): образ с карты Tang — в тот же .d64; с карты
 * Evo — тоже в сам образ (0.10, 26.11.2026; плагин VDAC4 Cores 0.24, без .sst), только изменённые секторы (0.11,
 * 22.12.2026; плагин 0.25).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "ps2_hid.h"
#include "zm_app.h"

#define APP_VERSION "0.12"
#define C64_PERSONALITY 0x07u
#define SILENCE_MS 1500u          /* плагин молчит дольше — Evo сбросилась: назад в слот 0 */
#define R_JOYS     0x148u         /* LINK 52 */
#define R_STATUS   0x14Cu         /* LINK 53 */
#define R_KEY      0x150u         /* LINK 54: W событие клавиши; R событий в очереди (16) */
#define HID_PGUP_C 75u
#define HID_F11_C  68u
#define HID_F12_C  69u

static const zm_core_t *core;
static volatile int state, running, exit_req;
static volatile int worker_done = 1, audio_done = 1;
static char core_name[16] = "C64";
static char error_text[64];
static uint32_t core_version;
static void *lock, *wake, *link_lock;
static volatile int session_live;
static volatile uint32_t session_id;

/* очередь от плагина (под lock) */
static uint8_t ps2_ring[256];
static uint8_t ps2_head, ps2_tail, ps2_lost;
static uint8_t joy;
static uint32_t alive_ms;

static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t gray_dec(uint32_t g) { for (uint32_t s = 1; s < 32; s <<= 1) g ^= g >> s; return g; }
static int link_rd(uint32_t a, uint32_t *v) { return core->link_read(a, v, 1); }
static int link_wr(uint32_t a, uint32_t v) { return core->link_write(a, &v, 1); }
static int live_read(uint32_t a, uint32_t *words, uint32_t n)
{
    core->mutex_lock(link_lock);
    const int r = session_live ? core->link_read(a, words, n) : ZM_ERROR;
    core->mutex_unlock(link_lock);
    return r;
}
static void end_session(void)
{
    core->mutex_lock(link_lock);
    session_live = 0;
    core->mutex_unlock(link_lock);
}
static void fail(const char *text)
{
    strncpy(error_text, text, sizeof error_text - 1);
    error_text[sizeof error_text - 1] = 0;
    core->log("c64: %s", text);
    state = 255;
}

#include "c64_settings.h"
#include "c64_files.h"
#include "c64_menu.h"
#include "c64_audio.h"

/* --- клавиатура C64: нажатые — чтобы отпустить их при меню и сбросе --- */
static uint8_t keys_down[128];
static int input_no_menu, menu_later;   /* фоновая запись диска (c64_save.h): F11 — открыть меню после неё */

static void key_send(unsigned code, int up)
{
    link_wr(R_KEY, (up ? 0x80u : 0u) | (code & 0x7Fu));
    keys_down[code & 0x7F] = (uint8_t)!up;
}

/* все нажатые — отпустить (очередь ядра — 16 событий, по одному раз в 32 мкс) */
static void keys_release_all(void)
{
    for (unsigned c = 0; c < 128; c++) {
        if (!keys_down[c]) continue;
        uint32_t n = 0;
        for (int i = 0; i < 50 && link_rd(R_KEY, &n) == ZM_OK && n >= 15; i++) core->delay(1);
        key_send(c, 1);
    }
}

/* Сброс машины (меню: PAL/NTSC, модель SID, «сброс»): C64 стоит в сбросе, клавиши отпущены, звук — заново */
static void c64_restart(void)
{
    drive_settle();                           /* буфер дорожки — в образ до сброса дисковода */
    link_wr(R_CTRL, c64_ctrl(0));
    memset(keys_down, 0, sizeof keys_down);   /* клавиатура ядра сбрасывается вместе с машиной (kbd_reset) */
    core->delay(20);
    link_wr(R_CTRL, c64_ctrl(1));
    snd_restart = 1;
}

/* Kempston → джойстик C64 */
static uint32_t joy_of(uint8_t j)
{
    uint32_t c = 0;
    if (j & 8) c |= 1u;                /* вверх */
    if (j & 4) c |= 2u;                /* вниз */
    if (j & 2) c |= 4u;                /* влево */
    if (j & 1) c |= 8u;                /* вправо */
    if (j & 16) c |= 16u;              /* огонь */
    return joy_port ? c << 8 : c;
}

static void input_step(ps2_hid_t *kb, uint32_t *joy_sent, uint8_t *joy_prev)
{
    uint8_t bytes[64];
    unsigned n = 0;
    core->mutex_lock(lock);
    const int lost = ps2_lost;
    ps2_lost = 0;
    while (ps2_tail != ps2_head && n < sizeof bytes) bytes[n++] = ps2_ring[ps2_tail++];
    const uint8_t j = joy;
    core->mutex_unlock(lock);
    if (lost) { ps2_hid_init(kb); keys_release_all(); ja_release_all(); }
    for (unsigned i = 0; i < n; i++) {
        uint16_t ev[2];
        const int m = ps2_hid_byte(kb, bytes[i], ev);
        for (int k = 0; k < m; k++) {
            if (ev[k] == PS2_HID_CLEAR) { keys_release_all(); ja_release_all(); continue; }
            /* фоновая запись диска на карту Evo (drive_tick) ждёт плагин: меню — после неё */
            if (input_no_menu && !menu_open && (ev[k] & 0x7f) == HID_F11_C) { if (!(ev[k] & 0x80)) menu_later = 1; continue; }
            const int was_open = menu_open;
            if (menu_key(ev[k])) {
                if (!was_open && menu_open) { keys_release_all(); ja_release_all(); }   /* что держали — отпустить */
                continue;
            }
            if (ja_input(ev[k])) continue;                       /* клавиатура как джойстик: в порт, не в C64 */
            unsigned code = ev[k] & 0x7f;
            const int up = (ev[k] & 0x80) != 0;
            if (code == HID_F12_C) continue;                        /* выход — у плагина */
            if (code == HID_PGUP_C) code = HID_F11_C;              /* RESTORE */
            key_send(code, up);
        }
    }
    /* Kempston: в C64; при открытом меню — стрелки и огонь меню */
    if (menu_open) {
        const uint8_t press = (uint8_t)(j & ~*joy_prev);
        if (press & 8) menu_key(HID_UP);
        if (press & 4) menu_key(HID_DOWN);
        if (press & 2) menu_key(HID_LEFT);
        if (press & 1) menu_key(HID_RIGHT);
        if (press & 16) menu_key(HID_ENTER);
    }
    *joy_prev = j;
    menu_tick();
    /* Kempston и клавиатурный джойстик — в один порт (joy_port), биты складываются */
    const uint32_t keys = joy_port ? (uint32_t)ja_mask << 8 : ja_mask;
    const uint32_t p = menu_open ? 0 : (joy_of(j) | keys);
    if (p != *joy_sent && link_wr(R_JOYS, p) == ZM_OK) *joy_sent = p;
}

/* состояние ввода потока слоя: input_poll зовётся и из ожидания плагина при фоновой записи диска */
static ps2_hid_t in_kb;
static uint32_t in_joy_sent;
static uint8_t in_joy_prev;
static void input_poll(void) { input_step(&in_kb, &in_joy_sent, &in_joy_prev); }

#include "c64_save.h"

/* --- ядро --- */
static int load_core(void)
{
    menu_open = 0;
    if (!running || exit_req) return 0;
    if (!cfg_prepare()) return 0;
    slot0_size_read();
    core->log("c64: loading core %s", core_name);
    const int r = core->core_load(core_name, &core_version);
    if (r == ZM_NOT_FOUND) { fail("core not found in the BL616 cache nor on the Tang SD (\\CORES)"); return 0; }
    if (r != ZM_OK) { fail("core did not start (Tang is back in TS-Config)"); return 0; }
    if ((core_version >> 24) != C64_PERSONALITY) {
        fail("loaded core is not Commodore 64 (VERSION personality)");
        core->core_back(10000);
        return 0;
    }
    cfg_apply_picture();
    link_wr(R_JOYS, 0);
    link_wr(R_CTRL, c64_ctrl(1));                    /* машина работает */
    memset(keys_down, 0, sizeof keys_down);
    core->mutex_lock(lock);
    ps2_head = ps2_tail = 0;
    ps2_lost = 0;
    alive_ms = core->millis();
    core->mutex_unlock(lock);
    core->mutex_lock(link_lock);
    session_id = session_id + 1 == 0 ? 1 : session_id + 1;
    session_live = 1;
    core->mutex_unlock(link_lock);
    state = 2;
    core->log("c64: core runs, VERSION %08X, %s, SID %s", (unsigned)core_version, video_ntsc ? "NTSC" : "PAL",
              sid_8580 ? "8580" : "6581");
    return 1;
}

static void leave_core(void)
{
    menu_open = 0;
    menu_img = 0;
    drive_leave();                                   /* карта Tang: записи дисковода — на неё */
    drive_name[0] = 0;                               /* ядро выгружается — дисковод его пуст при новом запуске */
    rom_discard();
    cfg_save();
    end_session();
    if (core->core_back(10000) != ZM_OK) { fail("could not return the Tang to TS-Config (slot 0)"); return; }
    state = 3;
}

static void worker(void *arg)
{
    (void)arg;
    while (running) {
        if (state != 1) { core->signal_wait(wake, 50); continue; }
        if (!load_core()) continue;
        ps2_hid_init(&in_kb);
        in_joy_sent = 0;
        in_joy_prev = 0;
        while (running && state == 2) {
            input_poll();
            drive_tick();                            /* записи дисковода — на карту, когда игра дописала */
            core->mutex_lock(lock);
            const uint32_t now = core->millis();
            const int32_t quiet = (int32_t)(now - alive_ms);
            core->mutex_unlock(lock);
            if (exit_req || quiet > (int32_t)SILENCE_MS) {
                core->log(exit_req ? "c64: exit - back to slot 0" : "c64: the plugin is silent (Evo reset?) - back to slot 0");
                leave_core();
                break;
            }
            core->signal_wait(wake, 5);
        }
    }
    end_session();
    worker_done = 1;
}

static int command(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    uint8_t ok = 0;
    core->mutex_lock(lock);
    alive_ms = core->millis();                       /* любая команда — плагин жив */
    core->mutex_unlock(lock);
    if (cmd == 0x6E || cmd == 0x6F) return evo_command(cmd, p, n);
    if (cmd >= 0x77 && cmd <= 0x79) return rom_receive(cmd, p, n);
    if (cmd == 0x7a && n > 5) return rom_receive(cmd, p, n);   /* 0.12: порция DMA; короткая 0x7A — вопрос ниже */
    if (cmd == 0x7a) {
        /* «возьми образ у экрана ядер»: файла с панели WC C64.ELF пока не берёт — возможностей ноль, не взят */
        const uint8_t caps[] = {1, 0, 0};
        return core->reply(0xfa, caps, n == 1 ? 3 : 2);
    }
    if (cmd == 0x70) {
        const int idle = state == 0 || state == 3 || state == 255;
        if (idle && n <= 16 && (n == 0 || p[n - 1] == 0)) {
            if (n > 1) memcpy(core_name, p, n);
            error_text[0] = 0;
            exit_req = 0;
            ok = 1;
            state = 1;
        }
        core->reply(0xF0, &ok, 1);
        if (ok) core->signal_give(wake);
    } else if (cmd == 0x71) {
        /* [Kempston #1F, кнопки мыши, X, Y, байты PS/2…] — мышь C64 0.1 не нужна */
        if (n >= 4) {
            core->mutex_lock(lock);
            joy = p[0];
            for (unsigned i = 4; i < n; i++) {
                if ((uint8_t)(ps2_head + 1) == ps2_tail) { ps2_head = ps2_tail; ps2_lost = 1; break; }
                ps2_ring[ps2_head++] = p[i];
            }
            core->mutex_unlock(lock);
            ok = 1;
        }
        evo_reply_input(ok);
        if (ok) core->signal_give(wake);
    } else if (cmd == 0x72) {
        uint8_t st[5 + sizeof error_text + 1];
        st[0] = (uint8_t)state;
        wr32(st + 1, core_version);
        const size_t len = strlen(error_text);
        memcpy(st + 5, error_text, len + 1);
        core->reply(0xF2, st, (uint16_t)(5 + len + 1));
    } else if (cmd == 0x73) {
        exit_req = 1;
        if (state == 0 || state == 3 || state == 255) state = 3;
        ok = 1;
        core->reply(0xF3, &ok, 1);
        core->signal_give(wake);
    } else {
        return ZM_ERROR;
    }
    return ZM_OK;
}

static int start(const zm_core_t *c)
{
    core = c;
    if (c->abi_major != 1 || c->abi_minor < 9 ||
        c->size < offsetof(zm_core_t, sd_write) + sizeof c->sd_write || !c->core_load || !c->sd_read)
        return ZM_ERROR;
    lock = c->mutex_create();
    link_lock = c->mutex_create();
    wake = c->signal_create();
    if (!lock || !link_lock || !wake) return ZM_NO_MEMORY;
    if (c64_sid_open(c, 6581, 1, C64_HZ_PAL) != ZM_OK) return ZM_NO_MEMORY;
    state = 0;
    exit_req = 0;
    error_text[0] = 0;
    session_live = 0;
    running = 1;
    worker_done = 0;
    int r = c->task_start(worker, NULL, 8192, 3, 1);
    if (r != ZM_OK) { worker_done = 1; running = 0; return r; }
    audio_done = 0;
    r = c->task_start(audio_task, NULL, 6144, 4, 0);
    if (r != ZM_OK) { audio_done = 1; running = 0; return r; }
    c->log("c64: C64.ELF " APP_VERSION " ready");
    return ZM_OK;
}

static void stop(void)
{
    running = 0;
    if (wake) core->signal_give(wake);
    for (unsigned i = 0; i < 2000 && !(worker_done && audio_done); i++) core->delay(10);
    if (worker_done && audio_done) { c64_sid_close(); rom_discard(); menu_items_free(); }
}

#ifndef C64_APP_HOST_TEST
int main(int argc, char **argv)
{
    static const zm_app_t app = {sizeof(zm_app_t), ZM_APP_ABI_MAJOR, ZM_APP_ABI_MINOR, "c64", APP_VERSION,
                                 0x6E, 0x7e, start, stop, command, NULL, NULL, NULL};
    if (argc != 3) return 0;
    *(const zm_app_t **)argv[2] = &app;
    return ZM_APP_ABI_MAJOR;
}
#endif
