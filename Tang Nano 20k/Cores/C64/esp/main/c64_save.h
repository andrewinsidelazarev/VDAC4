/* SPDX-License-Identifier: GPL-3.0-or-later
 * C64.ELF 0.9 (22.11.2026): записи дисковода 1541 — на карту, откуда взят образ; 0.10 (26.11.2026): и на карте Evo —
 * в сам образ, без .sst; 0.11 (22.12.2026): на карту Evo — только изменённые секторы.
 *
 * Игра пишет на диск (сохранение, таблица рекордов): дисковод ядра пишет сектор в буфер дорожки, буфер — в образ в
 * SDRAM (c1541_sd: при уходе головки с дорожки и по гашению светодиода), и каждый записанный в образ блок 512 Б
 * считает LINK 5D (ядро 0.5). Слой видит, что счётчик сдвинулся и затих, буфер дорожки чист (LINK 5C бит 12) и блок
 * не идёт, читает образ мостом и пишет его в тот же файл .d64:
 *   карта Tang — sd_write прошивки: временный .tmp, чтение обратно, прежняя копия — .d64.bak;
 *   карта Evo — плагин WC VDAC4 Cores 0.25+: SS_EDIT/SS_PUT/SS_COMMIT — прямо в файл образа, только секторы, которые
 *     отличаются от лежащих на карте (их копия — drive_shadow), каждый читается обратно. Игра меняет единицы секторов
 *     из 342; образ целиком шёл на плате до 28 с (22.12.2026), а выход в WC раньше конца терял записи. Секторы
 *     дорожки 18 (каталог диска и карта свободных блоков) идут последними: оборвись запись на середине, каталог
 *     останется прежним — как на настоящей дискете, если вынуть её во время записи.
 *   Правка не вышла (плагин 0.24, файл на карте другой, сбой карты) — образ целиком: SS_GAME/SS_PUT/SS_COMMIT —
 *     временный <имя>.sts, каждый сектор читается обратно, затем .sts урезается до размера образа и заменяет его.
 *     Плагин старше 0.24 и на SS_GAME молчит — записи на Evo до выхода не пробуются («UPDATE VDAC4COR.WMF»).
 * Когда пишется:
 *   счётчик стоит SAVE_QUIET_MS при закрытом меню — в фоне: игра идёт, ввод (клавиатура, джойстик) идёт в C64, F11
 *     откроет меню после записи;
 *   при открытии меню (F11) — в меню можно снова открыть этот же образ, и он должен прийти с записями;
 *   перед сменой и выниманием диска (сбой — строка «REPEAT TO DROP»: повтор того же действия идёт без записи);
 *   при выходе в WC — только карта Tang: при выходе плагин запросов карты Evo уже не исполняет, и записи на Evo
 *     позже последнего фонового сохранения теряются.
 * Плагин переписывает «игру» — файл своего последнего удачного READ. Прочитан с тех пор другой файл — слой находит
 * образ дисковода в его папке по имени (номер записи мог сдвинуться: .sts плагин создаёт в той же папке, замена
 * ставит образ на место временного) и читает его заново (READ, файл — в сторону).
 */
#define SAVE_QUIET_MS 1500u          /* счётчик записей стоит — игра дописала */
#define SAVE_POLL_MS  250u
#define SAVE_RETRY_MS 15000u         /* после сбоя записи на карту — не чаще */
#define DRIVE_MSG_MS  2500u
#define EVO_OLD_PLUGIN "UPDATE VDAC4COR.WMF"   /* плагин старше 0.24: SS_GAME не знает */

static uint32_t drive_msg_until;
static int drive_msg_on;
static int evo_plugin_old;           /* плагин молчал на SS_GAME: записи на карту Evo не пробовать до выхода */
/* До выхода писать образ целиком: плагин молчал на SS_EDIT (0.24) либо правка оборвалась на середине. Во втором случае
   на карте часть новых секторов, а образ, открытый в меню, — прежний: вставь его снова — и сравнение шло бы не с тем,
   что лежит на карте. Целая запись от этого не зависит. */
static int evo_no_edit;
static unsigned drive_sent;          /* секторов ушло на карту Evo последней записью — для журнала */

