# Демы VDAC4

Три приложения ESP32-S3 для платы VDAC4 — исходники и готовые файлы. Каждое запускается с Evo
своим SPG: запускатель [ESP App SPG](../ESP32%20S3%20Zero%20N8R8/Network/ESP%20App%20SPG/README.md)
передаёт ELF приложения в ESP и запускает его. ESP — хост FT812, картинку выводит ядро FT812
Tang (слот 1), 3D-сцены считает сопроцессор BL616.

| Дема | Готовый файл — на карту Evo, в любую папку | Что это |
|---|---|---|
| [`boing`](boing/README.md) | [`boing/_SD/BOING.SPG`](boing/_SD/BOING.SPG) | шарик Boing Ball (Amiga) на FT812, со звуком |
| [`demo3d`](demo3d/README.md) | [`demo3d/_SD/DEMO3D.SPG`](demo3d/_SD/DEMO3D.SPG) | золотой тор и кубы на орбите — 3D-команды BL616 |
| [`WALL-E`](WALL-E/README.md) | [`WALL-E/_SD/ROOMTEST.SPG`](WALL-E/_SD/ROOMTEST.SPG) | ROOMTEST: комната, робот и лампа — 3D BL616, на экране FPS и время кадра |

`ИМЯ.ELF` рядом с SPG — тот же модуль, что лежит внутри SPG; на карту его класть не нужно.

## Сборка

- **BOING и DEMO3D** — `build.bat` в папке демы (общий сценарий [`build_demo.ps1`](build_demo.ps1)):
  ESP-IDF (`E:\zx\esp\idf-env.ps1` или переменная `ZIFI_IDF_ENV`) собирает ELF, проверка
  `check_module_symbols.py` сверяет его с загрузчиком ESP, затем запускатель собирает SPG. Готовое —
  в `_SD` демы.
- **WALL-E** — `build.bat` (`build.ps1`); проверки на ПК — `test/run.ps1` (кадры через сопроцессор
  BL616 и модель FT) и `test/launcher_test.py` (запускатель Z80), подробно — в
  [README](WALL-E/README.md).

Всё остальное берётся из этого же репозитория: SDK модулей и загрузчик ELF — из прошивки ESP
(`ESP32 S3 Zero N8R8/Firmware`), запускатель — `ESP32 S3 Zero N8R8/Network/ESP App SPG`,
сопроцессор BL616 — `Tang Nano 20k/BL616/copro`.

## На плате

- BOING, DEMO3D и WALL-E запускались на плате 28.11.2026 (прошивка ESP 0.1.182).
- WALL-E 0.3 с прошивкой BL616 42 (29.11.2026): 256×192 RGB565 с SSAA — 16 FPS, BL616 54 мс.
- Здесь лежит WALL-E **0.4** (неизменные сетки комнаты в кэше BL616): собран и проверен на ПК, на
  плате ещё не запускался.

## В эмуляторе Unreal NG (29.11.2026, модель TSL-VDAC4)

- BOING — 49 кадров/с, DEMO3D — 19,4 кадра/с (те же SPG, что здесь).
- WALL-E там не проверить: модель сопроцессора BL616 в Unreal NG — 3D API 3, текстурную
  `CMD_3D_TEXMESH` (ею нарисована комната) она принимает, но не рисует, и SSAA не моделирует.
- `WALL-E/test/launcher_test.py` сейчас не проходит («loader stuck») ни здесь, ни в прежней
  папке: модель ESP стенда SDK (`Network/tests/test_esp_app_spg_z80.py`) ушла вперёд, тест под неё
  не обновлён. `WALL-E/test/run.ps1` (сопроцессор и модель FT) проходит.
