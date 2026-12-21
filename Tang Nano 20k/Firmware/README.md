# Прошивка Tang Nano 20K платы VDAC4

Видеотракт платы: штатное видео ZX Evolution в режиме TS-Config (`M_SEL=0`) приходит на плату
двумя фазами мультиплексоров 2×8 и выводится по HDMI. Устройство — GW2AR-LV18QN88C8/I7.

Во flash Tang четыре ядра (multiboot; слот 2 — шрифты ПЗУ FT812):

| Слот flash | Ядро | Файл | Версия |
|---|---|---|---|
| 0 (0x000000) — при включении | **кадровый буфер TS-Config** `ts_fb_hdmi_top` | [`firmware/ts_fb_hdmi_top.fs`](firmware/ts_fb_hdmi_top.fs) | 1.46, выводы TMDS `DRIVE=4` (`0x0101012E`) |
| 1 (0x100000) | **FT812** (то же ядро с видеоконтроллером FT812), вывод 1366×768 | [`firmware/ts_fb_slot1.fs`](firmware/ts_fb_slot1.fs) | 1.45, выводы TMDS `DRIVE=4` (`0x0201012D`) |
| 3 (0x300000) | **видео**: аппаратный декодер MJPEG для FTVIEW4 | [`firmware/ts_fb_video.bin`](firmware/ts_fb_video.bin) | 1.47, выводы TMDS `DRIVE=4` (`0x0501012F`): мост microSD Tang в медиа-FIFO — видео с SD2 |
| 4 (0x400000) | **ОС**: 2D-ускоритель и вывод 1280×720 (ядро ОС; грузит ESP 0.1.194+ по `tang core load OS`) | [`firmware/os_core.bin`](firmware/os_core.bin) | 0.10, выводы TMDS `DRIVE=4` (`0x1001000A`) |

Исходники здесь — дерево 1.47: 1.45 и мост microSD в ядре видео (`fb_sdspi` с потоком в медиа-FIFO, второй вход
`vp_core`; видео с SD2 WC, 12.11.2026). Образ видео (1.47) собран из него; образ слота 1 (1.45) — из дерева 1.45 (коммит `090e13b`).
Образ слота 0 (1.46) — исходники 1.32 (коммит `c37b1ae`), `DRIVE=4` и окно захвата растров Evo по замерам на
плате (`rtl/raster_detect.sv`; та же правка окна есть в здешнем дереве).

Рядом с `.fs` слотов 0 и 1 лежат те же образы двоичными — `ts_fb_hdmi_top.bin`, `ts_fb_slot1.bin` (байт в байт
то, что пишется во flash, как `.bin` Gowin). По `.bin` всех трёх слотов сверяет flash Tang и ставит ядра плагин
[VDAC4 Online Update 2](../../ESP32%20S3%20Zero%20N8R8/Network/Online%20Update/README.md), а версию слота он берёт
из таблицы выше: при новом выпуске ядра обновлять `.fs`, `.bin` и строку таблицы вместе.

Ядро ОС (слот 4, `firmware/os_core.bin`, 21.12.2026 добавлено в комплект первой прошивки по слову пользователя) —
только образ: его исходники пока не в этом репозитории. Онлайн-обновление слот 4 не ставит; его пишут
[первая прошивка VDAC4](../../Flasher/README.md) (шаг 3) и `tang_tool.py update --slot 4`. На плате ядро 0.10
работает с 19.12.2026: грузится из слота 4 за 0,7 с, F12 (сброс Evo) возвращает ПЛИС в слот 0.

