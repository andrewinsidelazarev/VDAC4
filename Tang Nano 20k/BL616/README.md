# BL616 модуля Tang Nano 20K

BL616 — второй микроконтроллер на Tang Nano 20K. На VDAC4 у него своя прошивка:

- **Сопроцессор FT812** — то, что в настоящем FT812 делает микропрограмма J1: кольцо RAM_CMD,
  виджеты, текст шрифтами ПЗУ, картинки CMD_LOADIMAGE (JPEG, в том числе прогрессивный, PNG всех
  видов, с прошивки 40 — WebP; с прошивки 39 — и свои CMD_LOADIMAGE_BOX и CMD_IMAGEINFO, см.
  «Картинки» и [`docs/images.md`](docs/images.md)), CMD_INFLATE. Регистры,
  дисплей-лист и RAM_G — в ядре FT812 (слот 1 flash Tang), BL616 читает и пишет их по SPI.
- **Свои 3D-команды VDAC4** `0xFFFFFFA0…AF`: сетки из RAM_G, отсечение, свет, z-буфер, текстуры,
  туман; кадр уходит в RAM_G битмапом. Версия 3D API — 3 ([`docs/3d-api-v3.md`](docs/3d-api-v3.md),
  заголовок для программ [`copro/vdac3d.h`](copro/vdac3d.h)).
- **Видео FT812** (с прошивки 31): CMD_MEDIAFIFO, CMD_VIDEOSTART, CMD_VIDEOFRAME — MJPEG AVI из
  медиа-FIFO; CMD_LOADIMAGE с OPT_FULLSCREEN вписывает картинку в 1024×768 (с 30) — для FTVIEW.
- **Кэш ядер** для ядер с карты Tang (Next, NES): ESP кладёт ядро во flash BL616, BL616 грузит
  его в ПЛИС по JTAG, а по просьбе ядра (F12) возвращает TS-Config.
- **Перезагрузка ПЛИС** при переходе между слотами flash Tang (TS-Config ↔ FT812), с прошивки 35 —
  в любой слот (команда BOOT ящика: заголовок битстрима с адресом перехода по JTAG и Reconfig;
  ядро видео — слот 3).
- **Обновление по сети** через ESP — USB нужен только для первой установки.

