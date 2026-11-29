/* SPDX-License-Identifier: Apache-2.0
 * VIDEO.ELF: команды плагина FTVIEW4, загрузка ядра видео и сеанс.
 *
 * Запуск (как у слоёв ядер VDAC4 Cores): плагин шлёт 2D CORE_APP "VIDEO" — прошивка ESP берёт
 * CORES/VIDEO.ELF с microSD Tang и запускает это приложение; затем 70 START — рабочая задача
 * грузит ядро (core_load "VIDEO": с ESP 0.1.101 и BL616 35 — из слота 3 flash Tang за доли
 * секунды; слот пуст — CORES/VIDEO.BIN через кэш BL616) и ждёт плагин.
 * Плагин шлёт STATUS не реже раза в SILENCE_MS (тело — что рисовать), EXIT — назад в слот 0.
 * Сброс Evo (F12) или плагин пропал без EXIT: M_SEL гаснет — сеанс кончается сразу (core_gone, 0.14).
 *
 * Команды (ответ — команда | 0x80):
 *   70 START [имя ядра,0]           → F0 [1 — грузим / 0 — нельзя сейчас]
 *   72 STATUS [тело панели]         → F2 [состояние][VERSION LE32][слотов LE32][отменено LE16]
 *                                       [звук: 0 нет, 1 ждёт, 2 играет, 3 нет декодера][ошибка,0]
 *        тело: [1][флаги VS_*][кадр начала LE32][кадров LE32][мкс на кадр LE32]
 *              [байтов звука до начала потока LE32][имя,0]
 *        VS_VOL_UP/VS_VOL_DOWN (0.13) — клавиши громкости: шаг и автоповтор здесь (volume_keys).
 *        Новый поток (ролик, перемотка): REG_CPURESET 1 (новая эпоха звука), HDR (новый ролик),
 *        STATUS с новыми кадром начала и байтами звука, REG_CPURESET 0, подача.
 *   73 EXIT                         → F3 [1]: ядро — назад в слот 0, затем состояние 3
 *   76 HDR [смещение LE32][последний][байты]  → F6 [1]: заголовок AVI (hdrl) для звука
 *   77 LIST [показ][всего LE16][первая LE16][выбор LE16][текущий LE16][сообщение,0][строки,0…]
 *                                   → F7 [1]: окно списка роликов (показ 0 — убрать)
 *   78 MSG [вид: 0 убрать, 1 сведения, 2 ошибка][заголовок,0][строка,0][строка,0] → F8 [1]
 *   7A FEED, 7B STOP — ролик с SD2 WC в ядро без Evo (0.10, feed.c). Ответ STATUS с 0.10:
 *        [состояние][VERSION][слотов][отменено][звук][подача: 0 нет, 1 идёт, 2 всё, 3 ошибка][ошибка,0]
 * Состояния: 0 — ждёт START, 1 — грузит ядро, 2 — ядро работает, 3 — вернулись в слот 0,
 *            255 — ошибка (текст в STATUS).
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "video.h"

#define SILENCE_MS 2000u          /* плагин молчит дольше — Evo сброшена или плагин упал: назад */
#define SILENCE_LONG_MS 60000u    /* … а с окном на экране: таблица перемотки, чтение каталога */
#define WATCH_MS 100u             /* так часто — ядро ещё наше и M_SEL ещё 1? (core_gone) */

video_app_t V;
static volatile int state, exit_req, worker_done = 1;
volatile int audio_done = 1, hud_done = 1;
static char core_name[16] = "VIDEO";
static char error_text[64];
static void* wake;
static volatile uint32_t status_ms;
/* Для журнала при выходе по тишине (12.11.2026: «the plugin is silent» на 7-й секунде ролика с SD2,
   причины журнал не показал): последняя команда плагина, паузы между STATUS за сеанс. */
static volatile uint32_t last_cmd_ms;
static volatile uint8_t last_cmd;
static uint32_t gap_max, gap_n;

