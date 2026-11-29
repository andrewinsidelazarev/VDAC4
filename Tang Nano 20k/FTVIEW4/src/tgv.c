// Банк TGV (страница 16 FTVIEW4.WMF): ролики TGV на плате VDAC4.
//
// ЧТО ТАКОЕ TGV. Видео TS-Config: заголовок 512 байт («TGA Video»,
// +16 — сколько секторов занимает звук, +32 — строк в кадре), затем весь звук ролика (MP3), затем кадры
// подряд. Кадр — палитра 256 цветов TS-Config (RGB555: 0RRRRRGG GGGBBBBB, 512 байт) и точки: 256 в
// строке, байт на точку (номер цвета палитры). Кадр ролика длится 4 кадра TS-Config (48,828125 Гц):
// 81,92 мс, 12,207 кадра в секунду.
//
// КАК ИГРАЕТ. Кадры идут в ядро FT812 (слот 1 Tang) — туда же, куда картинки и AVI без ядра видео.
// Палитра в формате PALETTED565 (здесь RGB555 пересчитывается в RGB565), точки — как есть; растягивает
// и сглаживает (BILINEAR) само ядро: 256×192 — ровно вчетверо, на весь экран 1024×768. Буферов кадра
// в памяти ядра (RAM_G) два: пока показан один, во второй грузится следующий кадр.
// Звук MP3 декодирует ESP и выводит на свой ЦАП: модуль TGV.ELF (исходник — ../tgv_elf) лежит на
// карте Evo в /WC/ESP; плагин сам кладёт его в кэш ESP, как банк ядра видео — VIDEO.ELF. Звук не
// заливается целиком: плагин доливает его по ходу ролика порциями, когда ESP просит (флаг WANT).
// Кадры и звук лежат в разных местах файла, поэтому файл открыт двумя потоками WC: поток ролика
// (с которым WC запустил плагин) читает кадры, второй поток плагина — звук; у каждого своя позиция.
//
// ВРЕМЯ. Часы — счётчик кадров ядра FT (REG_FRAMES, 59,08 Гц): кадр ролика n показывается на кадре
// ядра «срок + n·4,84». Звук ведёт эти часы: TGV.ELF говорит, сколько миллисекунд прозвучало; разошлись
// больше чем на 5 кадров ядра (~85 мс) — сроки сдвигаются. Плагин не успевает с картой (кадр 49 КБ
// при 192 строках) — опоздавшие кадры пропускаются, звук не ждёт.
//
// УПРАВЛЕНИЕ — как у AVI. Панель (полоса, время, громкость, подсказки) видна 15 с после любой клавиши,
// на паузе — всегда. Space — пауза (в конце ролика — сначала); Left/Right — на 10 с; Home — сначала;
// Up/Down — громкость ЦАП ESP; PgUp/PgDn — соседний ролик папки (за краем — соседний файл WC); Enter —
// список роликов папки (банк списка) поверх кадра; в конце ролика список открывается сам; Esc — выход.
//
// СПИСОК — ОБЩИЙ: в нём и TGV, и AVI (MJPEG). Выбран AVI (в списке или соседний по PgUp/PgDn) — его
// играет банк ядра видео (страница 11) на ядре видео Tang (слот 3): tg_to_avi возвращает Tang в слот 0
// и передаёт управление туда; обратно — так же (core.c pick → main_dispatch здесь).

#include "avi_shared.h"
#include "avi_list.h"

// --- обмен с ESP (esp_link.asm, тот же блок и тот же адрес, что у банка ядра видео) ------------
#define ESP_LINK 0xB6E0     // = esp_link в build.py
typedef struct
{
  u8 *buf;            // ProtoBuf: принятый ответ
  u16 *rxlen;         // ProtoRxLen
  u8 cmd, resp;
  void *data;
  u16 len, polls;
  u8 repeat;
} ESP_ARGS;
#define ESP ((ESP_ARGS*)(ESP_LINK + 6))
#define ESP_POLLS 6000      // опросов на быстрый ответ (как у банка ядра видео)

u8 esp_init() __naked
{
  __asm
    jp ESP_LINK
  __endasm;
}

u8 esp_go() __naked
{
  __asm
    jp ESP_LINK + 3
  __endasm;
}

// Кадр cmd и ответ resp не дольше repeat × polls опросов. true — ответ пришёл (он в ESP->buf).
bool esp_call(u8 cmd, u8 resp, void *data, u16 len, u8 repeat, u16 polls)
{
  ESP->cmd = cmd;
  ESP->resp = resp;
  ESP->data = data;
  ESP->len = len;
  ESP->polls = polls;
  ESP->repeat = repeat;
  return !esp_go();
}

#define CMD_MOD_QUERY 0x69  // [флаги][длина LE32][время FAT LE32][имя, 0] -> [0 есть / 1 шли / 2 нет
                            //   места / 3 плохое имя][свободно LE32]
#define CMD_MOD_PUT 0x6A    // [смещение LE32][данные] -> [1 принято][принято всего LE32]
#define CMD_MOD_COMMIT 0x6B // -> [1 положен в кэш]
#define CMD_APP_START 0x6C  // [имя, 0] -> [итог int8][приложение, 0][версия, 0]
#define CMD_APP_STOP 0x6D
// Команды TGV.ELF (../tgv_elf/main/app.c, «ПРОТОКОЛ»).
#define TG_OPEN 0xE0        // [длина MP3 LE32] -> #F4 [0 — готово]
#define TG_DATA 0xE1        // [MP3 до 1024 байт] -> #F5
#define TG_CTL  0xE2        // [действие] -> #F5
#define TG_STAT 0xE3        // -> #F5
#define TG_R_OPEN 0xF4
#define TG_R_STAT 0xF5      // [флаги][свободно 4][принято 4][звучит, мс 4][обрывов 2][громкость]
#define TC_PLAY 1           // первый кадр на экране — звук пошёл
#define TC_PAUSE 2
#define TC_RESUME 3
#define TC_STOP 4
#define TC_VOL_UP 5         // громкость ЦАП ESP на шаг (TGV.ELF 1.1)
#define TC_VOL_DOWN 6
#define TC_SLOT0 7          // Tang — в слот 0, TS-Config (TGV.ELF 1.2: core_back прошивки)
#define TS_WANT 1           // пришлите ещё звука
#define TS_PLAYING 2        // звук идёт
#define TS_READY 4          // начало звука раскодировано, «играть» — мгновенно
#define TS_DONE 8           // звук отыгран весь
#define TS_ERROR 16         // MP3 испорчен
#define TS_SLOT0 32         // Tang вернулся в слот 0 (после TC_SLOT0)
#define TS_SLOT0_FAIL 64    // не вернулся

