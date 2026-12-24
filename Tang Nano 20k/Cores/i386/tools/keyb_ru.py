#!/usr/bin/env python3
# Русская раскладка клавиатуры FreeDOS с переключением по Ctrl + Shift (24.12.2026).
#
#   python tools/keyb_ru.py KEYBRD2.SYS KEYBRU.SYS      — сделать файл раскладки
#   from keyb_ru import make                             — то же из других сценариев (make_hdd.py, update_hdd.py)
#
# ЗАЧЕМ. Драйвер клавиатуры FreeDOS (KEYB) берёт раскладку из файла-библиотеки KEYBRD2.SYS. В русской раскладке
# оттуда переключение зашито так: Alt + левый Shift — латинские буквы, Alt + правый Shift — русские. Привычнее
# Ctrl + Shift, как в Windows. Компилятора раскладок (KC) в образе FreeDOS «Lite» нет, поэтому сценарий правит
# готовую раскладку: формат описан в исходнике драйвера (KEYB.PAS, пакет KEYB) и разобран ниже.
#
# ФАЙЛ-БИБЛИОТЕКА (KCF): заголовок «KCF», 0, 1; байт признаков (бит 0 — «только чтение»: тогда у раскладок нет
# имён файлов); строка описания с длиной; дальше раскладки подряд:
#   слово — длина блока; блок: байт длины списка имён, список имён (номер 2 байта + имя, через запятую), данные;
#   байт — сумма всех байтов блока. Нулевая длина — конец.
# ДАННЫЕ РАСКЛАДКИ: байт — число подраскладок (у русской по две на кодовую страницу: латинская и русская), байт —
# число добавочных «плоскостей»; заголовок 20 байт; по 8 байт на подраскладку (кодовая страница и три адреса:
# блок клавиш, диакритика, строки); по 8 байт на плоскость (какие клавиши-модификаторы должны быть нажаты, какие
# нет). Плоскость — это столбец в записи клавиши: без модификаторов, с Shift, дальше добавочные.
# ЗАПИСЬ КЛАВИШИ: скан-код, байт признаков (младшие три бита — число столбцов минус 1, бит 7 — столбцы по два
# байта), байт «какие столбцы — команды», сами столбцы. Команда 120 + n — перейти на подраскладку n.
#
# ЧТО МЕНЯЕТСЯ.
#   1. Вторая добавочная плоскость (в ней стоят команды переключения) требовала Alt (признак 0008h). Теперь она
#      требует Ctrl (0004h).
#   2. В латинских подраскладках команда «на русскую» стояла только на правом Shift (скан-код 54), в русских
#      команда «на латинскую» — только на левом (42). Теперь в каждой подраскладке команда стоит на обоих Shift:
#      Ctrl + любой Shift переключает туда и обратно.
#   3. В библиотеке остаётся одна русская раскладка: файл в 20 раз меньше.
# Shift при этом надо нажимать, уже держа Ctrl. Пока раскладка загружена, сочетания Ctrl + Shift + клавиша до
# программ не доходят: Shift, нажатый при Ctrl, драйвер забирает себе.
#
# KEYB и раскладки — свободные программы (GNU GPL 2), автор раскладок — Henrique Peron. Этот сценарий и есть
# «исходный текст» изменения.
import struct
import sys

ALT, CTRL = 0x0008, 0x0004
LEFT_SHIFT, RIGHT_SHIFT = 42, 54


def library(data):
    """Разобрать библиотеку: (заголовок до первой раскладки, [блоки раскладок без длины и суммы])."""
    if data[:5] != b'KCF\x00\x01':
        raise SystemExit('это не библиотека раскладок KEYB (нет заголовка KCF)')
    at = 7 + data[6]
    head, blocks = data[:at], []
    while True:
        size, = struct.unpack_from('<H', data, at)
        at += 2
        if size == 0:
            return head, blocks
        if not data[5] & 1:
            raise SystemExit('библиотека с именами файлов раскладок — такой формат сценарий не разбирает')
        block = data[at:at + size]
        if sum(block) & 255 != data[at + size]:
            raise SystemExit('контрольная сумма раскладки в библиотеке не сходится')
        blocks.append(block)
        at += size + 1