/* есть записи, которых нет на карте (в образе SDRAM или ещё в буфере дорожки) */
static int drive_unsaved(void)
{
    uint32_t w = 0, st = 0;
    if (drive_card < 0) return 0;
    if (link_rd(R_DWRITES, &w) != ZM_OK || link_rd(R_DSTAT, &st) != ZM_OK) return 0;
    return (uint16_t)w != drive_wsaved || (st & DSTAT_DIRTY);
}

/* Сделать образ дисковода «игрой» плагина: найти его в папке (сначала прежний номер, затем по имени) и прочитать
   (READ). Принятый файл — в сторону: rom_data меню (открытый образ) не трогается. 1 — плагин помнит наш образ. */
static int drive_evo_select(void)
{
    uint16_t found = 0;
    const int f = evo_find(drive_path, drive_file, drive_evo_index, &found);
    if (f <= 0) { drive_why = f < 0 ? "EVO SD: NO ANSWER" : "EVO SD: DISK NOT FOUND"; return 0; }
    uint8_t req[sizeof evo_req];
    req[0] = EVO_READ;
    req[1] = (uint8_t)found;
    req[2] = (uint8_t)(found >> 8);
    const size_t n = 3 + evo_put_path(req + 3, drive_path);
    uint8_t *keep = rom_data;
    const size_t keep_size = rom_size, keep_rx = rom_received;
    const int keep_ready = rom_ready;
    rom_data = NULL;
    rom_size = rom_received = 0;
    rom_ready = 0;
    evo_rom_wait = 1;
    const int answered = evo_request(req, (uint16_t)n, EVO_WAIT_MS);
    evo_rom_wait = 0;
    const int ok = rom_ready && rom_data && rom_size == drive_size;
    rom_discard();
    rom_data = keep;
    rom_size = keep_size;
    rom_received = keep_rx;
    rom_ready = keep_ready;
    error_text[0] = 0;
    if (!ok) {
        evo_game_known = 0;
        drive_why = answered ? "EVO SD: DISK NOT FOUND" : "EVO SD: NO ANSWER";
        return 0;
    }
    drive_evo_index = found;
    evo_game_set(drive_path, drive_file);
    return 1;
}

/* Поток SS_PUT (evo_ss_build — следующий пакет по ответу на прошлый) и SS_COMMIT [size]. list — номера секторов buf по
   порядку передачи, NULL — подряд; bytes — байтов в потоке. 1 — плагин всё записал и проверил. */
static int drive_evo_stream(const uint8_t *buf, const uint16_t *list, size_t bytes, size_t size)
{
    uint8_t req[5];
    core->mutex_lock(lock);
    evo_ss_buf = buf;
    evo_ss_list = list;
    evo_ss_size = (uint32_t)bytes;
    evo_ss_at = 0;
    evo_done = 0;
    evo_status = 0;
    evo_code = 255;
    evo_ss_build();
    core->mutex_unlock(lock);
    uint32_t seen = 0, start = core->millis();
    while (running && !exit_req && !evo_done) {
        const uint32_t at = evo_ss_at;
        if (at != seen) {
            seen = at;
            start = core->millis();
            if (drive_progress) drive_progress(at, bytes);
        }
        if (core->millis() - start > EVO_WAIT_MS) break;
        if (evo_wait_tick) evo_wait_tick();
        core->delay(5);
    }
    core->mutex_lock(lock);
    const int sent = evo_done && evo_code == 0 && evo_ss_at + SS_CHUNK >= bytes;
    evo_req_pending = 0;
    evo_ss_buf = NULL;
    evo_ss_list = NULL;
    core->mutex_unlock(lock);
    if (!sent) return 0;
    req[0] = EVO_SS_COMMIT;
    wr32(req + 1, (uint32_t)size);
    return evo_request(req, 5, EVO_WAIT_MS) && evo_code == 0;
}

/* Секторы buf, которых нет на карте (не как в drive_shadow), — в list по порядку записи: сначала данные, затем дорожка
   18 диска (19 секторов по 256 с 18/0: карта свободных блоков и каталог). Число секторов. */
static unsigned drive_evo_changed(const uint8_t *buf, size_t size, uint16_t *list)
{
    const size_t dir = d64_off(18, 0), dir_end = dir + 19u * 256u;
    unsigned n = 0;
    for (int pass = 0; pass < 2; pass++)
        for (size_t at = 0; at < size; at += 512u) {
            const size_t len = size - at < 512u ? size - at : 512u;
            const int in_dir = at + len > dir && at < dir_end;
            if (in_dir == pass && memcmp(buf + at, drive_shadow + at, len)) list[n++] = (uint16_t)(at / 512u);
        }
    return n;
}