// --- ролик ------------------------------------------------------------------------------------
u32 tg_cluster, tg_size;     // первый кластер и длина файла
u16 tg_lines;                // строк в кадре (чётное, 2…256)
u8 tg_fsec;                  // секторов на кадр: палитра и строки по две в секторе
u32 tg_data;                 // сектор файла, с которого идут кадры (1 + звук)
u32 tg_mp3;                  // байтов звука (по секторам, хвост последнего — нули: MP3 их пропустит)
u16 tg_mp3s;                 // секторов звука
u32 tg_total;                // кадров в ролике

// Растяжение кадра на экран — та же структура, что у AVI: её получает банк списка (картинка под
// окном списка рисуется так же).
LIST_VIEW hud_v;
#define hud_w hud_v.w
#define hud_h hud_v.h
#define hud_ta hud_v.ta
#define hud_te hud_v.te
u16 hud_bar, hud_total;      // полоса: делений; длина ролика, с
u32 hud_unit;                // кадров на деление полосы

// Память ядра FT (RAM_G): два буфера точек по 64 КБ и две палитры по 512 байт.
#define BMP(b) ((u32)(b) << 16)
#define PAL(b) (0x20000UL + ((u32)(b) << 9))

// --- два потока WC ---------------------------------------------------------------------------
// Поток — страница WildDOS: функции WC берут её из #600B (и на время вызова ставят в окно #0000),
// прямой вход GIPAG (#44D7) и проход FAT (avi_walk.c) работают со страницей в окне #0000 (#6000).
// Поток ролика — страница, с которой WC запустил плагин (dos_v, она же в окне #0000); поток звука —
// свой поток плагина 0 (dos_a, STREAM #FE копирует в него поток панели: панели WC это не трогает).
u8 dos_v, dos_a;

// Поставить поток звука на кластер c: API 50 (GIPAGPL) ставит выбранный поток на кластер из #7F28 —
// там WC хранит файл, с которым запустил плагин; на время вызова — наш кластер.
bool audio_gipag(u32 *c)
{
  u32 saved = *(u32*)0x7F28;
  bool ok;
  *(volatile u8*)0x600B = dos_a;
  *(u32*)0x7F28 = *c;
  ok = wc_rewind();
  *(u32*)0x7F28 = saved;
  *(volatile u8*)0x600B = dos_v;
  return ok;
}

// Пропустить n секторов в потоке звука (API 61 LOADNONE по 255).
bool audio_skip(u32 n)
{
  bool ok = true;
  *(volatile u8*)0x600B = dos_a;
  while (n && ok)
  {
    u8 k = n > 255 ? 255 : (u8)n;
    ok = wc_skip512(k);
    n -= k;
  }
  *(volatile u8*)0x600B = dos_v;
  return ok;
}

// Пропуск n секторов в потоке ролика — проходом цепочки FAT (avi_walk.c), как у перемотки AVI: LOADNON
// ядра на каждый кластер заново читает сектор FAT. fat_walk считает секторы от начала текущего кластера
// потока, поэтому к n прибавляется, сколько секторов кластера уже прочитано (NSDC, #3848).
#include "avi_walk.c"

bool disk_skip(u32 n)
{
  u8 spc = *(u8*)WD_BSECPC, k;
  if (*(u8*)0x6000 != *(u8*)0x600B || !spc || (spc & (spc - 1)) || *(u8*)0x3849)
  {
    while (n)
    {
      k = n > 255 ? 255 : n;
      if (!wc_skip512(k)) return false;
      n -= k;
    }
    return true;
  }
  fw_count = n + *(u8*)0x3848;
  if (!fat_walk()) return false;
  while (fw_rest)
  {
    k = fw_rest > 31 ? 31 : fw_rest;
    if (wc_load512(fs_buf, k) != 0xC000 + ((u16)k << 9)) return false;
    fw_rest -= k;
  }
  return true;
}

// --- звук (TGV.ELF) --------------------------------------------------------------------------
u8 audio;                    // 1 — TGV.ELF запущен, звук есть
u8 tg_flags, tg_volume;      // из последнего ответа #F5
u32 tg_played;               // звучит, мс (с последнего TG_OPEN)
u32 mp3_left;                // байтов звука ещё не отдано ESP
#define MP3_BUF ((u8*)0xC000)   // порция звука — в странице буфера 1 (за ней — список и кадр банков)
#define MOD_BUF ((u8*)0xD000)   // кадр MOD_PUT

// Команда TGV.ELF; ответ #F5 разбирается в tg_flags/tg_played/tg_volume. ESP не ответила — звук
// выключается (ролик идёт дальше без него).
bool tg_call(u8 cmd, void *data, u16 len)
{
  u8 *b;
  if (!audio) return false;
  if (!esp_call(cmd, cmd == TG_OPEN ? TG_R_OPEN : TG_R_STAT, data, len, 4, ESP_POLLS))
  {
    audio = 0;
    return false;
  }
  b = ESP->buf;
  if (cmd == TG_OPEN) return !b[0];
  tg_flags = b[0];
  memcpy(&tg_played, b + 9, 4);
  // Громкость — с TGV.ELF 1.1 (16-й байт); у прежнего ответа 15 байт — громкость не показывается.
  tg_volume = *ESP->rxlen > 15 ? b[15] : 0;
  return true;
}

bool tg_ctl(u8 action)
{
  return tg_call(TG_CTL, &action, 1);
}