Готовый образ — [`firmware/vdac4_copro_bl616.bin`](firmware/vdac4_copro_bl616.bin), прошивка **44**
(259456 байтов, SHA-256 `c60532e6ae33bb5182c8d1a49056f853bc39bdc4f55b13ae66cc0322a9145f2d`):
прогрессивный JPEG на весь экран (просмотрщик картинок FTVIEW4) выводится чётким. Хост сообщает
длину файла в параметре `CMD_LOADIMAGE`, и копия файла, нужная для вывода полосами, ложится в память
BL616 или в RAM_G за холстом (см. «JPEG прогрессивный» в [`docs/images.md`](docs/images.md)). Прежде
снимок 753×924 4:4:4 в 126 КБ выводился «только DC» — в 8 раз мельче, размыто. 3D и всё прочее — как
у 43. Проверена на ПК (`copro/test`) и на модели BL616 (rvsim: тот снимок — около 1,5 с); на плате
ещё не проверялась. Прошлая — 43
(259312 байтов, SHA-256 `85b29cdd4af8138be2d407be37e9d0855678b3fb0c426a836189608f37863dbf`): 3D быстрее,
картинка бит в бит та же, 3D API прежний (4). Строки фона выше и ниже всех треугольников уходят в
RAM_G первыми — из маленького буфера, посылкой с повтором, пока считаются полосы; полосы — в три
буфера через очередь посылок шины (`wr_queue`/`wr_until`, кольцо в `fpga_link.c`), внизу кадра —
мельче; короткая строка треугольника считается прямым путём, без деления на куски. В модели BL616
(rvsim с моделью DMA по замерам платы, ROOMTEST 256×192 без SSAA) `CMD_3D_RENDER` 18,9 → 15,7 мс
на кадр; SSAA 256×192 идёт прежним путём. Проверена на ПК (`copro/test`, `app/test`); на плате
с 30.11.2026. Прошлая — 42 (255808 байтов, SHA-256
`e65799e02e884e08ade03d2fd745e7f04e6c1bcc4495a00f2325a5530e53e90f`), 3D API 4:
SSAA быстрого пути с цветом раз на точку (глубина у каждого из 4 отсчётов, тексель и свет — один
раз в центре точки; внутри треугольников текстура не усредняется по отсчётам), z-буфер без очистки
(поколение полосы в старших 7 битах z), флаг 8 «сетка не меняется» у `CMD_3D_TEXMESH`. Кадры без
SSAA — бит в бит те же, что у 41. В модели BL616 (rvsim, сцена ROOMTEST 256×192) кадр с SSAA
25,9 → 16,0 млн тактов (−38 %), без SSAA −3 %. На плате работает (29.11.2026): ядра из кэша, картинки
FTVIEW4, 3D; ROOMTEST с SSAA 256×192 — 16 кадров/с, 54 мс на кадр BL616 (на прошивке 37 было 11). Прошлая — 41
(246144 байта, SHA-256 `4d93bf4ce9c2f749080b94d0198e7e78581aa639d6bf84483f966d4285442fee`): уменьшение
по площади (рамка, вписывание больше 4 раз) в один проход — до двух раз быстрее, выход бит в бит
тот же (см. [`docs/images.md`](docs/images.md)). Проверена на ПК и на модели BL616; на плате с
07.11.2026 (по сети, CP_INFO `C0290201`). Прошлая — 40 (243408 байтов, SHA-256
`b9551e7833ab050ef1750ad268c6fc1cafb634fd05bd0a306b4efce822d93868`): WebP для TSafari, на
плате с 07.11.2026 (по сети, CP_INFO `C0280201`), с TSafari и просмотрщиком картинок ещё не
проверялась. До неё — 39 (161904 байта, SHA-256
`25860afac13568a6a2a6932a714193854868067740edad3688a42667f635ab94`): картинки для TSafari, на плате с 04.11.2026 (по сети, CP_INFO `C0270201`), просмотрщик картинок WC и 3D на
ней работают, с TSafari ещё не проверялась. Ещё раньше — 38 (141568 байтов, SHA-256
`308dd94aa917b99c6987bd2cf78efce30e5684cac7bb48ed1138995fe825d3f9`).

В прошивке 38: сдвиг битстрима по JTAG в ITCM и прямой записью в регистры GPIO, такт около 5 МГц по расчёту. Ядро Amiga (907 КБ) выходит на LINK за 2,1 с, на прошивке 36 было 9,8 с. **Прошивку 37 ставить нельзя:** ядро из кэша грузится у неё около 25 с, а ESP ждёт 15 с и сообщает «no core answered on LINK after the load».

В прошивке 37: два ребра на строку вместо трёх в быстром пути (те же границы, сверено с полным перебором на 388 370 треугольниках), подготовка кадра и TEXMESH в ITCM, константы горячего кода без чтения из flash. Кадры в модели побитно те же, что у 36. На плате: ROOMTEST 33 кадра/с без SSAA и 11 с SSAA (на 36 было 30 и 10,7).

В прошивке 36: быстрый путь текстур работает и с SSAA, и с цветом без квантования; старые пути MESH и SSAA без программного
`double` (`(float)int64`); горячий код в ITCM; `pump` не ждёт места в очереди ПЛИС; чтение на 53,3 МГц, если самопроверка
проходит на обеих фазах (контрольной суммы у чтения нет). На плате: ROOMTEST с SSAA 7 → 10,7 кадра/с, без SSAA 27 → 30.
Она стоит на плате с 27.10.2026. ESP показывает версию в слове CP_INFO: `C023xxxx`. Что менялось
в 25–35 — в начале [`app/main.c`](app/main.c).

