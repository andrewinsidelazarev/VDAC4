/* SPDX-License-Identifier: Apache-2.0
 * NES.ELF: VDAC4 core loader, cartridge transfer, Evo keyboard and ESP audio.
 * START/INPUT/STATUS/EXIT use the existing WC VDAC4 Cores command ABI.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "rom_image.h"
#include "ps2_hid.h"
#include "zm_app.h"

#define APP_VERSION "0.12"

/* регистры LINK ядра Next (next_link.sv) */
#define R_STATUS     0x08u
#define R_UART_FREE  0x0Cu
#define R_KEY        0x10u
#define R_MOUSE      0x14u
#define R_JOY        0x18u
#define R_KEYS_CLEAR 0x1Cu
#define R_AUDIO_WP   0x20u
#define R_AUDIO_DIV  0x24u
#define R_CLK_KHZ    0x28u
#define R_UART_WP    0x30u
#define R_UART_RP    0x34u
#define R_UART_TX    0x38u
#define R_UART_DIV   0x40u
#define W_UART       0x1000u
#define W_AUDIO      (core_version >= 0x04010007u ? 0x6000u : 0x2000u)   /* кольцо звука: 0.7+ — 0x6000 */
#define AUDIO_CELLS  2048u
#define UART_CELLS   1024u
#define UART_TX_FIFO 64u          /* очередь UART_TX ядра, байтов (UART_FREE[6:0] — свободно) */
#define UART_TX_BUSY 0x80u        /* UART_FREE[7] (ядро 0.3+): передатчик ещё шлёт байт */
#define UART_BAUD0   115200u      /* скорость ESP-AT после START (как у модуля после сброса) */

#define SILENCE_MS   1500u        /* плагин молчит дольше — Evo сбросилась: назад в слот 0 */
#define AUDIO_LAG_MS 30u          /* кольцо звука не читали дольше (оборот — 42,7 мс): догнать */
#define AUDIO_CHUNK  512u         /* отсчётов за порцию не больше (10,7 мс звука; по 16 за обмен LINK) */
#define AUDIO_SLEEP_MS 4u         /* сон между порциями: 192 отсчёта, оборот кольца — 42,7 мс */

static const zm_core_t *core;
static volatile int state, running, exit_req;
static volatile int worker_done = 1, audio_done = 1;
static char core_name[16] = "NES";
static char error_text[64];
static uint32_t core_version, clk_khz = 21600;
static void *lock, *wake, *link_lock;

/* Сеанс ядра Next: пока session_live, задачи сети и звука трогают LINK ядра — под link_lock и с
   проверкой. Выход снимает сеанс под тем же замком до core_back: после возврата в слот 0 по этим
   адресам уже регистры TS-Config. session_id — номер сеанса (задача сети начинает свой). */
static volatile int session_live;
static volatile uint32_t session_id;

/* очередь от плагина (под lock) */
static uint8_t ps2_ring[256];
static uint8_t ps2_head, ps2_tail, ps2_lost;
/* Только задача ввода: готовые события остаются до успешной записи LINK.
   64 байта дают не более 128 событий плюс CLEAR при переполнении. */
static uint16_t key_pending[129];
static unsigned key_pending_n, key_pending_at;
static uint8_t joy, mouse_btn, mouse_base, last_x, last_y;
static int32_t mouse_dx, mouse_dy;
static uint32_t input_ms;
/* game_menu.h: образ с карты Evo из меню — 0x77…0x79 принимаются и во время игры */
static volatile int evo_rom_wait;
/* START без картриджа (0.7: NES из меню ядер плагина) — ядро стартует сразу с меню F1, игра — из него */
static int menu_start;
/* game_menu.h: идёт загрузка из меню F1 — ошибка остаётся в меню, сеанс ядра живёт */
static volatile int menu_loading;

static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static uint32_t gray_dec(uint32_t g)
{
    for (uint32_t s = 1; s < 32; s <<= 1)
        g ^= g >> s;
    return g;
}

static int link_rd(uint32_t a, uint32_t *v) { return core->link_read(a, v, 1); }
static int link_wr(uint32_t a, uint32_t v) { return core->link_write(a, &v, 1); }

/* LINK из задач сети и звука: только пока сеанс жив */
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



static int32_t clamp127(int32_t v) { return v > 127 ? 127 : v < -127 ? -127 : v; }

