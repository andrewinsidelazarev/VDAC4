# Раздел FAT16 внутри образа диска (22.12.2026): ровно столько, сколько нужно сценариям make_hdd.py и update_hdd.py.
import struct


class Fat16:
    """Раздел FAT16 внутри образа диска: ровно столько, сколько нужно этому сценарию."""

    def __init__(self, image):
        self.d = image
        self.part = struct.unpack_from('<I', image, 446 + 8)[0] * 512          # первый раздел таблицы MBR
        bps, self.spc, rsv, self.nfat, self.nroot, tot16, _, self.fatsz = struct.unpack_from('<HBHBHHBH', image,
                                                                                               self.part + 11)
        if bps != 512 or image[self.part + 54:self.part + 59] != b'FAT16':
            raise SystemExit('в образе нет раздела FAT16 с секторами по 512 байт')
        self.fat = self.part + rsv * 512
        self.root = self.fat + self.nfat * self.fatsz * 512
        self.data = self.root + self.nroot * 32
        self.csize = self.spc * 512
        total = tot16 or struct.unpack_from('<I', image, self.part + 32)[0]
        self.clusters = (self.part + total * 512 - self.data) // self.csize

    @staticmethod
    def format(source, cylinders=136, spc=32):
        """Новый пустой диск: один загрузочный раздел FAT16. Загрузочный код — от раздела source."""
        total = cylinders * 16 * 63
        d = bytearray(total * 512)
        d[0:446] = source.d[0:446]                      # код главной загрузочной записи
        count = total - 63                              # раздел — с сектора 63 до конца диска
        end = cylinders - 1
        d[446:462] = bytes([0x80, 1, 1, 0, 0x06, 15, 63 | (end >> 8) << 6, end & 0xff]) + struct.pack('<II', 63, count)
        d[510:512] = b'\x55\xaa'
        part = 63 * 512
        d[part:part + 512] = source.d[source.part:source.part + 512]    # загрузочный сектор раздела
        fatsz = 1                                       # секторов в одной таблице FAT: подбираем под число кластеров
        while (((count - 1 - 32 - 2 * fatsz) // spc) + 2) * 2 > fatsz * 512:
            fatsz += 1
        struct.pack_into('<HBHBHHBHHHII', d, part + 11, 512, spc, 1, 2, 512, 0, 0xf8, fatsz, 63, 16, 63, count)
        for n in range(2):
            struct.pack_into('<HH', d, part + (1 + n * fatsz) * 512, 0xfff8, 0xffff)
        fs = Fat16(d)
        if fs.clusters < 4085 + 16:
            raise SystemExit('для FAT16 мало кластеров: диск нужен больше')
        return fs

    def copy_tree(self, folder, source, source_folder, skip=()):
        """Скопировать папку другого диска со всем содержимым; даты и свойства файлов сохраняются."""
        for at in source.slots(source_folder):
            e = bytes(source.d[at:at + 32])
            if e[0] == 0:
                break
            if e[0] == 0xe5 or e[11] == 0x0f or e[11] & 8 or e[0:1] == b'.':
                continue                                # стёртые, длинные имена, метка диска, «.» и «..»
            base, ext = e[:8].decode('cp437').rstrip(), e[8:11].decode('cp437').rstrip()
            name = base + ('.' + ext if ext else '')
            if name in skip:
                continue
            first, size = struct.unpack_from('<HI', e, 26)
            if e[11] & 0x10:
                self.copy_tree(self.mkdir(name, folder), source, first)
            else:
                data = b''.join(bytes(source.d[source.offset(c):source.offset(c) + source.csize]) for c in source.chain(first))[:size]
                self.write(folder, name, data)
                new = self.find(folder, name)
                self.d[new + 11] = e[11]
                self.d[new + 22:new + 26] = e[22:26]

    # --- таблица FAT: номер следующего кластера цепочки; пишется в обе копии
    def get(self, c):
        return struct.unpack_from('<H', self.d, self.fat + c * 2)[0]

    def put(self, c, value):
        for n in range(self.nfat):
            struct.pack_into('<H', self.d, self.fat + n * self.fatsz * 512 + c * 2, value)

    def chain(self, c):
        out = []
        while 2 <= c < 0xfff0:
            out.append(c)
            c = self.get(c)
        return out

    def offset(self, c):
        return self.data + (c - 2) * self.csize

    def store(self, data):
        """Положить данные в свободные кластеры; возвращает номер первого (0 — данных нет)."""
        need = (len(data) + self.csize - 1) // self.csize
        free = [c for c in range(2, self.clusters + 2) if self.get(c) == 0][:need]
        if len(free) < need:
            raise SystemExit('на диске образа нет места')
        for i, c in enumerate(free):
            piece = data[i * self.csize:(i + 1) * self.csize]
            self.d[self.offset(c):self.offset(c) + self.csize] = piece.ljust(self.csize, b'\0')
            self.put(c, free[i + 1] if i + 1 < need else 0xffff)
        return free[0] if free else 0

    # --- папки: записи по 32 байта; у корня место постоянное, у прочих — цепочка кластеров
    def slots(self, folder):
        """Адреса всех записей папки в образе (folder: 0 — корень, иначе первый кластер папки)."""
        if folder == 0:
            return list(range(self.root, self.data, 32))
        return [self.offset(c) + i for c in self.chain(folder) for i in range(0, self.csize, 32)]

    @staticmethod
    def name83(name):
        base, _, ext = name.upper().partition('.')
        if not 0 < len(base) <= 8 or len(ext) > 3:
            raise SystemExit(f'имя {name} не помещается в 8.3')
        return base.ljust(8).encode('ascii') + ext.ljust(3).encode('ascii')

    def find(self, folder, name):
        key = self.name83(name)
        for at in self.slots(folder):
            if self.d[at] == 0:
                break
            if self.d[at] != 0xe5 and self.d[at + 11] != 0x0f and bytes(self.d[at:at + 11]) == key:
                return at
        return None

    def entry(self, folder, name, attr, cluster, size):
        """Записать запись папки: поверх прежней с этим именем или в первое свободное место."""
        at = self.find(folder, name)
        if at is None:
            at = next((a for a in self.slots(folder) if self.d[a] in (0, 0xe5)), None)
            if at is None and folder != 0:
                # записи в папке кончились: ей добавляется ещё один кластер (у корня место постоянное)
                last = self.chain(folder)[-1]
                more = self.store(bytes(self.csize))
                self.put(last, more)
                at = self.offset(more)
            if at is None:
                raise SystemExit('в папке образа нет свободных записей')
        stamp = struct.pack('<HH', 12 << 11, (2026 - 1980) << 9 | 12 << 5 | 22)     # 12:00, 22.12.2026
        self.d[at:at + 32] = self.name83(name) + bytes([attr]) + bytes(10) + stamp + struct.pack('<HI', cluster, size)

    def write(self, folder, name, data):
        """Создать или заменить файл."""
        at = self.find(folder, name)
        if at is not None:
            for c in self.chain(struct.unpack_from('<H', self.d, at + 26)[0]):
                self.put(c, 0)                          # прежние кластеры — свободны
        self.entry(folder, name, 0x20, self.store(data), len(data))

    def mkdir(self, name, parent=0):
        """Папка в папке parent (0 — корень); возвращает её первый кластер."""
        at = self.find(parent, name)
        if at is not None:
            return struct.unpack_from('<H', self.d, at + 26)[0]
        c = self.store(bytes(self.csize))
        self.entry(parent, name, 0x10, c, 0)
        # записи «.» (сама папка) и «..» (родитель, у корня номер 0) — первыми в кластере папки
        stamp = struct.pack('<HH', 12 << 11, (2026 - 1980) << 9 | 12 << 5 | 22)
        for i, (dots, target) in enumerate(((b'.', c), (b'..', parent))):
            at = self.offset(c) + i * 32
            self.d[at:at + 32] = dots.ljust(11) + b'\x10' + bytes(10) + stamp + struct.pack('<HI', target, 0)
        return c

    def read(self, folder, name):
        at = self.find(folder, name)
        if at is None:
            raise SystemExit(f'в образе нет файла {name}')
        c, size = struct.unpack_from('<HI', self.d, at + 26)
        return b''.join(bytes(self.d[self.offset(x):self.offset(x) + self.csize]) for x in self.chain(c))[:size], c