## Что здесь

| Папка | Что |
|---|---|
| [`copro`](copro) | ядро сопроцессора на C: команды FT812 (`ft_copro.c`), картинки (`ft_image.c`), inflate (`ft_inflate.c`, tinfl из miniz 3.1.2), 3D (`ft_3d.c`); декодер WebP — libwebp 1.5.0 в [`copro/third_party/libwebp`](copro/third_party/libwebp) (правки VDAC4 — [`README.VDAC4.md`](copro/third_party/libwebp/README.VDAC4.md)) |
| [`copro/test`](copro/test) | проверка ядра на ПК против bt8xxemu: поток Weather 2, CMD_GRADIENT, CMD_TEXT, CMD_NUMBER, CMD_PROGRESS, JPEG/PNG; картинки (JPEG, PNG, WebP) против Pillow (`test_task_images.py`, `data/task`) |
| [`docs`](docs) | 3D API ([`3d-api-v3.md`](docs/3d-api-v3.md)), картинки: возможности и пределы ([`images.md`](docs/images.md)) |
| [`app`](app) | прошивка (bouffalo_sdk): связь с ПЛИС (`fpga_link.c`), главный цикл (`main.c`), кэш ядер (`core_cache.c`, `core_jtag.c`), обновление по сети (`fw_update.c`) |
| [`app/test`](app/test) | проверка на ПК: связь поверх модели ПЛИС, JTAG, кэш ядер, обновление по сети вместе с кодом ESP |
| [`firmware`](firmware) | готовый образ и файл для первой установки по USB |

## Картинки

Полное описание — [`docs/images.md`](docs/images.md): команды, форматы, выход, пределы размеров и
памяти, ошибки, время, проверки. Коротко:

- **CMD_LOADIMAGE** (как FT812) разбирает:
  - JPEG baseline и прогрессивный;
  - PNG всех видов и глубин, с tRNS и Adam7;
  - WebP: с потерями, с прозрачностью, без потерь, первый кадр анимации.

  Предел — 2047×2047. Флаг VDAC4 OPT_FULLSCREEN вписывает картинку в холст 1024×768.
- **CMD_LOADIMAGE_BOX** `0xFFFFFFB0` (VDAC4) кладёт картинку в рамку и в `room` байтов RAM_G
  (уменьшение по площади, источник до 65535 по стороне). **CMD_IMAGEINFO** `0xFFFFFFB1` сообщает
  размеры и формат выхода. При ошибке причина лежит в RAM_CMD: «IMG», код, число, строка.
- JPEG и WebP — бит в бит с Pillow. PNG как есть — по правилам FT812.
- **Чего нет:**
  - GIF, BMP, AVIF;
  - JPEG арифметический, lossless, 12 бит, CMYK;
  - OPT_MEDIAFIFO у картинок;
  - большие WebP с прозрачностью (плоскость альфы — 2 байта на точку всей картинки), VP8L больше
    ~240×240, VP8 больше ~1280×720 вне рамки — «велика»;
  - большой прогрессивный JPEG в CMD_LOADIMAGE — тоже «велика» (через рамку идёт).

