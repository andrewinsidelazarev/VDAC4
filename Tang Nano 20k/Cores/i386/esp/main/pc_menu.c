// Меню ядра «ПК 386». Описание — в pc_menu.h.
//
// Окно — 30 строк по 56 знаков. Строка 0 — шапка, строка 28 — подсказка по клавишам (обе на подложке),
// строка 27 — сообщение. Главное меню занимает строки 2…8, список файлов — строки 4…26.
// Новый диск создаётся в два шага: сначала размер, потом язык (английский или русский).
// Знака «*» в текстах нет: в шрифте окна на его месте стрелка.
#include "pc_menu.h"
#include <stdio.h>
#include <string.h>

#define ROWS 30
#define COLS 56
#define LIST_ROW 4                      // первая строка списка файлов (строка 2 — разделитель, 3 — пустая)
#define LIST_ROWS 23                    // строк списка на экране
#define HELP_ROW 28
#define NOTE_ROW 27
enum { S_MAIN, S_HDD, S_CD, S_NEW, S_LANG };
enum { I_HDD, I_CD, I_EJECT, I_NEW, I_RESET, I_CAD, I_SCALE, I_COUNT };
#define SIZES 4
static const char *const size_text[SIZES] = {"70 MB", "250 MB", "500 MB", "1 GB"};

static void row(pc_menu_t *m, int r, const char *text, int color) { m->host.row(m->host.ctx, r, text, color); }

