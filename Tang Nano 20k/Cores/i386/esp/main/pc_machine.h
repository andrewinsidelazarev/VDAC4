// Машина ПК со стороны ESP (22.12.2026): обмен с ядром по LINK и все устройства, которые живут на ESP.
//
// Этот модуль не знает, как устроена прошивка ESP: всё, что ему нужно, — две функции «прочитать слова LINK»
// и «записать слова LINK». В слое I386.ELF это функции прошивки, в модели на ПК (sim/) — QSPI модели ядра.
// Поэтому один и тот же код проверяется на ПК и работает на плате.
//
// Номера слов LINK — в начале fpga/pc_link.sv. Адрес для функций обмена — байтовый (номер слова × 4).
#ifndef PC_MACHINE_H
#define PC_MACHINE_H
#include "pc_hw.h"
#include "pc_ide.h"
#include "pc_kbc.h"
#include "pc_cmos.h"
#include "pc_sound.h"
#include "pc_sb.h"
#include "pc_net.h"

typedef struct pc_link_io {
    void *ctx;
    int (*read)(void *ctx, uint32_t addr, uint32_t *words, uint32_t count);          // 0 — успех
    int (*write)(void *ctx, uint32_t addr, const uint32_t *words, uint32_t count);
} pc_link_io_t;

typedef struct pc_machine {
    pc_link_io_t io;
    pc_hw_t   hw;               // связь устройств с машиной — через LINK
    pc_ide_t  ide;
    pc_kbc_t  kbc;
    pc_cmos_t cmos;
    pc_sound_t *snd;            // куда складывать звук (NULL — звука нет)
    pc_sb_t   sb;               // Sound Blaster и DMA
    pc_net_t *net;              // сетевая карта (NULL — её нет, порты пустые)
    uint64_t  now8;             // время машины, единицы 8 мкс (развёрнуто из 24 бит регистра 5Bh)
    uint64_t  last_event;       // время последнего события звука: назад оно не идёт
    uint32_t  ctrl;             // слово управления (LINK 50h)
    uint32_t  ring_rp;          // докуда дочитано кольцо событий
    uint32_t  bridge_seq;       // номер последней команды моста памяти
    int       error;            // обмен по LINK дал сбой
    // что происходило (для журнала и проверок)
    uint32_t  events, waits, unknown_waits;
    uint8_t   post;             // последний код POST (порт 80h)
    void (*on_post)(void *ctx, uint8_t code);
    void *post_ctx;
} pc_machine_t;

// Подготовить машину: процессор остановлен, таблица портов записана, устройства сброшены.
// ram_kb — память ПК для CMOS; now — часы (можно NULL).
int pc_machine_init(pc_machine_t *m, const pc_link_io_t *io, uint32_t ram_kb,
                    void (*now)(void *, pc_time_t *), void *now_ctx);
// Память ПК через мост: так кладётся BIOS (addr — адрес в SDRAM, кратный 4; len дополняется до слова).
int pc_machine_mem_write(pc_machine_t *m, uint32_t addr, const uint8_t *data, uint32_t len);
int pc_machine_mem_read(pc_machine_t *m, uint32_t addr, uint8_t *data, uint32_t len);
// Ждать, пока ядро очистит память после включения (до tries опросов); 1 — готово.
int pc_machine_ram_ready(pc_machine_t *m);
// Отпустить (1) или остановить (0) процессор ПК.
void pc_machine_run(pc_machine_t *m, int run);
// Подключить звук: snd уже подготовлен (pc_snd_init). Звать после pc_machine_init.
void pc_machine_sound(pc_machine_t *m, pc_sound_t *snd);
// Вставить сетевую карту: память под неё даёт вызвавший, mac — её адрес, tx получит кадры, которые шлёт ПК.
// Звать после pc_machine_init. Принятые кадры отдавать pc_net_rx(m->net, …) из той же задачи, что зовёт pc_machine_poll.
void pc_machine_net(pc_machine_t *m, pc_net_t *net, const uint8_t mac[6], void (*tx)(void *, const uint8_t *, int), void *tx_ctx);
// Время машины сейчас (единицы 8 мкс от начала работы). Звать не реже раза в минуту: счётчик ядра — 24 бита.
uint64_t pc_machine_time(pc_machine_t *m);
// Один проход обслуживания: дочитать кольцо событий, ответить на «ожидание». Возвращает, сколько сделано.
int pc_machine_poll(pc_machine_t *m);

#endif
