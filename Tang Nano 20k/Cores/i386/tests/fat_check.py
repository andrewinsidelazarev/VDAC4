# Независимая сверка нового диска (22.12.2026): читает FAT16 своим кодом и сравнивает с исходным диском.
# Проверяет: таблицы FAT одинаковы, цепочки не пересекаются и не рвутся, файлы и папки DOS те же до байта.
import struct
from pathlib import Path

ROOT_WANTED = {'KERNEL.SYS', 'COMMAND.COM', 'FDCONFIG.SYS', 'FDAUTO.BAT', 'FREEDOS', 'DN'}


class Disk:
    def __init__(self, path):
        self.d = Path(path).read_bytes()
        part, count = struct.unpack_from('<II', self.d, 446 + 8)
        bps, self.spc, rsv, nfat, nroot, tot16, _, fatsz = struct.unpack_from('<HBHBHHBH', self.d, part * 512 + 11)
        assert bps == 512 and self.d[510:512] == b'\x55\xaa' and self.d[part * 512 + 510:part * 512 + 512] == b'\x55\xaa'
        base = (part + rsv) * 512
        self.fat = [struct.unpack_from(f'<{fatsz * 256}H', self.d, base + n * fatsz * 512) for n in range(nfat)]
        self.root = base + nfat * fatsz * 512
        self.data = self.root + nroot * 32
        self.clusters = ((part + (tot16 or struct.unpack_from('<I', self.d, part * 512 + 32)[0])) * 512 - self.data) // (self.spc * 512)
        self.used = {}
        self.end = (part + count) * 512

    def chain(self, c, name):
        out = []
        while 2 <= c < 0xfff0:
            if c in self.used:
                raise SystemExit(f'кластер {c} сразу в «{self.used[c]}» и «{name}»')
            self.used[c] = name
            out.append(c)
            c = self.fat[0][c]
        size = self.spc * 512
        return b''.join(self.d[self.data + (x - 2) * size:self.data + (x - 1) * size] for x in out)

    def tree(self, raw=None, path='', only=None):
        raw = self.d[self.root:self.data] if raw is None else raw
        out = {}
        for i in range(0, len(raw), 32):
            e = raw[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 8 or e[:1] == b'.':
                continue
            ext = e[8:11].decode('cp437').rstrip()
            name = e[:8].decode('cp437').rstrip() + ('.' + ext if ext else '')
            if only and name not in only:
                continue
            first, size = struct.unpack_from('<HI', e, 26)
            body = self.chain(first, path + name)
            if e[11] & 0x10:
                out.update(self.tree(body, path + name + '/'))
            else:
                if len(body) < size:
                    raise SystemExit(f'{path}{name}: цепочка короче файла')
                out[path + name] = (body[:size], bytes(e[11:12]), bytes(e[22:26]))
        return out


def iso_tree(path):
    """Файлы установочного компакт-диска (ISO 9660) своим кодом: всё из корня, кроме папки BOOT."""
    d = Path(path).read_bytes()
    assert d[16 * 2048:16 * 2048 + 6] == b'\x01CD001'
    out = {}

    def walk(lba, size, prefix):
        at, end = lba * 2048, lba * 2048 + size
        while at < end:
            n = d[at]
            if n == 0:
                at = (at // 2048 + 1) * 2048
                continue
            name = d[at + 33:at + 33 + d[at + 32]]
            if name not in (b'\0', b'\1'):
                where, length = struct.unpack_from('<I', d, at + 2)[0], struct.unpack_from('<I', d, at + 10)[0]
                text = name.split(b';')[0].decode('ascii')
                y, mo, day, h, mi, s = d[at + 18:at + 24]
                stamp = struct.pack('<HH', h << 11 | mi << 5 | s // 2, (y + 1900 - 1980) << 9 | mo << 5 | day)
                if d[at + 25] & 2:
                    if prefix or text != 'BOOT':
                        walk(where, length, prefix + text + '/')
                else:
                    out[prefix + text] = (d[where * 2048:where * 2048 + length], b'\x20', stamp)
            at += n
    root = 16 * 2048 + 156
    walk(struct.unpack_from('<I', d, root + 2)[0], struct.unpack_from('<I', d, root + 10)[0], '')
    return out


def check_iso(disc, made):
    """Диски, поставленные с установочного компакт-диска: те же файлы до байта, FAT без лишнего."""
    tree = iso_tree(disc)
    # правки, без которых не ставится Windows (tools/himemx.py, tools/noswap.py): диск без них — брак
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
    import himemx
    if himemx.fix(tree['FREEDOS/BIN/HIMEMX.EXE'][0]) is not None:
        raise SystemExit(f'{disc}: HIMEMX.EXE без правки — Windows не поставится')
    if 'FREEDOS/BIN/NOSWAP.COM' not in tree or b'\r\nNOSWAP\r\n' not in tree['FDAUTO.BAT'][0]:
        raise SystemExit(f'{disc}: нет NOSWAP')
    return check(None, made, tree, 'с компакт-диска')


def check(source, made, src=None, what='DOS'):
    src = src or Disk(source).tree(only=ROOT_WANTED)
    for path in made:
        d = Disk(path)
        if d.fat[0] != d.fat[1]:
            raise SystemExit(f'{path}: копии FAT разные')
        new = d.tree()
        if new != src:
            raise SystemExit(f'{path}: состав не тот — лишние {sorted(set(new) - set(src))[:5]}, нет {sorted(set(src) - set(new))[:5]}')
        busy = {c for c in range(2, d.clusters + 2) if d.fat[0][c]}
        if busy != set(d.used):
            raise SystemExit(f'{path}: в FAT заняты лишние кластеры')
        if not 4085 <= d.clusters < 65525 or d.end > len(d.d):
            raise SystemExit(f'{path}: размер не для FAT16 — {d.clusters} кластеров')
        print(f'  сверка {Path(path).name}: {len(new)} файлов {what} те же до байта, кластеров {d.clusters}, занято {len(busy)}')
    return True
