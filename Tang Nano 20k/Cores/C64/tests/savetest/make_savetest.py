# SPDX-License-Identifier: GPL-3.0-or-later
# Дискета SAVETEST.D64 с программой «SAVE TEST» (savetest.bas) — проверка записи дисковода 8 (27.11.2026).
#
# Запуск:  python -I make_savetest.py                  — SAVETEST.D64 рядом с этим файлом
#          python -I make_savetest.py --out ФАЙЛ.D64   — в другое место
#          python -I make_savetest.py --after N        — дискета, какой её оставил бы N-й запуск программы
#                                                         (с файлами COUNT и DATA) — для модели ядра
#          python -I make_savetest.py --script ФАЙЛ    — ещё и сценарий модели ядра (sim/run_model.py --script)
#
# Как устроены файлы, которые здесь собираются (для начинающего):
#
# 1. Программа BASIC в памяти C64 — это не текст, а цепочка строк. Каждая строка:
#      2 байта — адрес следующей строки (младший байт первым), 2 байта — номер строки,
#      сама строка, где ключевые слова (PRINT, GOTO…) заменены одним байтом-токеном ($80…$CB), и байт 0.
#    После последней строки — «адрес следующей» 0000: конец программы. C64 сам делает такую замену, когда
#    вы набираете строку и жмёте Return; здесь то же делает tokenize().
#    Файл PRG — это два байта адреса загрузки ($0801 — начало BASIC) и затем байты программы.
#
# 2. D64 — образ дискеты 1541: 35 дорожек, на дорожках 1–17 по 21 сектору, 18–24 по 19, 25–30 по 18,
#    31–35 по 17; сектор — 256 байт, всего 683 сектора = 174 848 байт. Дорожка 18 служебная:
#      сектор 0 — BAM (Block Availability Map): по 4 байта на дорожку — сколько свободно и битовая карта
#                 «сектор свободен»; там же имя диска и его ID;
#      сектор 1 и дальше — каталог: по 8 записей по 32 байта (тип, где первый сектор файла, имя, длина).
#    Файл — цепочка секторов: байты 0–1 сектора — дорожка и сектор следующего, в последнем секторе
#    байт 0 = 0, а байт 1 — номер последнего занятого байта. Полезных байтов в секторе — 254.
import argparse
import sys
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8')
HERE = Path(__file__).resolve().parent

# Ключевые слова BASIC V2 в порядке токенов: первое — $80 (END), последнее — $CB (GO). C64 ищет их в
# строке именно в этом порядке, поэтому «INPUT#» ($84) находится раньше «INPUT» ($85), а «PRINT#» ($98)
# раньше «PRINT» ($99).
KEYWORDS = ('END FOR NEXT DATA INPUT# INPUT DIM READ LET GOTO RUN IF RESTORE GOSUB RETURN REM STOP ON WAIT '
            'LOAD SAVE VERIFY DEF POKE PRINT# PRINT CONT LIST CLR CMD SYS OPEN CLOSE GET NEW TAB( TO FN SPC( '
            'THEN NOT STEP + - * / ^ AND OR > = < SGN INT ABS USR FRE POS SQR RND LOG EXP COS SIN TAN ATN PEEK '
            'LEN STR$ VAL ASC CHR$ LEFT$ RIGHT$ MID$ GO').split()
assert len(KEYWORDS) == 0xCB - 0x80 + 1


def tokenize_line(text: str) -> bytes:
    """Строка BASIC без номера → байты с токенами (как CRUNCH в ПЗУ C64)."""
    out = bytearray()
    i = 0
    quote = False                    # внутри кавычек ключевые слова не заменяются
    raw = False                      # после REM — до конца строки, после DATA — до двоеточия
    data = False
    while i < len(text):
        c = text[i]
        if quote or raw:
            out.append(ord(c))
            if c == '"':
                quote = False
            i += 1
            continue
        if c == '"':
            quote = True
            out.append(ord(c))
            i += 1
            continue
        if data:
            out.append(ord(c))
            if c == ':':
                data = False
            i += 1
            continue
        for n, kw in enumerate(KEYWORDS):
            if text.startswith(kw, i):
                out.append(0x80 + n)
                i += len(kw)
                if kw == 'REM':
                    raw = True
                elif kw == 'DATA':
                    data = True
                break
        else:
            if c == '?':                 # «?» — сокращение PRINT
                out.append(0x99)
            else:
                out.append(ord(c))
            i += 1
    return bytes(out)


