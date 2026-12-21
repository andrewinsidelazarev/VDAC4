/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Прошивка BL616 модуля Tang Nano 20K для VDAC4: сопроцессор FT812 (bl616/copro). Кольцо
 * RAM_CMD, дисплей-лист, RAM_G и регистры — в ПЛИС (fpga/vdac2, ft_core); BL616 читает и
 * пишет их по SPI (fpga_link.c) и исполняет команды. Ставится вторичной прошивкой с 0x40000
 * за FPGA Partner (как FPGA Companion MiSTle) — USB-JTAG Tang при этом остаётся.
 *
 * Работа: опрос сопроцессора, пока у него есть дело; без дела — ждать IRQ_N от ПЛИС (кольцо
 * не пусто или был сброс сопроцессора), но не дольше 10 мс. Раз в полсекунды — слово
 * состояния для ESP (LINK 0x30, CP_INFO): {C0, версия, ошибка, состояние, счётчик}; сборка для
 * плат rev 3920/3921 ставит в нём ещё разряд 15 (board_rev.h, BOARD_INFO_BITS).
 * Раз в 50 мс — почтовый ящик ПЛИС: новая прошивка от ESP (fw_update.c); пока она идёт,
 * сопроцессор стоит, а CP_INFO — ответы обновления {C1, …}.
 * С прошивки 9 — самопроверка частот SPI (fpga_link.c, fpga_speed_test): пока ядро FT812
 * загружено и сопроцессор свободен; итог — в CP_INFO, разряды 11…10: 0 — ещё не было (запись
 * 40 МГц), 2 — запись 40 МГц, 3 — 80; отчёт — в RAM_G (FPGA_REPORT_ADDR).
 * С прошивки 4 — перезагрузка ПЛИС по просьбе ядра (бит 7 флагов STATUS, ядро 1.13+): JTAG
 * Reconfig с выводов BL616 (fpga_jtag.c) — так работает multiboot (слоты flash Tang).
 * С прошивки 14 — кэш ядер во flash BL616 (core_cache.c, docs/next-core.md): ESP кладёт ядро
 * (ZX Next и другие, которых нет во flash Tang) через тот же почтовый ящик, BL616 грузит его в
 * SRAM ПЛИС по JTAG (core_jtag.c); пока работает ядро из кэша, BL616 только ждёт его просьбу о
 * перезагрузке — назад в слот 0.
 */
#include <stdio.h>

#include "bflb_mtimer.h"
#include "board.h"

#ifndef FTC_BRIDGE
#include "core_cache.h"
#include "core_jtag.h"
#include "core_mailbox.h"
#endif
#include "board_rev.h"
#include "fpga_jtag.h"
#include "fpga_link.h"
#include "ft_copro.h"
#include "fw_update.h"

