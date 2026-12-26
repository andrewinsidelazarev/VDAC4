// Меню ядра «ПК 386» (22.12.2026): выбор образа жёсткого диска и компакт-диска, смена диска на ходу, сброс.
//
// Открывается клавишей F11 поверх картинки ПК (окно рисует ПЛИС, pc_osd.sv: 56 знаков на 30 строк).
// Пока меню открыто, клавиши идут ему, а не ПК; сам ПК продолжает работать.
//
// Модуль не знает ни про прошивку ESP, ни про LINK: рисование, список файлов карты и действия ему даёт
// хозяин через таблицу функций. В слое I386.ELF это функции прошивки (esp/main/app.c), в проверке на ПК —
// подставные (tests/menu_host.c). Поэтому меню проверяется без платы.
//
// Образы меню показывает только с карты microSD Tang: доступ к файлу «как к диску» прошивка даёт слоям
// только к ней. Образы на карте Evo и на флешке — дело будущих версий прошивки.
#ifndef PC_MENU_H
#define PC_MENU_H
#include <stdint.h>

#define PC_MENU_NAME 64                 // имя в списке (длиннее — обрезается)
#define PC_MENU_PATH 200                // путь на карте
#define PC_MENU_MAX  160                // файлов и папок в одном списке (остальные не показываются)

typedef struct pc_menu_entry {
    char     name[PC_MENU_NAME];
    uint32_t size;                      // байт
    uint8_t  dir;                       // 1 — папка
} pc_menu_entry_t;

typedef struct pc_menu_host {
    void *ctx;
    // Строка окна: row 0…29, текст до 56 знаков (заглавные латинские, цифры, знаки), цвет 0 — белый,
    // 1 — жёлтый, 2 — голубой, 3 — серый.
    void (*row)(void *ctx, int row, const char *text, int color);
    // Окно: показать или убрать; подсвеченная строка (−1 — нет); строки на подложке и с разделителем (биты).
    void (*show)(void *ctx, int visible, int selected, uint32_t band_rows, uint32_t rule_rows);
    // Список папки карты: папки и файлы с окончанием suffix, начиная с записи skip, не больше cap.
    // Возвращает число записей (0 — больше нет), *more — есть ли ещё; меньше нуля — карта не читается.
    int (*list)(void *ctx, const char *path, const char *suffix, uint32_t skip, pc_menu_entry_t *out, int cap, int *more);
    // Действия; 0 — получилось.
    int (*set_hdd)(void *ctx, const char *path);    // другой образ жёсткого диска: ПК перезапускается
    int (*set_cd)(void *ctx, const char *path);     // вставить образ компакт-диска; NULL — вынуть диск
    void (*reset)(void *ctx);                       // перезапустить ПК
    // Создать образ жёсткого диска: size — 0…3 (70, 250, 500 МБ, 1 ГБ), lang — 0 английский, 1 русский;
    // имя файла — в path (cap байт).
    // 0 — готов и загружается; 1 — готов, но DOS на нём нет; −1 — нет места; −2 — не получилось; −3 — прервано.
    int (*create)(void *ctx, int size, int lang, char *path, int cap);
    // SIZE 0/1/2 = 100/95/90 %. 0 — успех, 1 — не сохранено, -1 — ошибка LINK.
    int (*set_scale)(void *ctx, int scale);
    int (*send_cad)(void *ctx);                    // только клавиши ПК, без сброса платы или ядра
} pc_menu_host_t;

// Клавиши меню (слой переводит в них коды клавиатуры)
enum { PC_KEY_UP = 1, PC_KEY_DOWN, PC_KEY_PGUP, PC_KEY_PGDN, PC_KEY_ENTER, PC_KEY_ESC, PC_KEY_BACK, PC_KEY_MENU, PC_KEY_LEFT, PC_KEY_RIGHT };

typedef struct pc_menu {
    pc_menu_host_t host;
    int  open;                          // окно на экране
    int  screen;                        // 0 — главное меню, 1 — образ диска, 2 — образ компакт-диска, 3 — новый диск: размер,
                                        // 4 — новый диск: язык
    int  size;                          // новый диск: выбранный размер
    int  lang;                          // новый диск: 0 — английский, 1 — русский
    int  scale_count;                   // 0 = фиксированный, 2 = 100/95, 3 = 100/95/90
    int  scale;                         // выбранный размер картинки
    int  item;                          // строка главного меню
    char hdd[PC_MENU_PATH], cd[PC_MENU_PATH];       // что подключено сейчас (пустая строка — ничего)
    char path[PC_MENU_PATH];            // открытая папка
    char note[60];                      // сообщение внизу окна
    int  count, top, cursor;            // список: записей, первая на экране, выбранная
    pc_menu_entry_t list[PC_MENU_MAX];
} pc_menu_t;

int pc_menu_scale_count(uint32_t version);
void pc_menu_init(pc_menu_t *m, const pc_menu_host_t *host, uint32_t version);
// Что подключено сейчас — для строк главного меню (NULL или "" — ничего).
void pc_menu_set_images(pc_menu_t *m, const char *hdd, const char *cd);
void pc_menu_open(pc_menu_t *m);
void pc_menu_close(pc_menu_t *m);
void pc_menu_key(pc_menu_t *m, int key);

#endif