static void fail(const char *text)
{
    strncpy(error_text, text, sizeof error_text - 1);
    error_text[sizeof error_text - 1] = 0;
    core->log("nes: %s", text);
    if (!menu_loading)
        state = 255;
}

static int menu_key(uint16_t ev);   /* game_menu.h: меню F1 съедает клавиши */

/* ---- ввод (задача ядра) ---- */
static void input_step(ps2_hid_t *kb, uint8_t *joy_sent, uint8_t *btn_sent)
{
    uint8_t bytes[64];
    unsigned n = 0;
    core->mutex_lock(lock);
    const int lost = ps2_lost;
    ps2_lost = 0;
    while ((lost || key_pending_at == key_pending_n) && ps2_tail != ps2_head && n < sizeof bytes)
        bytes[n++] = ps2_ring[ps2_tail++];
    /* мышь: не больше ±127 за запись, остаток — следующей */
    const int32_t dx = clamp127(mouse_dx), dy = clamp127(mouse_dy);
    mouse_dx -= dx;
    mouse_dy -= dy;
    const uint8_t j = joy, b = mouse_btn;
    core->mutex_unlock(lock);
    if (lost || key_pending_at == key_pending_n) {
        key_pending_at = key_pending_n = 0;
        if (lost) {
            ps2_hid_init(kb);
            key_pending[key_pending_n++] = PS2_HID_CLEAR;
        }
        for (unsigned i = 0; i < n; i++) {
            uint16_t ev[2];
            const int m = ps2_hid_byte(kb, bytes[i], ev);
            for (int k = 0; k < m; k++)
                key_pending[key_pending_n++] = ev[k];
        }
    }
    while (key_pending_at < key_pending_n) {
        const uint16_t ev = key_pending[key_pending_at];
        const int clear = ev == PS2_HID_CLEAR;
        if (!clear && menu_key(ev)) { key_pending_at++; continue; }
        if (link_wr(clear ? R_KEYS_CLEAR : R_KEY, clear ? 0 : ev) != ZM_OK)
            break;
        key_pending_at++;
        if (clear)
            *btn_sent = *joy_sent = 0;
    }
    if (dx || dy || b != *btn_sent) {
        link_wr(R_MOUSE, (uint32_t)(uint8_t)dx | (uint32_t)(uint8_t)dy << 8 | (uint32_t)(b & 7) << 16);
        *btn_sent = b;
    }
    if (j != *joy_sent) {
        if (link_wr(R_JOY, j) == ZM_OK) *joy_sent = j;
    }
}

/* ---- звук: кольцо отсчётов (LINK 0x2000…) → pcm_write ---- */
#include "audio_level.h"
static nes_audio_t nes_audio;     /* отсчёт без знака → без постоянной составляющей (0.8) */

typedef struct {
    uint32_t rp, last_ms;
    uint32_t lags;                /* сколько раз догоняли (кольцо давно не читали или почти полно) */
} audio_pos_t;

/* Порция: указатель кольца — одним чтением, затем все новые отсчёты (не больше AUDIO_CHUNK) по 16
   за обмен LINK → pcm_write. Вернёт, сколько отсчётов взято (0 — нечего). Обмен LINK — опрос SPI в
   цикле: читать указатель перед каждыми 16 отсчётами (0.3) значило два обмена на 0,33 мс звука, и с
   прочей работой ядро 0 оставалось без простоя дольше сторожевого таймера (0.3 на плате) */
static uint32_t audio_step(audio_pos_t *a)
{
    static float frames[16 * 2];
    uint32_t v = 0, words[16];
    if (live_read(R_AUDIO_WP, &v, 1) != ZM_OK)
        return 0;
    const uint32_t now = core->millis();
    const uint32_t wp = gray_dec(v & 0x7FF);
    uint32_t have = (wp - a->rp) & (AUDIO_CELLS - 1);
    /* отстали (ESP была занята): кольцо давно не читали — разность указателей уже не говорит,
       сколько оборотов пропущено, — или оно почти полно: догнать */
    if (now - a->last_ms > AUDIO_LAG_MS || have > AUDIO_CELLS - 256) {
        a->rp = (wp - 256) & (AUDIO_CELLS - 1);
        have = 256;
        a->lags++;
    }
    a->last_ms = now;
    if (have > AUDIO_CHUNK)
        have = AUDIO_CHUNK;
    uint32_t taken = 0;
    while (taken < have && running && session_live) {
        uint32_t n = have - taken > 16 ? 16 : have - taken;
        if (n > AUDIO_CELLS - a->rp)
            n = AUDIO_CELLS - a->rp;
        if (live_read(W_AUDIO + 4 * a->rp, words, n) != ZM_OK)
            break;
        nes_audio_convert(&nes_audio, words, n, frames);
        /* pcm_write ждёт места и может принять не всё: дописать остаток */
        uint32_t done = 0;
        while (done < n && running && session_live) {
            const int w = core->pcm_write(frames + 2 * done, n - done);
            if (w <= 0)
                break;
            done += (uint32_t)w;
        }
        a->rp = (a->rp + n) & (AUDIO_CELLS - 1);
        taken += n;
    }
    return taken;
}