`firmware/romfonts.bin` — шрифты ПЗУ FT812 для слота 2 (образ VD4FONT1, 285 992 байта, SHA-256 `0bfd543a…`):
заголовок, таблица кусков и сами куски ПЗУ FT812 (таблица шрифтов для адреса 0x201EE0, глифы для
0x2BAC3C…0x2FFFFF), собран `scripts/ft_rom_fonts.py` из ПЗУ, снятого с bt8xxemu. Во flash Tang он лежит файлом
целиком с 0x200000 — так его пишут [первая прошивка VDAC4](../../Flasher/README.md) (шаг 4, слот 2 стирается
целиком) и `tang_tool.py update --slot 2`. ESP при запуске копирует образ к себе и после каждой загрузки ядра
FT812 раскладывает куски в SDRAM по их адресам ПЗУ. Онлайн-обновление слот 2 не трогает.

**Выводы TMDS — `DRIVE=4`** у всех трёх ядер (`scripts/gowin_fb.tcl` меняет это при сборке; в общем `.cst` осталось 8).
При 8 в ядре FT812 экран терял сигнал в Zuma Deluxe, при 16 — и в других программах, при 4 не теряет.

Ядро слота 0 само уходит в слот 1, когда программа Evo обращается к FT812 (переход разрешает ESP),
и возвращается обратно по сбросу. Ядра для запуска из кэша BL616 (ZX Next, NES) — в [`../Cores`](../Cores).

**Ядро слота 0** — 1280×720p50 от кварца Tang, картинка на всю высоту экрана, 4:3 или 16:9, размер
100/95/90 %, сглаживание, экранное меню, AVI InfoFrame, связь LINK с ESP32-S3, настройки во flash
Tang, мост к microSD Tang для ESP. **FRAME BLEND** (с 1.32, пункт меню Tang на ESP, по умолчанию
выключен): вывод среднего двух последних кадров Evo — демо с мерцанием кадров A/B дают ровный цвет.
**Окно захвата** (с 1.46) стоит по замерам на плате: в Base Conf картинка больше не сдвинута вправо.
Если картинку TS-Config раньше подгоняли поправкой H ADJUST в меню Tang (около +23), верните её к 0.
Описание — [Docs/a3-fpga-framebuffer.md](../Docs/a3-fpga-framebuffer.md).

**Ядро слота 1** — то же с видеоконтроллером FT812 (регистры, дисплей-лист, RAM_G, отрисовка);
командный сопроцессор FT812 исполняет BL616 модуля Tang. Описание —
[Docs/ft812-emulation.md](../Docs/ft812-emulation.md). С 1.41 оно выводит **1366×768** с
сокращённым гашением (VESA DMT, 72 МГц, 60 Гц): кадр FT812 1024×768 при 4:3 и 100 % — точка в точку,
без масштаба 768 → 720; 16:9 — 1360×768. Размер картинки — пункт **FT SIZE** меню Tang (прошивка ESP
`vdac4-0.1.104`), отдельно от SIZE ядер 720p. SDRAM ядра FT812 — 121,5 МГц от второй PLL с подбором
сдвига клока после включения (с 1.38), растеризатор ускорен в 1.39–1.40 и 1.44. С 1.44 смена листа и `INT_SWAP` идут по
событию кадра и не ждут растеризатор; не успевший кадр не показывается.

**Ядро видео** (слот 3, личность 05) — для плагина FTVIEW4: ролики MJPEG декодирует ПЛИС
(`rtl/vp_*.sv`, декодер [`third_party/core_jpeg`](third_party/core_jpeg), Apache-2.0), вывод 720p50
окном ASPECT/SIZE слота 0, звук — через ESP. Грузит его BL616 (прошивка 35) по команде ESP; слой ESP —
[`../Cores/VIDEO`](../Cores/VIDEO).

## Как обновить ядро Tang

**По сети через ESP** (прошивка ESP `vdac4-0.1.99` и новее, плата в Evo), из
`ESP32 S3 Zero N8R8/Firmware`:

```bash
python tools/tang_tool.py update <IP ESP> "../../Tang Nano 20k/Firmware/firmware/ts_fb_hdmi_top.fs"
python tools/tang_tool.py update --slot 1 <IP ESP> "../../Tang Nano 20k/Firmware/firmware/ts_fb_slot1.fs"
python tools/tang_tool.py update --slot 3 <IP ESP> "../../Tang Nano 20k/Firmware/firmware/ts_fb_video.bin"
python tools/tang_tool.py update --slot 4 <IP ESP> "../../Tang Nano 20k/Firmware/firmware/os_core.bin"
```