Прошивки: 39 — задание `task_bl616_images.md` (прогрессивный JPEG, все PNG, рамка, IMAGEINFO, отчёт
об ошибке), 40 — WebP (libwebp 1.5.0, правки — [`copro/third_party/libwebp/README.VDAC4.md`](copro/third_party/libwebp/README.VDAC4.md)),
41 — уменьшение по площади в один проход, до двух раз быстрее, выход бит в бит тот же.
42 — 3D API 4: SSAA с цветом раз на точку, z-буфер без очистки, кэш сеток у `CMD_3D_TEXMESH`
(флаг 8), по замеру ROOMTEST на плате 28.11.2026 — см. [`docs/3d-api-v3.md`](docs/3d-api-v3.md).
43 — 3D быстрее при той же картинке: фон отдельно и первым, три буфера полос с очередью посылок,
мелкие полосы внизу, прямой путь короткой строки (см. раздел «Скорость» в
[`docs/3d-api-v3.md`](docs/3d-api-v3.md)).
44 — прогрессивный JPEG на весь экран (CMD_LOADIMAGE с OPT_FULLSCREEN) выводится чётким, а не
«только DC»: хост сообщает длину файла, копия файла ложится в память BL616 или в RAM_G за холстом
(см. «JPEG прогрессивный» в [`docs/images.md`](docs/images.md)).

## Установка

**Обновление по сети** — Evo включена, USB не нужен (`tang_tool.py` — в
[`ESP32 S3 Zero N8R8/Firmware/tools`](../../ESP32%20S3%20Zero%20N8R8/Firmware/tools)):

```
python tang_tool.py bl616 <IP ESP> vdac4_copro_bl616.bin
```

ESP проверяет SHA-256 и передаёт образ BL616 через ядро Tang. BL616 собирает его в памяти,
проверяет ещё раз, пишет во flash и перезапускается; `tang_tool` печатает новую версию.

**Первая установка по USB** — только на столе: Evo выключена, USB и Evo вместе не включать.
Образ ставится с адреса 0x40000 на место FPGA Companion; FPGA Partner Sipeed с 0x0 (USB-JTAG для
прошивки ПЛИС) остаётся. Tang подключить по USB с нажатой кнопкой UPDATE — BL616 появится как
«Bouffalo CDC DEMO» (COM-порт), затем в папке `firmware`:

```
BLFlashCommand.exe --interface=uart --baudrate=2000000 --port=COMn --chipname=bl616 --cpu_id= --config=flash_vdac4_copro.ini
```

`BLFlashCommand.exe` — из bouffalo_sdk (`tools/bflb_tools/bouffalo_flash_cube`). После записи
переподключить USB без кнопки. USB-клавиатура NextNano через FPGA Companion после этого не
работает: на VDAC4 клавиатура идёт от Evo через ESP.

## Сборка

Нужны bouffalo_sdk, компилятор T-Head (Xuantie GCC), make, ninja, cmake, python3:

```sh
export BL_SDK_BASE=<путь к bouffalo_sdk>
export PATH=<xuantie-gcc>/bin:$BL_SDK_BASE/tools/make:$BL_SDK_BASE/tools/ninja:$BL_SDK_BASE/tools/cmake/bin:$PATH
sh app/build.sh                 # → app/out/vdac4_copro_bl616.bin
```

bouffalo_sdk не собирает проект из пути с пробелами, поэтому `build.sh` копирует исходники в
каталог `WORK` (по умолчанию — во временный) и собирает там.

Проверки на ПК: `sh copro/test/run.sh` (нужны bt8xxemu и образ ПЗУ FT812 в `FT812_ROM_DIR`),
`sh app/test/run.sh`, `sh app/test/run_cache.sh`, `sh app/test/run_update.sh` (вместе с кодом
ESP из [`ESP32 S3 Zero N8R8/Firmware`](../../ESP32%20S3%20Zero%20N8R8/Firmware)).

## Лицензии

Файлы прошивки помечены SPDX `Apache-2.0`. tinfl — из [miniz](https://github.com/richgel999/miniz)
(MIT, [`copro/third_party/miniz/LICENSE`](copro/third_party/miniz/LICENSE)). Декодер WebP — libwebp
(BSD, [`copro/third_party/libwebp/COPYING`](copro/third_party/libwebp/COPYING), патенты —
[`PATENTS`](copro/third_party/libwebp/PATENTS)). Загрузка ПЛИС по JTAG
повторяет порядок FPGA-Companion MiSTle (Apache-2.0).
