# UNZIP4.WMF — распаковка ZIP и RAR на ESP32 платы VDAC4

Плагин Wild Commander: `Enter` на `.ZIP` или `.RAR` извлекает архив в текущий каталог панели — с
вложенными каталогами, вопросом о замене файлов и проверкой CRC. Распаковку считает ESP32-S3 платы:
модуль `UNZIP4.ELF` (ZIP, Deflate) или `UNRAR4.ELF` (RAR 1.5–5, UnRAR 7.3.2); Z80 только читает архив
и пишет файлы через WC. Распаковывать можно на карту Evo, на SD Tang и на флешку ESP (тома VDAC4 VFS).

Русские имена файлов в архиве определяются сами: UTF-8 (с флагом и без), CP866, CP1251, KOI8-R и блок
Info-ZIP `#7075`; macOS-разложенные «й» и «ё» собираются обратно.

## Файлы

| Файл | Куда на карте Evo |
|---|---|
| [`build/vdac4/UNZIP4.WMF`](build/vdac4/UNZIP4.WMF) | `/WC` |
| [`../../Sound/modules/out/UNZIP4.ELF`](../../Sound/modules/out/UNZIP4.ELF) | `/WC/ESP` |
| [`../../Sound/modules/out/UNRAR4.ELF`](../../Sound/modules/out/UNRAR4.ELF) | `/WC/ESP` |

В `wc.ini`, раздел `[PLUGINS]`, — строка `UNZIP4.WMF` (ниже `FILEX.WMF`). Онлайн-обновление
([VDAC4UPD.WMF](../Online%20Update/README.md)) находит все три файла само; плагин, которого на карте
ещё нет, оно предлагает без отметки — его потом вписывают в `wc.ini`.

Исходники, сборка и проверки — в репозитории
[Wild Commander Improved](https://github.com/andrewinsidelazarev/Wild-Commander-Improved),
`source/plugins/unzip4.wmf`.