// Одна порция звука (до 1024 байт — два сектора), если ESP просит. Ошибка чтения звука — ролик
// дальше без звука.
bool mp3_feed()
{
  u16 n;
  u8 sec;
  bool ok;
  if (!audio || !mp3_left || !(tg_flags & TS_WANT)) return false;
  n = mp3_left > 1024 ? 1024 : (u16)mp3_left;
  sec = (n + 511) >> 9;
  wc_map_buffer(1);
  *(volatile u8*)0x600B = dos_a;
  ok = wc_load512(MP3_BUF, sec) == 0xC000 + ((u16)sec << 9);
  *(volatile u8*)0x600B = dos_v;
  if (!ok) { tg_ctl(TC_STOP); audio = 0; return false; }
  mp3_left -= n;
  return tg_call(TG_DATA, MP3_BUF, n);
}

// Модуль /WC/ESP/TGV.ELF — в кэш ESP (если его там нет или он изменился: имя, длина, время записи) и
// запустить. Как esp_module банка ядра видео (core.c): каталог — служебным потоком WC (#FD), у
// старого WC — от корня тома панели; потом #600B — прежний.
static const u8 fe_wc[] = "\x10" "wc", fe_esp[] = "\x10" "esp", fe_elf[] = "\0" "TGV.ELF";
u8 mod_entry[32];

bool esp_module()
{
  u32 size, off;
  u16 n;
  u8 *q = MOD_BUF;
  u8 dos = *(volatile u8*)0x600B, cloned = 0;
  bool ok = false;
  wc_map_buffer(1);
  if (!wc_stream(0xFD, 0))
  {
    cloned = 1;
    wc_stream(0xFE, 0);
    wc_stream(0xFF, 0);
    if (!wc_fentry(fe_wc, &size)) goto back;
    wc_api_ix(_GDIR);
  }
  if (!wc_fentry(fe_esp, &size)) goto back;
  wc_api_ix(_GDIR);
  if (!wc_fentry(fe_elf, &size)) goto back;
  wc_tentry(mod_entry);
  q[0] = 0;                                 // флаги 0 — модуль (не ресурс)
  memcpy(q + 1, &size, 4);
  memcpy(q + 5, mod_entry + 22, 4);         // время и дата записи FAT
  memcpy(q + 9, fe_elf + 1, sizeof fe_elf - 1);
  if (!esp_call(CMD_MOD_QUERY, CMD_MOD_QUERY | 0x80, q, 9 + sizeof fe_elf - 1, 32, 0xFFFF)) goto back;
  if (ESP->buf[0] == 1)
  {
    wc_api_ix(_GFILE);
    for (off = 0; off < size; off += n)
    {
      n = size - off > 512 ? 512 : (u16)(size - off);
      if (!wc_load512(q + 4, 1)) goto back;
      memcpy(q, &off, 4);
      if (!esp_call(CMD_MOD_PUT, CMD_MOD_PUT | 0x80, q, 4 + n, 4, ESP_POLLS) || ESP->buf[0] != 1)
        goto back;
    }
    if (!esp_call(CMD_MOD_COMMIT, CMD_MOD_COMMIT | 0x80, 0, 0, 32, 0xFFFF) || ESP->buf[0] != 1) goto back;
  }
  else if (ESP->buf[0]) goto back;
  ok = true;
back:
  *(volatile u8*)0x600B = dos;
  return ok;
}

// Связь с ESP, модуль и второй поток WC. false — без звука (нет ESP, модуля, старый WC без потоков).
// no_sound — почему: 1 нет ESP, 2 нет /WC/ESP/TGV.ELF или ESP его не взяла, 3 не запустился, 4 WC
// без своих потоков (панель покажет «No sound N»).
u8 no_sound;
bool audio_start()
{
  u8 p0;
  no_sound = 1;
  if (esp_init()) return false;
  no_sound = 2;
  if (!esp_module()) return false;
  no_sound = 3;
  if (!esp_call(CMD_APP_START, CMD_APP_START | 0x80, (void*)(fe_elf + 1), sizeof fe_elf - 1, 32, 0xFFFF) ||
      ESP->buf[0] || memcmp(ESP->buf + 1, "tgv", 4))
  {
    esp_call(CMD_APP_STOP, CMD_APP_STOP | 0x80, 0, 0, 4, 0xFFFF);
    return false;
  }
  // Свой поток плагина для звука: копия потока панели (STREAM #FE выбирает поток 0).
  no_sound = 4;
  dos_v = *(volatile u8*)0x600B;
  if (!wc_stream(0xFE, 0)) p0 = dos_v;
  else p0 = *(volatile u8*)0x600B;
  *(volatile u8*)0x600B = dos_v;
  if (p0 == dos_v)
  {
    esp_call(CMD_APP_STOP, CMD_APP_STOP | 0x80, 0, 0, 4, 0xFFFF);
    return false;
  }
  dos_a = p0;
  no_sound = 0;
  return true;
}

// --- FT812 ------------------------------------------------------------------------------------
// Тот же режим 1024×768@59, что у банка изображений (vdac2_init в main.c): ядро FT VDAC4 и FT812
// VDAC2 одинаковы для плагина. Режим монитора FT812 (M_SEL = 1) — сразу: ядро FT812 Tang без обмена
// с M_SEL = 0 через 0,5 с уходит назад в TS-Config, а модуль ESP грузится дольше.
bool ft_start()
{
  u16 tries = 0xFFFF;
  if ((ts_rreg(TS_STATUS) & 7) != 7) return false;
  graphics_active = 1;
  ft_cmd(FT_CMD_PWRDOWN);
  ft_cmd(FT_CMD_ACTIVE);
  ft_cmd(FT_CMD_SLEEP);
  ft_cmd(FT_CMD_CLKEXT);
  ft_cmdp(FT_CMD_CLKSEL, 8 | 0x40);
  ft_cmd(FT_CMD_ACTIVE);
  ft_cmd(FT_CMD_RST_PULSE);
  while (ft_rreg8(FT_REG_ID) != FT_ID || ft_rreg16(FT_REG_CPURESET))
    if (!--tries || *(volatile u8*)_ABT) return false;
  ft_wreg8(FT_REG_PCLK, 0);
  ft_wreg16(FT_REG_HCYCLE, 1344);
  ft_wreg16(FT_REG_HOFFSET, 320);
  ft_wreg16(FT_REG_HSYNC0, 24);
  ft_wreg16(FT_REG_HSYNC1, 160);
  ft_wreg16(FT_REG_VCYCLE, 806);
  ft_wreg16(FT_REG_VOFFSET, 37);
  ft_wreg16(FT_REG_VSYNC0, 2);
  ft_wreg16(FT_REG_VSYNC1, 8);
  ft_wreg16(FT_REG_HSIZE, 1024);
  ft_wreg16(FT_REG_VSIZE, 768);
  ft_wreg8(FT_REG_SWIZZLE, 0);
  ft_wreg8(FT_REG_PCLK_POL, 0);
  ft_wreg8(FT_REG_CSPREAD, 0);
  ft_ccmd_start(cmdl);
  ft_ClearColorRGB(0, 0, 0);
  ft_Clear(1, 1, 1);
  ft_Display();
  ft_write_dl(cmdl, 3);
  ft_wreg8(FT_REG_DLSWAP, FT_DLSWAP_FRAME);
  ft_wreg8(FT_REG_ADAPTIVE_FRAMERATE, 0);
  ft_wreg32(FT_REG_GPIOX_DIR, 0x8000UL);
  ft_wreg32(FT_REG_GPIOX, 0x9200UL);
  ft_wreg8(FT_REG_PCLK, 1);
  ft_wreg8(FT_REG_INT_EN, 0);
  wc_vmode(0x87);
  return true;
}