/* Правка образа на карте Evo на месте: SS_EDIT [size], изменённые секторы, SS_COMMIT. 1 — на карте всё; 0 — не вышло,
   писать целиком (оборвалась посреди секторов — и дальше до выхода, evo_no_edit). */
static int drive_evo_edit(const uint8_t *buf, size_t size)
{
    static uint16_t list[(0x100000u - 1u) / 512u + 1u];      /* образ не длиннее памяти дисковода, 1 МБ */
    uint8_t req[5];
    const unsigned n = drive_evo_changed(buf, size, list);
    drive_sent = n;
    if (!n) return 1;                /* игра записала то же, что было */
    req[0] = EVO_SS_EDIT;
    wr32(req + 1, (uint32_t)size);
    if (!evo_request(req, 5, EVO_WAIT_MS)) {
        if (running) {
            evo_no_edit = 1;
            core->log("c64: drive 8: the VDAC4 Cores plugin does not answer SS_EDIT (VDAC4COR.WMF 0.25+), "
                      "writing the whole image");
        }
        return 0;
    }
    if (evo_code) {
        core->log("c64: drive 8: SS_EDIT refused, code %d", evo_code);
        return 0;
    }
    if (!drive_evo_stream(buf, list, n * 512u, size)) {
        core->log("c64: drive 8: in-place write failed at %u of %u sectors, code %d", (unsigned)evo_ss_at / 512u, n, evo_code);
        evo_no_edit = 1;
        drive_shadow_set(NULL, 0);
        return 0;
    }
    memcpy(drive_shadow, buf, size);
    return 1;
}

/* Образ — на карту Evo, в сам файл: изменённые секторы на месте (drive_evo_edit), а не вышло — целиком: SS_GAME [total],
   поток SS_PUT, SS_COMMIT [size]. buf — образ (size байт) и нули до total, кратного 512: плагин пишет целыми секторами, а
   при замене урезает файл до size. 1 — записан. */
static int drive_evo_write(const uint8_t *buf, size_t total, size_t size)
{
    uint8_t req[5];
    const int ours = evo_game_known && !strcmp(evo_game_dir, drive_path) && !strcmp(evo_game_file, drive_file);
    if (!ours && !drive_evo_select()) return 0;
    if (drive_shadow && !evo_no_edit && drive_evo_edit(buf, size)) return 1;
    if (!running || exit_req) { drive_why = "EVO SD: NO ANSWER"; return 0; }
    drive_sent = (unsigned)(total / 512u);
    evo_moves++;                     /* .sts и замена меняют каталог: номера записей у плагина сдвигаются */
    req[0] = EVO_SS_GAME;
    wr32(req + 1, (uint32_t)total);
    if (!evo_request(req, 5, EVO_WAIT_MS)) {
        if (!running) { drive_why = "EVO SD: NO ANSWER"; return 0; }
        evo_plugin_old = 1;          /* OPEN плагин исполняет сразу: молчит — операции 9 у него нет */
        drive_why = EVO_OLD_PLUGIN;
        core->log("c64: drive 8: the VDAC4 Cores plugin does not answer SS_GAME - VDAC4COR.WMF 0.24+ is needed");
        return 0;
    }
    if (evo_code) {
        drive_why = evo_code == 3 ? "EVO SD: UPDATE WC" : evo_code == 1 ? "EVO SD: NO FOLDER" : "EVO SD WRITE FAILED";
        return 0;
    }
    if (!drive_evo_stream(buf, NULL, total, size)) { drive_why = "EVO SD WRITE FAILED"; return 0; }
    if (!evo_no_edit) drive_shadow_set(buf, size);
    return 1;
}

/* Записи дисковода — на карту. bg — фоновая (дисковод занят — сразу «позже»), иначе ждать дисковод до 2 с.
   1 — на карте всё (записано сейчас или нечего); 0 — сбой (drive_why); -1 — дисковод пишет, позже. */