static void wr32(uint8_t* p, uint32_t v)
{
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t rd32(const uint8_t* p)
{
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }

/* --- LINK под замком сеанса --------------------------------------------------------------------- */
int vlink_read(uint32_t a, uint32_t* words, uint32_t n)
{
  V.core->mutex_lock(V.link_lock);
  const int r = V.session_live ? V.core->link_read(a, words, n) : ZM_ERROR;
  V.core->mutex_unlock(V.link_lock);
  return r;
}
int vlink_write(uint32_t a, const uint32_t* words, uint32_t n)
{
  V.core->mutex_lock(V.link_lock);
  const int r = V.session_live ? V.core->link_write(a, words, n) : ZM_ERROR;
  V.core->mutex_unlock(V.link_lock);
  return r;
}
int vlink_wr(uint32_t a, uint32_t v) { return vlink_write(a, &v, 1); }

static void fail(const char* text)
{
  strncpy(error_text, text, sizeof error_text - 1);
  error_text[sizeof error_text - 1] = 0;
  V.core->log("video: %s", text);
  state = 255;
}

/* копия строки с нулём на конце из данных команды; вернёт, сколько байтов занято (с нулём) */
static uint16_t take_str(char* out, size_t cap, const uint8_t* p, uint16_t n)
{
  uint16_t i = 0;
  while (i < n && p[i]) i++;
  const size_t len = i < cap - 1 ? i : cap - 1;
  memcpy(out, p, len);
  out[len] = 0;
  return (uint16_t)(i < n ? i + 1 : i);
}

/* --- ядро --------------------------------------------------------------------------------------- */
static int load_core(void)
{
  const zm_core_t* core = V.core;
  core->log("video: loading core %s", core_name);
  const int r = core->core_load(core_name, &V.core_version);
  if (r == ZM_NOT_FOUND) { fail("core not found: Tang flash slot 3 empty, not on the Tang SD (CORES)"); return 0; }
  if (r != ZM_OK) { fail("core did not start (Tang is back in TS-Config)"); return 0; }
  if ((V.core_version >> 24) != VIDEO_PERSONALITY) {
    fail("loaded core is not the video core (VERSION personality)");
    core->core_back(10000);
    return 0;
  }
  /* приём звука ядром — до «работает»: плагин пускает поток сразу, а задача звука просыпается
     позже; пока приём выключен, ядро звуковые чанки пропускает (audio.c, set_ctl) */
  uint32_t wp = 0;
  if (core->link_read(R_AU_WP, &wp, 1) == ZM_OK) core->link_write(R_AU_CTL, (const uint32_t[]){1u | (wp >> 24) << 8}, 1);
  core->mutex_lock(V.link_lock);
  V.session_id = V.session_id + 1 == 0 ? 1 : V.session_id + 1;
  V.session_live = 1;
  core->mutex_unlock(V.link_lock);
  status_ms = core->millis();
  gap_max = gap_n = 0;
  state = 2;
  core->log("video: core runs, VERSION %08X", (unsigned)V.core_version);
  return 1;
}

static void end_session(void)
{
  V.core->mutex_lock(V.link_lock);
  V.session_live = 0;
  V.core->mutex_unlock(V.link_lock);
}

/* Сеанс ещё жив? (0.14, пользователь 28.11.2026: «если оверлей активный и нажать F12 сброс, то
   оверлей так и останется висеть».) Плагин ставит M_SEL = 1, как только ядро заработало, и держит его
   до EXIT; сброс Evo гасит M_SEL (бит 12 STATUS ядра), а ядро с M_SEL = 0 через 0,5 с без обмена уходит
   в слот 0 само (правило возврата ядра видео). Тишину плагина ждать нельзя: с окном на экране — 60 с
   (SILENCE_LONG_MS), и всё это время панель и окно писали бы свои регистры оверлея уже ядру TS-Config,
   а возврат в слот 0 там ничего не перезагружает (Tang уже в нём) — оверлей висел бы до выключения.
   Вернёт 0 — всё в порядке, 1 — M_SEL погас (два чтения подряд: не сбой одного чтения), 2 — на Tang уже
   не ядро видео. M_SEL ждётся только после того, как его видели 1: до него плагин ещё ждёт «работает». */
static uint8_t msel_seen, msel_low;

static int core_gone(void)
{
  uint32_t w[2];
  if (vlink_read(R_VERSION, w, 2) != ZM_OK) return 0;   /* LINK занят или сбой — в следующий раз */
  if ((w[0] >> 24) != VIDEO_PERSONALITY) return 2;
  if (w[1] & ST_MSEL) { msel_seen = 1; msel_low = 0; return 0; }
  return msel_seen && ++msel_low >= 2 ? 1 : 0;
}

/* Оверлеи 0 (окно) и 1 (панель) — выключить, если Tang уже в TS-Config: туда панель и окно могли успеть
   записать свои регистры, пока ядро видео уходило само, а перезагрузки слота 0 не будет. Если же ядро
   видео ещё на месте, его оверлеи пропадут вместе с ним при возврате в слот 0 — трогать нечего. */
static void overlays_off_in_slot0(void)
{
  const zm_core_t* core = V.core;
  uint32_t version = 0;
  core->mutex_lock(V.link_lock);
  if (core->link_read(R_VERSION, &version, 1) == ZM_OK && (version >> 24) == TS_PERSONALITY) {
    const uint32_t off = 0;
    core->link_write(R_OVL(0), &off, 1);
    core->link_write(R_OVL(1), &off, 1);
    core->log("video: overlays 0 and 1 off in TS-Config (the video core had left by itself)");
  }
  core->mutex_unlock(V.link_lock);
}

static void leave_core(void)
{
  feed_halt();                      /* подача с SD2 — до возврата: мост TS-Config другой */
  end_session();                    /* звук и панель отпускают LINK до возврата в слот 0 */
  overlays_off_in_slot0();          /* после end_session: панель и окно больше не пишут */
  if (V.core->core_back(10000) != ZM_OK) { fail("could not return the Tang to TS-Config (slot 0)"); return; }
  state = 3;
}

/* START → ядро → сеанс (STATUS плагина) → EXIT или тишина → ждать START снова */
static void worker(void* arg)
{
  (void)arg;
  const zm_core_t* core = V.core;
  while (V.running) {
    if (state != 1) { core->signal_wait(wake, 50); continue; }
    if (!load_core()) continue;
    msel_seen = msel_low = 0;
    uint32_t watch_ms = core->millis();
    while (V.running && state == 2) {
      const uint32_t quiet = core->millis() - status_ms;
      /* долгие дела плагина (таблица перемотки по idx1, чтение каталога) идут без STATUS — при
         окне сообщения или списка */
      const uint32_t limit = (V.msg.shown || V.list.shown) ? SILENCE_LONG_MS : SILENCE_MS;
      int gone = 0;
      if (core->millis() - watch_ms >= WATCH_MS) {
        watch_ms = core->millis();
        gone = core_gone();
      }
      if (exit_req || quiet > limit || gone) {
        const uint32_t now = core->millis();
        if (exit_req) core->log("video: exit — back to slot 0");
        else if (gone == 1) core->log("video: M_SEL is 0 — the Evo was reset or the plugin left without EXIT; back to slot 0");
        else if (gone == 2) core->log("video: the Tang is no longer in the video core (it left by itself); session ends");
        else
          core->log("video: the plugin is silent %u ms — back to slot 0 (last command %02X %u ms ago, feed %u)",
                    (unsigned)quiet, (unsigned)last_cmd, (unsigned)(now - last_cmd_ms), (unsigned)feed_state);
        if (gap_n || !exit_req)
          core->log("video: STATUS gaps over 0.5 s: %u, longest %u ms", (unsigned)gap_n, (unsigned)gap_max);
        leave_core();
        break;
      }
      core->signal_wait(wake, 20);
    }
  }
  end_session();                    /* выгрузка: ядро вернёт прошивка ESP */
  worker_done = 1;
}

/* --- громкость ----------------------------------------------------------------------------------- */
/* Клавиши вверх/вниз во время ролика (пользователь, 22.11.2026). FTVIEW4 опрашивает их раз в тик WC и
   ставит в STATUS VS_VOL_UP/VS_VOL_DOWN, если клавишу держали с прошлого STATUS (банк ядра плагина
   полон — шаг и автоповтор здесь). Шаг — 16 из 255, как у MP3-плеера (MP3_VOLUME_STEP, клавиши те же);
   держат — первый шаг сразу, следующий через VOL_DELAY_MS, дальше раз в VOL_REPEAT_MS. Громкость —
   общая для ЦАП ESP (core->set_volume): её же ставит плеер, и после выхода из ролика она остаётся.
   Показ — в панели (hud.cpp, core->volume). Обе клавиши сразу — ничего. */
#define VOL_STEP 16
#define VOL_DELAY_MS 400u
#define VOL_REPEAT_MS 150u
static uint8_t vol_held;          /* какую держат: VS_VOL_UP, VS_VOL_DOWN или 0 */
static uint32_t vol_next_ms;      /* когда следующий шаг удерживаемой */

static void volume_keys(uint8_t flags, uint32_t now)
{
  const zm_core_t* core = V.core;
  const uint8_t key = flags & (VS_VOL_UP | VS_VOL_DOWN);
  if (key != VS_VOL_UP && key != VS_VOL_DOWN) { vol_held = 0; return; }
  if (!core->set_volume || !core->volume) return;
  if (key == vol_held && (int32_t)(now - vol_next_ms) < 0) return;
  vol_next_ms = now + (key == vol_held ? VOL_REPEAT_MS : VOL_DELAY_MS);
  vol_held = key;
  const int v = core->volume();
  core->set_volume((uint8_t)(key == VS_VOL_UP ? (v > 255 - VOL_STEP ? 255 : v + VOL_STEP)
                                              : (v < VOL_STEP ? 0 : v - VOL_STEP)));
}

/* --- команды ------------------------------------------------------------------------------------ */
static int cmd_status(const uint8_t* p, uint16_t n)
{
  const zm_core_t* core = V.core;
  const uint32_t now = core->millis(), gap = now - status_ms;
  if (state == 2) {
    if (gap > gap_max) gap_max = gap;
    if (gap > 500) gap_n++;
  }
  status_ms = now;
  if (n >= 18 && p[0] == 1) {
    core->mutex_lock(V.lock);
    V.status.flags = p[1];
    V.status.base_frame = rd32(p + 2);
    V.status.total_frames = rd32(p + 6);
    V.status.us_frame = rd32(p + 10);
    V.status.audio_base = rd32(p + 14);
    take_str(V.status.name, sizeof V.status.name, p + 18, (uint16_t)(n - 18));
    V.ui_serial++;
    core->mutex_unlock(V.lock);
    volume_keys(p[1], now);
  }
  uint32_t slots = 0, aborts = 0;
  if (state == 2) {
    vlink_read(R_SLOTS, &slots, 1);
    vlink_read(R_ABORTS, &aborts, 1);
  }
  uint8_t st[16 + sizeof error_text];
  st[0] = (uint8_t)state;
  wr32(st + 1, V.core_version);
  wr32(st + 5, slots);
  st[9] = (uint8_t)aborts; st[10] = (uint8_t)(aborts >> 8);
  st[11] = V.audio_state;
  st[12] = feed_state;
  const size_t len = strlen(error_text);
  memcpy(st + 13, error_text, len + 1);
  return core->reply(0xF2, st, (uint16_t)(13 + len + 1));
}

/* Окно списка: [показ (#80 — строки за пришедшими не стирать: их раньше принёс VC_ROWS)][всего]
   [первая][выбор][текущий LE16][сообщение, 0][строки, 0…]. Имена — целиком: 17 строк в кадр 1024
   байтов не входят, и FTVIEW4 (e14a+) шлёт строки с 9-й раньше, командой 0x79. */
static int cmd_list(const uint8_t* p, uint16_t n)
{
  uint8_t ok = 0;
  if (n >= 9) {
    V.core->mutex_lock(V.lock);
    video_list_t* L = &V.list;
    const int keep = p[0] & 0x80;
    L->shown = p[0] & 0x7F;
    L->total = rd16(p + 1);
    L->first = rd16(p + 3);
    L->selected = rd16(p + 5);
    L->current = rd16(p + 7);
    uint16_t at = 9;
    at += take_str(L->message, sizeof L->message, p + at, (uint16_t)(n - at));
    for (int i = 0; i < LIST_ROWS; i++) {
      if (at < n) at += take_str(L->rows[i], sizeof L->rows[i], p + at, (uint16_t)(n - at));
      else if (!keep) L->rows[i][0] = 0;
    }
    V.ui_serial++;
    V.core->mutex_unlock(V.lock);
    ok = 1;
  }
  return V.core->reply(0xF7, &ok, 1);
}

/* Строки страницы списка с [первая]: [первая][строки, 0…] — до VC_LIST, окно не перерисовывается */
static int cmd_rows(const uint8_t* p, uint16_t n)
{
  uint8_t ok = 0;
  if (n >= 1 && p[0] < LIST_ROWS) {
    V.core->mutex_lock(V.lock);
    uint16_t at = 1;
    for (int i = p[0]; i < LIST_ROWS && at < n; i++)
      at += take_str(V.list.rows[i], sizeof V.list.rows[i], p + at, (uint16_t)(n - at));
    V.core->mutex_unlock(V.lock);
    ok = 1;
  }
  return V.core->reply(0xF9, &ok, 1);
}

static int cmd_msg(const uint8_t* p, uint16_t n)
{
  uint8_t ok = 0;
  if (n >= 1) {
    V.core->mutex_lock(V.lock);
    video_msg_t* M = &V.msg;
    M->shown = p[0];
    uint16_t at = 1;
    M->title[0] = M->line1[0] = M->line2[0] = 0;
    if (at < n) at += take_str(M->title, sizeof M->title, p + at, (uint16_t)(n - at));
    if (at < n) at += take_str(M->line1, sizeof M->line1, p + at, (uint16_t)(n - at));
    if (at < n) at += take_str(M->line2, sizeof M->line2, p + at, (uint16_t)(n - at));
    V.ui_serial++;
    V.core->mutex_unlock(V.lock);
    ok = 1;
  }
  return V.core->reply(0xF8, &ok, 1);
}

static int command(uint8_t cmd, const uint8_t* p, uint16_t n)
{
  const zm_core_t* core = V.core;
  uint8_t ok = 0;
  last_cmd = cmd;
  last_cmd_ms = core->millis();
  switch (cmd) {
  case 0x70:                                    /* START */
    if ((state == 0 || state == 3 || state == 255) && n <= sizeof core_name && (n == 0 || p[n - 1] == 0)) {
      if (n > 1) memcpy(core_name, p, n);
      error_text[0] = 0;
      exit_req = 0;
      status_ms = core->millis();
      ok = 1;
      state = 1;
    }
    core->reply(0xF0, &ok, 1);
    if (ok) core->signal_give(wake);
    return ZM_OK;
  case 0x72:
    cmd_status(p, n);
    return ZM_OK;
  case 0x73:                                    /* EXIT */
    exit_req = 1;
    if (state == 0 || state == 255) state = 3;
    ok = 1;
    core->reply(0xF3, &ok, 1);
    core->signal_give(wake);
    return ZM_OK;
  case 0x76:                                    /* HDR: заголовок AVI для звука */
    if (n >= 5) {
      status_ms = core->millis();
      avi_info_add(rd32(p), p + 5, (uint32_t)(n - 5), p[4]);
      ok = 1;
    }
    core->reply(0xF6, &ok, 1);
    return ZM_OK;
  case 0x77:
    status_ms = core->millis();
    cmd_list(p, n);
    return ZM_OK;
  case 0x78:
    status_ms = core->millis();
    cmd_msg(p, n);
    return ZM_OK;
  case 0x79:
    status_ms = core->millis();
    cmd_rows(p, n);
    return ZM_OK;
  case 0x7A:                                    /* FEED: ролик с SD2 — подача отсюда */
    status_ms = core->millis();
    cmd_feed(p, n);
    return ZM_OK;
  case 0x7B:                                    /* STOP: подачу — стоп */
    status_ms = core->millis();
    cmd_stop();
    return ZM_OK;
  default:
    return ZM_ERROR;
  }
}

static int start(const zm_core_t* c)
{
  memset(&V, 0, sizeof V);
  V.core = c;
  if (c->abi_major != 1 || c->abi_minor < 6 ||
      c->size < offsetof(zm_core_t, app_done) + sizeof c->app_done || !c->core_load || !c->link_read)
    return ZM_ERROR;
  V.lock = c->mutex_create();
  V.link_lock = c->mutex_create();
  wake = c->signal_create();
  if (!V.lock || !V.link_lock || !wake)
    return ZM_NO_MEMORY;
  avi_info_reset();
  state = 0;
  exit_req = 0;
  vol_held = 0;
  error_text[0] = 0;
  V.running = 1;
  worker_done = 0;
  int r = c->task_start(worker, NULL, 6144, 3, 1);
  if (r != ZM_OK) { worker_done = 1; V.running = 0; return r; }
  audio_done = 0;
  r = c->task_start(audio_task, NULL, 8192, 4, 0);         /* звук — ядро 0, выше панели */
  if (r != ZM_OK) { audio_done = 1; V.running = 0; return r; }
  hud_done = 0;
  r = c->task_start(hud_task, NULL, 6144, 1, 0);           /* панель — ядро 0, ниже всех */
  if (r != ZM_OK) { hud_done = 1; V.running = 0; return r; }
  r = feed_init();                                         /* подача с SD2 — ядро 0, ниже звука */
  if (r != ZM_OK) { feed_done = 1; V.running = 0; return r; }
  c->log("video: VIDEO.ELF " APP_VERSION " ready");
  return ZM_OK;
}

static void stop(void)
{
  V.running = 0;
  if (wake) V.core->signal_give(wake);
  feed_halt();
  for (unsigned i = 0; i < 300 && !(worker_done && audio_done && hud_done && feed_done); i++)
    V.core->delay(10);
}

#ifndef VIDEO_APP_HOST_TEST
int main(int argc, char** argv)
{
  static const zm_app_t app = {sizeof(zm_app_t), ZM_APP_ABI_MAJOR, ZM_APP_ABI_MINOR, "video", APP_VERSION,
                               0x6E, 0x7E, start, stop, command, NULL, NULL, NULL};
  if (argc != 3)
    return 0;
  *(const zm_app_t**)argv[2] = &app;
  return ZM_APP_ABI_MAJOR;
}
#else
/* стенд на ПК: таблица приложения напрямую */
const zm_app_t* video_app_table(void)
{
  static const zm_app_t app = {sizeof(zm_app_t), ZM_APP_ABI_MAJOR, ZM_APP_ABI_MINOR, "video", APP_VERSION,
                               0x6E, 0x7E, start, stop, command, NULL, NULL, NULL};
  return &app;
}
#endif