// С ядра FT: сброс сопроцессора, экран WC (API 80, MNGV_PL — M_SEL = 0). Дальше с FT812 не говорим.
void ft_leave()
{
  if (!graphics_active) return;
  ft_cp_reset();
  ft_wreg8(FT_REG_INT_EN, 0);
  ft_spi_unsel();
  wc_video_clock(0);
  __asm
    push ix
    xor a
    ex af, af
    ld a, #80
    call _WCAPI
    xor a
    ex af, af
    ld a, #_MNGV_PL
    call _WCAPI
    pop ix
  __endasm;
  graphics_active = 0;
}

// Модуль звука — стоп и снять.
void audio_stop()
{
  if (!audio) return;
  tg_ctl(TC_STOP);
  esp_call(CMD_APP_STOP, CMD_APP_STOP | 0x80, 0, 0, 4, 0xFFFF);
  audio = 0;
}

// Выход: звук — стоп и модуль снять, поток WC — прежний, FT812 — сброс сопроцессора, экран WC. Любой
// wc_exit идёт через неё.
void view_cleanup()
{
  audio_stop();
  if (dos_v) *(volatile u8*)0x600B = dos_v;
  ft_leave();
}

// Страница WildDOS — снова в окне #0000. Экран WC при уходе с ядра (API 80 — видеостраница в окно
// #0000 под палитру GEDPL, затем MNGV_PL) оставляет в окне видеостраницу (#6000 = #20), а прямой вход
// GIPAG (#44D7) и проход FAT работают со страницей окна #0000: ролик, переданный другому банку, читался
// из видеопамяти — разбор заголовка его отвергал (плата 29.11.2026: «Cannot display file, Reason 00»).
// Поток WildDOS — #600B; так же окно ставит сам WC (MD20.ASM L6011_108: #6000 и порт #10AF).
void wd_window() __naked
{
  __asm
    ld a, (0x600B)
    ld (0x6000), a
    ld bc, #0x10AF
    out (c), a
    ret
  __endasm;
}

// В другой банк кода без возврата — хвостом шлюза wc_video_bank (crt0.s, #BF6E): стек — входной WC
// (переходы не копят его), общий кадр #BFE0 переносится, вход — main_dispatch того банка.
void bank_go(u8 page) __naked
{
  page;
  __asm
    ld sp, (_ret_sp)
    jp 0xBF6E
  __endasm;
}

void wait_ticks(u8 n)
{
  u8 t = *(volatile u8*)_TMN;
  while ((u8)(*(volatile u8*)_TMN - t) < n) ;
}

// Ролик AVI (AVI_FAR->cluster/size) — банку ядра видео (страница 11), на ядро видео Tang (слот 3).
// Прошивка ESP грузит ядро видео из слота 3 только из TS-Config (слот 0: мост к flash Tang есть лишь у
// него), а ядро FT (слот 1) само уходит в слот 0 только через 0,5 с простоя. Поэтому: с ядром FT
// прощаемся (экран WC; обмен с FT812 из слота 0 снова увёл бы Tang в слот 1); TGV.ELF возвращает Tang
// в слот 0 сразу (TC_SLOT0) и говорит, когда он там; без модуля или без ответа — ждём 3 с, пока
// ядро FT уйдёт само. Напрямую из слота 1 в слот 3 Tang не переходит.
// «Tang в слоте 0» — ещё не «можно грузить ядро видео»: прошивка ESP отвечает на возврат, как только
// TS-Config появился на LINK, а мост к flash Tang поднимает после этого (tang_flash::begin читает
// через него сектор настроек — 0,1…0,4 с), и пока моста нет, слот 3 она не читает и ядро видео не
// грузит (core_store.cpp loadSlot: «Tang flash is not readable»). По журналу ESP платы (29.11.2026)
// мост готов через 16 мс после возврата: после флага — ещё 0,2 с.
void tg_to_avi()
{
  u8 n;
  bool slot0 = false;
  ft_leave();
  if (audio)
  {
    tg_ctl(TC_STOP);
    tg_ctl(TC_SLOT0);
    for (n = 0; n < 30 && audio && !(tg_flags & (TS_SLOT0 | TS_SLOT0_FAIL)); ++n)   // до 3 с
    {
      wait_ticks(5);
      tg_call(TG_STAT, 0, 0);
    }
    slot0 = audio && (tg_flags & TS_SLOT0);
  }
  wait_ticks(slot0 ? 10 : 150);
  audio_stop();
  if (dos_v) *(volatile u8*)0x600B = dos_v;
  bank_go(11);
}

// Окно сообщения показывает банк списка (здесь для окон нет места) и возвращает управление.
void list_error(u8 op)
{
  wc_map_buffer(1);
  LIST_FAR->op = op;
  LIST_FAR->code = fail_at;
  far_call_tgv(LIST_PAGE, LIST_FAR);
}