def names(block):
    ids, out, i = block[1:1 + block[0]], [], 0
    while i < len(ids):
        j = ids.find(b',', i + 2)
        j = len(ids) if j < 0 else j
        out.append((struct.unpack_from('<H', ids, i)[0], ids[i + 2:j].decode('ascii')))
        i = j + 1
    return out


def entries(keys, at):
    """Записи блока клавиш с адреса at: [(адрес, длина, скан-код)]; за последней — нулевой байт."""
    out = []
    while keys[at]:
        size = 3 + ((keys[at + 1] & 7) + 1) * (2 if keys[at + 1] & 0x80 else 1)
        out.append((at, size, keys[at]))
        at += size
    return out


def make(source):
    """Из библиотеки KEYBRD2.SYS — библиотека с одной русской раскладкой, переключение Ctrl + Shift."""
    head, blocks = library(source)
    block = next((b for b in blocks if (0, 'RU') in names(b)), None)
    if block is None:
        raise SystemExit('в библиотеке нет русской раскладки RU')
    ids = block[:1 + block[0]]
    lay = bytearray(block[1 + block[0]:])
    subs, planes = lay[0], lay[1]
    plane = 20 + 8 * subs + 8 * (planes - 1)             # последняя плоскость — с командами переключения
    if planes != 2 or struct.unpack_from('<H', lay, plane)[0] != ALT:
        raise SystemExit('русская раскладка не та: плоскость переключения — не «Alt»')
    struct.pack_into('<H', lay, plane, CTRL)

    # Команда переключения — на оба Shift. Вставки сдвигают всё, что лежит дальше, поэтому идём с конца файла к
    # началу и поправляем адреса в таблице подраскладок.
    added = 0
    table = [list(struct.unpack_from('<4H', lay, 20 + 8 * i)) for i in range(subs)]
    for start in sorted({t[1] for t in table if t[1]}, reverse=True):
        items = entries(lay, start)
        codes = {code for _, _, code in items}
        have = next(((at, size) for at, size, code in items if code in (LEFT_SHIFT, RIGHT_SHIFT)
                     and size == 7 and 120 <= lay[at + 6] < 140), None)
        if have is None:
            continue                                    # подраскладка без переключения (общая часть, латиница 437…)
        other = RIGHT_SHIFT if lay[have[0]] == LEFT_SHIFT else LEFT_SHIFT
        if other in codes:
            raise SystemExit('русская раскладка не та: у второго Shift уже есть своя запись')
        copy = bytes([other]) + bytes(lay[have[0] + 1:have[0] + have[1]])
        # записи идут по возрастанию скан-кода: вставляем перед первой записью с бо́льшим кодом
        where = next((at for at, _, code in items if code > other), items[-1][0] + items[-1][1])
        lay[where:where] = copy
        added += 1
        for t in table:
            for k in (1, 2, 3):
                if t[k] > where or (t[k] == where and t[k] != start):
                    t[k] += len(copy)
    for i, t in enumerate(table):
        struct.pack_into('<4H', lay, 20 + 8 * i, *t)
    if added != 8:
        raise SystemExit(f'русская раскладка не та: переключение найдено в {added} подраскладках, а должно быть в 8')

    info = b'VDAC4: RU, Ctrl+Shift (keyb_ru.py)'
    out = bytearray(b'KCF\x00\x01\x01' + bytes([len(info) + 15]) + b'Henrique Peron' + b'\xff' + info)
    body = bytes(ids) + bytes(lay)
    out += struct.pack('<H', len(body)) + body + bytes([sum(body) & 255]) + b'\x00\x00'
    return bytes(out)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit('запуск: python tools/keyb_ru.py KEYBRD2.SYS KEYBRU.SYS')
    result = make(open(sys.argv[1], 'rb').read())
    open(sys.argv[2], 'wb').write(result)
    print(f'{sys.argv[2]}: {len(result)} байт — русская раскладка, переключение Ctrl + Shift')