static int drive_save_now(int bg)
{
    uint32_t w0 = 0, w1 = 0, st = 0;
    if (drive_card < 0) return 1;
    const uint32_t start = core->millis();
    for (;;) {                                     /* буфер дорожки — в образе, блок не идёт */
        if (link_rd(R_DWRITES, &w0) != ZM_OK || link_rd(R_DSTAT, &st) != ZM_OK) { drive_why = "LINK FAILED"; return 0; }
        if (!(st & (DSTAT_BUSY | DSTAT_DIRTY))) break;
        if (bg || !running || core->millis() - start > 2000u) { drive_why = "DRIVE KEEPS WRITING"; return -1; }
        core->delay(20);
    }
    if ((uint16_t)w0 == drive_wsaved) return 1;
    if (drive_card == 1 && evo_plugin_old) { drive_why = EVO_OLD_PLUGIN; return 0; }
    const size_t total = drive_card ? (drive_size + 511u) & ~(size_t)511u : drive_size;   /* Evo: целые сектора */
    uint8_t *buf = core->alloc(total, ZM_MEM_PSRAM);
    if (!buf) { drive_why = "NO PSRAM"; return 0; }
    memset(buf, 0, total);
    int r, peeked = 1;
    drive_sent = 0;
    for (size_t at = 0; at < drive_size && peeked; at += 16384u) {   /* кусками: между ними — ввод (фоновая запись) */
        peeked = c64_peek(DISK_BASE + (uint32_t)at, buf + at, drive_size - at < 16384u ? drive_size - at : 16384u);
        if (evo_wait_tick) evo_wait_tick();
    }
    if (!peeked) {
        drive_why = "SDRAM BRIDGE FAILED";
        r = 0;
    } else if (link_rd(R_DWRITES, &w1) != ZM_OK || link_rd(R_DSTAT, &st) != ZM_OK || (uint16_t)w1 != (uint16_t)w0 ||
               (st & (DSTAT_BUSY | DSTAT_DIRTY))) {
        drive_why = "DRIVE KEEPS WRITING";        /* писал, пока образ читался: образ неполный — позже */
        r = -1;
    } else if (drive_card == 0) {
        const int e = core->sd_write(drive_path, buf, drive_size, &running);
        r = e == ZM_OK;
        if (!r) drive_why = e == ZM_BUSY ? "TANG SD IS BUSY" : "TANG SD WRITE FAILED";
    } else {
        r = drive_evo_write(buf, total, drive_size);
    }
    /* Тот же образ открыт в меню (строка «вставить» берёт его из памяти): и там — как на карте, иначе повторная
       вставка вернула бы в дисковод диск без записей. */
    if (r > 0 && menu_img && rom_data && rom_size == drive_size && menu_img_card == drive_card &&
        !strcmp(menu_img_path, drive_path) && !strcmp(menu_img_name, drive_file))
        memcpy(rom_data, buf, drive_size);
    core->free(buf);
    if (r > 0) {
        drive_wsaved = (uint16_t)w0;
        drive_discard = 0;
    }
    if (r > 0 && drive_card)
        core->log("c64: drive 8: %s saved to Evo SD, %u of %u sectors, %u ms", drive_file, drive_sent,
                  (unsigned)(total / 512u), (unsigned)(core->millis() - start));
    else
        core->log("c64: drive 8: %s %s%s", drive_file, r > 0 ? "saved to " : "not saved: ", r > 0 ? "Tang SD" : drive_why);
    return r;
}

/* Запись при открытом меню: строка состояния и полоса хода; что было в строке у зовущего — назад */
static int drive_save_menu(void)
{
    char status[OSD_COLS + 1];
    memcpy(status, menu_status, sizeof status);
    const int color = menu_status_color, progress = menu_progress;
    const unsigned lo = menu_progress_lo, hi = menu_progress_hi;
    menu_set_status(drive_card ? "SAVING DISK 8 TO EVO SD..." : "SAVING DISK 8 TO TANG SD...", C_WHITE);
    menu_progress = 0;
    menu_draw();
    menu_progress_lo = 0;
    menu_progress_hi = 100;
    drive_progress = menu_progress_part;
    const int r = drive_save_now(0);
    drive_progress = NULL;
    memcpy(menu_status, status, sizeof status);
    menu_status_color = color;
    menu_progress = progress;
    menu_progress_lo = lo;
    menu_progress_hi = hi;
    if (r > 0) drive_retry_at = 0;
    return r > 0;
}