/* Сеанс звука — пока работает ядро этого сеанса */
static void audio_session(void)
{
    const uint32_t id = session_id;
    uint32_t div = 0, v = 0;
    zm_pcm_format_t fmt = {0, 2};
    if (live_read(R_AUDIO_DIV, &div, 1) == ZM_OK && div >= 100) {
        fmt.rate = clk_khz * 1000u / div;
        if (core->pcm_open(&fmt) != ZM_OK)
            fmt.rate = 0;
    }
    if (fmt.rate == 0) {
        while (running && session_live && session_id == id)
            core->delay(50);
        return;
    }
    core->log("nes: audio %u Hz", (unsigned)fmt.rate);
    nes_audio_reset(&nes_audio, (float)fmt.rate);
    audio_pos_t a = {0, core->millis(), 0};
    if (live_read(R_AUDIO_WP, &v, 1) == ZM_OK)
        a.rp = gray_dec(v & 0x7FF);
    /* Порция, затем сон AUDIO_SLEEP_MS — всегда. Задача звука — на ядре 0 с приоритетом 4: в 0.2
       она спала только при пустом кольце, в 0.3 — 1 мс после 32 шагов, и оба раза сторожевой
       таймер задач перезапускал ESP (ядро 0 без простоя 5 с) */
    while (running && session_live && session_id == id) {
        audio_step(&a);
        core->delay(AUDIO_SLEEP_MS);
    }
    core->pcm_close();
    if (a.lags)
        core->log("nes: audio caught up %u times", (unsigned)a.lags);
}

static void audio_task(void *arg)
{
    (void)arg;
    while (running) {
        while (running && !session_live)
            core->delay(20);
        if (running)
            audio_session();
    }
    audio_done = 1;
}

static int save_prepare(const uint8_t*, size_t, int);
static int save_restore(void);
static void nes_cfg_finish(void);
static void nes_cfg_schedule(void);
#define NES_BATTERY_SAVE
static void region_cartridge(const uint8_t *p, uint32_t crc);   /* region.h: NTSC или PAL */
#define NES_REGION
static uint32_t game_crc;         /* CRC32 игры в ядре; 0 — игры нет */
#include "rom_source.h"
#include "rom_browser.h"
#include "rom_loader.h"
#include "battery_save.h"
#include "core_settings.h"
#include "region.h"
#include "game_menu.h"
#include "snapshot.h"

/* ---- ядро ---- */

