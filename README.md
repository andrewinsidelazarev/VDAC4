# VDAC4

Плата VDAC4 для ZX Evolution (TS-Config): Tang Nano 20K, модуль Waveshare
ESP32-S3-Zero-N8R8 и ЦАП PCM5102. ESP32-S3 подключена к Evo по SPI — к той же
шине, что и SD-карта (порты `#57`/`#77`), и работает ведомой: Z80 обращается к ней
двоичным протоколом ZiFi. Сеть, разбор HTTP, файловые серверы и декодирование
звука делает ESP; программы Z80 — плагины Wild Commander и `zifi.spg` —
показывают интерфейс и работают с картой Evo.

## Первая прошивка платы — готовая программа

> [!TIP]
> **Прошить новую плату или поставить прошивки заново можно готовой программой — собирать ничего не нужно.**
>
> **[⬇ Скачать VDAC4Flasher.exe](https://github.com/andrewinsidelazarev/VDAC4/raw/main/Flasher/VDAC4Flasher.exe)** — одна программа для Windows 10/11.
>
> Она сама скачивает свежие прошивки отсюда, с GitHub, и по шагам записывает их по USB во все три части платы:
> модуль ESP32-S3 Zero, BL616 модуля Tang Nano 20K и flash ПЛИС Tang. Перед записью старые прошивки сохраняются
> в папку `Backup` рядом с программой. Python, ESP-IDF, Gowin и другие программы не нужны.

Как пользоваться:

1. Создайте пустую папку (например, `VDAC4` на рабочем столе) и скачайте в неё `VDAC4Flasher.exe`.
2. Выньте плату VDAC4 из ZX Evolution или выключите Evo. **Питание Evo и USB одновременно не включать.**
3. Запустите программу. Если Windows покажет «Windows защитила ваш компьютер» (у программы нет цифровой
   подписи), нажмите «Подробнее», затем «Выполнить в любом случае».
4. Дальше программа ведёт сама — на каждом шаге в окне написано, куда подключить кабель:
   - шаг 1 — USB к модулю ESP32-S3 Zero;
   - шаг 2 — USB к модулю Tang Nano 20K с нажатой кнопкой UPDATE;
   - шаг 3 — USB к Tang ещё раз, уже без кнопки.

Нужны USB-кабель с данными (зарядный без данных не подойдёт) и интернет. Подробнее —
[`Flasher/README.md`](Flasher/README.md). Дальнейшие обновления прошивок идут по сети, из Wild Commander.

## Журнал платы — Консоль VDAC4

> **[⬇ Скачать VDAC4Console.exe](https://github.com/andrewinsidelazarev/VDAC4/raw/main/Console/VDAC4Console.exe)** — программа для Windows 10/11:
> журнал ESP платы вживую, по сети. USB, Python и установка не нужны.

Если что-то не работает (например, ядро не запускается), причину покажет журнал ESP:

1. Включите Evo с платой VDAC4. ПК должен быть в той же сети, что и ESP.
2. Запустите `VDAC4Console.exe` — плату программа найдёт сама. Если Windows покажет «Windows защитила ваш
   компьютер» (у программы нет цифровой подписи), нажмите «Подробнее», затем «Выполнить в любом случае».
3. Дождитесь зелёной строки «Подключено» и повторите сбой на Evo.
4. Нажмите «Сохранить в файл…» и пришлите файл разработчику.

Подробнее — [`Console/README.md`](Console/README.md).

## Что где

| Папка | Что там |
|---|---|
| [`Docs`](Docs) | блок-схема платы VDAC4 A4 ([PNG](Docs/TS_VDAC_A4-block-diagram.png), [SVG](Docs/TS_VDAC_A4-block-diagram.svg), [PDF](Docs/TS_VDAC_A4-block-diagram.pdf)) |
| [`Hardware`](Hardware) | плата VDAC4, ревизии A5 (текущая) и A4: проекты KiCad, комплекты для заказа на JLCPCB, PDF схем и BOM; перемычки ЦАП и меры предосторожности — в [`Hardware/README.md`](Hardware/README.md) |
| [`ESP32 S3 Zero N8R8/Docs`](ESP32%20S3%20Zero%20N8R8/Docs) | ESP32-S3: схемы подключения (SPI к IDE-40, звук GY-PCM5102, распиновка), описание прошивки, канала SPI, команд и наладки ([`VDAC4.md`](ESP32%20S3%20Zero%20N8R8/Docs/VDAC4.md)), протокол кадров ([`PROTOCOL.md`](ESP32%20S3%20Zero%20N8R8/Docs/PROTOCOL.md)) |
| [`ESP32 S3 Zero N8R8/Firmware`](ESP32%20S3%20Zero%20N8R8/Firmware) | прошивка ESP32-S3: канал SPI, Wi-Fi, серверы, вывод звука, загрузчик модулей |
| [`ESP32 S3 Zero N8R8/Network`](ESP32%20S3%20Zero%20N8R8/Network) | сетевые программы Z80: `zifi.spg`, плагины FTP, SMB, NTP, WC Update, заставки погоды, утилиты |
| [`ESP32 S3 Zero N8R8/Sound`](ESP32%20S3%20Zero%20N8R8/Sound) | VDAC4 Media Player: модули ESP (декодеры) и плагин |
| [`Tang Nano 20k/Docs`](Tang%20Nano%2020k/Docs) | Tang Nano 20K: кадровый буфер TS-Config → HDMI 720p50, LINK с ESP, настройки во flash Tang, обновление через ESP ([`a3-fpga-framebuffer.md`](Tang%20Nano%2020k/Docs/a3-fpga-framebuffer.md)); генлок-тракт ([`a3-fpga-video.md`](Tang%20Nano%2020k/Docs/a3-fpga-video.md)); распиновка ESP/Tang ([`a3-interface-pinmap.md`](Tang%20Nano%2020k/Docs/a3-interface-pinmap.md)) |
| [`Tang Nano 20k/Firmware`](Tang%20Nano%2020k/Firmware) | прошивка Tang (GW2AR-18): RTL, тестбенчи, сборка в Gowin; готовые ядра flash Tang — TS-Config [`firmware/ts_fb_hdmi_top.fs`](Tang%20Nano%2020k/Firmware/firmware/ts_fb_hdmi_top.fs) (слот 0) и FT812 [`firmware/ts_fb_slot1.fs`](Tang%20Nano%2020k/Firmware/firmware/ts_fb_slot1.fs) (слот 1) |
| [`Tang Nano 20k/BL616`](Tang%20Nano%2020k/BL616) | прошивка BL616 модуля Tang: сопроцессор FT812, 3D-команды VDAC4, кэш ядер карты Tang, обновление по сети; готовый образ — прошивка 24 [`firmware/vdac4_copro_bl616.bin`](Tang%20Nano%2020k/BL616/firmware/vdac4_copro_bl616.bin) |
| [`Tang Nano 20k/FTVIEW4`](Tang%20Nano%2020k/FTVIEW4) | плагин Wild Commander FTVIEW4 для VDAC4: картинки и ролики через FT812 и BL616, MJPEG AVI — через ядро видео Tang (слот 3) и VIDEO.ELF на ESP; сборка — [`build/FTVIEW4.WMF`](Tang%20Nano%2020k/FTVIEW4/build/FTVIEW4.WMF) |
| [`Flasher`](Flasher) | первая прошивка платы по USB: программа для Windows [`VDAC4Flasher.exe`](Flasher/VDAC4Flasher.exe) шьёт ESP32-S3, BL616 и flash ПЛИС Tang прошивками с GitHub, перед записью сохраняя прежние в `Backup` |
| [`Console`](Console) | журнал ESP по сети: программа для Windows [`VDAC4Console.exe`](Console/VDAC4Console.exe) сама находит плату, показывает вывод ESP вживую и сохраняет его в файл |
| [`TS-Config`](TS-Config) | прошивка самой Evo: TS-Config для VDAC2 с SPI 28 МГц, с которой проверялась плата ([`zxevo_fw_vdac2-spi28.bin`](TS-Config/zxevo_fw_vdac2-spi28.bin), ставится как `ZXEVO_FW.BIN` с SD) |
| [`demo`](demo) | демы VDAC4 — приложения ESP с исходниками и готовыми SPG: BOING (шарик на FT812), DEMO3D (тор и кубы на 3D-командах BL616), WALL-E (комната с роботом и замером FPS) |
| [`Tang Nano 20k/Cores`](Tang%20Nano%2020k/Cores) | все ядра Tang и их установка; ядра для карты Tang — ZX Spectrum Next и NES / Денди со слоями ESP, их исходники (GPL-3.0) и правка ROM NextZXOS |

Что нужно на стороне Evo — в
[README сетевой части](ESP32%20S3%20Zero%20N8R8/Network/README.md#что-нужно).

Собственный код — [MIT](LICENSE); сторонние компоненты и их лицензии перечислены
в README частей.