ESP проверяет образ, пишет его во flash Tang и сверяет чтением; новое ядро загружается при
следующем включении Evo. Настройки Tang (последний сектор flash) при этом сохраняются. Пока
переписывается слот 1, переход в него запрещён.

**По USB** — Gowin Programmer, External Flash Mode, `firmware/ts_fb_hdmi_top.fs` по адресу 0. Плата
при этом вынута из Evo: питание Evo и USB одновременно не включать. Слот 1 — только через ESP.

## Две прошивки видеотракта

| Верхний модуль | Развёртка выхода | Задержка | Описание |
|---|---|---|---|
| `ts_fb_hdmi_top` | **1280×720p50 CEA-861** от кварца Tang (сборка HD = 0 — 720×576p50 точка в точку); ядро FT812 — 1366×768@60 VESA | до ~1 кадра | [a3-fpga-framebuffer.md](../Docs/a3-fpga-framebuffer.md) |
| `ts_hdmi_top` | генлок: 896×640, 31,25 кГц, кадр 48,83 Гц (как у входа) | < 1 строки | [a3-fpga-video.md](../Docs/a3-fpga-video.md) |

Файлы кадрового буфера:

| Файл | Назначение |
|---|---|
| `rtl/ts_fb_hdmi_top.sv` | верхний модуль: выводы, PLL, SDRAM, flash, HDMI; параметры сборки слотов 0 и 1 |
| `rtl/fb_clocking.sv` | rPLL от кварца 27 МГц: 371,25 МГц TMDS, 61,875 МГц SDRAM, 74,25 МГц пиксели (ядро FT812 — 360 / 72 МГц; его SDRAM — вторая PLL, 121,5 МГц) |
| `rtl/ts_fb_core.sv` | тракт без примитивов и регистры LINK (карта — в комментарии) |
| `rtl/ts_mux_capture.sv`, `rtl/raster_detect.sv`, `rtl/active_bbox.sv` | приём двух фаз мультиплексора, определение растра Evo, границы картинки |
| `rtl/fb_capture.sv`, `rtl/async_fifo.sv`, `rtl/fb_cdc.sv` | окно захвата, FIFO и переход между доменами |
| `rtl/sdram_burst.sv`, `rtl/fb_core.sv` | контроллер встроенной SDRAM (пакеты по 8 слов, пачки до 64 слов), буферы кадров (3, с FRAME BLEND — 4) |
| `rtl/fb_avg_rom.sv`, `rtl/fb_avg_tab.svh` | FRAME BLEND: таблица среднего двух цветов по яркости (`scripts/gen_avg_tab.py`) |
| `rtl/fb_scanout.sv`, `rtl/fb_line_ram.sv` | развёртка 720p (у ядра FT812 — 1366×768): масштаб, ASPECT/SIZE, сглаживание; буфер строк |
| `rtl/hdmi_tx.sv`, `rtl/tmds_encoder.sv`, `rtl/tmds_serializer_gowin.sv` | HDMI: TMDS, острова данных, AVI InfoFrame |
| `rtl/fb_ui.sv`, `rtl/fb_osd.sv`, `rtl/fb_osd_rom.sv`, `rtl/fb_ovl.sv` | кнопки и UI_KEY, экранное меню (ПЗУ — `scripts/gen_osd_rom.py`), оверлеи ESP |
| `rtl/fb_link.sv` | LINK: ведомый QSPI для ESP32-S3 |
| `rtl/fb_flash.sv` | flash Tang: загрузка настроек при включении, мост для ESP |
| `rtl/fb_sdspi.sv`, `rtl/sd_bridge.sv` | мост к microSD Tang для ESP (ядра Next/NES, файлы карты) |
| `rtl/ft_core.sv`, `rtl/ft_*.sv` | FT812 слота 1: регистры, RAM_G в SDRAM, обход дисплей-листа и отрисовка |
| `rtl/sdram_train` (в `sdram_burst.sv`) | SDRAM ядра FT812 на 121,5 МГц: подбор сдвига клока микросхемы после включения |
| `rtl/vp_core.sv`, `rtl/vp_*.sv`, `third_party/core_jpeg` | ядро видео: разбор AVI, декодер MJPEG, запись кадров, темп |
| `rtl/cp_link.sv`, `rtl/cp_spi.sv` | связь с BL616 (сопроцессор FT812, кэш ядер) |
| `rtl/fb_pattern.sv`, `rtl/legacy_palette.sv` | испытательная таблица, палитра RGB555 → RGB888 |
| `constraints/ts_fb_hdmi_top.cst`, `.sdc`, `scripts/gowin_fb.tcl`, `scripts/gowin_fb_slot1.tcl` | выводы, ограничения, сборка слотов 0 и 1 в gw_sh |
| `tb/tb_ts_fb.sv`, `tb/sdram_model.sv`, `tb/spi_flash_model.sv`, `tb/sd_card_model.sv`, `tb/tb_ft_*.sv` | тестбенчи: сквозной через декодер TMDS, модели SDRAM, flash и SD, FT812 |