/* Загрузка ядра; 1 — работает */
static int load_core(void)
{
    key_pending_at = key_pending_n = 0;
    menu_open = menu_force = 0;
    if (!menu_start) {
        if (rom_from_sd && (!rom_read_sd() || !save_prepare(rom_data,rom_size,1))) return 0;
        if (!save_prepared || !save_restored) { fail("Battery save has not been restored"); return 0; }
    }
    if (!running || exit_req) return 0;
    if (!menu_start && (!rom_ready || !rom_data)) { fail("Choose a .nes cartridge first"); return 0; }
    if (!nes_cfg_prepare()) return 0;
    slot0_size_read();                              /* SIZE слота 0 — пока он ещё на LINK */
    core->log("nes: loading core %s", core_name);
    const int r = core->core_load(core_name, &core_version);
    if (r == ZM_NOT_FOUND) {
        fail("core not found in the BL616 cache nor on the Tang SD (\\CORES)");
        return 0;
    }
    if (r != ZM_OK) {
        fail("core did not start (Tang is back in TS-Config)");
        return 0;
    }
    if ((core_version >> 24) != 0x04) {
        fail("loaded core is not NES (VERSION personality)");
        core->core_back(10000);
        return 0;
    }
    if (menu_start && core_version < 0x04010007u) {
        fail("start from the menu needs NES core 0.7+ (F1 menu)"); core->core_back(10000); return 0;
    }
    if (!nes_cfg_apply()) {
        fail("Cannot apply core .cfg to NES"); core->core_back(10000); return 0;
    }
    if (menu_start) {
        game_crc = 0;                               /* игры в ядре нет: F5/F6 откажут */
    } else {
        region_file = "";                           /* имя известно только у файла с карты Tang */
        if (rom_from_sd) region_file = strrchr(rom_path, '/') ? strrchr(rom_path, '/') + 1 : rom_path;
        if (!load_cartridge(rom_data, rom_size)) {
            fail("cartridge transfer failed (length, CRC or parser)");
            core->core_back(10000);
            return 0;
        }
        snap_game(rom_data, rom_size, loaded_crc);
        rom_discard(); /* После CRC FPGA копия в PSRAM больше не нужна. */
    }
    uint32_t v = 0;
    if (link_rd(R_CLK_KHZ, &v) == ZM_OK && v > 1000 && v < 200000)
        clk_khz = v;
    link_wr(R_KEYS_CLEAR, 0);
    core->mutex_lock(lock);
    ps2_head = ps2_tail = 0;                        /* ввод — с нуля: очередь, мышь от первого пакета */
    ps2_lost = 0;
    mouse_dx = mouse_dy = 0;
    mouse_base = 1;
    input_ms = core->millis();
    core->mutex_unlock(lock);
    core->mutex_lock(link_lock);
    session_id = session_id + 1 == 0 ? 1 : session_id + 1;
    session_live = 1;
    core->mutex_unlock(link_lock);
    state = 2;
    core->log("nes: core runs, VERSION %08X%s", (unsigned)core_version, menu_start ? ", game from the F1 menu" : "");
    if (menu_start)
        menu_show_forced();                         /* машина на паузе, меню — до выбора .nes */
    return 1;
}

/* Назад в слот 0: сеть и звук сначала отпускают LINK ядра; «вернулись» — по ответу core_back */
static void leave_core(void)
{
    /* 0.5: F12 не сохраняет — battery RAM не снимается и .sav не пишется (сохранения — F5/F6) */
    save_discard();
    menu_open = menu_force = 0;
    menu_items_free();    /* 0.9: список папки меню — до следующего F1 не нужен */
    game_crc = 0;
    rom_from_sd = 0;      /* 0.7: выбор карты Tang — на один сеанс; следующий START без образа — снова меню */
    end_session();
    state=5;
    if (!save_returned) nes_cfg_capture();
    const int captured=save_capture();
    if (!save_returned) {
        if (core->core_back(10000)!=ZM_OK) {
            fail("could not return the Tang to TS-Config (slot 0)"); return;
        }
        save_returned=1;
    }
    if (!captured) { fail("Battery read failed; previous save kept intact"); return; }
    if (!save_size) nes_cfg_finish();
    else if(save_is_sd) save_write_sd();
    else state=6; // WC получает снимок и подтверждает запись перед APP_STOP.
}

/* Сеансы: START → ядро → ввод → выход (F12 или тишина плагина) → снова ждать START */
static void worker(void *arg)
{
    (void)arg;
    ps2_hid_t kb;
    uint8_t joy_sent = 0, btn_sent = 0;
    while (running) {
        if (state == 5 && nes_cfg_pending) { nes_cfg_finish(); continue; }
        if (state == 5 && save_returned && save_captured) { save_write_sd(); continue; }
        if (state == 4 && browser_phase == 1) { browser_read(); continue; }
        if (state != 1) {
            core->signal_wait(wake, 50);
            continue;
        }
        if (!load_core())
            continue;
        ps2_hid_init(&kb);
        joy_sent = btn_sent = 0;                    /* после KEYS_CLEAR в ядре */
        while (running && state == 2) {
            input_step(&kb, &joy_sent, &btn_sent);
            core->mutex_lock(lock);
            const uint32_t quiet = core->millis() - input_ms;
            core->mutex_unlock(lock);
            if (exit_req || quiet > SILENCE_MS) {
                core->log(exit_req ? "nes: exit — back to slot 0" : "nes: the plugin is silent (Evo reset?) — back to slot 0");
                leave_core();
                break;
            }
            core->signal_wait(wake, 5);
        }
    }
    end_session();                                  /* выгрузка: ядро вернёт прошивка ESP */
    worker_done = 1;
}