def petscii(text: str) -> bytes:
    """Только заглавные латинские, цифры и знаки: в PETSCII у них те же коды, что в ASCII."""
    for ch in text:
        if not (' ' <= ch <= ']'):
            sys.exit(f'знак {ch!r} не годится для C64 (только заглавные буквы, цифры, знаки)')
    return text.encode('ascii')


def read_source(path: Path):
    """Строки «номер текст» из .bas; строки с «#» и пустые — пояснения, их нет в программе."""
    lines = []
    for raw in path.read_text(encoding='utf-8').splitlines():
        if not raw.strip() or raw.lstrip().startswith('#'):
            continue
        num, _, rest = raw.strip().partition(' ')
        lines.append((int(num), rest))
    nums = [n for n, _ in lines]
    assert nums == sorted(nums) and len(set(nums)) == len(nums), 'номера строк должны идти по возрастанию'
    return lines


def build_prg(lines, base=0x0801) -> bytes:
    """Программа BASIC в памяти C64 с адреса base; PRG = адрес загрузки + эти байты."""
    mem = bytearray()
    for num, text in lines:
        body = tokenize_line(petscii(text).decode('ascii'))
        nxt = base + len(mem) + 4 + len(body) + 1          # адрес следующей строки
        mem += bytes([nxt & 255, nxt >> 8, num & 255, num >> 8]) + body + b'\0'
    mem += b'\0\0'                                         # «следующей строки нет» — конец программы
    return bytes([base & 255, base >> 8]) + bytes(mem)


def detokenize(prg: bytes):
    """Обратно в текст (как LIST) — самопроверка tokenize()."""
    base = prg[0] | prg[1] << 8
    mem = prg[2:]
    p = 0
    out = []
    while True:
        link = mem[p] | mem[p + 1] << 8
        if link == 0:
            return out
        num = mem[p + 2] | mem[p + 3] << 8
        q = p + 4
        text = ''
        quote = False
        while mem[q]:
            b = mem[q]
            if b == 0x22:
                quote = not quote
            text += KEYWORDS[b - 0x80] if b >= 0x80 and not quote else chr(b)
            q += 1
        out.append((num, text))
        assert link == base + q + 1, f'строка {num}: неверный адрес следующей'
        p = q + 1


# ---------- дискета D64 ----------

SPT = [21] * 17 + [19] * 7 + [18] * 6 + [17] * 5              # секторов на дорожках 1…35


def offset(track: int, sector: int) -> int:
    """Смещение сектора в файле D64: все сектора прежних дорожек плюс номер сектора."""
    return (sum(SPT[:track - 1]) + sector) * 256


