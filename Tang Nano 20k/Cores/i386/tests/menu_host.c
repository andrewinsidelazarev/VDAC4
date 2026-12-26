// Проверка меню ядра «ПК 386» на ПК (22.12.2026): esp/main/pc_menu.c с подставной картой и подставным окном.
// Карта — маленькое дерево папок в памяти; окно — 30 строк текста, которые меню «рисует». Проверяется ход по
// меню клавишами, список файлов порциями (как отдаёт карта), выбор образов, отказ карты и подсказки.
// Запуск — python tests/run_host.py menu
#include <stdio.h>
#include <string.h>
#include "pc_menu.h"

static int checks = 0, errors = 0;
#define CHECK(what, got, want) do { checks++; if ((long long)(got) != (long long)(want)) { errors++; \
    printf("ОШИБКА: %s: получено %lld, ждали %lld\n", what, (long long)(got), (long long)(want)); } } while (0)
#define HAS(what, r, text) do { checks++; if (!strstr(screen[r], text)) { errors++; \
    printf("ОШИБКА: %s: в строке %d «%s» нет «%s»\n", what, r, screen[r], text); } } while (0)

// ---- подставное окно
static char screen[30][64];
static int color[30], visible, selected;
static void h_row(void *c, int r, const char *text, int col) { (void)c; snprintf(screen[r], sizeof screen[r], "%s", text); color[r] = col; }
static void h_show(void *c, int vis, int sel, uint32_t band, uint32_t rule) { (void)c; (void)band; (void)rule; visible = vis; selected = sel; }

// ---- подставная карта: папка, имя, размер, признак папки
static const struct { const char *dir, *name; uint32_t size; int is_dir; } card[] = {
    {"/PC", "GAMES", 0, 1}, {"/PC", "BIOS.ROM", 65536, 0}, {"/PC", "HDD.IMG", 33554432, 0},
    {"/PC", "dos622.img", 2097152, 0}, {"/PC", "FREEDOS.ISO", 240000000, 0},
    {"/PC/GAMES", "DOOM.IMG", 104857600, 0}, {"/PC/GAMES", "CD1.ISO", 681574400, 0},
    {"/", "PC", 0, 1}, {"/", "CORES", 0, 1},
};
static int card_broken = 0, list_calls = 0;
static int ends(const char *name, const char *suffix) {
    const size_t n = strlen(name), s = strlen(suffix);
    if (n < s) return 0;
    for (size_t i = 0; i < s; i++) { char a = name[n - s + i], b = suffix[i]; if (a >= 'A' && a <= 'Z') a += 32; if (a != b) return 0; }
    return 1;
}
static int h_list(void *c, const char *path, const char *suffix, uint32_t skip, pc_menu_entry_t *out, int cap, int *more) {
    (void)c;
    list_calls++;
    if (card_broken) return -1;
    int n = 0;
    uint32_t seen = 0;
    *more = 0;
    if (!strcmp(path, "/MANY")) {                       // папка с сорока образами: карта отдаёт их по 16
        for (uint32_t i = skip; i < 40; i++) {
            if (n == cap) { *more = 1; break; }
            snprintf(out[n].name, sizeof out[n].name, "DISK%02u%s", (unsigned)i, suffix);
            out[n].size = 1048576; out[n].dir = 0; n++;
        }
        return n;
    }
    for (unsigned i = 0; i < sizeof card / sizeof card[0]; i++) {
        if (strcmp(card[i].dir, path) || (!card[i].is_dir && !ends(card[i].name, suffix))) continue;
        if (seen++ < skip) continue;
        if (n == cap) { *more = 1; break; }
        snprintf(out[n].name, sizeof out[n].name, "%s", card[i].name);
        out[n].size = card[i].size; out[n].dir = (uint8_t)card[i].is_dir; n++;
    }
    return n;
}

// ---- подставные действия
static char got_hdd[200], got_cd[200];
static int hdd_calls, cd_calls, eject_calls, reset_calls, refuse;
static int h_set_hdd(void *c, const char *path) { (void)c; hdd_calls++; if (refuse) return -1; snprintf(got_hdd, sizeof got_hdd, "%s", path); return 0; }
static int h_set_cd(void *c, const char *path) {
    (void)c;
    if (!path) { eject_calls++; got_cd[0] = 0; return 0; }
    cd_calls++;
    if (refuse) return -1;
    snprintf(got_cd, sizeof got_cd, "%s", path);
    return 0;
}
static int cad_calls, cad_status;
static int h_cad(void *ctx) { (void)ctx; cad_calls++; return cad_status; }
static void h_reset(void *c) { (void)c; reset_calls++; }
static int create_calls, create_size, create_lang, create_result;
static int h_create(void *c, int size, int lang, char *path, int cap) {
    (void)c;
    create_calls++; create_size = size; create_lang = lang;
    snprintf(path, (size_t)cap, "/PC/DISK1.IMG");
    HAS("во время создания видно «ждите»", 27, "PLEASE WAIT");
    return create_result;
}