/* 8 — номер отвергнутой сборки Codex (bl616/_rejected_codex_2026-10-19); 9 принимала по сети
   только образы меньше ~70 КБ (образ — в malloc, куча после декодера картинок мала); 10 — мост
   (FTC_BRIDGE): только обновление по сети, без сопроцессора — маленький образ, который 9
   принимает; с него ставится 11; 12 — учёт очереди ПЛИС (адрес посылки и запрос чтения —
   тоже места, разбор Codex 20.10.2026), готовность чтения — только по годному снимку; 13 —
   сглаживание 3D SSAA 2×2 (3D версии 2, формат CMD_3D_TARGET | 0x100); 14 — кэш ядер во flash
   BL616 и их загрузка в ПЛИС по JTAG; 15 — по разбору Codex 21.10.2026: при запуске с ядром из
   кэша в ПЛИС (UserCode) — ящик не трогать, вести ядро; ожидание чтения и места — с пределом;
   пустой каталог — во flash до первой записи; отказ JTAG до настройки — без перезагрузки ПЛИС;
   16 — метрики шрифтов CMD_TEXT с проверкой и кэшем ПЗУ-шрифтов: чтение ПЛИС под нагрузкой
   (нули по пределу ожидания) клало все знаки строки в одну точку (R-Type, 21.10.2026);
   17…24 — 3D API версии 3 (текстуры, туман, порог alpha) и ускорения его рендера (UNDERRUN);
   25 — быстрый путь текстурированных треугольников (ft_3d.c raster_tex_fast): перспектива
   кусками по 16 точек, цвет целыми, проверки на кусок, 32-битные рёбра (26.10.2026);
   26 — замер фаз RENDER и TEXMESH на плате: по просьбе программы (метка в RAM_G по
   FTC3D_DIAG_ADDR) суммы мкс кладутся за меткой (ft_3d.c ftc3d_diag);
   27 — очистка полос словами (memset SDK побайтный: 11 мс кадра), в замере — куски и опросы чтения;
   28 — по модели кэша данных (16 КБ, 2 пути, ~110 тактов на строку с вытеснением): owner полосы не
   чистится, обход полосы — по плотному массиву строк треугольников, очистка и растеризация —
   записью мимо кэша (MHCR.WA = 0); по просьбе программы варианты перебираются по кадрам с
   суммами по каждому (ft_3d.c render_variant, ftc3d_diag);
   29 — обычный вариант 7 (лучший по замеру 28 на плате: RENDER 40,3 мс против 46,8), рёбра
   треугольника сразу в 32 битах, шаг строки без массива в памяти, конец куска — один раз, цикл
   точек без счётчика; картинка побайтно та же, что у 28;
   30 — CMD_LOADIMAGE с OPT_FULLSCREEN (8): картинка вписана в холст RGB565 1024×768 с
   сохранением пропорций (эталон — Pillow: draft уменьшенным ДКП libjpeg-turbo + resize
   BILINEAR), для FTVIEW.WMF; JPEG держит одну строку MCU (до 2047 точек в ширину без вписывания,
   с вписыванием — любой, после уменьшения ДКП уже 2048);
   31 — видео FT812: CMD_MEDIAFIFO, CMD_VIDEOSTART, CMD_VIDEOFRAME (MJPEG AVI из медиа-FIFO, разбор
   потока — как bt8xxemu, кадр — как libjpeg, без DHT — стандартные таблицы), для ftview
   (docs/ft812-mjpeg-video.md);
   32 — ускорение кадра JPEG (плата 26.10.2026: кадр 512×288 ~110 мс): точки RGB565 — словами,
   растяжка цветности 4:2:2 — при переводе цвета, блок без AC — заливкой, запись байтов в ПЛИС —
   без ожидания в два буфера по 256 слов (DMA идёт, пока считается следующая строка); кадры
   побайтно те же (rvsim: 65 → 38,5 мс счёта на кадр 4,4 КБ);
   33 — пустой кадровый чанк (длина 0, повтор кадра у кодировщика) VIDEOFRAME пропускает, как
   bt8xxemu (32 ставила ошибку IMAGE — у ftview Reason 04: КИНО «Мама, мы все тяжело больны»,
   кадр 1); растяжка цветности 4:2:0 — тоже при переводе цвета;
   34 — ft_image.c и ft_copro.c собираются с -O2 (были -Os, как весь SDK);
   35 — команда BOOT ящика: переход в любой слот flash Tang (ядро видео — слот 3) — заголовок
   битстрима с адресом перехода по JTAG и Reconfig (core_jtag_boot); ядро из кэша или слота не
   отвечает — назад в слот 0 тем же переходом по адресу 0;
   36…38 — ускорения 3D (SSAA быстрым путём, рёбра и подготовка кадра в ITCM) и запуск ядра из кэша
   (см. git VDAC4);
   39 — картинки для браузера TSafari (задание task_bl616_images.md, ft_image.c): прогрессивный
   JPEG (бит в бит с libjpeg; большой — полосами с копией файла), PNG всех глубин и видов с tRNS и
   Adam7, команды VDAC4 CMD_LOADIMAGE_BOX (0xFFFFFFB0: в рамку и в room байтов RAM_G, уменьшение по
   площади) и CMD_IMAGEINFO (0xFFFFFFB1), причина ошибки картинки — в RAM_CMD; OPT_FULLSCREEN с
   уменьшением больше 4 раз — по площади на холст;
   40 — WebP в CMD_LOADIMAGE и CMD_LOADIMAGE_BOX (ft_image.c, декодер libwebp 1.5.0 в
   copro/third_party/libwebp): VP8, VP8 с альфой, VP8L, у анимации — первый кадр; у рамки большой
   файл — в RAM_G в конце room, разделы VP8 читаются оттуда окнами;
   41 — уменьшение по площади (рамка, вписывание больше 4 раз) в один проход по строке источника:
   без массивов сумм строки и границ точек, точка выхода — сразу из последней строки источника
   (кэш данных 16 КБ больше не выметается каждой строкой); выход бит в бит тот же;
   42 — 3D (ft_3d.c, 3D API 4): SSAA быстрого пути с цветом раз на точку (raster_tex_ms: глубина у
   каждого из 4 отсчётов, тексель и свет — один раз в центре точки), z-буфер без очистки
   (поколение полосы в старших 7 битах z), флаг 8 «сетка не меняется» у CMD_3D_TEXMESH (кэш, как у
   CMD_3D_MESH). Кадры без SSAA — бит в бит те же;
   43 — 3D быстрее при той же картинке (ft_3d.c, fpga_link.c; замер — модель BL616 rvsim с моделью
   DMA по плате, WALL-E 256×192: RENDER 18,9 → 15,7 мс): строки фона выше и ниже всех треугольников
   уходят в RAM_G первыми из маленького буфера посылкой с повтором, пока считаются полосы; полосы —
   в три буфера через очередь посылок шины (wr_queue/wr_until, кольцо в fpga_link.c), внизу
   области — мельче (хвост); короткая строка треугольника — прямым путём без деления на куски,
   tex_hidden — только для строк от 8 точек;
   44 — прогрессивный JPEG на весь экран — чёткий (ft_image.c, ft_copro.c). CMD_LOADIMAGE с
   OPT_FULLSCREEN: разряды 8–30 параметра — длина файла от хоста (округлённая вверх до 256, 0 — не
   известна), а RAM_G за холстом до своего конца — рабочее место разбора. Копия файла, нужная для
   вывода полосами, ложится в память BL616, если по длине влезает, иначе — в RAM_G за холстом.
   Прежде место под неё бралось по оценке «8 байтов на блок» только в памяти BL616, и снимок 753×924
   4:4:4 в 126 КБ выводился «только DC» — в 8 раз мельче, размыто (07.12.2026) */
