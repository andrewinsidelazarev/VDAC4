"""Банк TGV FTVIEW4 (страница 16, src/tgv.c) на модели Z80.

Плагин исполняется процессором; WC API, SD и функции SDK FT812 — модели test_ftview.Machine и
test_core.CoreMachine (ESP — модель канала SPI платы VDAC4 из тестов Network проекта VDAC4). Свои
модели здесь:
- ядро FT812 (FtCore): REG_ID, REG_FRAMES (кадры ядра идут со временем Z80, 16,926 мс), REG_DLSWAP
  (смена листа — на следующем кадре ядра), RAM_G и сопроцессор: из потока команд собирается каждый
  показанный лист — адрес точек и палитры, тексты и числа панели;
- TGV.ELF (TgvElf): TG_OPEN/DATA/CTL/STAT как ../tgv_elf/main/app.c — флаг WANT
  (в «кольце» меньше 48 КБ), READY, звук идёт по времени Z80 после «играть» с заданным потоком
  байтов, пауза, громкость;
- два потока WC: поток ролика — страница панели (её же видит прямой GIPAG), свой поток плагина —
  отдельная страница (STREAM #FE), как в WC Improved (MD20.ASM XSTREAM: потоки плагина #F3/#F4).

Время модели — такты Z80 (14 МГц); тик WC — каждые 20 мс; sd_cost — тактов на сектор LOAD512 (медленная
карта).

Переходы между плеерами (общий список AVI + TGV) — BothMachine: слот Tang (0 — TS-Config, 1 — ядро
FT812, 3 — ядро видео), оба модуля ESP. Правила платы: из слота 0 первый обмен Evo с FT812 уводит Tang
в слот 1; ядро видео (START VIDEO.ELF) грузится только из слота 0 — иначе тест падает; в слот 0
возвращают EXIT VIDEO.ELF и TCTL 7 TGV.ELF. После возврата в слот 0 прошивка ESP ещё BRIDGE_MS
поднимает мост к flash Tang (tang_flash::begin) и только затем взводит переход в слот FT812: до
этого START VIDEO.ELF кончается отказом «ядро не встало» (как на плате 29.11.2026), а обмен Evo с
FT812 Tang никуда не уводит.
"""
import struct
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import test_ftview  # noqa: E402
from test_ftview import lfn_entries, rom_read  # noqa: E402
import test_core  # noqa: E402
from test_core import CoreMachine, VideoCore, VideoElf, frame, Hold, EspSide  # noqa: E402
import avigen  # noqa: E402

API_SPKE, API_UPPP, API_DWWW, API_LFFF, API_RGGG = 0x10, 0x11, 0x12, 0x13, 0x14
API_HOME, API_ENKE, API_ESC, API_PGU, API_PGD = 0x1B, 0x16, 0x17, 0x19, 0x1A

LINES = 16                       # маленький кадр: 512 + 16·256 = 4,5 КБ (тест быстрее)
MP3_RATE = 4000                  # байтов звука в секунду (32 кбит/с)
Z80_HZ = 14000000
FT_T = 1344 * 806 * Z80_HZ // 64000000   # тактов Z80 на кадр ядра FT (16,926 мс)
TICK_T = Z80_HZ // 50                    # тик WC — 20 мс
PANEL, STREAM0, STREAM1, WC_STREAM = 0xF8, 0xF3, 0xF4, 0xF5
# После возврата в слот 0: мост к flash Tang и взвод BOOT (прошивка ESP). Журнал платы 29.11.2026:
# «Tang reloaded» → «settings» → «armed» за 16 мс; здесь — с запасом.
BRIDGE_MS = 100
TGV_ELF = bytes(range(256)) * 3 + b'TGV.ELF end'


def frame_data(n, lines=LINES):
    """Кадр n: палитра TS-Config (RGB555) и точки — свои у каждого кадра."""
    pal = [(n * 37 + i * 113) & 0x7FFF for i in range(256)]
    pixels = bytes((n * 7 + y * 3 + x) & 255 for y in range(lines) for x in range(256))
    return struct.pack('<256H', *pal) + pixels


def rgb565(palette):
    words = struct.unpack('<256H', palette)
    return struct.pack('<256H', *(((w & 0x7FE0) << 1) | (w & 0x1F) for w in words))


def mp3_bytes(seconds):
    """«MP3» для модели TGV.ELF: байты-счётчик (модель их не декодирует, только считает)."""
    n = int(seconds * MP3_RATE)
    return bytes((i * 131 + (i >> 8)) & 255 for i in range(n))