class D64:
    def __init__(self, name: str, disk_id: str):
        self.d = bytearray(174848)
        self.free = [set(range(n)) for n in SPT]               # свободные сектора каждой дорожки
        self.free[17] -= {0, 1}                                # 18/0 — BAM, 18/1 — первый сектор каталога
        self.name, self.disk_id = petscii(name), petscii(disk_id)
        self.dir = []                                          # записи каталога по 32 байта (без первых двух)

    def alloc(self, count: int):
        """count секторов под файл, как их выбирает DOS 1541: с дорожки 17 вниз, затем с 19 вверх,
        на дорожке — через 10 секторов (пока DOS обрабатывает сектор, диск поворачивается дальше)."""
        order = list(range(17, 0, -1)) + list(range(19, 36))
        got = []
        for t in order:
            s = 0
            while self.free[t - 1] and len(got) < count:
                while s not in self.free[t - 1]:
                    s = (s + 1) % SPT[t - 1]
                self.free[t - 1].discard(s)
                got.append((t, s))
                s = (s + 10) % SPT[t - 1]
            if len(got) == count:
                return got
        sys.exit('на дискете нет места')

    def add(self, name: str, kind: int, data: bytes):
        """Файл: kind 0x82 — PRG, 0x81 — SEQ (0x80 — бит «файл закрыт»)."""
        chunks = [data[i:i + 254] for i in range(0, len(data), 254)] or [b'']
        secs = self.alloc(len(chunks))
        for k, (t, s) in enumerate(secs):
            body = chunks[k]
            if k + 1 < len(secs):
                head = bytes(secs[k + 1])                      # где следующий сектор
            else:
                head = bytes([0, len(body) + 1])               # последний: номер последнего байта
            o = offset(t, s)
            self.d[o:o + 256] = (head + body).ljust(256, b'\0')
        e = bytearray(30)
        e[0] = kind
        e[1:3] = bytes(secs[0])
        e[3:19] = petscii(name).ljust(16, b'\xa0')             # имя дополняется кодом $A0
        e[28] = len(secs) & 255                                # длина в блоках (секторах)
        e[29] = len(secs) >> 8
        self.dir.append(bytes(e))

    def image(self) -> bytes:
        bam = bytearray(256)
        bam[0:4] = bytes([18, 1, 0x41, 0])                     # каталог с 18/1, формат «A»
        for t in range(1, 36):
            bits = sum(1 << s for s in self.free[t - 1])
            bam[4 * t:4 * t + 4] = bytes([len(self.free[t - 1]), bits & 255, bits >> 8 & 255, bits >> 16])
        bam[0x90:0xA0] = self.name.ljust(16, b'\xa0')
        bam[0xA0:0xA2] = b'\xa0\xa0'
        bam[0xA2:0xA4] = self.disk_id
        bam[0xA4] = 0xA0
        bam[0xA5:0xA7] = b'2A'                                 # версия DOS
        bam[0xA7:0xAB] = b'\xa0' * 4
        assert len(self.dir) <= 8, 'программа рассчитана на один сектор каталога'
        sec = bytearray(256)
        sec[1] = 0xFF                                          # следующего сектора каталога нет
        for k, e in enumerate(self.dir):
            sec[32 * k + 2:32 * k + 32] = e
        d = bytearray(self.d)
        d[offset(18, 0):offset(18, 0) + 256] = bam
        d[offset(18, 1):offset(18, 1) + 256] = sec
        return bytes(d)


def data_line(i: int, n: int) -> str:
    """Строка I файла DATA при запуске N — то же, что подпрограмма 700 в savetest.bas."""
    b = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' * 2
    r = (i + n) % 26
    return b[r:r + 26]


def model_script(prg: bytes, frames: int) -> str:
    """Сценарий модели ядра: диск в дисковод, программа в память мостом (кусками по 64 байта — 16 слов,
    как пишет ESP), указатели конца программы (как LOAD), RUN; каждые 50 кадров — экран ($0400) и каталог."""
    mem = prg[2:]
    end = 0x0801 + len(mem)
    lines = ['2 wr 0x16c 1']
    for k in range(0, len(mem), 64):
        lines.append('80 pokeh 0x%04x %s' % (0x0801 + k, mem[k:k + 64].hex()))
    lines.append('80 pokeh 0x002d ' + bytes([end & 255, end >> 8] * 3).hex())
    lines.append('82 type RUN\\n')
    for f in range(100, frames + 1, 50):
        for row in range(25):
            lines.append('%d peek 0x%04x 40' % (f, 0x0400 + 40 * row))
        for k in range(0, 256, 32):
            lines.append('%d peek 0x%06x 32' % (f, 0x100000 + offset(18, 1) + k))
    return '\n'.join(lines) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', type=Path, default=HERE / 'SAVETEST.D64')
    ap.add_argument('--after', type=int, default=0)
    ap.add_argument('--script', type=Path)
    ap.add_argument('--frames', type=int, default=1500)
    a = ap.parse_args()

    lines = read_source(HERE / 'savetest.bas')
    prg = build_prg(lines)
    assert detokenize(prg) == lines, 'токены не переводятся обратно в тот же текст'
    disk = D64('VDAC4 SAVE TEST', 'V4')
    disk.add('SAVE TEST', 0x82, prg)
    if a.after:                                   # как после N-го запуска: COUNT и DATA (PRINT# — « N », Return)
        disk.add('COUNT', 0x81, b' %d \r' % a.after)
        disk.add('DATA', 0x81, b''.join(data_line(i, a.after).encode() + b'\r' for i in range(1, 17)))
    img = disk.image()
    a.out.write_bytes(img)
    free = sum(len(f) for t, f in enumerate(disk.free) if t != 17)
    print(f'{a.out}: программа {len(prg) - 2} байт ({(len(prg) + 253) // 254} блоков), свободно {free} блоков')
    if a.script:
        a.script.write_text(model_script(prg, a.frames), encoding='ascii', newline='\n')
        print(f'{a.script}: сценарий модели, {a.frames} кадров')


if __name__ == '__main__':
    main()