Файлы `ft812_core`, `ft812_spi`, `video_timing_480p`, `video_pll_x5` — от ранней ветки FT812 и в
сборку не входят.

## Симуляция (Icarus Verilog 13)

Установка в отдельную папку, без прав администратора и изменения PATH:

```bash
py -3 tools/bootstrap_a3_rtl_tools.py --directory <папка> --package iverilog --env ucrt64
```

Из этой папки (`Tang Nano 20k/Firmware`):

```bash
sh scripts/run_fb_sim.sh              # кадровый буфер: сценарии в уменьшенном растре, flash, LINK, FRAME BLEND
sh scripts/run_fb_sim.sh hd 1 1       # настоящий растр Evo → 720p50, 16:9, 95 % (~1 ч)
sh scripts/run_fb_sim.sh hd 1 1 avg   # то же с FRAME BLEND
sh scripts/run_fb_sim.sh flash        # только flash Tang: настройки и мост
sh scripts/run_sim.sh                 # генлок-тракт
```

Сценарий `full` подаёт на вход картинку: её делает `scripts/scr2hex.py` из экрана `.scr`
(в репозитории картинок нет). Поведенческие заглушки PLL, CLKDIV и сериализатора включаются
только макросом `SIMULATION`; для синтеза собираются примитивы Gowin.

## Синтез (Gowin 1.9.11.03 Education)

```bash
gw_sh scripts/gowin_fb.tcl        # слот 0: impl/pnr/ts_fb_hdmi_top.fs
gw_sh scripts/gowin_fb_slot1.tcl  # слот 1 (FT812)
gw_sh scripts/gowin_fb_video.tcl  # ядро видео: impl/pnr/ts_fb_video.bin
gw_sh scripts/gowin_genlock.tcl   # генлок: impl/pnr/ts_hdmi_top.fs
```

Ядро 1.46 (слот 0): логика 7 351 (36 %), BSRAM 30/46; Fmax `clk_mem` 116,2 МГц при нужных 61,875,
пикселей 96,3 при 74,25, захвата 91,4; нарушенных путей нет. Ядро 1.45 (слот 1): логика 99 %, BSRAM 46/46,
DSP 23,75/24; Fmax `clk_sd` 131,9 при 121,5, `clk_mem` 60,8 при 60,75, пикселей 72,5 при 72; нарушенных
путей нет, но запас `clk_mem` всего +0,003 нс. Ядро видео 1.47 (слот 3): логика 92 %, BSRAM 46/46; Fmax `clk_mem` 67,9 при 61,875,
пикселей 83,5 при 74,25; нарушенных путей нет.