// Имя файла из пути: то, что после последней косой черты.
static const char *leaf(const char *path) {
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void draw_main(pc_menu_t *m) {
    char line[COLS + 8];
    for (int r = 0; r < ROWS; r++) row(m, r, "", 0);
    row(m, 0, " PC 386 - VDAC4", 0);
    snprintf(line, sizeof line, " HARD DISK C:  %.38s", m->hdd[0] ? leaf(m->hdd) : "- NONE -");
    row(m, 2 + I_HDD, line, 0);
    snprintf(line, sizeof line, " CD-ROM    D:  %.38s", m->cd[0] ? leaf(m->cd) : "- EMPTY -");
    row(m, 2 + I_CD, line, 0);
    row(m, 2 + I_EJECT, " EJECT CD", m->cd[0] ? 0 : 3);
    row(m, 2 + I_NEW, " NEW HARD DISK", 0);
    row(m, 2 + I_RESET, " RESET PC", 0);
    row(m, 2 + I_CAD, " SEND CTRL+ALT+DEL", 0);
    if (m->host.set_scale) {
        snprintf(line, sizeof line, " SIZE          %d%%   <  >", 100 - 5 * m->scale);
        row(m, 2 + I_SCALE, line, 0);
    }
    row(m, 10, " IMAGES ARE TAKEN FROM THE TANG SD CARD", 3);
    row(m, 11, " HARD DISK - .IMG FILES, CD-ROM - .ISO FILES", 3);
    row(m, NOTE_ROW, m->note, 1);
    row(m, HELP_ROW, " ENTER - SELECT   ESC, F11 - CLOSE   F12 - EXIT TO WC", 2);
    m->host.show(m->host.ctx, 1, 2 + m->item, 1u << 0 | 1u << HELP_ROW, 1u << 9);
}

static void draw_new(pc_menu_t *m) {
    char line[COLS + 8];
    for (int r = 0; r < ROWS; r++) row(m, r, "", 0);
    row(m, 0, " NEW HARD DISK", 0);
    for (int i = 0; i < SIZES; i++) { snprintf(line, sizeof line, " %s", size_text[i]); row(m, 2 + i, line, 0); }
    row(m, 8, " A NEW .IMG FILE IS MADE IN THE PC FOLDER OF THE CARD.", 3);
    row(m, 9, " DOS AND DOS NAVIGATOR ARE INSTALLED FROM THE DISC", 3);
    row(m, 10, " PC/I386.ISO, SO THE NEW DISK BOOTS. WITHOUT THAT FILE", 3);
    row(m, 11, " DOS IS COPIED FROM THE PRESENT DISK C:.", 3);
    row(m, NOTE_ROW, m->note, 1);
    row(m, HELP_ROW, " ENTER - NEXT   ESC - BACK", 2);
    m->host.show(m->host.ctx, 1, 2 + m->size, 1u << 0 | 1u << HELP_ROW, 1u << 6);
}

// Второй шаг нового диска: язык. Русский — это DOS Navigator и сообщения DOS по-русски и русская раскладка клавиатуры.
static void draw_lang(pc_menu_t *m) {
    char line[COLS + 8];
    for (int r = 0; r < ROWS; r++) row(m, r, "", 0);
    snprintf(line, sizeof line, " NEW HARD DISK %s - LANGUAGE", size_text[m->size]);
    row(m, 0, line, 0);
    row(m, 2, " ENGLISH", 0);
    row(m, 3, " RUSSIAN", 0);
    row(m, 6, " RUSSIAN: DOS NAVIGATOR AND DOS MESSAGES IN RUSSIAN,", 3);
    row(m, 7, " AND THE RUSSIAN KEYBOARD LAYOUT:", 3);
    row(m, 8, " CTRL + SHIFT SWITCHES RUSSIAN AND LATIN LETTERS.", 3);
    row(m, NOTE_ROW, m->note, 1);
    row(m, HELP_ROW, " ENTER - CREATE   ESC - BACK", 2);
    m->host.show(m->host.ctx, 1, 2 + m->lang, 1u << 0 | 1u << HELP_ROW, 1u << 4);
}

static void draw_list(pc_menu_t *m) {
    char line[COLS + 8];
    for (int r = 0; r < ROWS; r++) row(m, r, "", 0);
    row(m, 0, m->screen == S_HDD ? " SELECT A HARD DISK IMAGE (.IMG)" : " SELECT A CD-ROM IMAGE (.ISO)", 0);
    snprintf(line, sizeof line, " TANG SD:%.44s", m->path);
    row(m, 1, line, 2);
    if (m->count == 0) row(m, LIST_ROW, " NO IMAGES IN THIS FOLDER", 3);
    for (int i = 0; i < LIST_ROWS && m->top + i < m->count; i++) {
        const pc_menu_entry_t *e = &m->list[m->top + i];
        if (e->dir) snprintf(line, sizeof line, " [%.40s]", e->name);
        else if (e->size >= 10u * 1024 * 1024) snprintf(line, sizeof line, " %-40.40s %7u MB", e->name, (unsigned)(e->size >> 20));
        else snprintf(line, sizeof line, " %-40.40s %7u KB", e->name, (unsigned)((e->size + 1023) >> 10));
        row(m, LIST_ROW + i, line, e->dir ? 1 : 0);
    }
    row(m, NOTE_ROW, m->note, 1);
    row(m, HELP_ROW, " ENTER - OPEN   BACKSPACE - FOLDER UP   ESC - BACK", 2);
    m->host.show(m->host.ctx, 1, m->count ? LIST_ROW + m->cursor - m->top : -1, 1u << 0 | 1u << HELP_ROW, 1u << 2);
}

static void draw(pc_menu_t *m) {
    if (m->screen == S_MAIN) draw_main(m); else if (m->screen == S_NEW) draw_new(m); else if (m->screen == S_LANG) draw_lang(m); else draw_list(m);
}

// Прочитать папку m->path целиком (карта отдаёт её порциями).
static void load(pc_menu_t *m) {
    const char *suffix = m->screen == S_HDD ? ".img" : ".iso";
    m->count = m->top = m->cursor = 0;
    m->note[0] = 0;
    for (int more = 1; more && m->count < PC_MENU_MAX; ) {
        const int cap = PC_MENU_MAX - m->count < 16 ? PC_MENU_MAX - m->count : 16;
        const int n = m->host.list(m->host.ctx, m->path, suffix, (uint32_t)m->count, &m->list[m->count], cap, &more);
        if (n < 0) { snprintf(m->note, sizeof m->note, " THE CARD CANNOT BE READ"); break; }
        if (n == 0) break;
        m->count += n;
    }
}

static void enter_list(pc_menu_t *m, int screen) {
    m->screen = screen;
    // начать с папки, где лежит подключённый образ; ничего не подключено — с папки PC
    const char *now = screen == S_HDD ? m->hdd : m->cd;
    const char *cut = now[0] ? strrchr(now, '/') : NULL;
    if (cut && cut != now) snprintf(m->path, sizeof m->path, "%.*s", (int)(cut - now), now);
    else if (cut) strcpy(m->path, "/");
    else strcpy(m->path, "/PC");
    load(m);
    draw(m);
}

static void to_main(pc_menu_t *m) { m->screen = S_MAIN; draw(m); }

static void move(pc_menu_t *m, int delta) {
    if (m->count == 0) return;
    m->cursor += delta;
    if (m->cursor < 0) m->cursor = 0;
    if (m->cursor > m->count - 1) m->cursor = m->count - 1;
    if (m->cursor < m->top) m->top = m->cursor;
    if (m->cursor >= m->top + LIST_ROWS) m->top = m->cursor - LIST_ROWS + 1;
    draw(m);
}

static void list_key(pc_menu_t *m, int key) {
    if (key == PC_KEY_UP) move(m, -1);
    else if (key == PC_KEY_DOWN) move(m, 1);
    else if (key == PC_KEY_PGUP) move(m, -LIST_ROWS);
    else if (key == PC_KEY_PGDN) move(m, LIST_ROWS);
    else if (key == PC_KEY_ESC) { m->note[0] = 0; to_main(m); }
    else if (key == PC_KEY_BACK) {
        char *cut = strrchr(m->path, '/');
        if (!cut || !m->path[1]) { m->note[0] = 0; to_main(m); return; }     // выше корня карты — назад в меню
        if (cut == m->path) m->path[1] = 0; else *cut = 0;
        load(m);
        draw(m);
    } else if (key == PC_KEY_ENTER && m->count) {
        const pc_menu_entry_t *e = &m->list[m->cursor];
        char full[PC_MENU_PATH];
        const size_t path_len = strlen(m->path), name_len = strlen(e->name);
        if (path_len + name_len + 2 > sizeof full) { snprintf(m->note, sizeof m->note, " THE PATH IS TOO LONG"); draw(m); return; }
        // путь папки, косая черта (у корня «/» она уже есть) и имя
        size_t at = path_len;
        memcpy(full, m->path, path_len);
        if (m->path[1]) full[at++] = '/';
        memcpy(full + at, e->name, name_len + 1);
        if (e->dir) { strcpy(m->path, full); load(m); draw(m); return; }
        if (m->screen == S_HDD) {
            if (m->host.set_hdd(m->host.ctx, full) != 0) { snprintf(m->note, sizeof m->note, " THE IMAGE CANNOT BE OPENED"); draw(m); return; }
            strcpy(m->hdd, full);
            pc_menu_close(m);                   // ПК перезапущен с новым диском: меню больше не нужно
        } else {
            if (m->host.set_cd(m->host.ctx, full) != 0) { snprintf(m->note, sizeof m->note, " THE IMAGE CANNOT BE OPENED"); draw(m); return; }
            strcpy(m->cd, full);
            snprintf(m->note, sizeof m->note, " CD INSERTED");
            to_main(m);
        }
    }
}

static void new_key(pc_menu_t *m, int key) {
    if (key == PC_KEY_UP || key == PC_KEY_DOWN) { m->size = (m->size + (key == PC_KEY_UP ? SIZES - 1 : 1)) % SIZES; m->note[0] = 0; draw(m); }
    else if (key == PC_KEY_ESC || key == PC_KEY_BACK) { m->note[0] = 0; to_main(m); }
    else if (key == PC_KEY_ENTER) { m->note[0] = 0; m->screen = S_LANG; draw(m); }      // размер выбран — к языку
}

static void lang_key(pc_menu_t *m, int key) {
    if (key == PC_KEY_UP || key == PC_KEY_DOWN) { m->lang = !m->lang; m->note[0] = 0; draw(m); }
    else if (key == PC_KEY_ESC || key == PC_KEY_BACK) { m->note[0] = 0; m->screen = S_NEW; draw(m); }
    else if (key == PC_KEY_ENTER) {
        char path[PC_MENU_PATH] = "";
        snprintf(m->note, sizeof m->note, " CREATING THE DISK, PLEASE WAIT");
        draw(m);
        const int r = m->host.create(m->host.ctx, m->size, m->lang, path, sizeof path);
        if (r == 0) snprintf(m->note, sizeof m->note, " %.20s IS READY: SELECT IT AS HARD DISK C:", leaf(path));
        else if (r == 1) snprintf(m->note, sizeof m->note, " %.20s IS READY, BUT WITHOUT DOS", leaf(path));
        else if (r == -1) snprintf(m->note, sizeof m->note, " NOT ENOUGH SPACE ON THE CARD");
        else if (r == -3) snprintf(m->note, sizeof m->note, " INTERRUPTED");
        else snprintf(m->note, sizeof m->note, " THE DISK WAS NOT CREATED: CARD ERROR");
        if (r >= 0) { m->item = I_HDD; to_main(m); } else draw(m);
    }
}

static void main_key(pc_menu_t *m, int key) {
    const int count = m->host.set_scale ? I_COUNT : I_SCALE;
    if (key == PC_KEY_UP) { m->item = (m->item + count - 1) % count; m->note[0] = 0; draw(m); }
    else if (key == PC_KEY_DOWN) { m->item = (m->item + 1) % count; m->note[0] = 0; draw(m); }
    else if (key == PC_KEY_ESC) pc_menu_close(m);
    else if (m->item == I_SCALE && m->host.set_scale &&
             (key == PC_KEY_LEFT || key == PC_KEY_RIGHT || key == PC_KEY_ENTER)) {
        const int n = m->scale_count;
        const int next = (m->scale + (key == PC_KEY_LEFT ? n - 1 : 1)) % n;
        const int result = m->host.set_scale(m->host.ctx, next);
        if (result >= 0) m->scale = next;
        snprintf(m->note, sizeof m->note, "%s", result < 0 ? " SIZE IS UNCHANGED - LINK ERROR" :
                 result > 0 ? " SIZE CHANGED BUT NOT SAVED" : "");
        draw(m);
    }
    else if (key == PC_KEY_ENTER) {
        if (m->item == I_HDD) enter_list(m, S_HDD);
        else if (m->item == I_CD) enter_list(m, S_CD);
        else if (m->item == I_EJECT) {
            if (m->cd[0] && m->host.set_cd(m->host.ctx, NULL) == 0) { m->cd[0] = 0; snprintf(m->note, sizeof m->note, " CD EJECTED"); }
            draw(m);
        } else if (m->item == I_NEW) { m->note[0] = 0; m->screen = S_NEW; draw(m); }
        else if (m->item == I_RESET) { m->host.reset(m->host.ctx); pc_menu_close(m); }
        else if (m->item == I_CAD) {
            if (m->host.send_cad && m->host.send_cad(m->host.ctx) == 0) pc_menu_close(m);
            else { snprintf(m->note, sizeof m->note, " KEYBOARD BUSY - TRY AGAIN"); draw(m); }
        }
    }
}

// Сколько размеров картинки умеет ядро. Номер версии приходит из ядра одним 32-битным словом. Старший байт — личность
// (08 — «ПК 386»), следующий — ветка, два младших — номер сборки в ней. 0x080D0003 — это 0.13.3: 0Dh = 13.
// 0.13.1 и 0.13.2 работают с фиксированным окном. С 0.13.3 вся ветка 0.13 умеет 100 и 95 %, поэтому здесь диапазон:
// с точным номером пункт SIZE пропал бы уже в 0.13.4. У 0.14 и 0.15 размеров три, у 0.16 фиксированное DMT.
int pc_menu_scale_count(uint32_t version) {
    if (version >= 0x080D0003u && version < 0x080E0000u) return 2;
    if (version >= 0x080E0000u && version < 0x08100000u) return 3;
    return 0;
}

void pc_menu_init(pc_menu_t *m, const pc_menu_host_t *host, uint32_t version) {
    memset(m, 0, sizeof *m);
    m->host = *host;
    m->scale_count = pc_menu_scale_count(version);
    if (!m->scale_count) m->host.set_scale = NULL;
    m->scale = m->scale_count == 2 ? 1 : 0;
}

void pc_menu_set_images(pc_menu_t *m, const char *hdd, const char *cd) {
    snprintf(m->hdd, sizeof m->hdd, "%s", hdd ? hdd : "");
    snprintf(m->cd, sizeof m->cd, "%s", cd ? cd : "");
}

void pc_menu_open(pc_menu_t *m) {
    m->open = 1;
    m->screen = S_MAIN;
    m->note[0] = 0;
    draw(m);
}

void pc_menu_close(pc_menu_t *m) {
    m->open = 0;
    m->host.show(m->host.ctx, 0, -1, 0, 0);
}

void pc_menu_key(pc_menu_t *m, int key) {
    if (!m->open) return;
    if (key == PC_KEY_MENU) { pc_menu_close(m); return; }       // F11 закрывает меню с любого экрана
    if (m->screen == S_MAIN) main_key(m, key); else if (m->screen == S_NEW) new_key(m, key);
    else if (m->screen == S_LANG) lang_key(m, key); else list_key(m, key);
}