/* 0.10: прошивка умеет «файл следующему приложению» (ABI 1.14) */
static int handoff_ok(void)
{
    return core->size >= offsetof(zm_core_t, handoff_take) + sizeof core->handoff_take && core->handoff_take;
}

/* Картридж, оставленный экраном ядер: блок становится памятью слоя (rom_discard освободит его).
   Дальше — как после #79: проверка образа и сохранения. 1 — взят. */
static int rom_take_handoff(void)
{
    const int idle = state == 0 || state == 3 || state == 255;
    if (!idle || !handoff_ok())
        return 0;
    uint32_t size = 0;
    uint8_t *data = (uint8_t *)core->handoff_take(&size);
    if (!data)
        return 0;
    rom_discard();
    rom_data = data;
    rom_size = rom_received = size;
    rom_from_sd = 0;
    error_text[0] = 0;
    state = 0;
    const char *error = size >= 16 && size <= NES_ROM_MAX ? rom_check(rom_data, rom_size) : "Invalid cartridge file size";
    if (error) {
        fail(error);
        rom_discard();
        return 0;
    }
    if (!save_prepare(rom_data, rom_size, 0)) {
        rom_discard();
        return 0;
    }
    rom_ready = 1;
    core->log("nes: cartridge %u bytes from the cores screen", (unsigned)size);
    return 1;
}