static int drive_flush(void) { return menu_open ? drive_save_menu() : drive_save_now(0) > 0; }

/* Перед сменой или выниманием диска. 1 — можно менять; 0 — сбой записи, диск на месте, текст — в error_text
   (повтор того же действия идёт без записи). */
static int drive_release(void)
{
    if (!drive_unsaved() || drive_flush()) { drive_discard = 0; return 1; }
    if (drive_discard) {
        core->log("c64: drive 8: %s - unsaved writes dropped", drive_file);
        drive_discard = 0;
        return 1;
    }
    drive_discard = 1;
    snprintf(error_text, sizeof error_text, "DISK NOT SAVED: %s. REPEAT TO DROP", drive_why);
    return 0;
}

/* F11: записи — на карту до списка папки. NULL — на карте всё; иначе строка сбоя для меню. */
static const char *menu_save_disk(void)
{
    static char text[OSD_COLS + 1];
    drive_discard = 0;
    if (!drive_unsaved() || drive_save_menu()) return NULL;
    snprintf(text, sizeof text, "DISK NOT SAVED: %s", drive_why);
    return text;
}

/* Окно поверх игры на DRIVE_MSG_MS (только при закрытом меню; снимает drive_tick) */
static void drive_message(const char *text)
{
    if (menu_open) return;
    const unsigned n = (unsigned)strlen(text);
    osd_clear();
    osd_band_rows = 1u << 13;
    osd_put(13, n < OSD_COLS ? (OSD_COLS - n) / 2 : 0, text, C_YELLOW, OSD_COLS);
    osd_flush();
    link_wr(R_OSD_CTRL, 63u << 8 | 1u);
    drive_msg_on = 1;
    drive_msg_until = core->millis() + DRIVE_MSG_MS;
}

/* Фоновая запись (поток слоя, каждый круг): счётчик записей сдвинулся и стоит SAVE_QUIET_MS, дисковод свободен */
static void drive_tick(void)
{
    static uint32_t polled;
    const uint32_t now = core->millis();
    if (drive_msg_on && (menu_open || (int32_t)(now - drive_msg_until) >= 0)) {
        if (!menu_open) link_wr(R_OSD_CTRL, 63u << 8);
        drive_msg_on = 0;
    }
    if (drive_card < 0 || menu_open || now - polled < SAVE_POLL_MS) return;
    polled = now;
    uint32_t w = 0, st = 0;
    if (link_rd(R_DWRITES, &w) != ZM_OK || link_rd(R_DSTAT, &st) != ZM_OK) return;
    if ((uint16_t)w != drive_wlast) { drive_wlast = (uint16_t)w; drive_wtime = now; return; }
    if (drive_wlast == drive_wsaved || (st & (DSTAT_BUSY | DSTAT_DIRTY)) || now - drive_wtime < SAVE_QUIET_MS) return;
    if (drive_retry_at && (int32_t)(now - drive_retry_at) < 0) return;
    if (drive_card == 1 && evo_plugin_old) return;  /* окно «UPDATE VDAC4COR.WMF» уже было; меню F11 скажет снова */
    input_no_menu = 1;                            /* пока пишется — ввод в C64, F11 — после */
    evo_wait_tick = input_poll;
    const int r = drive_save_now(1);
    evo_wait_tick = NULL;
    input_no_menu = 0;
    error_text[0] = 0;
    drive_retry_at = r > 0 ? 0 : (core->millis() + (r < 0 ? 1000u : SAVE_RETRY_MS)) | 1u;
    if (r == 0) {
        char text[OSD_COLS + 1];
        snprintf(text, sizeof text, "DISK 8 NOT SAVED: %s", drive_why);
        drive_message(text);
    }
    if (menu_later) {
        menu_later = 0;
        keys_release_all();
        ja_release_all();
        menu_key(HID_F11);
    }
}

/* Выход в WC: карта Tang — записи на неё; карта Evo — уже нельзя (плагин запросов не исполняет) */
static void drive_leave(void)
{
    if (drive_card == 0) drive_save_now(0);
    else if (drive_card == 1 && drive_unsaved())
        core->log("c64: drive 8: %s - Evo SD writes after the last save are lost at exit", drive_file);
    drive_card = -1;
}
