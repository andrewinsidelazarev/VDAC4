/* SPDX-License-Identifier: Apache-2.0
 * Приставка, под которую сделан картридж (NES.ELF 0.12, ядро NES 0.12).
 * NES для США и Японии (NTSC) показывает 60 кадров в секунду, европейская (PAL) — 50, и на строку экрана у неё
 * приходится меньше тактов процессора: 106,6 вместо 113,7. Игра считает такты, когда меняет картинку посреди
 * экрана, поэтому европейский картридж на приставке NTSC идёт в 1,2 раза быстрее, а на границах экрана видны
 * цветные полоски (так было с Tom & Jerry 25.12.2026). Ядро 0.12 умеет обе приставки, регистр 88.
 *
 * Как выбирается. AUTO: PAL, если так сказано в заголовке файла или в его имени — (E), (Europe), (Germany),
 * PAL…; иначе NTSC. Заголовок об этом чаще молчит, а имя у картриджа, пришедшего с панели WC, слою неизвестно,
 * поэтому в меню F1 есть F9: AUTO → NTSC → PAL. Выбор запоминается для этой игры в /CORES/nes.cfg строкой
 * region_XXXXXXXX=1 (NTSC) или 2 (PAL), где XXXXXXXX — CRC32 файла игры. */
#define R_REGION     0x88u        /* W/R {0x5247, pal[0]}; смена перезапускает игру, как F4 */
#define REGION_CORE  0x0401000Cu
enum { REGION_AUTO = 0, REGION_NTSC = 1, REGION_PAL = 2 };

static const char *region_file = "";   /* имя файла загружаемой игры; "" — неизвестно */
static int region_is_pal;              /* что сейчас в ядре */
static int region_auto_pal;            /* что решил AUTO для этой игры */
static unsigned region_choice;         /* выбор F9 для этой игры */
static char region_key[20];            /* строка этой игры в nes.cfg */

/* Режим — в ядро; 1 — записан и прочитан обратно. Ядро до 0.12 — всегда NTSC. */
static int region_apply(int pal)
{
    uint32_t r = 0;
    if (core_version < REGION_CORE) { region_is_pal = 0; return !pal; }
    if (link_wr(R_REGION, 0x52470000u | (uint32_t)pal) != ZM_OK || link_rd(R_REGION, &r) != ZM_OK ||
        r != (0x52470000u | (uint32_t)pal)) return 0;
    region_is_pal = pal;
    return 1;
}

/* Заголовок: NES 2.0 — байт 12, старый iNES — бит 0 байта 9 (если хвост заголовка не забит мусором) */
static int region_header_pal(const uint8_t *p)
{
    if ((p[7] & 12) == 8) return (p[12] & 3) == 1;
    unsigned dirty = p[9] & 0xfe;
    for (unsigned i = 10; i < 16; i++) dirty |= p[i];
    return !dirty && (p[9] & 1);
}

/* Слово w (длиной n, без учёта регистра) есть в списке через пробел */
static int region_word_in(const char *w, unsigned n, const char *list)
{
    while (*list) {
        unsigned k = 0;
        while (list[k] && list[k] != ' ') k++;
        if (k == n) {
            unsigned i = 0;
            while (i < n && (w[i] >= 'a' && w[i] <= 'z' ? w[i] - 32 : w[i]) == list[i]) i++;
            if (i == n) return 1;
        }
        list += k;
        while (*list == ' ') list++;
    }
    return 0;
}

/* Имя файла: слова в скобках — «(Europe)», «(USA, Europe)», короткие пометки «(E)», «(U)»; EUROPE и PAL — и без
   скобок. Есть США, Япония или весь мир — картридж идёт на приставке NTSC. */
static int region_name_pal(const char *name)
{
    int pal = 0, ntsc = 0, inside = 0;
    while (*name) {
        unsigned n = 0;
        while ((name[n] >= 'a' && name[n] <= 'z') || (name[n] >= 'A' && name[n] <= 'Z') ||
               (name[n] >= '0' && name[n] <= '9')) n++;
        if (!n) {
            if (*name == '(') inside = 1; else if (*name == ')') inside = 0;
            name++;
            continue;
        }
        if (region_word_in(name, n, "EUROPE PAL")) pal = 1;
        if (region_word_in(name, n, "USA JAPAN WORLD NTSC")) ntsc = 1;
        /* одна–две буквы — пометка, только если в скобках больше ничего нет: «(E)», но не «(Rev A)» */
        if (inside && name[-1] == '(' && name[n] == ')') {
            if (region_word_in(name, n, "E G F S I SW UK A GERMANY FRANCE SPAIN ITALY SWEDEN AUSTRALIA SCANDINAVIA"))
                pal = 1;
            if (region_word_in(name, n, "U J W UE JU JUE")) ntsc = 1;
        }
        name += n;
    }
    return pal && !ntsc;
}

/* Картридж передан, ядро ещё в сбросе: выбрать приставку этой игры. crc — CRC32 файла */
static void region_cartridge(const uint8_t *p, uint32_t crc)
{
    unsigned saved = 0;
    const int header = region_header_pal(p);
    region_auto_pal = header || region_name_pal(region_file);
    snprintf(region_key, sizeof region_key, "region_%08X", (unsigned)crc);
    region_choice = core_cfg_integer(&nes_cfg, region_key, REGION_PAL, &saved, NULL, NULL) == 1 ? saved : REGION_AUTO;
    const int pal = region_choice == REGION_AUTO ? region_auto_pal : region_choice == REGION_PAL;
    const int ok = region_apply(pal);
    core->log("nes: %s (%s)%s", pal ? "PAL, 50 Hz" : "NTSC, 60 Hz",
              region_choice ? "nes.cfg" : !region_auto_pal ? "AUTO" : header ? "AUTO: file header" : "AUTO: file name",
              ok ? "" : core_version < REGION_CORE ? " - needs NES core 0.12" : " - was not applied");
}

/* F9 в меню: следующий выбор для загруженной игры. Вернёт текст для строки состояния, *bad — это отказ */
static const char *region_next(int *bad)
{
    *bad = 1;
    if (!game_crc) return "LOAD A GAME FIRST, THEN CHOOSE ITS REGION";
    const unsigned choice = (region_choice + 1) % 3;
    const int pal = choice == REGION_AUTO ? region_auto_pal : choice == REGION_PAL;
    const int restart = pal != region_is_pal;
    if (restart && !region_apply(pal)) return "REGION WAS NOT APPLIED";
    region_choice = choice;
    if (!core_cfg_set(&nes_cfg, region_key, choice, REGION_PAL)) return "NO ROOM IN NES.CFG: NOT REMEMBERED";
    *bad = 0;
    return restart ? pal ? "PAL (EUROPE), 50 HZ: THE GAME WILL RESTART" : "NTSC (USA, JAPAN), 60 HZ: THE GAME WILL RESTART"
                   : "REGION IS REMEMBERED FOR THIS GAME";
}