#ifdef FTC_BRIDGE
#define FW_VERSION 0x0A
#else
#define FW_VERSION 0x2C
#endif

#ifndef FTC_BRIDGE
static ftc_t cop;
#endif

/* Коды ошибок сопроцессора должны помещаться в разряды 14…12 CP_INFO: разряд 15 — отметка
   ревизии платы (board_rev.h). Новый код 8 и больше — сначала найти отметке другое место. */
#ifndef FTC_BRIDGE
_Static_assert(FTC_FAULT_IMAGE < 8, "код ошибки сопроцессора задел бы разряд 15 CP_INFO");
#endif

int main(void)
{
    board_init();
    printf("VDAC4: сопроцессор FT812, версия %d\r\n", FW_VERSION);
#ifdef VDAC4_TANG_3921
    /* сборка для другой ревизии платы (board_rev.h): видно в консоли BL616 по USB */
    printf("сборка для Tang Nano 20K rev 3920/3921: MOSI GPIO3, MISO GPIO2\r\n");
#endif

    while (fpga_link_init() != 0)
        bflb_mtimer_delay_ms(100);          /* ядро VDAC4 ещё не загружено */
    printf("связь с ПЛИС есть\r\n");

    ftc_bus_t bus;
    fpga_bus(&bus);
#ifndef FTC_BRIDGE
    /* В ПЛИС уже ядро из кэша (сброс одного BL616 при работающем ZX Next): у него нет ящика —
       чтение ящика ждало бы готовности вечно. Сперва вести его (возврат по BOOT или молчанию),
       ящик, обновление и сопроцессор — когда ПЛИС снова в ядре VDAC4. */
    uint32_t uc = 0;
    if (core_jtag_usercode(&uc) == CORE_JTAG_OK && (uc >> 8) == CC_MARK && (uc & 0xFFu) >= 0x03u) {
        printf("в ПЛИС ядро из кэша (UserCode %08X): ждать возврата в слот 0\r\n", (unsigned)uc);
        core_cache_adopt(&bus, (uint32_t)bflb_mtimer_get_time_ms());
        while (core_cache_poll((uint32_t)bflb_mtimer_get_time_ms()))
            ;
    }
#endif
    fw_update_init(&bus);
#ifndef FTC_BRIDGE
    core_cache_init(&bus);
    ftc_init(&cop, &bus);
    fw_update_set_buffer(FTC_SCRATCH(&cop), (uint32_t)FTC_SCRATCH_BYTES);   /* образ — в общую рабочую память */
#endif

    uint64_t t_info = 0, t_boot = 0, t_spd = 0;
    uint32_t beat = 0;
    int busy = 0, spd = 0;
    for (;;) {
        uint64_t now = bflb_mtimer_get_time_ms();
#ifndef FTC_BRIDGE
        if (core_cache_poll((uint32_t)now))
            continue;                       /* запись ядра в кэш или в ПЛИС — ядро из кэша */
#endif
        if (fw_update_poll((uint32_t)now))
            continue;                       /* идёт обновление прошивки: сопроцессор стоит */
#ifndef FTC_BRIDGE
        if (fw_update_clobbered())
            cop.scratch_dirty = 1;          /* обновление брошено: общая рабочая память испорчена */
        busy = ftc_poll(&cop);
#endif
        now = bflb_mtimer_get_time_ms();
        if (fpga_boot_requested() && (t_boot == 0 || now - t_boot >= 2000)) {
            /* ядро просит перезагрузку (BOOT от ESP, автопереход multiboot): свой RECONFIG_N
               ПЛИС не перезагружает — JTAG Reconfig; пока ПЛИС грузится, снимков STATUS нет */
            t_boot = now;
            printf("ПЛИС просит перезагрузку: JTAG Reconfig\r\n");
            fpga_jtag_reconfig();
            continue;
        }
#ifndef FTC_BRIDGE
        if (spd <= 0 && !busy && now - t_spd >= 1000) {
            t_spd = now;
            int r = fpga_speed_test();
            spd = r > 0 ? r : 0;
            if (r > 0)
                printf("SPI: запись %u МГц\r\n", (unsigned)(fpga_write_hz() / 1000000u));
        }
#endif
        if (now - t_info >= 500 && !fw_update_owns_info((uint32_t)now)
#ifndef FTC_BRIDGE
            && !core_cache_owns_info((uint32_t)now)
#endif
        ) {
            t_info = now;
#ifdef FTC_BRIDGE
            uint32_t state = 0, fault = 0;
#else
            uint32_t state = cop.held ? 2u : busy ? 1u : 0u, fault = (uint32_t)cop.fault & 15u;
#endif
            /* разряды: 31…24 — C0, 23…16 — версия, 15…12 — ошибка (коды 0…5, разряд 15 занят
               отметкой ревизии BOARD_INFO_BITS), 11…10 — скорость SPI, 9…8 — состояние,
               7…0 — счётчик */
            fpga_info(0xC0000000u | ((uint32_t)FW_VERSION << 16) | (fault << 12) |
                      ((uint32_t)spd << 10) | (state << 8) | (beat++ & 0xFFu) | BOARD_INFO_BITS);
        }
        if (!busy)
            while (!fpga_irq() && bflb_mtimer_get_time_ms() - now < 10)
                ;
    }
}