void tg_fail()
{
  view_cleanup();
  if (!*(volatile u8*)_ABT) list_error(LIST_OP_FILE);
  wc_exit(WC_EXIT);
}

// --- открытие ролика ---------------------------------------------------------------------------
// Секунд от начала до кадра n: кадр — 81,92 мс = 2048/25 000 с.
u16 tg_seconds(u32 n)
{
  return n * 2048 / 25000;
}

// Заголовок по tg_cluster/tg_size. false — не TGV или повреждён (fail_at — где).
bool tg_header()
{
  u32 sectors = tg_size >> 9;
  u16 *h = (u16*)fs_buf;
  wc_map_buffer(2);
  if (!wc_gipag(&tg_cluster) || wc_load512(fs_buf, 1) != 0xC200) { fail(30); return false; }
  tg_mp3s = h[8];
  tg_lines = h[16];
  if (!tg_lines || tg_lines > 256 || (tg_lines & 1)) { fail(31); return false; }
  tg_fsec = 1 + (tg_lines >> 1);
  tg_data = 1 + (u32)tg_mp3s;
  tg_mp3 = (u32)tg_mp3s << 9;
  if (sectors < tg_data + tg_fsec) { fail(32); return false; }
  tg_total = (sectors - tg_data) / tg_fsec;
  // Кадр — во весь экран 1024×768 с сохранением пропорций (TS-Config: точки квадратные).
  if ((u32)tg_lines * 1024 > 256UL * 768)
  {
    hud_h = 768; hud_w = 256UL * 768 / tg_lines;
  }
  else
  {
    hud_w = 1024; hud_h = (u32)tg_lines * 4;
  }
  hud_ta = 256UL * 256 / hud_w;
  hud_te = (u32)tg_lines * 256 / hud_h;
  hud_unit = tg_total / 1000 + 1;
  hud_bar = tg_total / hud_unit;
  hud_total = tg_seconds(tg_total);
  return true;
}

// --- кадр в память ядра FT -----------------------------------------------------------------------
// Следующий кадр (up_frame) грузится в задний буфер back шагами по CHUNK секторов: шаг — ~15 мс, и
// смена показанного кадра между шагами не опаздывает больше чем на шаг. Страница буфера 2 — под шаг.
#define CHUNK 16
u32 up_frame;                // какой кадр в заднем буфере (грузится или готов)
u8 up_sec;                   // сколько его секторов уже загружено
u8 up_ready;                 // кадр up_frame загружен целиком
u8 back;                     // задний буфер: 0 или 1
u8 up_cost;                  // сколько кадров ядра FT грузился прошлый кадр (по нему — пропуск)
u32 up_t0;                   // кадр ядра, когда начал грузиться этот

// Палитра TS-Config (0RRRRRGG GGGBBBBB) → RGB565 на месте: красный и зелёный — на бит влево
// (у зелёного младший бит 0), синий — как был.
void pal_565(u16 *p)
{
  u8 i = 0;
  do
  {
    u16 w = *p;
    *p++ = ((w & 0x7FE0) << 1) | (w & 0x1F);
  } while (++i);
}

bool up_step()
{
  u8 n = tg_fsec - up_sec;
  u8 *p = fs_buf;
  u16 bytes;
  u32 at;
  if (n > CHUNK) n = CHUNK;
  wc_map_buffer(2);
  if (*(volatile u8*)_ABT || wc_load512(fs_buf, n) != 0xC000 + ((u16)n << 9)) { fail(33); return false; }
  bytes = (u16)n << 9;
  if (!up_sec)
  {
    pal_565((u16*)fs_buf);
    ft_load_ram_dma(fs_buf, *(u8*)_PAGE3, PAL(back), 512);
    p += 512;
    bytes -= 512;
    at = BMP(back);
  }
  else at = BMP(back) + ((u32)(up_sec - 1) << 9);
  if (bytes) ft_load_ram_dma(p, *(u8*)_PAGE3, at, bytes);
  up_sec += n;
  if (up_sec == tg_fsec) up_ready = 1;
  return true;
}

// Пропустить кадр в потоке ролика целиком (опоздал): его секторы не читаются.
bool up_skip()
{
  wc_map_buffer(2);                         // хвост кластера дочитывается в страницу 2
  if (!disk_skip(tg_fsec)) { fail(34); return false; }
  ++up_frame;
  return true;
}

// --- панель (шаблон команд, как у AVI: avi_controls.c) ---------------------------------------------
// Шаблон собирается один раз на ролик и при смене вида (пауза, панель видна или нет); на кадр в нём
// меняются слова: адрес точек и палитры, полоса, минуты, секунды, громкость. Шаблон — в хвосте кода
// банка (#B560…#B6DF, под обменом с ESP): DATA банка занята (cmdl). Код не заходит на этот адрес —
// проверяет build.py.
__at (0xB560) u32 hud_cmd[96];
u16 hud_len, i_pal, i_src, i_prog, i_min, i_sec, i_vol;
u8 hud_state;                // вид, для которого собран шаблон; 0 — не собран
u8 paused, ended;
u16 hud_left;                // тики WC, пока видна панель
#define HUD_TICKS 750

u8 hud_want()
{
  return paused + 1 | (paused || hud_left ? 4 : 0);
}

void hud_time(u16 x, u16 s)
{
  ft_Number(x, 730, 26, FT_OPT_RIGHTX, s / 60);
  ft_Text(x, 730, 26, 0, ":");
  ft_Number(x + 9, 730, 26, 2, s % 60);
}