def tgv_file(frames, seconds=None, lines=LINES):
    seconds = frames * 0.08192 if seconds is None else seconds
    mp3 = mp3_bytes(seconds)
    header = bytearray(512)
    header[:16] = b'TGA Video v0.2  '
    sectors = -(-len(mp3) // 512)
    struct.pack_into('<H', header, 16, sectors)
    struct.pack_into('<H', header, 32, lines)
    body = bytes(header) + mp3.ljust(sectors * 512, b'\0')
    return body + b''.join(frame_data(n, lines) for n in range(frames)), mp3


class FtCore:
    """Ядро FT812 (слот 1) для банка TGV: регистры, RAM_G, сопроцессор, показанные листы."""
    CMD_LEN = {0xFFFFFF0F: 4, 0xFFFFFF2E: 3}           # PROGRESS, NUMBER: слов параметров

    def __init__(self, machine):
        self.m = machine
        self.ramg = bytearray(0x40000)
        self.words, self.dl, self.displays = bytearray(), [], []
        self.swap_at = None
        self.texts, self.numbers = [], []
        self.text_buf = None

    def frames(self):
        return self.m.t // FT_T

    def read(self, addr, n):
        if addr == 0x302000:
            return bytes([0x7C]) + bytes(n - 1)
        if addr == 0x302004:
            return self.frames().to_bytes(4, 'little')[:n]
        if addr == 0x302054:
            pending = self.swap_at is not None and self.frames() < self.swap_at
            return bytes([2 if pending else 0]) + bytes(n - 1)
        if addr == 0x302574:
            return (0xFFC).to_bytes(4, 'little')[:n]
        if addr >= 0x300000:                    # прочие регистры (REG_CPURESET и т. п.) — 0
            return bytes(n)
        if addr >= 0x200000:
            return rom_read(addr, n)
        if addr < len(self.ramg):
            return bytes(self.ramg[addr:addr + n])
        return bytes(n)

    def write(self, addr, data):
        if addr < len(self.ramg):
            self.ramg[addr:addr + len(data)] = data
        elif addr == 0x302578:
            self.words += data
            while len(self.words) >= 4:
                if not self._word():
                    break

    def _take(self, k):
        out = [int.from_bytes(self.words[i * 4:i * 4 + 4], 'little') for i in range(k)]
        del self.words[:k * 4]
        return out

    def _word(self):
        w = int.from_bytes(self.words[:4], 'little')
        if w == 0xFFFFFF00:                     # CMD_DLSTART
            self._take(1)
            self.dl, self.texts, self.numbers = [], [], []
        elif w == 0xFFFFFF01:                   # CMD_SWAP: лист — со следующего кадра ядра
            self._take(1)
            self.swap_at = self.frames() + 1
            self.displays.append(dict(at=self.swap_at, dl=self.dl, texts=self.texts, numbers=self.numbers,
                                      sound=self.m.elf.played_ms() if hasattr(self.m.elf, 'played_ms') else 0,
                                      **self._bitmap()))
        elif w == 0xFFFFFF0C:                   # CMD_TEXT: x, y, шрифт, опции, строка до кратного 4
            body = bytes(self.words[12:])
            if b'\0' not in body:
                return False
            s = body.split(b'\0')[0]
            words = 3 + (len(s) + 4) // 4
            self._take(words)
            self.texts.append(s.decode('cp866'))
        elif w in self.CMD_LEN:
            k = 1 + self.CMD_LEN[w]
            if len(self.words) < k * 4:
                return False
            ws = self._take(k)
            if w == 0xFFFFFF2E:
                self.numbers.append(ws[3])
        elif w >> 24 == 0xFF:
            raise AssertionError(('команда сопроцессора вне модели', hex(w)))
        else:
            self.dl.append(self._take(1)[0])
        return True

    def _bitmap(self):
        """Адрес точек и палитры показанного листа и что в RAM_G по ним в момент смены."""
        src = [w & 0x3FFFFF for w in self.dl if w >> 24 == 0x01]
        pal = [w & 0x3FFFFF for w in self.dl if w >> 24 == 0x2A]
        out = dict(src=src[0] if src else None, pal=pal[0] if pal else None)
        if src and pal:
            out['pixels'] = bytes(self.ramg[src[0]:src[0] + 256 * self.m.lines])
            out['palette'] = bytes(self.ramg[pal[0]:pal[0] + 512])
        return out


class TgvElf(VideoElf):
    """Прошивка ESP и TGV.ELF 1.1: модуль (как VIDEO.ELF у test_core) и команды #E0…#E3."""

    def __init__(self, rate=MP3_RATE, volume=255, **kw):
        super().__init__(app='tgv', **kw)
        self.rate, self.volume = rate, volume
        self.sessions, self.ctl = [], []
        self.s = None

    def now_ms(self):
        return self.machine.t * 1000 // Z80_HZ

    def played_ms(self):
        s = self.s
        if not s or s['play'] is None:
            return 0
        t = (s['paused'] if s['paused'] is not None else self.now_ms()) - s['play'] - s['pause_total']
        return max(0, min(t, len(s['data']) * 1000 // self.rate))

    def status_frame(self):
        s = self.s
        flags = 0
        received = len(s['data']) if s else 0
        total = s['total'] if s else 0
        played = self.played_ms()
        played_bytes = played * self.rate // 1000
        done = bool(s) and total > 0 and played_bytes >= total
        if s and received < total and received - played_bytes < 48 * 1024:
            flags |= 1                                      # WANT
        if s and s['play'] is not None and s['paused'] is None and not done:
            flags |= 2                                      # PLAYING
        if s and received >= min(total, 2048):
            flags |= 4                                      # READY
        if done:
            flags |= 8                                      # DONE
        if getattr(self, 'slot0', False):
            flags |= 0x20                                   # SLOT0
        return frame(0xF5, struct.pack('<BIIIHB', flags, 256 * 1024 - received, received, played, 0,
                                       self.volume))

    def __call__(self, cmd, payload):
        if not 0xE0 <= cmd <= 0xE3 or self.app is None:
            return super().__call__(cmd, payload)
        self.commands.append(cmd)
        if cmd == 0xE0:
            self.s = dict(total=struct.unpack('<I', payload)[0], data=bytearray(), play=None, paused=None,
                          pause_total=0, opened=self.machine.t)
            self.sessions.append(self.s)
            return frame(0xF4, b'\0')
        s = self.s
        if cmd == 0xE1:
            assert s is not None and len(s['data']) + len(payload) <= s['total'], 'TDATA сверх длины'
            assert len(payload) <= 1024
            s['data'] += payload
        elif cmd == 0xE2:
            op = payload[0]
            self.ctl.append((self.machine.ft.frames(), op))
            if op == 1 and s and s['play'] is None:
                s['play'] = self.now_ms()
            elif op == 2 and s and s['paused'] is None:
                s['paused'] = self.now_ms()
            elif op == 3 and s and s['paused'] is not None:
                s['pause_total'] += self.now_ms() - s['paused']
                s['paused'] = None
            elif op == 4:
                self.s = None
            elif op in (5, 6):
                self.volume = min(255, self.volume + 16) if op == 5 else max(0, self.volume - 16)
            elif op == 7:                                   # Tang — в слот 0 (core_back)
                self.slot0 = True
                self.machine.slot = 0
        return self.status_frame()


class TgvMachine(CoreMachine):
    """Банк TGV: ядро FT — FtCore, ESP — TgvElf, два потока WC (страница панели и свой поток)."""

    def __init__(self, data, *, elf=None, lines=LINES, sd_cost=0, module=True, bank='tgv', **kw):
        self.lines, self.sd_cost = lines, sd_cost
        self.t, self.next_tick = 0, TICK_T
        self.apos, self.adata = None, None           # свой поток плагина: позиция и файл
        self.audio_reads, self.frame_reads = [], []
        self.slot = 0                                # слот Tang (BothMachine)
        elf_file = TGV_ELF if module else None
        super().__init__(data, elf=elf or TgvElf(), bank=bank, elf_file=elf_file, **kw)
        self.video = self.core                       # ядро видео (модель test_core)
        self.ft = FtCore(self)
        self.core = self.ft
        self.chip = self.ft
        self.cpu.memory[0x6000] = self.cpu.memory[0x600B] = PANEL
        self.set('_filesize', len(data), 4)

    def input(self, port):
        # ts_rreg(TS_STATUS): VDAC2 есть (биты 2…0 = 7)
        if port & 0xFF == 0xAF and not self.slave.selected:
            return 7
        return super().input(port)

    def wc_files(self, a):
        m = self.cpu
        if a == 0x39:                                # STREAM
            d = (m.de >> 8) & 0xFF
            self.stream_log.append(d)
            if d == 0xFD and not self.wc_service:
                m.a, m.f = 2, 0
                return
            self.cwd = {0xFD: '/wc', 0xFE: 'panel', 0xFF: '/'}.get(d, self.cwd)
            page = {0xFD: WC_STREAM, 0xFE: STREAM0, 0: STREAM0, 1: STREAM1}
            m.memory[0x600B] = page.get(d, m.memory[0x600B])
            m.a, m.f = 0, 0x40
        elif a == 0x3B:                              # FENTRY: /WC/ESP/TGV.ELF
            flag = m.memory[m.hl]
            name = bytes(m.memory[m.hl + 1:m.hl + 40]).split(b'\0')[0].decode().upper()
            self.fentries.append((self.cwd, flag, name))
            key = (self.cwd, flag, name)
            if key in (('/', 0x10, 'WC'), ('/wc', 0x10, 'ESP')):
                self.found, size = self.cwd.rstrip('/') + '/' + name.lower(), 0
            elif key == ('/wc/esp', 0, 'TGV.ELF') and self.elf_file is not None:
                self.found, size = 'file', len(self.elf_file)
            else:
                self.found = None
            if self.found:
                m.hl, m.de, m.f = size & 0xFFFF, size >> 16, 0
            else:
                m.f = 0x40
        else:
            super().wc_files(a)

    def api(self):
        m = self.cpu
        a = m.a
        if a == 0x50:
            # API 80 (MNG0VPL, MD20.ASM): видеостраница A' + #20 — в окно #0000, #6000 — она. Страница
            # WildDOS из окна уходит: прямой вход GIPAG (#44D7) после этого работал бы с видеопамятью.
            page = m._Z80State__alt_af[1]
            if page < 0x40:
                m.memory[0x6000] = page + 0x20
        audio = m.memory[0x600B] == STREAM0 and not self.reading_elf
        if a == 0x30 and self.sd_cost:
            self.t += self.sd_cost * m.b
        if audio and a in (0x30, 0x32, 0x3D):
            if a == 0x32:                            # GIPAGPL по кластеру из #7F28
                cluster = int.from_bytes(m.memory[0x7F28:0x7F2C], 'little')
                for chain, data, eoc in self.objects:
                    if cluster in chain:
                        break
                else:
                    raise AssertionError(('GIPAGPL потока звука вне файлов', cluster))
                self.adata, self.apos = data, chain.index(cluster) * self.spc * 512
                self.audio_reads.append(('gipag', self.apos))
            elif a == 0x3D:
                self.apos += m.b * 512
                self.audio_reads.append(('skip', m.b))
            else:
                count = m.b * 512
                assert self.apos is not None and self.apos + count <= len(self.adata) + 511, 'звук: за файлом'
                m.set_memory_block(m.hl, self.adata[self.apos:self.apos + count].ljust(count, b'\xA5'))
                self.audio_reads.append(('read', self.apos, count))
                self.apos += count
                m.hl = (m.hl + count) & 0xFFFF
            m.a, m.f = 0, 0x40
            self.api_calls.append(a)
            self.page_log.append(None)
            self.ret()
            return
        if a == 0x30 and m.memory[0x600B] == PANEL:
            self.frame_reads.append((self.pos, m.b))
        super().api()

    def call(self, name, args=b'', limit=30000):
        """Как CoreMachine.call, но время — такты Z80: тик WC — каждые 20 мс, кадры ядра FT — по ним же."""
        m = self.cpu
        m.sp = 0x5D00
        m.set_memory_block(m.sp, b'\x00\x70' + args)
        m.pc = self.s[name]
        for _ in range(limit):
            m.ticks_to_stop = 50000
            event = m.run()
            self.t += 50000 - int.from_bytes(bytes(m._StateBase__ticks_to_stop), 'little')
            while self.t >= self.next_tick:
                self.next_tick += TICK_T
                m.memory[0x6009] = (m.memory[0x6009] + 1) & 255
                if self.kb_count not in (0, 0xFF):
                    self.kb_count -= 1
            if m.pc == 0x7000:
                return
            if event & 1:
                if m.pc == 0x6006:
                    self.api()
                elif m.pc in self.stubs:
                    self.stub(self.stubs[m.pc])
        raise AssertionError(('Execution limit', name, hex(m.pc)))


class BothChip:
    """SPI FT812 платы: в слоте 1 — ядро FT812, в слоте 3 — ядро видео; из слота 0 (TS-Config) первый
    обмен уводит Tang в слот 1 (BOOT взведён прошивкой ESP)."""

    def __init__(self, machine):
        self.m = machine

    def _core(self):
        m = self.m
        if m.slot == 0 and m.t >= m.bridge_at:   # BOOT взведён — первый обмен уводит в слот FT812
            m.slot = 1
            m.slot_log.append(1)
        return m.video if m.slot == 3 else m.ft

    def read(self, addr, n):
        if self.m.slot == 0 and self.m.t < self.m.bridge_at:
            return bytes(n)                      # TS-Config, BOOT ещё не взведён: FT812 не отвечает
        return self._core().read(addr, n)

    def write(self, addr, data):
        if self.m.slot == 0 and self.m.t < self.m.bridge_at:
            return None
        return self._core().write(addr, data)


class BothElf(TgvElf):
    """Оба модуля ESP: TGV.ELF и VIDEO.ELF (по имени APP_START). START VIDEO.ELF — только из слота 0."""

    def __call__(self, cmd, payload):
        m = self.machine
        if cmd == 0x6C:
            self.app_name = 'tgv' if payload.split(b'\0')[0] == b'TGV.ELF' else 'video'
            self.state, self.exit_seen, self.load_polls = 0, False, 3
        if cmd == 0x70 and self.app == 'video':
            assert m.slot == 0, ('ядро видео грузится только из слота 0 (TS-Config)', m.slot)
            # мост к flash Tang ещё не поднят — слот 3 не читается, ядро не грузится (ошибка 255)
            self.core_error = m.t < m.bridge_at
            m.early_starts += self.core_error
        was = self.state
        out = super().__call__(cmd, payload)
        if self.app_name == 'video' or self.app == 'video':
            if was != 2 and self.state == 2:
                m.slot = 3
                m.slot_log.append(3)
            if was == 2 and self.state == 3:
                m.slot = 0
                m.slot_log.append(0)
                m.bridge_at = m.t + BRIDGE_MS * Z80_HZ // 1000
        if cmd == 0xE2 and payload[:1] == b'\x07':
            m.slot_log.append(0)
            m.bridge_at = m.t + BRIDGE_MS * Z80_HZ // 1000
        return out


class BothMachine(TgvMachine):
    """Оба плеера: банк TGV и банк ядра видео, слоты Tang, оба модуля в /WC/ESP."""

    def __init__(self, data, *, bank='tgv', **kw):
        self.slot_log = []
        self.bridge_at = 0                           # с этого времени мост к flash Tang готов
        self.early_starts = 0                        # START VIDEO.ELF до готовности моста
        super().__init__(data, elf=BothElf(), bank=bank, **kw)
        self.core = self.video                       # VideoElf: эпохи ядра видео
        self.chip = BothChip(self)

    def wc_files(self, a):
        m = self.cpu
        if a == 0x3B:                                # FENTRY: и TGV.ELF, и VIDEO.ELF
            flag = m.memory[m.hl]
            name = bytes(m.memory[m.hl + 1:m.hl + 40]).split(b'\0')[0].decode().upper()
            if (self.cwd, flag) == ('/wc/esp', 0) and name in ('TGV.ELF', 'VIDEO.ELF'):
                self.fentries.append((self.cwd, flag, name))
                self.found = 'file'
                m.hl, m.de, m.f = len(self.elf_file) & 0xFFFF, len(self.elf_file) >> 16, 0
                return
        super().wc_files(a)


def tgv_volume(m, others=(), avis=(), current=b'BETA    TGV'):
    """Каталог: текущий ролик (BETA.TGV), другие TGV (имя, кадров), ролики AVI MJPEG (имя, кадров),
    испорченный TGV и чужой AVI. В общем списке имена — с расширением."""
    d = bytearray(m.dir_entry(b'.          ', 0, 0, 0x10) + m.dir_entry(b'..         ', 0, 0, 0x10))
    files = {'BETA': m.objects[0][0][0]}
    d.extend(m.dir_entry(current, files['BETA'], len(m.objects[0][1])))
    for name, frames in avis:
        # кадры по 4 КБ: ролик AVI длиннее роликов TGV этих тестов
        data, _, info = avigen.make_avi(frames, audio=False, frame=lambda n: bytes([n & 255]) * 4096)
        c = m.add_object(data)
        sfn = (name.upper()[:8].ljust(8) + 'AVI').encode()
        d.extend(lfn_entries(name + '.avi', sfn))
        d.extend(m.dir_entry(sfn, c, len(data)))
        files[name] = (c, len(data), data, info)
    for name, frames in others:
        data = tgv_file(frames)[0]
        c = m.add_object(data)
        sfn = (name.upper()[:8].ljust(8) + 'TGV').encode()
        d.extend(lfn_entries(name + '.tgv', sfn))
        d.extend(m.dir_entry(sfn, c, len(data)))
        files[name] = (c, len(data))
    bad = bytearray(tgv_file(3)[0])
    struct.pack_into('<H', bad, 32, 15)              # нечётное число строк — не TGV
    c = m.add_object(bytes(bad))
    d.extend(m.dir_entry(b'BAD     TGV', c, len(bad)))
    c = m.add_object(b'RIFF....AVI ')
    d.extend(m.dir_entry(b'CLIP    AVI', c, 12))
    d.extend(bytes(-len(d) % 512 + 512))
    m.dir_cluster = m.add_object(bytes(d), eoc=True)
    return files


def esc_when(cond):
    """Шаг сценария: условие — и Esc (флаг ABT)."""
    return (cond, lambda mm: mm.cpu.memory.__setitem__(0x6004, 1))


@unittest.skipIf(EspSide is None, 'нет тестов Network VDAC4 (VDAC4_NETWORK_TESTS)')
class TgvTests(unittest.TestCase):

    def run_tgv(self, m, limit=40000):
        m.call('_far_entry', limit=limit)
        return m

    def frame_of(self, disp, lines=LINES):
        """Номер кадра ролика по содержимому RAM_G показанного листа (точки и палитра)."""
        for n in range(10000):
            fd = frame_data(n, lines)
            if disp['pixels'] == fd[512:] :
                self.assertEqual(disp['palette'], rgb565(fd[:512]), ('палитра не того кадра', n))
                return n
        self.fail('на экране не кадр ролика')

    def shown(self, m):
        return [d for d in m.ft.displays if d.get('src') is not None and d['pal'] is not None]

    def check_exit(self, m):
        e = m.elf
        self.assertEqual(e.commands[-1], 0x6D, 'последней — APP_STOP')
        self.assertEqual(m.wc_calls[-2:], [(0x50, 0), (0x40, 0)], 'текст WC')
        self.assertEqual(m.cpu.memory[0x600B], PANEL, 'поток WC — прежний')

    def test_whole_tgv_with_sound_list_at_end_and_exit(self):
        """Ролик целиком: TGV.ELF из /WC/ESP, звук — с первым кадром, все кадры по порядку и в срок,
        палитра RGB565, звук — весь MP3 байт в байт; в конце — список TGV папки; Esc — выход."""
        data, mp3 = tgv_file(30)
        m = TgvMachine(data, elf=TgvElf(cached=False),
                       script=[esc_when(lambda mm: mm.bank == 'list'),
                                     esc_when(lambda mm: mm.bank == 'tgv' and mm.elf.s is None)])
        files = tgv_volume(m, [('Alpha', 5)])
        self.run_tgv(m)
        e = m.elf
        self.assertEqual(e.app_starts, ['TGV.ELF'])
        self.assertEqual(e.stored, TGV_ELF, 'модуль — в кэш ESP байт в байт')
        shown = [self.frame_of(d) for d in self.shown(m)]
        firsts = sorted(set(shown))
        self.assertEqual(firsts, list(range(30)), 'показаны все кадры')
        self.assertEqual(shown[:30], sorted(shown[:30]), 'по порядку')
        # в срок: кадр n — на кадре ядра первого + n·4,84 (±1)
        at = {}
        for d, n in zip(self.shown(m), shown):
            at.setdefault(n, d['at'])
        for n in range(1, 30):
            self.assertAlmostEqual(at[n] - at[0], n * 4.839891, delta=1.01, msg=n)
        # звук: один ролик, весь MP3, «играть» — когда первый кадр уже на экране
        s = e.sessions[0]
        self.assertEqual(s['total'], -(-len(mp3) // 512) * 512)
        self.assertEqual(bytes(s['data']), mp3.ljust(s['total'], b'\0'))
        play = [f for f, op in e.ctl if op == 1]
        self.assertEqual(len(play), 1)
        self.assertLessEqual(at[0] - 1, play[0])
        # звук и кадры вместе: кадр n уходит на экран, когда звука прозвучало n·81,92 мс (±1,5 кадра ядра)
        for d, n in zip(self.shown(m), shown):
            if 0 < n < 29:
                self.assertAlmostEqual(d['sound'], n * 81.92, delta=26, msg=n)
        self.check_exit(m)

    def test_without_module_plays_silent_and_says_so(self):
        data, mp3 = tgv_file(12)
        m = TgvMachine(data, module=False, script=[esc_when(lambda mm: len(self.shown(mm)) >= 12)])
        tgv_volume(m)
        self.run_tgv(m)
        shown = sorted(set(self.frame_of(d) for d in self.shown(m)))
        self.assertEqual(shown, list(range(12)))
        self.assertTrue(any('No sound' in d['texts'] for d in m.ft.displays))
        self.assertNotIn(0xE0, m.elf.commands)

    def test_pause_holds_video_and_sound(self):
        data, mp3 = tgv_file(60)
        n = lambda mm: len(self.shown(mm))
        # пауза ~1 с (60 кадров ядра), затем снова Space
        m = TgvMachine(data, script=[(lambda mm: n(mm) >= 10, [API_SPKE]),
                                     (lambda mm: mm.elf.ctl and mm.elf.ctl[-1][1] == 2 and
                                      mm.core.frames() - mm.elf.ctl[-1][0] >= 60, [API_SPKE]),
                                     esc_when(lambda mm: n(mm) >= 30)])
        tgv_volume(m)
        self.run_tgv(m)
        ops = [op for f, op in m.elf.ctl]
        self.assertEqual(ops[:3], [1, 2, 3])
        paused = [f for f, op in m.elf.ctl if op == 2][0]
        resumed = [f for f, op in m.elf.ctl if op == 3][0]
        during = [d for d in self.shown(m) if paused + 1 < d['at'] <= resumed]
        self.assertTrue(all(self.frame_of(d) == self.frame_of(during[0]) for d in during), 'на паузе кадр стоит')
        self.assertIn('Paused: Space play | Left/Right seek | Enter list | Esc exit',
                      sum((d['texts'] for d in m.ft.displays), []))

    def test_right_seeks_ten_seconds_video_and_sound(self):
        data, mp3 = tgv_file(400, lines=4)
        m = TgvMachine(data, lines=4, script=[(lambda mm: len(self.shown(mm)) >= 5, [API_RGGG]),
                                              esc_when(lambda mm: len(mm.elf.sessions) == 2 and
                                                       len(self.shown(mm)) >= 12)])
        tgv_volume(m)
        self.run_tgv(m)
        shown = [self.frame_of(d, 4) for d in self.shown(m)]
        before = max(n for n in shown if n < 100)
        after = [n for n in shown if n >= 100]
        self.assertTrue(after and before + 122 - 1 <= after[0] <= before + 122 + 2, (before, after[:3]))
        # звук — с той же доли: сектор звука = секторов · кадр / кадров
        sectors = -(-len(mp3) // 512)
        s = m.elf.sessions[1]
        a = sectors * after[0] // 400
        self.assertEqual(s['total'], (sectors - a) * 512)
        self.assertEqual(bytes(s['data']), mp3.ljust(sectors * 512, b'\0')[a * 512:a * 512 + len(s['data'])])

    def test_volume_keys_step_esp_volume_and_panel_shows_it(self):
        data, mp3 = tgv_file(80)
        n = lambda mm: len(self.shown(mm))
        m = TgvMachine(data, elf=TgvElf(volume=128),
                       script=[(lambda mm: n(mm) >= 5, [API_UPPP]),
                               (lambda mm: n(mm) >= 10, [API_DWWW]),
                               (lambda mm: n(mm) >= 15, [API_DWWW]),
                               esc_when(lambda mm: n(mm) >= 25)])
        tgv_volume(m)
        self.run_tgv(m)
        ops = [op for f, op in m.elf.ctl if op in (5, 6)]
        self.assertEqual(ops, [5, 6, 6])
        self.assertEqual(m.elf.volume, 112)
        last = [d for d in m.ft.displays if 'Vol' in d['texts']][-1]
        self.assertIn((112 * 100 + 127) // 255, last['numbers'])

    def test_slow_card_skips_late_frames_and_keeps_time(self):
        """Карта не успевает (кадр читается дольше 81,92 мс): опоздавшие кадры пропускаются, показанные
        идут в свой срок — звук не ждёт."""
        data, mp3 = tgv_file(60, lines=64)
        m = TgvMachine(data, lines=64, sd_cost=40000,
                       script=[esc_when(lambda mm: len(self.shown(mm)) >= 12)])
        tgv_volume(m)
        self.run_tgv(m)
        disp = self.shown(m)
        shown = [self.frame_of(d, 64) for d in disp]
        self.assertEqual(shown, sorted(shown))
        self.assertLess(len(set(shown)), max(shown) + 1, 'пропуски были')
        f0 = disp[0]['at']
        for d, n in zip(disp[1:], shown[1:]):
            self.assertGreaterEqual(d['at'] - f0 + 1.01, n * 4.839891, ('кадр раньше срока', n))
            self.assertLessEqual(d['at'] - f0, n * 4.839891 + 8, ('кадр сильно позже срока', n))

    def test_enter_list_both_formats_with_palette_and_choose_another_tgv(self):
        """Enter — общий список: TGV и AVI MJPEG по имени, с расширением; испорченный TGV и чужой AVI в
        него не идут; кадр под окном — с палитрой. Выбран другой TGV — он с начала, тем же плеером."""
        data, mp3 = tgv_file(40)
        m = TgvMachine(data)
        tgv_volume(m, [('Alpha', 6), ('Gamma', 4)], avis=[('Clip', 3)])
        m.script = [(lambda mm: len(self.shown(mm)) >= 5, [API_ENKE]),
                    # список: Alpha.tgv, BETA.TGV, Clip.avi, Gamma.tgv — курсор на BETA; вверх и Enter
                    (lambda mm: mm.bank == 'list', [API_UPPP]),
                    (lambda mm: mm.bank == 'list', [API_ENKE]),
                    esc_when(lambda mm: mm.bank == 'tgv' and len(mm.elf.sessions) >= 2 and
                             len(self.shown(mm)) >= 9)]
        self.run_tgv(m)
        lists = [d for d in m.ft.displays if 'Videos in this folder' in d['texts']]
        self.assertTrue(lists)
        known = ('Alpha.tgv', 'BETA.TGV', 'Clip.avi', 'Gamma.tgv', 'BAD.TGV', 'CLIP.AVI', 'XVID.AVI')
        names = [t for t in lists[-1]['texts'] if t in known]
        self.assertEqual(names, ['Alpha.tgv', 'BETA.TGV', 'Clip.avi', 'Gamma.tgv'])
        self.assertIsNotNone(lists[-1]['pal'], 'кадр под окном — с палитрой')
        self.assertEqual(lists[-1]['pixels'], frame_data(self.frame_of(lists[-1]))[512:])
        self.assertEqual(m.elf.sessions[-1]['total'], -(-len(mp3_bytes(6 * 0.08192)) // 512) * 512)
        self.assertNotIn(11, [pg for a, pg in zip(m.api_calls, m.page_log) if a == 79], 'банк ядра не звался')

    def test_list_avi_goes_to_video_core_through_slot0(self):
        """В общем списке выбран AVI: звук — стоп, TGV.ELF возвращает Tang в слот 0 (TCTL 7), модуль
        снят, управление — банку ядра видео: VIDEO.ELF, ядро видео из слота 3, ролик — выбранный AVI.
        Слоты: 1 (TGV) → 0 → 3 (AVI); с ядром FT812 после слота 0 плагин не говорит."""
        data, mp3 = tgv_file(40, lines=4)
        m = BothMachine(data, lines=4)
        files = tgv_volume(m, [('Alpha', 6)], avis=[('Clip', 30)])
        clip = files['Clip'][2]
        # AVI длиннее ролика TGV: разбор заголовка AVI сверяет RIFF с длиной файла — она должна быть
        # выбранного AVI, а не прежнего TGV (плата 29.11.2026: «Cannot display file, Reason 00»)
        self.assertGreater(len(clip), len(data))
        m.script = [(lambda mm: len(self.shown(mm)) >= 5, [API_ENKE]),
                    # список: Alpha.tgv, BETA.TGV, Clip.avi — курсор на BETA; вниз и Enter — Clip.avi
                    (lambda mm: mm.bank == 'list', [API_DWWW]),
                    (lambda mm: mm.bank == 'list', [API_ENKE]),
                    esc_when(lambda mm: mm.bank == 'core' and mm.video.slots >= 5)]
        self.run_tgv(m)
        e = m.elf
        self.assertEqual(m.slot_log, [1, 0, 3, 0], 'слоты: FT812, TS-Config, ядро видео, выход')
        ops = [op for f, op in e.ctl]
        self.assertEqual(ops[-3:], [4, 7, 4], 'звук — стоп, Tang — в слот 0, модуль — стоп перед снятием')
        self.assertEqual(e.app_starts, ['TGV.ELF', 'VIDEO.ELF'])
        stop, start = e.commands.index(0x6D), e.commands.index(0x70)
        self.assertLess(stop, start, 'TGV.ELF снят до загрузки ядра видео')
        pages = [pg for a, pg in zip(m.api_calls, m.page_log) if a == 79]
        self.assertIn(11, pages)
        info = files['Clip'][3]
        self.assertEqual(bytes(e.hdrs[0]), clip[:info['movi_start']], 'HDR — заголовок выбранного AVI')
        stream = bytes(m.video.streams[-1])
        self.assertTrue(stream and clip.startswith(stream[:4096]), 'поток ядра — выбранный AVI')
        self.assertEqual(e.commands[-1], 0x6D, 'последней — APP_STOP')
        self.assertEqual(m.wc_calls[-2:], [(0x50, 0), (0x40, 0)], 'текст WC')
        self.assertEqual(m.windows, [], 'окон ошибок не было')
        self.assertEqual(m.early_starts, 0, 'ядро видео — когда мост к flash Tang уже готов')

    def test_avi_list_tgv_goes_to_ft_core_through_slot0(self):
        """Плеер AVI (ядро видео, слот 3): в общем списке выбран TGV — EXIT (слот 0), VIDEO.ELF снят,
        управление — банку TGV: первый обмен с FT812 уводит Tang в слот 1, TGV.ELF, кадры выбранного TGV."""
        avi = avigen.make_avi(40, audio=False)[0]
        m = BothMachine(avi, bank='core')
        files = tgv_volume(m, [('Alpha', 12)], current=b'BETA    AVI')
        alpha = [d for ch, d, _ in m.objects if ch[0] == files['Alpha'][0]][0]
        m.script = [(lambda mm: mm.video.slots >= 5, [API_ENKE]),
                    # список (окно — у ESP): Alpha.tgv, BETA.AVI — курсор на BETA; вверх и Enter
                    (lambda mm: len(mm.elf.lists) >= 2, [API_UPPP]),
                    (lambda mm: True, [API_ENKE]),
                    esc_when(lambda mm: mm.bank == 'tgv' and len(self.shown(mm)) >= 6)]
        # пока переход в слот FT812 не взведён (BRIDGE_MS), ft_start опрашивает REG_ID без ответа
        m.call('_far_entry', limit=400000)
        e = m.elf
        self.assertEqual(m.slot_log[:3], [3, 0, 1], 'слоты: ядро видео, TS-Config, FT812')
        self.assertEqual(e.app_starts, ['VIDEO.ELF', 'TGV.ELF'])
        self.assertIn(0x73, e.commands, 'EXIT ядру видео')
        pages = [pg for a, pg in zip(m.api_calls, m.page_log) if a == 79]
        self.assertIn(16, pages)
        shown = [self.frame_of(d) for d in self.shown(m)]
        self.assertEqual(shown[:6], sorted(shown[:6]))
        self.assertEqual(shown[0], 0, 'выбранный TGV — с начала')
        self.assertEqual(e.sessions[0]['total'], int.from_bytes(alpha[16:18], 'little') * 512)
        self.assertEqual(e.commands[-1], 0x6D)
        self.assertEqual(m.wc_calls[-2:], [(0x50, 0), (0x40, 0)], 'текст WC')

    def test_pgdn_neighbour_of_other_format_switches_player(self):
        """PgDn в плеере TGV: соседний по списку — AVI: тот же переход через слот 0."""
        data, mp3 = tgv_file(40, lines=4)
        m = BothMachine(data, lines=4)
        files = tgv_volume(m, avis=[('Clip', 30)])   # список: BETA.TGV, Clip.avi
        self.assertGreater(len(files['Clip'][2]), len(data))
        m.script = [(lambda mm: len(self.shown(mm)) >= 5, [API_PGD]),
                    esc_when(lambda mm: mm.bank == 'core' and mm.video.slots >= 5)]
        self.run_tgv(m)
        self.assertEqual(m.slot_log, [1, 0, 3, 0])
        self.assertEqual(m.elf.app_starts, ['TGV.ELF', 'VIDEO.ELF'])
        self.assertEqual(m.windows, [], 'окон ошибок не было')

    def test_core_try_takes_tgv_to_bank_16(self):
        data, mp3 = tgv_file(6)
        m = TgvMachine(data, script=[esc_when(lambda mm: len(self.shown(mm)) >= 3)])
        tgv_volume(m)
        m.select_bank('image')
        m.set('_file_ext', 5)
        m.call('_core_try', limit=40000)
        pages = [p for a, p in zip(m.api_calls, m.page_log) if a == 79]
        self.assertEqual(pages[0], 16)
        self.assertEqual(m.bank, 'tgv')
        self.assertGreaterEqual(len(self.shown(m)), 3)


if __name__ == '__main__':
    unittest.main()