static pc_menu_t menu;
static int scale_value, scale_result;
static int h_scale(void *ctx, int n) { (void)ctx; scale_value = n; return scale_result; }
static void keys(const int *k, int n) { for (int i = 0; i < n; i++) pc_menu_key(&menu, k[i]); }
#define KEYS(...) do { const int k_[] = {__VA_ARGS__}; keys(k_, (int)(sizeof k_ / sizeof k_[0])); } while (0)

int main(void) {
    const pc_menu_host_t host = {NULL, h_row, h_show, h_list, h_set_hdd, h_set_cd, h_reset, h_create, h_scale, h_cad};
    pc_menu_init(&menu, &host, 0x080F0000u);
    pc_menu_set_images(&menu, "/PC/HDD.IMG", "");

    // клавиши до открытия меню не действуют
    KEYS(PC_KEY_ENTER, PC_KEY_DOWN);
    CHECK("закрытое меню не рисует", visible, 0);

    // главное меню
    pc_menu_open(&menu);
    CHECK("меню открыто", visible, 1);
    CHECK("подсвечена строка диска", selected, 2);
    HAS("шапка", 0, "PC 386");
    HAS("строка диска", 2, "HDD.IMG");
    HAS("привод пуст", 3, "EMPTY");
    CHECK("пункт «вынуть диск» серый, пока привод пуст", color[4], 3);
    HAS("подсказка", 28, "F11");
    KEYS(PC_KEY_UP);
    CHECK("вверх с первой строки — на последнюю", selected, 8);
    HAS("размер по умолчанию", 8, "100%");
    KEYS(PC_KEY_RIGHT);
    CHECK("95 процентов", scale_value, 1);
    HAS("95 процентов", 8, "95%");
    KEYS(PC_KEY_ENTER);
    CHECK("90 процентов", scale_value, 2);
    HAS("90 процентов", 8, "90%");
    KEYS(PC_KEY_RIGHT);
    CHECK("100 процентов", scale_value, 0);
    scale_result = -1;
    KEYS(PC_KEY_LEFT);
    CHECK("ошибка LINK", menu.scale, 0);
    HAS("ошибка LINK", 27, "LINK ERROR");
    scale_result = 1;
    KEYS(PC_KEY_LEFT);
    CHECK("ошибка сохранения", menu.scale, 2);
    HAS("ошибка сохранения", 27, "NOT SAVED");
    scale_result = 0;
    KEYS(PC_KEY_RIGHT);
    CHECK("масштаб не сбрасывает машину", reset_calls, 0);
    KEYS(PC_KEY_DOWN, PC_KEY_DOWN);
    CHECK("вниз по кругу", selected, 3);

    // выбор образа компакт-диска: в списке папки и только файлы .iso
    KEYS(PC_KEY_ENTER);
    HAS("шапка списка", 0, "CD-ROM IMAGE");
    HAS("папка по умолчанию", 1, "/PC");
    HAS("первая запись — папка", 4, "[GAMES]");
    HAS("вторая — образ", 5, "FREEDOS.ISO");
    HAS("размер в мегабайтах", 5, "228 MB");
    CHECK("образов диска в списке ISO нет", menu.count, 2);
    CHECK("подсвечена первая запись", selected, 4);
    // в папку и выбор образа
    KEYS(PC_KEY_ENTER);
    HAS("вошли в папку", 1, "/PC/GAMES");
    HAS("образ в папке", 4, "CD1.ISO");
    KEYS(PC_KEY_ENTER);
    CHECK("образ вставлен: вызов", cd_calls, 1);
    CHECK("образ вставлен: путь", strcmp(got_cd, "/PC/GAMES/CD1.ISO"), 0);
    HAS("после выбора — главное меню с именем", 3, "CD1.ISO");
    HAS("сообщение", 27, "CD INSERTED");
    CHECK("меню осталось открытым", visible, 1);
    CHECK("пункт «вынуть диск» теперь белый", color[4], 0);

    // вынуть диск
    KEYS(PC_KEY_DOWN, PC_KEY_ENTER);
    CHECK("диск вынут: вызов", eject_calls, 1);
    HAS("привод снова пуст", 3, "EMPTY");
    HAS("сообщение о выемке", 27, "EJECTED");

    // выбор образа диска: начинаем с папки подключённого образа, имена без учёта регистра
    KEYS(PC_KEY_UP, PC_KEY_UP, PC_KEY_ENTER);
    HAS("шапка списка дисков", 0, "HARD DISK IMAGE");
    CHECK("папка, образ и ещё образ", menu.count, 3);
    HAS("образ со строчными буквами в имени", 6, "dos622.img");
    HAS("размер в килобайтах", 6, "2048 KB");
    // отказ открыть образ
    refuse = 1;
    KEYS(PC_KEY_DOWN, PC_KEY_ENTER);
    HAS("отказ: сообщение", 27, "CANNOT BE OPENED");
    CHECK("отказ: меню открыто", visible, 1);
    refuse = 0;
    KEYS(PC_KEY_ENTER);
    CHECK("диск выбран: путь", strcmp(got_hdd, "/PC/HDD.IMG"), 0);
    CHECK("диск выбран: два обращения (отказ и успех)", hdd_calls, 2);
    CHECK("после смены диска меню закрыто", visible, 0);

    // назад по папкам: из /PC в корень карты, из корня — в главное меню
    pc_menu_open(&menu);
    KEYS(PC_KEY_ENTER, PC_KEY_BACK);
    HAS("корень карты", 1, "TANG SD:/");
    CHECK("в корне две папки", menu.count, 2);
    KEYS(PC_KEY_BACK);
    HAS("из корня — в главное меню", 2, "HARD DISK C:");
    // Esc из списка — в главное меню, Esc из главного — закрыть
    KEYS(PC_KEY_ENTER, PC_KEY_ESC);
    HAS("Esc из списка", 2, "HARD DISK C:");
    KEYS(PC_KEY_ESC);
    CHECK("Esc из главного меню закрывает", visible, 0);

    // длинный список: карта отдаёт по 16 записей, меню собирает все и листает
    pc_menu_open(&menu);
    pc_menu_set_images(&menu, "/MANY/DISK00.img", "");
    list_calls = 0;
    KEYS(PC_KEY_ENTER);
    CHECK("собрано сорок записей", menu.count, 40);
    CHECK("три обращения к карте", list_calls, 3);
    HAS("первая на экране", 4, "DISK00");
    KEYS(PC_KEY_PGDN);
    CHECK("страница вниз: курсор", menu.cursor, 23);
    HAS("страница вниз: первая строка", 4, "DISK01");
    KEYS(PC_KEY_PGDN, PC_KEY_PGDN);
    CHECK("дальше конца не уходит", menu.cursor, 39);
    HAS("последняя запись внизу", 26, "DISK39");
    KEYS(PC_KEY_PGUP, PC_KEY_PGUP, PC_KEY_UP);
    CHECK("страница вверх до начала", menu.cursor, 0);
    // F11 закрывает с любого экрана
    KEYS(PC_KEY_MENU);
    CHECK("F11 закрывает меню из списка", visible, 0);

    // карта не читается
    pc_menu_open(&menu);
    card_broken = 1;
    KEYS(PC_KEY_ENTER);
    HAS("отказ карты", 27, "CANNOT BE READ");
    card_broken = 0;
    KEYS(PC_KEY_ESC);

    // новый диск: выбор размера, отказ, успех — и курсор сразу на выборе диска
    KEYS(PC_KEY_DOWN, PC_KEY_DOWN, PC_KEY_DOWN, PC_KEY_ENTER);
    HAS("экран нового диска", 0, "NEW HARD DISK"); HAS("размер", 3, "250 MB");
    HAS("размер 1 ГБ", 5, "1 GB");
    create_result = -1; KEYS(PC_KEY_DOWN, PC_KEY_ENTER);
    CHECK("размер выбран — диск ещё не создаётся", create_calls, 0); HAS("экран языка", 0, "250 MB - LANGUAGE");
    HAS("язык: русский", 3, "RUSSIAN"); CHECK("язык: курсор на английском", selected, 2);
    KEYS(PC_KEY_DOWN, PC_KEY_ENTER);
    CHECK("создание: размер", create_size, 1); CHECK("создание: русский", create_lang, 1); HAS("нет места", 27, "NOT ENOUGH SPACE");
    KEYS(PC_KEY_ESC);
    HAS("назад к размеру", 3, "250 MB");
    create_result = 0; KEYS(PC_KEY_UP, PC_KEY_ENTER, PC_KEY_UP, PC_KEY_ENTER);
    CHECK("создание: вызовов", create_calls, 2); CHECK("создание: 70 МБ", create_size, 0); CHECK("создание: английский", create_lang, 0);
    HAS("готово: имя", 27, "DISK1.IMG IS READY"); CHECK("готово: курсор на выборе диска", selected, 2);

    // сброс ПК
    KEYS(PC_KEY_DOWN, PC_KEY_DOWN, PC_KEY_DOWN, PC_KEY_DOWN, PC_KEY_ENTER);
    CHECK("сброс: вызов", reset_calls, 1);
    CHECK("после сброса меню закрыто", visible, 0);

    // строки не длиннее окна и только знаки шрифта окна (20h…5Fh) либо строчные латинские: слой сделает их заглавными
    pc_menu_open(&menu);
    int bad = 0;
    for (int r = 0; r < 30; r++) {
        if (strlen(screen[r]) > 56) bad++;
        for (const char *p = screen[r]; *p; p++) if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7e) bad++;
    }
    CHECK("строки помещаются в окно", bad, 0);
    // знака «*» в текстах быть не должно: в шрифте окна на его месте стрелка
    menu.item = 0;
    int stars = 0;
    for (int r = 0; r < 30; r++) if (strchr(screen[r], '*')) stars++;
    KEYS(PC_KEY_ENTER);
    for (int r = 0; r < 30; r++) if (strchr(screen[r], '*')) stars++;
    CHECK("в текстах меню нет звёздочек", stars, 0);

    CHECK("0.13.1 fixed", pc_menu_scale_count(0x080D0001u), 0);
    CHECK("0.13.2 fixed", pc_menu_scale_count(0x080D0002u), 0);
    CHECK("0.16 fixed", pc_menu_scale_count(0x08100000u), 0);
    CHECK("0.14 legacy", pc_menu_scale_count(0x080E0000u), 3);
    // Следующие сборки ветки 0.13 тоже умеют два размера: меню не должно зависеть от точного номера 0.13.3.
    CHECK("0.13.3 two sizes", pc_menu_scale_count(0x080D0003u), 2);
    CHECK("0.13.4 two sizes", pc_menu_scale_count(0x080D0004u), 2);
    CHECK("0.13 last two sizes", pc_menu_scale_count(0x080DFFFFu), 2);
    pc_menu_init(&menu, &host, 0x080D0004u);
    pc_menu_open(&menu);
    KEYS(PC_KEY_UP);
    CHECK("0.13.4 menu", selected, 8);
    HAS("0.13.4 default", 8, "95%");
    pc_menu_init(&menu, &host, 0x080D0003u);
    pc_menu_open(&menu);
    KEYS(PC_KEY_UP);
    CHECK("0.13.3 menu", selected, 8);
    HAS("LG default", 8, "95%");
    KEYS(PC_KEY_RIGHT);
    CHECK("0.13.3 right", scale_value, 0);
    HAS("0.13.3 right", 8, "100%");
    KEYS(PC_KEY_RIGHT);
    CHECK("0.13.3 right wrap", scale_value, 1);
    KEYS(PC_KEY_LEFT);
    CHECK("0.13.3 left", scale_value, 0);
    KEYS(PC_KEY_LEFT);
    CHECK("0.13.3 left wrap", scale_value, 1);
    KEYS(PC_KEY_ENTER);
    CHECK("0.13.3 enter", scale_value, 0);
    KEYS(PC_KEY_MENU);
    pc_menu_open(&menu);
    HAS("0.13.3 reopen", 8, "100%");
    scale_result = -1;
    KEYS(PC_KEY_RIGHT);
    HAS("0.13.3 LINK error", 8, "100%");
    scale_result = 1;
    KEYS(PC_KEY_ENTER);
    HAS("0.13.3 save error", 8, "95%");
    HAS("0.13.3 save error message", 27, "NOT SAVED");
    pc_menu_init(&menu, &host, 0x080D0002u);
    menu.item = 0;
    pc_menu_open(&menu);
    KEYS(PC_KEY_UP);
    CHECK("на старом ядре нет SIZE", selected, 7);
    HAS("старое ядро, отправка клавиш", 7, "SEND CTRL+ALT+DEL");
    pc_menu_init(&menu, &host, 0x080D0004u);
    pc_menu_open(&menu);
    KEYS(PC_KEY_UP, PC_KEY_UP, PC_KEY_LEFT, PC_KEY_RIGHT);
    CHECK("CAD выбран", selected, 7);
    CHECK("стрелки без отправки", cad_calls, 0);
    HAS("CAD виден", 7, "SEND CTRL+ALT+DEL");
    HAS("RESET PC отдельно", 6, "RESET PC");
    cad_status = -1;
    KEYS(PC_KEY_ENTER);
    CHECK("очередь занята", visible, 1);
    HAS("сообщение", 27, "KEYBOARD BUSY");
    cad_status = 0;
    KEYS(PC_KEY_ENTER);
    CHECK("попытка и успешная отправка", cad_calls, 2);
    CHECK("закрытие после отправки", visible, 0);
    CHECK("без аппаратного сброса", reset_calls, 1);
    if (errors) printf("FAIL menu_host: ошибок %d из %d проверок\n", errors, checks);
    else printf("PASS menu_host: %d проверок\n", checks);
    return errors ? 1 : 0;
}