void hud_build()
{
  ft_ccmd_start(hud_cmd);
  ft_Dlstart(); ft_Clear(1, 1, 1);
  i_pal = ft_ccmdp; ft_PaletteSource(0);
  i_src = ft_ccmdp; ft_BitmapSource(0);
  ft_BitmapLayout(FT_PALETTED565, 256, tg_lines);
  ft_BitmapSize(FT_BILINEAR, FT_BORDER, FT_BORDER, hud_w, hud_h);
  ft_BitmapTransformA(hud_ta);
  ft_BitmapTransformE(hud_te);
  ft_Begin(FT_BITMAPS);
  ft_Vertex2ii((1024 - hud_w) / 2, (768 - hud_h) / 2, 0, 0);
  if (hud_want() & 4)
  {
    // Виджеты и шрифт не должны наследовать растяжение кадра. Полоса и текст — поверх низа кадра на
    // полупрозрачной тёмной полосе.
    ft_BitmapTransformA(256); ft_BitmapTransformE(256);
    ft_ColorRGB(0, 0, 0); ft_ColorA(160);
    ft_Begin(FT_RECTS);
    ft_Vertex2f(0, 700 * 16); ft_Vertex2f(1023 * 16, 767 * 16);
    ft_ColorA(255);
    ft_ColorRGB(255, 255, 255);
    i_prog = ft_ccmdp + 3;
    ft_Progress(24, 708, 976, 12, FT_OPT_FLAT, 0, hud_bar);
    i_min = ft_ccmdp + 3;
    ft_Number(80, 730, 26, FT_OPT_RIGHTX, 0);
    ft_Text(80, 730, 26, 0, ":");
    i_sec = ft_ccmdp + 3;
    ft_Number(89, 730, 26, 2, 0);
    hud_time(980, hud_total);
    // Звук: громкость ЦАП ESP, без него — почему его нет (no_sound: 1 нет ESP, 2 нет TGV.ELF, 3 не
    // запустился, 4 WC без потоков, 5 ESP перестала отвечать).
    if (audio)
    {
      ft_Text(950, 748, 26, FT_OPT_RIGHTX, "Vol");
      i_vol = ft_ccmdp + 3;
      ft_Number(984, 748, 26, FT_OPT_RIGHTX, 0);
      ft_Text(986, 748, 26, 0, "%");
    }
    else
    {
      ft_Text(988, 748, 26, FT_OPT_RIGHTX, "No sound");
      ft_Number(992, 748, 26, 0, no_sound);
    }
    ft_Text(512, 730, 26, FT_OPT_CENTERX,
            paused ? "Paused: Space play | Left/Right seek | Enter list | Esc exit" :
                     "Space pause | Left/Right seek | Up/Down volume | Enter list | Esc exit");
  }
  ft_Display(); ft_ccmd(FT_CCMD_SWAP);
  hud_len = ft_ccmdp << 2;
  hud_state = hud_want();
}

// Показать кадр shown из буфера buf.
u32 shown;
u8 front;                    // буфер показанного кадра
bool hud_draw()
{
  u32 *c = hud_cmd;
  if (hud_state != hud_want()) hud_build();
  c[i_pal] = (0x2AUL << 24) | PAL(front);
  c[i_src] = (1UL << 24) | BMP(front);
  if (hud_state & 4)
  {
    u16 s = tg_seconds(shown);
    ((u16*)&c[i_prog])[1] = shown / hud_unit;
    c[i_min] = s / 60;
    c[i_sec] = s % 60;
    if (audio) c[i_vol] = ((u16)tg_volume * 100 + 127) / 255;
  }
  return fifo_send((u8*)c, hud_len) && fifo_wait(0xFFC);
}

// --- часы -------------------------------------------------------------------------------------------
// Срок следующего кадра (up_frame) в кадрах ядра FT: целая часть и дробь /65536. Кадр ролика —
// 81,92 мс, кадр ядра — 1344·806/64 МГц = 16,926 мс: шаг 4,839891 = 4 + 55 043/65 536.
u32 due;
u16 due_frac;
#define STEP_FRAC 55043U
u32 seg_f0;                  // кадр ядра, на котором показан первый кадр отрезка (звук пошёл)
u32 seg_frame;               // первый кадр отрезка (после открытия или перемотки)
u32 pause_at;                // кадр ядра, на котором встала пауза

u32 ft_now()
{
  return ft_rreg32(FT_REG_FRAMES);
}

void due_step()
{
  u16 f = due_frac;
  due_frac += STEP_FRAC;
  due += 4 + (due_frac < f);
}

// Пора ли отдавать кадр: смена листа ядром — со следующего его кадра, поэтому кадром раньше срока
// (срок округлён: дробь от половины — следующий кадр ядра).
bool due_now(u32 now)
{
  return now + 1 >= due + (due_frac >= 0x8000);
}

// Звук ведёт часы. tg_played — мс звука с начала отрезка; столько кадров ядра (×59,0838/1000 ≈
// ×121/2048) прошло бы с seg_f0. Разошлись больше чем на 5 кадров (~85 мс) — сроки сдвигаются.
void av_sync(u32 now)
{
  u32 at;
  if (!audio || paused || !(tg_flags & TS_PLAYING)) return;
  at = seg_f0 + (tg_played * 121 >> 11);
  if (now > at + 5) { due += now - at; seg_f0 += now - at; }
  else if (at > now + 5) { due -= at - now; seg_f0 -= at - now; }
}

// --- отрезок: ролик с кадра f ---------------------------------------------------------------------
// После открытия, перемотки, Home и выбора в списке. Кадры — с кадра f; звук — с того же места: доля
// звука, как доля кадров (MP3 с постоянным потоком; с переменным — близко), с начала сектора — декодер
// MP3 сам найдёт начало своего кадра. TG_OPEN — новый звук, до первого кадра — начало звука в ESP
// (пока просит, не больше PREFILL порций), «играть» — когда первый кадр уже на экране.
#define PREFILL 32
bool tg_seek(u32 f)
{
  u32 a = 0, fs, tot = tg_total, len;
  u8 n;
  if (f >= tg_total) f = tg_total - 1;
  fs = f;
  ended = 0;
  // кадры: поток ролика — на кадр f
  *(volatile u8*)0x600B = dos_v;
  wc_map_buffer(2);
  if (!wc_gipag(&tg_cluster) || !disk_skip(tg_data + f * tg_fsec)) { fail(35); return false; }
  up_frame = f;
  up_sec = up_ready = 0;
  // звук: сектор a = секторов звука · f / кадров (числа ужимаются, чтобы произведение влезло в 32 бита)
  if (audio)
  {
    while (fs > 0xFFFF) { fs >>= 1; tot >>= 1; }
    if (tot) a = (u32)tg_mp3s * fs / tot;
    len = tg_mp3 - (a << 9);
    mp3_left = len;
    if (!tg_call(TG_OPEN, &len, 4) || !audio_gipag(&tg_cluster) || !audio_skip(1 + a))
    {
      if (audio) { tg_ctl(TC_STOP); audio = 0; }
      no_sound = 5;
    }
    else
    {
      tg_call(TG_STAT, 0, 0);
      for (n = 0; n < PREFILL && mp3_feed(); ++n) ;
    }
  }
  // первый кадр отрезка — целиком, в задний буфер (показанный ядро ещё рисует), и сразу на экран
  while (ft_rreg8(FT_REG_DLSWAP)) if (*(volatile u8*)_ABT) return false;
  while (!up_ready) if (!up_step()) return false;
  // звук раскодировал начало (READY) — тогда «играть» звучит сразу; ждём до 0,5 с
  if (audio)
  {
    u8 t = *(volatile u8*)_TMN;
    while (audio && !(tg_flags & TS_READY) && mp3_left && (u8)(*(volatile u8*)_TMN - t) < 25)
      if (!mp3_feed()) tg_call(TG_STAT, 0, 0);
  }
  front = back; back ^= 1;
  shown = up_frame;
  if (!hud_draw()) return false;
  seg_f0 = ft_now() + 1;
  seg_frame = shown;
  if (audio && !paused) tg_ctl(TC_PLAY);
  due = seg_f0; due_frac = 0;
  due_step();
  up_frame = shown + 1;
  up_sec = up_ready = 0;
  return true;
}