static int command(uint8_t cmd, const uint8_t *p, uint16_t n)
{
    uint8_t ok = 0;
    if (cmd == 0x6E || cmd == 0x6F) return evo_command(cmd, p, n);
    if (cmd == 0x7e && nes_cfg_pending) return nes_cfg_retry(p,n);
    if (cmd >= 0x7b && cmd <= 0x7e) return save_command(cmd,p,n);
    if (cmd >= 0x74 && cmd <= 0x76) return browser_command(cmd, p, n);
    if (cmd >= 0x77 && cmd <= 0x79) {
        const int r = rom_receive(cmd, p, n);
        if (cmd == 0x77 && rom_data && !rom_received && !rom_ready) rom_from_sd = 0;
        return r;
    }
    if (cmd == 0x7a && n > 5) return rom_receive(cmd, p, n);   /* 0.11: порция DMA; короткая 0x7A — вопрос ниже */
    if (cmd == 0x7a) {
        /* 0.10: [1] — взять образ, который оставил экран ядер (COREMENU рисует полосу хода; прошивка
           0.1.123+, ABI 1.14). Ответ [1][возможности][1 — взят / 0]; бит 8 — «умею брать». */
        const uint8_t took = n == 1 && p[0] == 1 ? (uint8_t)rom_take_handoff() : 0;
        const uint8_t caps[] = {1, (uint8_t)(5 | (sd_available() ? 2 : 0) | (handoff_ok() ? 8 : 0)), took};
        return core->reply(0xfa, caps, n == 1 ? 3 : 2);
    }
    if (cmd == 0x70) {
        /* новый сеанс — и после выхода или ошибки прежнего (приложение остаётся загруженным,
           например после сброса Evo) */
        const int idle = state == 0 || state == 3 || state == 255;
        if (idle && n <= 16 && (n == 0 || p[n - 1] == 0)) {
            if (n > 1)
                memcpy(core_name, p, n);
            /* 0.7: картриджа нет (NES из меню ядер плагина) — ядро с меню F1, игра — из него */
            menu_start = !(rom_ready || rom_from_sd);
            if (menu_start) {
                rom_discard();
                save_discard();
            }
            error_text[0] = 0;
            exit_req = 0;
            ok = 1;
            state = 1;
        }
        core->reply(0xF0, &ok, 1);
        if (ok)
            core->signal_give(wake);
    } else if (cmd == 0x71) {
        /* [джойстик Kempston (#1F целиком: 0…3 направления, 4 огонь — B Sega, 5 C, 6 A, 7 START),
           кнопки мыши (#FADF: 0 левая, 1 правая, 2 средняя,
           нажатая — 0), X (#FBDF), Y (#FFDF) — счётчики по модулю 256, байты PS/2…]: приращение
           мыши — здесь, по разности с прошлым пакетом (потерянный пакет движения не теряет);
           первый пакет сеанса и пакет после паузы только задают отсчёт */
        if (n >= 4) {
            core->mutex_lock(lock);
            const uint32_t now = core->millis();
            const int fresh = mouse_base || now - input_ms > 500;
            mouse_base = 0;
            input_ms = now;
            joy = p[0];
            mouse_btn = (uint8_t)(~p[1] & 7);
            if (!fresh) {
                mouse_dx += (int8_t)(uint8_t)(p[2] - last_x);
                mouse_dy += (int8_t)(uint8_t)(p[3] - last_y);
            }
            last_x = p[2];
            last_y = p[3];
            for (unsigned i = 4; i < n; i++) {
                if ((uint8_t)(ps2_head + 1) == ps2_tail) {
                    /* переполнение: очередь выбросить целиком — задача ядра отпустит клавиши и
                       начнёт разбор заново (иначе старый код нажатия без отпускания) */
                    ps2_head = ps2_tail;
                    ps2_lost = 1;
                    break;
                }
                ps2_ring[ps2_head++] = p[i];
            }
            core->mutex_unlock(lock);
            ok = 1;
        }
        evo_reply_input(ok);              /* game_menu.h: и запрос карты Evo, если ждёт */
        if (ok)
            core->signal_give(wake);
    } else if (cmd == 0x72) {
        uint8_t st[5 + sizeof error_text + 1];
        st[0] = (uint8_t)state;
        wr32(st + 1, core_version);
        const size_t len = strlen(error_text);
        memcpy(st + 5, error_text, len + 1);
        core->reply(0xF2, st, (uint16_t)(5 + len + 1));
    } else if (cmd == 0x73) {
        exit_req = 1;
        // Повтор EXIT после сбоя сохранения не должен скрыть ошибку и разрешить
        // APP_STOP до явного решения пользователя.
        if (state == 0 || state == 3 ||
            (state == 255 && !(save_size && (save_captured || save_returned)))) state = 3;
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
        c->size < offsetof(zm_core_t, sd_write) + sizeof c->sd_write ||
        !c->core_load || !c->sd_read || !c->sd_write)
        return ZM_ERROR;                               /* общий файловый транспорт */
    lock = c->mutex_create();
    link_lock = c->mutex_create();
    wake = c->signal_create();
    if (!lock || !link_lock || !wake)
        return ZM_NO_MEMORY;
    rom_data = NULL; rom_size = rom_received = 0; rom_ready = 0; rom_from_sd = 0;
    save_data=NULL; save_discard();
    browser_phase = 0; browser_count = browser_page = 0; browser_path[0] = '/'; browser_path[1] = 0;
    state = 0;
    exit_req = 0;
    error_text[0] = 0;
    session_live = 0;
    running = 1;
    worker_done = 0;
    /* 0.11: приоритет 1 — как у задачи прошивки, которая на этом же ядре ESP (1) отвечает плагину. Был 3: любой
       долгий счёт здесь оставлял плагин без ответа. При равных приоритетах задачи делят время по 1 мс. */
    int r = c->task_start(worker, NULL, 8192, 1, 1);
    if (r != ZM_OK) {
        worker_done = 1;
        running = 0;
        return r;
    }
    audio_done = 0;
    r = c->task_start(audio_task, NULL, 4096, 4, 0);
    if (r != ZM_OK) {
        audio_done = 1;
        running = 0;
        return r;
    }
    c->log("nes: NES.ELF " APP_VERSION " ready");
    return ZM_OK;
}

static void stop(void)
{
    running = 0;
    if (wake)
        core->signal_give(wake);
    /* дать задачам кончиться самим (сеть — соединение до 5 с, DNS), прежде чем ядро ESP их снимет;
       загрузка ядра идёт в задаче прошивки и выгрузку не держит */
    for (unsigned i = 0; i < 2000 && !(worker_done && audio_done); i++)
        core->delay(10);
    if (worker_done) { rom_discard(); save_discard(); menu_items_free(); }
}

#ifndef NES_APP_HOST_TEST
int main(int argc, char **argv)
{
    static const zm_app_t app = {sizeof(zm_app_t), ZM_APP_ABI_MAJOR, ZM_APP_ABI_MINOR, "nes", APP_VERSION,
                                 0x6E, 0x7e, start, stop, command, NULL, NULL, NULL};
    if (argc != 3)
        return 0;
    *(const zm_app_t **)argv[2] = &app;
    return ZM_APP_ABI_MAJOR;
}
#endif