// --- клавиши -------------------------------------------------------------------------------------
// Плеер: Space, Left, Right, Home, PgDn, PgUp, Enter, любая (панель на 15 с); Esc — флаг ABT.
// Вверх/вниз — громкость; их спрашиваем первыми: событие нажатия у WC одно на всех (core.c, keys_poll).
const u8 play_keys[8] = {_SPKE, _LFFF, _RGGG, _HOME, _PGD, _PGU, _ENKE, _ANYK};
u8 keys, edges, key_tick, vol_key, vol_hold;

void keys_poll()
{
  u8 k = 0, bit = 1, v = 0;
  const u8 *codes = play_keys;
  if (*(volatile u8*)_TMN == key_tick) return;
  key_tick = *(volatile u8*)_TMN;
  if (wc_api__bool(_UPPP)) v = TC_VOL_UP;
  if (wc_api__bool(_DWWW)) v = TC_VOL_DOWN;
  for (; bit; bit <<= 1, ++codes)
    if (wc_api__bool(*codes)) k |= bit;
  // Громкость: нажатие — шаг; держат — через 0,4 с по шагу каждые 0,16 с (как VIDEO.ELF 0.13). Пока
  // _ANYK видит клавишу, стрелку считаем нажатой: автоповтор WC сбивает её собственную проверку.
  if (v && v != vol_key) { vol_key = v; vol_hold = 0; tg_ctl(v); }
  else if (vol_key && (k & 128))
  {
    if (++vol_hold >= 20 && !((vol_hold - 20) & 7)) tg_ctl(vol_key);
    if (vol_hold == 252) vol_hold = 20;
  }
  else vol_key = 0;
  edges |= k & ~keys;
  keys = k;
}

// --- список роликов (банк списка) ---------------------------------------------------------------
// Его банк читает каталог (TGV и AVI с видео MJPG — общий список) и рисует окно поверх показанного
// кадра. Ролик — по кластеру и длине файла (AVI_FAR); кадр под окном — адрес точек, палитра и
// растяжение. true — выбран ролик (PICK_ALL): он в AVI_FAR, его формат — LIST_FAR->kind.
bool tg_list(u8 op)
{
  wc_map_buffer(1);
  AVI_FAR->cluster = tg_cluster;
  AVI_FAR->size = tg_size;
  AVI_FAR->width = 256;
  AVI_FAR->height = tg_lines;
  LIST_FAR->op = op;
  LIST_FAR->address = BMP(front);
  LIST_FAR->palette = PAL(front);
  LIST_FAR->view = hud_v;
  far_call_tgv(LIST_PAGE, LIST_FAR);
  wc_map_buffer(1);
  *(volatile u8*)0x600B = dos_v;
  return LIST_FAR->chosen;
}

// Выбранный ролик (AVI_FAR, формат kind): TGV — сюда (tg_cluster/size), AVI — банку ядра видео (не
// возвращается).
void tg_take(u8 kind)
{
  if (!kind) tg_to_avi();
  tg_cluster = AVI_FAR->cluster;
  tg_size = AVI_FAR->size;
}

// Соседний ролик папки для PgDn/PgUp (таблица — та же, что по Enter). true — tg_cluster/size — его.
bool tg_neighbour(bool next)
{
  u8 n, i;
  tg_list(LIST_OP_READ_ALL);
  n = LIST_FAR->count;
  i = LIST_FAR->sel;
  if (!LIST_FAR->ok || !n || (next ? i + 1 >= n : !i)) return false;
  i = next ? i + 1 : i - 1;
  AVI_FAR->cluster = LIST_E[i].cluster;
  AVI_FAR->size = LIST_E[i].size;
  tg_take(LIST_E[i].tgv);
  return true;
}

// Новый ролик (tg_cluster/size): заголовок, панель заново, с начала.
bool tg_open()
{
  paused = 0;
  hud_state = 0;
  hud_left = HUD_TICKS;
  if (!tg_header()) return false;
  return tg_seek(0);
}

// Пауза и продолжение: звук — TC_PAUSE/TC_RESUME, часы стоят, сроки сдвигаются на длину паузы.
void tg_pause(bool on)
{
  u32 now = ft_now();
  if (on == paused) return;
  paused = on;
  if (on) { pause_at = now; tg_ctl(TC_PAUSE); }
  else
  {
    due += now - pause_at;
    seg_f0 += now - pause_at;
    tg_ctl(TC_RESUME);
  }
}

// --- плеер ------------------------------------------------------------------------------------------
void tg_play()
{
  u8 tick = *(volatile u8*)_TMN, stat = 0;
  keys = 0xFF; edges = 0;
  key_tick = tick;
  if (!tg_open()) tg_fail();
  for (;;)
  {
    u8 edge;
    u32 now, target = 0;
    bool seek = false;
    if (view_failed) tg_fail();
    if (*(volatile u8*)_ABT) { view_cleanup(); wc_exit(WC_EXIT); }
    keys_poll();
    // Тики WC: панель гаснет; состояние звука — раз в 5 тиков (100 мс), если звук не доливался.
    while (*(volatile u8*)_TMN != tick)
    {
      ++tick;
      if (hud_left && !paused && !--hud_left) hud_state = 0xFF;
      ++stat;
    }
    edge = edges; edges = 0;
    if (edge) { if (!hud_left) hud_state = 0xFF; hud_left = HUD_TICKS; }
    now = ft_now();
    // Сверка часов со звуком — только по свежему ответу ESP: в нём время звука на сейчас.
    if (audio && !paused && !ended)
    {
      bool fresh = mp3_feed();
      if (!fresh && stat >= 5) fresh = tg_call(TG_STAT, 0, 0);
      if (fresh) { stat = 0; av_sync(now = ft_now()); }
    }
    // PgDn/PgUp — соседний ролик папки (AVI — банку ядра видео); за краем списка — соседний файл WC.
    if (edge & 48)
    {
      bool next = (edge & 16) != 0;
      tg_pause(true);
      if (tg_neighbour(next))
      {
        if (!tg_open()) tg_fail();
        keys = 0xFF; edges = 0;
        continue;
      }
      view_cleanup();
      wc_exit(next ? WC_NEXT_FILE : WC_PREV_FILE);
    }
    if (edge & 1)
    {
      // Space в конце ролика — сначала, как Home.
      if (ended) { target = 0; seek = true; }
      else { tg_pause(!paused); hud_state = 0xFF; }
    }
    if (edge & 14)
    {
      // На 10 с: 122 кадра (10 / 0,08192).
      target = shown;
      if (edge & 2) target = target > 122 ? target - 122 : 0;
      if (edge & 4) target = target + 122 < tg_total ? target + 122 : tg_total - 1;
      if (edge & 8) target = 0;
      seek = true;
    }
    if (edge & 64)
    {
      // Enter — список: ролик на паузе; выбран — он с начала, Esc — дальше, как был (чтение каталога
      // сдвинуло позиции потоков: ролик — заново с показанного кадра).
      bool was = paused;
      tg_pause(true);
      if (tg_list(LIST_OP_PICK_ALL))
      {
        tg_take(LIST_FAR->kind);
        if (!tg_open()) tg_fail();
        continue;
      }
      target = shown; seek = true;
      paused = was;
    }
    if (seek)
    {
      bool was = paused && !ended;
      if (audio) tg_ctl(TC_STOP);
      keys &= 1;
      paused = 0;
      hud_state = 0;
      if (!tg_seek(target)) tg_fail();
      if (was) tg_pause(true);
      continue;
    }
    if (paused || ended)
    {
      if (hud_state != hud_want() && !hud_draw()) tg_fail();
      continue;
    }
    // Следующий кадр. Не успеет к сроку — с запасом в 2 кадра ядра, если грузить его столько же,
    // сколько прошлый (up_cost), — пропустить, не читая: звук не ждёт, показанные кадры — в срок.
    if (!up_ready && up_frame < tg_total)
    {
      if (!up_sec)
      {
        while (up_frame + 1 < tg_total && now + up_cost > due + 2)
        {
          if (!up_skip()) tg_fail();
          due_step();
        }
        up_t0 = now;
      }
      if ((up_sec || !ft_rreg8(FT_REG_DLSWAP)) && !up_step()) tg_fail();
      if (up_ready) up_cost = ft_now() - up_t0 > 255 ? 255 : (u8)(ft_now() - up_t0);
    }
    // Срок подошёл — показать.
    if (up_ready && due_now(now))
    {
      front = back; back ^= 1;
      shown = up_frame;
      if (!hud_draw()) tg_fail();
      due_step();
      ++up_frame;
      up_sec = up_ready = 0;
    }
    else if (hud_state != hud_want() && !hud_draw()) tg_fail();
    // Конец: последний кадр показан и его срок прошёл, звук доигран (или его нет) — список поверх
    // последнего кадра. Esc в нём — пауза на последнем кадре (Space — сначала).
    if (up_frame >= tg_total && due_now(now) &&
        (!audio || !(tg_flags & TS_PLAYING) || (tg_flags & TS_DONE)))
    {
      ended = 1;
      if (audio) tg_ctl(TC_STOP);
      if (tg_list(LIST_OP_PICK_ALL))
      {
        tg_take(LIST_FAR->kind);
        if (!tg_open()) tg_fail();
        continue;
      }
      hud_state = 0xFF;
    }
  }
}

// --- вход --------------------------------------------------------------------------------------------
// picked — ролик выбран в общем списке банка ядра видео (он в AVI_FAR; Tang уже в слоте 0: первый же
// обмен ft_start с FT812 уводит его в слот 1); иначе — файл, с которым WC запустил плагин: кластер —
// из потока ядра после GIPAGPL (как AVI). Отсюда плагин не возвращается — выход в WC через wc_exit.
void tg_enter(bool picked)
{
  view_failed = 0;
  fail_at = 0;
  graphics_active = 0;
  audio = 0;
  dos_v = 0;
  wc_map_buffer(1);
  if (picked)
  {
    tg_cluster = AVI_FAR->cluster;
    tg_size = AVI_FAR->size;
  }
  else
  {
    wc_rewind();
    tg_cluster = *(u32*)0x38A8;
    tg_size = filesize;
  }
  dos_v = *(volatile u8*)0x600B;
  if (!ft_start()) { view_cleanup(); list_error(LIST_OP_NOFT); wc_exit(WC_EXIT); }
  wc_video_clock(1);
  audio = audio_start();
  tg_play();
}

// Из банка изображений (шлюз core_try, crt0.s: TGV — страница 16): входной кадр уже здесь.
void far_entry(void *p)
{
  p;
  tg_enter(false);
}

// WC входит только в банк изображений (#8000); это имя нужно шлюзам crt0.s.
void main() __naked
{
  __asm
    ret
  __endasm;
}

// Вход из банка ядра видео (core.c pick, шлюз bank_go): в общем списке выбран ролик TGV.
void main_dispatch()
{
  wd_window();
  tg_enter(true);
}
