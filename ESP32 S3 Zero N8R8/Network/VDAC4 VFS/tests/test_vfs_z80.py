"""VDAC4 VFS на эмуляторе Z80: настоящие страницы #05 и #02 WC Improved v1.11i из boot.$C,
собранные VFSRES.WMF и VDAC4VFS.WMF, канал SPI с моделью прошивки ESP (tests/spi_link_model.py) и
моделью службы VDISK.

Память — постраничная: окна #0000/#4000/#8000/#C000 переключают порты #10AF…#13AF (чтение
#13AF отдаёт страницу окна #C000), как TS-Config. Код WC исполняется настоящий: DOS_SWP, MNG8,
MNGC. Заглушки — только там, где нужен весь WC: DRACT (подключает страницу панели и, если
драйвер не выбран, уходит в настоящий DOS_SWP), ORIGA (DEVINI и чтение сектора 0 через
установленный драйвер), XPAN, STATUS, шлюз расширения (#5123) и SELDEV_INVALIDATE (#5BE4).

Проверяется: установка резидента; включение и выключение переключателем (сверка WC, поиск
страницы, переходник, «JP WC_TRAMP», состояние, перелёт через страницу #02 и перемонтирование
панели на SD2); DOS_SWP(6) — образ драйвера, прежние страница #C000, IX и прерывания; чтение
секторов в буфер любого окна, ожидание медленной ESP с окнами для прерываний, отказ источника,
прошивка без VDISK; отказы переключателя (чужой WC, нет резидента, занята область #02).
"""
import pathlib
import struct
import sys
import unittest

HERE = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE.parent / 'tests'))

import z80   # noqa: E402

from spi_link_model import EspSide, SlaveHd, SpiPorts   # noqa: E402
from test_spi_link_z80 import frame, take_frames   # noqa: E402

BUILD = HERE / 'build'
BREAK = 0x01
SENTINEL, API, SNIPPET, ORIGA_RESULT, STACK = 0x5F00, 0x5F10, 0x5F20, 0x5FF0, 0x5E00
RES_PAGE, TOGGLE_PAGE = 0x61, 0x62
WINDOW, WINDO2 = 0x7EA0, 0x7EC4
DRACT, ORIGA, XPAN, STATUS, GATE, SELDEV_INV = 0x6868, 0x63ED, 0x6149, 0x8723, 0x5123, 0x5BE4
SPACE, ENTER, ESC = 0x10, 0x16, 0x17
UP, DOWN = 0x11, 0x12
ANY = 0xFF                              # любая клавиша: её берёт только ANYK (окно итога)
CHOICE = {None: [], 'esc': [ESC], 'sd': [ENTER], 'tang': [DOWN, ENTER], 'vfs': [DOWN, DOWN, ENTER],
          'usb': [DOWN, DOWN, DOWN, ENTER]}
API_TABLE = 0x6FEF                      # PLUGIN_API_TABLE WC: адреса функций API (MD20.ASM)
REAL_UI = (0x01, 0x02, 0x0B)            # PRWOW, RRESB, TXTPR: с real_ui — настоящий код WC (WCIF.ASM)
DEV_SD1, DEV_SD2 = 1, 6                 # (IX+#1D) панели: первый и второй SD ZC


def symbols(path):
    out = {}
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        if ': EQU ' in line:
            name, value = line.split(': EQU ')
            out[name.strip()] = int(value.strip(), 16)
    return out


def wmf_page(path):
    data = path.read_bytes()
    assert data[16:32] == b'WildCommanderMDL'
    sectors = data[37]
    page = bytearray(0x4000)
    code = data[512:512 + sectors * 512]
    page[:len(code)] = code
    return page, data


class Vdisk:
    """Служба VDISK прошивки 0.1.100 (zifi/vdisk_service.hpp): сектор тома — узор от LBA; в режиме 1
    (SD2 = карта Tang) — записанное WRITE, остальное — тот же узор."""

    def __init__(self):
        self.gen = 1
        self.reads = []
        self.read_modes = []            # байт режима READ: None — без него (том VFS)
        self.commands = []
        self.modes = []                 # payload MODE по порядку
        self.writes = []                # LBA записей
        self.card = {}
        self.raw = False
        self.usb = False                # режим 2 (0.1.148): SD2 — том флешки ESP с записью
        self.no_usb = False             # MODE 2: флешки нет
        self.fail_lba = set()
        self.no_service = False
        self.no_mode = False            # прошивка до 0.1.100: MODE и WRITE без ответа
        self.no_card = False            # MODE 1: карту не отдать (ядро без моста)
        self.flags = 1                  # INFO: 1 — том собран; 0.1.97/0.1.98 на плате давали 2
        self.max_payload = 0
        self.max_request = 0
        self.readn = False              # прошивка 0.1.127+: READN (флаг INFO #20)
        self.readn_reqs = []            # (lba, секторов, режим)
        self.readdma = False            # прошивка 0.1.128+: READN с секторами через DMA (INFO #10)
        self.writen = False             # прошивка 0.1.150+: серия записи (INFO #80)
        self.series_status = 0          # серия: первый отказ с её начала
        self.write_replies = 0          # ответов на WRITE
        self.series_frames = 0          # кадров WRITE серии ([lba][флаги][сектор])
        self.core = None                # ядро канала (сеанс и очередь секторов) — ставит Wc
        self.pending = []               # (сеанс, сектор либо None — отказ): ещё не в очереди
        self.sector_gap = 0             # чтений буфера до каждого следующего сектора (карта медленная)
        self.gap_left = 0

    @staticmethod
    def sector(lba):
        return bytes((lba * 131 + i * 7 + (i >> 8)) & 255 for i in range(512))

    def __call__(self, cmd, p):
        self.commands.append(cmd)
        self.max_request = max(self.max_request, len(p))
        assert len(p) <= 1024, 'кадр Z80 -> ESP длиннее 1024'
        if self.no_service:
            reply = frame(0xEE, b'unsupported:%02X\0' % cmd)
        elif cmd in (0x18, 0x19) and self.no_mode:
            return b''                  # старая прошивка: неизвестная команда — без ответа
        elif cmd == 0x19:
            assert len(p) == 1 and p[0] <= 2, p
            self.modes.append(p[0])
            status = 0
            if (p[0] == 1 and self.no_card) or (p[0] == 2 and self.no_usb):
                status = 4
            else:
                self.raw = p[0] == 1
                self.usb = p[0] == 2
            reply = frame(0x99, bytes([status, self.info_flags()]) + struct.pack('<I', 0x03B00000))
        elif cmd == 0x18:
            # 0.1.150: [lba][флаги][сектор] — серия, ответ только на WRITE_LAST (vdisk_service.cpp)
            assert len(p) in (516, 517), len(p)
            series = len(p) == 517
            if series:
                assert self.writen, 'серия у прошивки без флага'
                self.series_frames += 1
            flags = p[4] if series else 0
            if flags & 1:
                self.series_status = 0
            lba = struct.unpack_from('<I', p)[0]
            if series and self.series_status:
                status = self.series_status
            else:
                status = 3 if not (self.raw or self.usb) else 2 if lba in self.fail_lba else 0
                if status == 0:
                    self.card[lba] = bytes(p[5:] if series else p[4:])
                    self.writes.append(lba)
            if series:
                if status and not self.series_status:
                    self.series_status = status
                if not flags & 2:
                    return b''
                status, self.series_status = self.series_status, 0
            self.write_replies += 1
            reply = frame(0x98, bytes([status]))
        elif cmd == 0x15:
            assert p == b''
            reply = frame(0x95, bytes([0, self.info_flags()]) + struct.pack('<II', self.gen, 0x08000000) + b'\1')
        elif cmd == 0x17:
            self.gen += 1
            reply = frame(0x97, b'\0' + struct.pack('<I', self.gen))
        elif cmd == 0x1E:
            assert self.readn, 'READN у прошивки без флага'
            assert len(p) == 6, p
            lba, count, mode = struct.unpack('<IBB', p)
            assert count >= 1
            self.readn_reqs.append((lba, count, mode))
            if mode & 0x80:
                # секторы — в очередь канала (ByteLink::pushSector), кадров нет
                assert self.readdma, 'READN DMA у прошивки без флага'
                session = self.core.sector_session
                if mode & 0x7F != self.mode_now():
                    self.pending.append((session, None))
                    return b''
                for i in range(count):
                    if lba + i in self.fail_lba:
                        self.pending.append((session, None))
                        break
                    data = self.card.get(lba + i, self.sector(lba + i)) if self.mode_now() else self.sector(lba + i)
                    self.pending.append((session, data))
                return b''
            if mode != self.mode_now():
                return frame(0x9E, b'\5')                # не тот режим
            out = b''
            for i in range(count):
                if lba + i in self.fail_lba:
                    out += frame(0x9E, b'\2')           # источник не ответил: серия кончилась
                    break
                data = self.card.get(lba + i, self.sector(lba + i)) if self.mode_now() else self.sector(lba + i)
                out += frame(0x9E, data[:256]) + frame(0x9E, data[256:])
            self.max_payload = max(self.max_payload, 256)
            return out
        elif cmd == 0x16:
            assert len(p) in (7, 8), p
            lba, ofs, n = struct.unpack('<IHB', p[:7])
            assert 1 <= n <= 248 and ofs + n <= 512
            self.reads.append((lba, ofs, n))
            self.read_modes.append(p[7] if len(p) == 8 else None)
            data = self.card.get(lba, self.sector(lba)) if self.mode_now() else self.sector(lba)
            if len(p) == 8 and p[7] != self.mode_now():
                reply = frame(0x96, b'\5')             # не тот режим
            else:
                reply = frame(0x96, b'\2' if lba in self.fail_lba else b'\0' + data[ofs:ofs + n])
        else:
            raise AssertionError(f'команда #{cmd:02X}')
        self.max_payload = max(self.max_payload, len(reply) - 5)
        assert len(reply) - 5 <= 256, 'кадр ESP -> Z80 длиннее 256'
        return reply

    def mode_now(self):
        return 1 if self.raw else 2 if self.usb else 0

    def info_flags(self):
        return ((0x41 if self.raw else 0x09 if self.usb else self.flags) | (0x20 if self.readn else 0) |
                (0x30 if self.readdma else 0) | (0x80 if self.writen else 0))

    def feed(self):
        """Служба кладёт секторы, пока в очереди канала есть место (pushSector ждёт)."""
        while self.pending:
            session, data = self.pending[0]
            if session != self.core.sector_session:
                self.pending.clear()                    # Z80 начала новый сеанс: серия брошена
                return
            if self.gap_left:
                self.gap_left -= 1
                return
            if data is None:
                self.core.fail_sectors(session)
            elif not self.core.push_sector(data, session):
                return
            self.pending.pop(0)
            self.gap_left = self.sector_gap


class Wc:
    """Z80 и память WC: страницы, окна, заглушки, канал до ESP."""

    def __init__(self, *, resident=True, real_ui=False):
        """real_ui — окна рисует настоящий код WC (PRWOW, RRESB, TXTPR) в текстовый экран: страница 0
        в окне #C000, строка — 256 байт, знаки с 0, цвета с 128; после каждого TXTPR снимок экрана —
        в self.screens."""
        self.real_ui = real_ui
        self.screens = []
        self._snap = False
        self.res_sym = symbols(BUILD / 'VFSRES.sym')
        self.tog_sym = symbols(BUILD / 'VDAC4VFS.sym')
        self.m = z80.Z80Machine()
        self.mem = self.m.memory
        self.pages = {0x05: bytearray((BUILD / 'wc' / 'page05.bin').read_bytes()),
                      0x02: bytearray((BUILD / 'wc' / 'page02.bin').read_bytes())}
        p5 = self.pages[0x05]
        p5[0x2006:0x2009] = bytes([0xC3, API & 255, API >> 8])   # API WC -> заглушка
        p5[API - 0x4000] = 0xC9
        snippet = bytes([0xCD, 0x03, 0x38,                        # CALL DEVINI
                         0x32, ORIGA_RESULT & 255, ORIGA_RESULT >> 8,
                         0x21, 0, 0, 0x11, 0, 0, 0xCD, 0x09, 0x38,  # XPOZI 0
                         0x21, 0x00, 0x32, 0x3E, 0x01, 0xCD, 0x0F, 0x38,   # RDDSE 1 -> #3200
                         0x32, (ORIGA_RESULT + 1) & 255, (ORIGA_RESULT + 1) >> 8,
                         0xC9])
        p5[SNIPPET - 0x4000:SNIPPET - 0x4000 + len(snippet)] = snippet
        for page in (0xF0, 0xF1):
            self.page(page)[0x38:0x3A] = bytes([0xFB, 0xC9])     # IM1: EI, RET
        if real_ui:                     # переменные экрана WC: 80×30, фон окон — с #8000 страницы #1D
            p5[0x200E] = 30
            p5[0x3F1D] = 80
            p5[0x2011:0x2013] = (0x8000).to_bytes(2, 'little')
            screen = self.page(0x00)
            for y in range(30):         # фон: белые точки по синему, чтобы видеть восстановление
                screen[y * 256:y * 256 + 80] = b'.' * 80
                screen[y * 256 + 128:y * 256 + 208] = bytes([0x17]) * 80
        self.res_page, self.res_file = wmf_page(BUILD / 'VFSRES.WMF')
        if resident:
            self.pages[RES_PAGE] = bytearray(self.res_page)
        self.tog_page, self.tog_file = wmf_page(BUILD / 'VDAC4VFS.WMF')
        self.pages[TOGGLE_PAGE] = bytearray(self.tog_page)
        self.window = [0xF0, 0x05, 0x02, 0x00]
        for w in range(4):
            self.mem[w * 0x4000:(w + 1) * 0x4000] = self.page(self.window[w])
        self.shadow_all()
        self.m.set_input_callback(self.port_in)
        self.m.set_output_callback(self.port_out)
        for address in (SENTINEL, API, DRACT, ORIGA, XPAN, STATUS, GATE, SELDEV_INV):
            self.m.set_breakpoint(address)
        self.hooks = {}
        self.calls = []
        self.api = []
        self.keys = []                  # очередь нажатий: ENTER #16, ESC #17, SPACE #10, ↑ #11, ↓ #12, ANY
        self.windows = []               # окна PRWOW: первые 8 байт описателя (X, Y, W, H, цвет)
        self.interrupts = 0
        self.ticks = 0
        # канал SPI и «прошивка»
        self.slave = SlaveHd()
        self.link = EspSide(self.slave)
        self.ports = SpiPorts(self.slave)
        self.ports.memory = self.mem
        self.link.rx = bytearray()
        self.link.tx = bytearray()
        self.vdisk = Vdisk()
        self.vdisk.core = self.link.core
        self.ports.locate = self._dma_locate
        self.reply_delay = 0                       # чтений буфера до ответа службы
        self.held = []
        self._stream = bytearray()
        self.slave.on_read = self._read_started
        self.slave.on_written = self._written
        # окно #8000 — WC; выбор панелей
        for base, page in ((WINDOW, 0), (WINDO2, 1)):
            self.poke(base + 0x1B, page)
            self.poke(base + 0x1C, 1)
            self.poke(base + 0x1D, 1)

    # --- память -------------------------------------------------------------------------------
    def page(self, n):
        return self.pages.setdefault(n, bytearray(0x4000))

    def flush(self):
        for w in range(4):
            self.page(self.window[w])[:] = self.mem[w * 0x4000:(w + 1) * 0x4000]

    def map(self, w, n):
        self.page(self.window[w])[:] = self.mem[w * 0x4000:(w + 1) * 0x4000]
        self.window[w] = n
        self.mem[w * 0x4000:(w + 1) * 0x4000] = self.page(n)

    def shadow_all(self):
        for w in range(4):
            self.mem[0x6000 + w] = self.window[w]

    def screen(self):
        """Текстовый экран WC (страница 0): живой, если она в окне #C000."""
        if self.window[3] == 0x00:
            return bytes(self.mem[0xC000:0x10000])
        return bytes(self.page(0x00))

    def peek(self, a):
        return self.mem[a]

    def poke(self, a, v):
        self.mem[a] = v & 255

    def word(self, a):
        return self.mem[a] | self.mem[a + 1] << 8

    # --- порты --------------------------------------------------------------------------------
    def port_in(self, port):
        if port & 0xFF == 0xAF and 0x10 <= port >> 8 <= 0x13:
            return self.window[(port >> 8) - 0x10]
        value = self.ports.read(port)
        return 0xFF if value is None else value

    def port_out(self, port, value):
        if port & 0xFF == 0xAF and 0x10 <= port >> 8 <= 0x13:
            self.map((port >> 8) - 0x10, value)
        self.ports.write(port, value)

    def _dma_locate(self, page, offset):
        """DMA пишет физическую страницу: стоит в окне — в живую память окна, иначе — в саму страницу."""
        for w in range(4):
            if self.window[w] == page:
                return self.mem, w * 0x4000 + offset
        return self.page(page), offset

    def _run_app(self):
        self.vdisk.feed()
        self.link.pump()
        self._stream += self.link.tx
        self.link.tx.clear()
        for command, payload in take_frames(self._stream):
            reply = self.vdisk(command, payload)
            if not reply:
                continue
            if self.reply_delay:
                self.held.append([self.reply_delay, reply])   # «прошивка» собирает ответ долго
            else:
                self.link.rx += reply
        self.link.pump()

    def _written(self):
        self.link._written()
        self._run_app()

    def _read_started(self, address):
        for item in self.held:
            item[0] -= 1
        while self.held and self.held[0][0] <= 0:
            self.link.rx += self.held.pop(0)[1]
        self._run_app()
        self.link._read_started(address)

    # --- исполнение ---------------------------------------------------------------------------
    def ret(self):
        m = self.m
        m.pc = self.word(m.sp)
        m.sp = (m.sp + 2) & 0xFFFF

    def stub(self):
        m = self.m
        pc = m.pc
        if pc == API:
            fn = m.a
            self.api.append(fn)
            if self._snap:              # прошлый вызов — TXTPR: окно дорисовано
                self.screens.append(self.screen())
                self._snap = False
            if self.real_ui and fn in REAL_UI:
                if fn == 0x01:
                    self.windows.append(bytes(self.mem[m.ix:m.ix + 8]))
                self._snap = fn == 0x0B
                m.pc = self.word(API_TABLE + 2 * fn)       # возврат — к вызвавшему, как из FUN WC
                return
            m.f &= ~0x40
            if fn in (0x10, 0x11, 0x12, 0x16, 0x17):    # SPACE, ↑, ↓, ENTER, ESC: NZ — нажата
                if self.keys and self.keys[0] == fn:
                    self.keys.pop(0)
                else:
                    m.f |= 0x40
            elif fn == 0x2D:                            # ANYK: NZ — нажата любая
                if self.keys:
                    self.keys.pop(0)
                else:
                    m.f |= 0x40
            elif fn == 0x01:                            # PRWOW
                self.windows.append(bytes(self.mem[m.ix:m.ix + 8]))
            m.step_over_breakpoint()
            return
        if pc == DRACT:
            ix = m.ix
            self.calls.append(('DRACT', ix))
            page = 0xF0 + self.peek(ix + 0x1B)
            self.map(0, page)
            self.poke(0x6000, page)
            if self.peek(ix + 0x1C) == 0:
                self.poke(ix + 0x1C, 1)
                m.a = self.peek(ix + 0x1D)
                m.pc = 0x4FF8                      # JP #401B: DOS_SWP, RET — к вызвавшему DRACT
                return
            self.ret()
            return
        if pc == ORIGA:
            self.calls.append(('ORIGA', m.ix))
            if self.mem[0x3800:0x3803] == bytes([0xC3]) + self.res_sym['D_SELDEV'].to_bytes(2, 'little'):
                self.poke(ORIGA_RESULT, 0xEE)
                self.poke(ORIGA_RESULT + 1, 0xEE)
                m.pc = SNIPPET                     # DEVINI и сектор 0 через наш драйвер
                return
            self.ret()
            return
        if pc in (XPAN, STATUS):
            self.calls.append(('XPAN' if pc == XPAN else 'STATUS', m.ix))
            self.ret()
            return
        if pc == GATE:                              # шлюз расширения: «распаковать штатный SD-ZC»
            self.calls.append(('GATE', self.peek(self.word(m.sp))))
            self.mem[0x3800:0x3804] = b'SDZC'
            m.pc = (self.word(m.sp) + 1) & 0xFFFF
            m.sp = (m.sp + 2) & 0xFFFF
            return
        if pc == SELDEV_INV:
            self.calls.append(('SELDEV', m.a))
            self.ret()
            return
        if pc in self.hooks:
            self.hooks[pc]()
            m.step_over_breakpoint()
            return
        raise AssertionError(f'точка #{pc:04X}')

    def run(self, pc, *, budget=400_000_000, **regs):
        m = self.m
        sp = STACK - 2
        self.mem[sp] = SENTINEL & 255
        self.mem[sp + 1] = SENTINEL >> 8
        m.sp = sp
        m.pc = pc
        for name, value in regs.items():
            setattr(m, name, value)
        spent = 0
        while spent < budget:
            m.ticks_to_stop = 2_000_000
            event = m.run()
            spent += 2_000_000 - m.ticks_to_stop
            if event & BREAK and m.pc == SENTINEL:
                self.ticks += spent
                return
            if m.halted:
                self.interrupts += 1
                m.on_handle_active_int()
                continue
            if event & BREAK:
                self.stub()
        raise AssertionError('Z80 не вернулся')

    # --- сценарии -----------------------------------------------------------------------------
    def install_resident(self):
        self.map(2, RES_PAGE)
        self.poke(0x6002, RES_PAGE)
        self.run(0x8000, a=0x06)
        self.map(2, 0x02)
        self.poke(0x6002, 0x02)

    def toggle(self, choice=None, ix=WINDOW):
        """choice — что выбрать в окне переключателей (13.11.2026): 'sd' — SD-Card 2, 'tang' — SD Tang,
        'vfs' — VFS, 'esc' — отмена; None — до окна выбора не дошло (отказ раньше). ix — активная
        панель (WC передаёт её плагину в IX). Итог: (первая строка сообщения окна итога — '', если
        окна не было; первая строка второго сообщения; подробности: прошлая работа драйвера, доклад
        ESP, самопроверка резидента)."""
        self.map(2, TOGGLE_PAGE)
        self.poke(0x6002, TOGGLE_PAGE)
        self.keys = CHOICE[choice] + [ANY]          # и любая клавиша — закрыть окно итога, если будет
        self.windows.clear()
        self.run(0x8000, a=0x03, ix=ix)
        if self.keys == [ANY]:
            self.keys = []                          # окна итога не было
        assert self.keys == [], ('не все клавиши взяты', self.keys)
        assert self.window[2] == TOGGLE_PAGE and self.peek(0x6002) == TOGGLE_PAGE, 'окно #8000 не вернулось плагину'
        self.flush()
        text = self.page(TOGGLE_PAGE)

        def string(address):
            if not address:
                return ''
            at = address - 0x8000
            end = text.index(0, at)
            return bytes(text[at:end]).decode()

        def first_line(address):     # без кодов TXTPR (центр, цвета)
            return ''.join(ch for ch in string(address).split('\r')[0] if ch >= ' ').strip()

        word = lambda name: int.from_bytes(text[self.tog_sym[name] - 0x8000:self.tog_sym[name] - 0x7FFE], 'little')
        msg = (first_line(word('T_Msg')), first_line(word('T_Msg2')),
               string(self.tog_sym['T_Diag3']).strip(), string(self.tog_sym['T_Diag4']).strip(),
               string(self.tog_sym['T_Diag5']).strip())
        self.map(2, 0x02)
        self.poke(0x6002, 0x02)
        return msg

    def core_bytes(self, a, n):
        self.flush()
        return bytes(self.page(0x05)[a - 0x4000:a - 0x4000 + n])


ORIGINAL = bytes(16) + bytes.fromhex('06002176 51B7281F 215D533D 28192101 563D2813 2133593D 280D043D '
                                     '28092176 513D2803 215D53DD E5110038 CD235119 CDE45B00 DDE1C9'.replace(' ', ''))


def cells(scr, x, y, n):
    """Знаки и цвета n клеток текстового экрана WC с (x, y)."""
    at = y * 256 + x
    return bytes(scr[at:at + n]), bytes(scr[at + 128:at + 128 + n])


def window_at(w, h):
    """X, Y окна по центру экрана 80×30 — как PRWOW для X/Y=#FF."""
    return (80 - w) // 2, (30 - h) // 2


class Vfs(unittest.TestCase):
    def setUp(self):
        for name in ('VFSRES.WMF', 'VDAC4VFS.WMF', 'wc/page05.bin'):
            if not (BUILD / name).exists():
                raise unittest.SkipTest('нет сборки: ' + name)

    def installed(self, wc):
        msg = wc.toggle('vfs')
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 1, msg)      # SIG_STATE: том VFS
        return msg

    def test_resident_init(self):
        wc = Wc()
        wc.install_resident()
        wc.flush()
        p = wc.page(RES_PAGE)
        self.assertEqual(bytes(p[0x100:0x108]), b'VDAC4VFS')
        self.assertEqual((p[0x109], p[0x10A]), (RES_PAGE, 0))
        self.assertEqual(p[0x3000 + wc.res_sym['D_PAGE'] - 0x3800], RES_PAGE)
        self.assertEqual(int.from_bytes(p[0x10B:0x10D], 'little'), wc.res_sym['RES_SWAP'])

    def test_toggle_on_remounts_sd2_and_off_restores(self):
        wc = Wc()
        wc.install_resident()
        wc.poke(WINDOW + 0x1D, 6)                  # левая панель — на SD2
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        msg = self.installed(wc)
        # диагностика: драйвер ещё не работал; самопроверка резидента прошла BEGIN и INFO
        self.assertTrue(msg[2].startswith('DRV SW0000 IO0000 BEGIN OK'), msg)
        self.assertEqual(msg[3], '', msg)
        self.assertRegex(msg[4], r'^SELF SW0000 IO000[2-9A-F] INFO OK W0000 R0[13]$')
        tramp = wc.core_bytes(0x4FE8, 16)
        swap = wc.res_sym['RES_SWAP']
        self.assertEqual(tramp, bytes([0xED, 0x57, 0xF3, 0xF5, 0x01, 0xAF, 0x13, 0xED, 0x58, 0x3E, RES_PAGE,
                                       0xED, 0x79, 0xC3, swap & 255, swap >> 8]))
        self.assertEqual(wc.core_bytes(0x501C, 3), bytes([0xC3, 0xE8, 0x4F]))
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 1)
        # старт WC (карту Tang — ESP), самопроверка, проверка прошивки, сброс, режим VFS, DEVINI
        self.assertEqual([c for c in wc.vdisk.commands if c != 0x16], [0x19, 0x15, 0x15, 0x17, 0x19, 0x15])
        self.assertEqual(wc.vdisk.modes, [0, 0])
        # перелёт: копия в странице #02, перемонтирована только панель на SD2
        r_start, r_len = wc.tog_sym['R_START'], wc.tog_sym['R_LEN']
        copy = bytes(wc.page(0x02)[r_start - 0x8000:r_start - 0x8000 + r_len])
        self.assertEqual(copy[:wc.tog_sym['R_BACK'] + 1 - r_start],
                         bytes(wc.page(TOGGLE_PAGE)[r_start - 0x8000:wc.tog_sym['R_BACK'] + 1 - 0x8000]))
        self.assertEqual(copy[wc.tog_sym['R_BACK'] + 1 - r_start], TOGGLE_PAGE)
        self.assertEqual(wc.calls[:3], [('DRACT', WINDOW), ('SELDEV', 0), ('ORIGA', WINDOW)])
        self.assertIn(('STATUS', WINDOW), wc.calls)
        self.assertEqual([c for c in wc.calls if c[0] == 'DRACT'], [('DRACT', WINDOW), ('DRACT', WINDOW)])
        # драйвер — в странице левой панели; DEVINI и сектор 0 через него
        image = bytes(wc.res_page[0x3000:0x3000 + wc.res_sym['D_END'] - 0x3800])
        panel = wc.page(0xF0)
        self.assertEqual(bytes(panel[0x3800:0x3800 + 9]), image[:9])
        self.assertEqual(panel[0x3800 + wc.res_sym['D_PAGE'] - 0x3800], RES_PAGE)
        self.assertEqual((wc.page(0x05)[ORIGA_RESULT - 0x4000], wc.page(0x05)[ORIGA_RESULT + 1 - 0x4000]), (0, 0))
        self.assertEqual(bytes(panel[0x3200:0x3400]), Vdisk.sector(0))
        self.assertLessEqual(wc.vdisk.max_payload, 249)
        self.assertEqual(wc.window[3], 0x00)
        # выключение: эталонные байты, SD2 снова штатный
        wc.calls.clear()
        msg = wc.toggle('sd')
        self.assertEqual(msg[0], '', 'удачная смена — без окна итога')
        # в записи — работа драйвера при перемонтировании: образ ставился, последнее — чтение сектора
        self.assertRegex(msg[2], r'^DRV SW000[1-9] IO[0-9A-F]{4} READ OK W0000 R')
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)
        # панель, где был VFS, — на диске 1: (13.11.2026): SD-ZC, DEVINI, корень
        self.assertEqual(wc.peek(WINDOW + 0x1D), DEV_SD1)
        self.assertEqual(wc.calls[:2], [('DRACT', WINDOW), ('GATE', 0x19)])
        self.assertIn(('ORIGA', WINDOW), wc.calls)
        self.assertEqual(bytes(wc.page(0xF0)[0x3800:0x3804]), b'SDZC')

    def test_toggle_keeps_sd1_driver_of_active_panel(self):
        """13.11.2026: активна панель на SD1 (в окне #0000 — её страница WildDOS с драйвером SD-ZC),
        вторая — на SD2. Самопроверка переключателя (INFO резидента) прежде писала флаги READN по
        #38DB — в код SD-ZC той панели, и её каталоги не читались до перечитывания. Теперь страница
        панели на SD1 не меняется; драйвер VFS — в странице панели на SD2, с флагами READN."""
        for choice, mode in (('tang', 'Tang'), ('vfs', 'VFS')):
            with self.subTest(mode=mode):
                wc = Wc()
                wc.vdisk.readn = wc.vdisk.readdma = True   # прошивка 0.1.128+: INFO с флагами #30
                wc.install_resident()
                wc.poke(WINDOW + 0x1D, 6)          # левая панель — на SD2
                wc.poke(WINDO2 + 0x1D, 1)          # правая (активная) — на SD1
                sdzc = bytes((0xC3, 0x40, 0x3A, 0xC3, 0x60, 0x3A, 0xC3, 0x80, 0x3A)) + bytes(range(256)) * 3
                wc.page(0xF1)[0x3800:0x3800 + len(sdzc)] = sdzc
                wc.map(0, 0xF1)                    # окно #0000 — страница активной панели
                msg = wc.toggle(choice, ix=WINDO2)
                self.assertEqual(msg[0], '', msg)
                self.assertEqual(wc.page(RES_PAGE)[0x10A], 2 if mode == 'Tang' else 1)
                wc.flush()
                self.assertEqual(bytes(wc.page(0xF1)[0x3800:0x3800 + len(sdzc)]), sdzc,
                                 'драйвер SD1 активной панели не тронут')
                image = bytes(wc.res_page[0x3000:0x3000 + wc.res_sym['D_END'] - 0x3800])
                readn = wc.res_sym['D_READN'] - 0x3800
                left = wc.page(0xF0)
                self.assertEqual(bytes(left[0x3800:0x3809]), image[:9], 'драйвер VFS — у панели на SD2')
                self.assertEqual(left[0x3800 + readn], 0x30, 'флаги READN — в живом драйвере VFS')

    def selector(self, scr):
        """Окно выбора на экране: строка полосы (0…2) и строка метки «◄ now» (0…2 или None);
        заодно — рамка, разделитель, вопрос, цвета строк и клавиш."""
        w, h = 56, 12
        x, y = window_at(w, h)
        chars, colours = cells(scr, x, y, w)
        self.assertEqual((chars[0], chars[-1]), (0xC9, 0xBB), 'двойная рамка')
        self.assertIn(b' VDAC4 VFS ', chars)
        head = chars.index(b' VDAC4 VFS ')
        self.assertEqual(set(colours[head:head + 11]), {0x71}, 'заголовок — инверсией окна')
        chars, colours = cells(scr, x, y + 9, w)
        self.assertEqual(chars, bytes([0xC7]) + bytes([0xC4]) * (w - 2) + bytes([0xB6]), 'разделитель ╟──╢')
        chars, colours = cells(scr, x, y + 2, w)
        title = chars.index(b'Choose what drive SD2 shows')
        self.assertEqual(set(colours[title:title + 27]), {0x1F})
        bar, now = None, None
        names = (b'SD-Card 2', b'SD Tang', b'VFS', b'USB Flash')
        for i in range(4):
            chars, colours = cells(scr, x, y + 4 + i, w)
            self.assertEqual(chars[5:5 + len(names[i])], names[i])
            if colours[2] == 0x50:              # полоса: чёрный по голубому, «►», по знаку поля с боков
                self.assertIsNone(bar, 'полоса — одна')
                bar = i
                self.assertEqual(colours[1:], bytes([0x17]) + bytes([0x50]) * (w - 4) + bytes([0x17]) * 2)
                self.assertEqual(chars[3], 0x10)
            else:                               # имя ярко-белым, пояснение голубым
                self.assertEqual(set(colours[5:5 + 12]), {0x1F})
                self.assertEqual(set(colours[17:17 + 31]), {0x15})
                self.assertEqual(chars[3], 0x20)
            if chars[48:53] == b'\x11 now':
                now = i
                if bar != i:
                    self.assertEqual(set(colours[48:53]), {0x1C}, '«◄ now» — ярко-зелёным')
            else:
                self.assertEqual(chars[48:53], b'     ')
        chars, colours = cells(scr, x, y + 10, w)
        for key in (b'\x18\x19', b'Enter', b'Esc'):
            at = chars.index(key)
            self.assertEqual(set(colours[at:at + len(key)]), {0x1E}, 'клавиши — жёлтым')
        at = chars.index(b' choose')
        self.assertEqual(set(colours[at:at + 7]), {0x17})
        return bar, now

    def test_selector_window(self):
        """13.11.2026: окно выбора «SD-Card 2 / SD Tang / VFS» в оформлении WC (настоящие PRWOW и
        TXTPR): двойная рамка с тенью, вопрос ярко-белым, выбранная строка — полоса чёрным по
        голубому со стрелкой «►», что стоит сейчас — зелёная метка «◄ now», под разделителем ╟──╢ —
        клавиши жёлтым. По умолчанию выбран SD-Card 2; ↑/↓ двигают полосу, прежняя строка
        перерисовывается целиком. Удачная смена окна итога не даёт; Esc и закрытие окна
        возвращают экран под ним."""
        wc = Wc(real_ui=True)
        wc.install_resident()
        wc.poke(WINDOW + 0x1D, 6)
        background = wc.screen()
        msg = wc.toggle('esc')
        self.assertEqual(msg[0], '')
        self.assertEqual(len(wc.windows), 1, 'только окно выбора')
        self.assertEqual((wc.windows[0][4], wc.windows[0][5], wc.windows[0][6]), (56, 12, 0x17))
        self.assertEqual(len(wc.screens), 1)
        self.assertEqual(self.selector(wc.screens[0]), (0, 0), 'полоса и метка — на SD-Card 2')
        self.assertEqual(wc.screen(), background, 'окно закрыто, экран под ним — прежний')
        self.assertEqual(wc.core_bytes(0x4FE8, 16), bytes(16), 'Esc ничего не менял')
        # ↓, ↓, ↑ — полоса на VFS, затем на SD Tang; Esc — отмена
        wc.screens.clear()
        wc.map(2, TOGGLE_PAGE)
        wc.poke(0x6002, TOGGLE_PAGE)
        wc.keys = [DOWN, DOWN, UP, ESC]
        wc.run(0x8000, a=0x03, ix=WINDOW)
        self.assertEqual([self.selector(s) for s in wc.screens], [(0, 0), (1, 0), (2, 0), (1, 0)])
        self.assertEqual(wc.screen(), background)
        # VFS поставлен: метка — на VFS, выбор по умолчанию — снова SD-Card 2
        wc.map(2, 0x02)
        wc.poke(0x6002, 0x02)
        self.installed(wc)
        self.assertEqual(len(wc.windows), 1, 'удачная смена — без окна итога')
        wc.screens.clear()
        wc.toggle('esc')
        self.assertEqual(self.selector(wc.screens[0]), (0, 2))

    def test_switch_between_modes(self):
        """Любой режим — в любой одним выбором: VFS -> SD Tang -> VFS -> SD-Card 2."""
        wc = Wc()
        wc.install_resident()
        wc.poke(WINDOW + 0x1D, 6)
        self.installed(wc)
        self.assertEqual(wc.toggle('tang')[0], '')
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 2)
        self.assertEqual(wc.core_bytes(0x501C, 3), bytes([0xC3, 0xE8, 0x4F]))
        self.assertEqual(wc.toggle('vfs')[0], '')
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 1)
        self.assertEqual(wc.vdisk.modes[-2:], [1, 0], 'карта Tang — WC, затем снова ESP')
        self.assertEqual(wc.peek(WINDOW + 0x1D), DEV_SD2, 'между VFS и SD Tang панель — на SD2')
        self.assertEqual(wc.toggle('sd')[0], '')
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        self.assertEqual(wc.peek(WINDOW + 0x1D), DEV_SD1, 'возврат SD-Card 2: панель — на 1:')
        # выбран тот же режим — ничего не делается
        self.assertEqual(wc.toggle('sd')[0], '')
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        # в странице #02 — копия перелёта с устройством 1:; новая смена её принимает (байт устройства
        # в сверку не входит), иначе было бы окно «SD2 has changed»
        r_dev = wc.tog_sym['R_DEV_ARG'] - 0x8000
        self.assertEqual(wc.page(0x02)[r_dev], DEV_SD1)
        wc.poke(WINDO2 + 0x1D, 6)                  # правая панель — на SD2
        self.assertEqual(wc.toggle('tang')[0], '')
        self.assertEqual(wc.page(0x02)[r_dev], DEV_SD2)
        self.assertEqual((wc.peek(WINDOW + 0x1D), wc.peek(WINDO2 + 0x1D)), (DEV_SD1, DEV_SD2))
        self.assertEqual(wc.toggle('sd')[0], '')
        self.assertEqual(wc.peek(WINDO2 + 0x1D), DEV_SD1)

    def test_error_window_red_with_details(self):
        """Ошибка — красное окно (как отказ FTP и SMB): что не так и что сделать, под ними —
        подробности для разбора; любая клавиша — назад в WC."""
        wc = Wc(real_ui=True)
        wc.install_resident()
        wc.vdisk.no_service = True
        background = wc.screen()
        msg = wc.toggle('vfs')
        self.assertEqual(msg[0], 'The ESP firmware has no VDAC4 VFS.')
        self.assertEqual(len(wc.windows), 2)
        self.assertEqual((wc.windows[1][4], wc.windows[1][6]), (56, 0x2F))
        text = wc.page(TOGGLE_PAGE)
        at = wc.tog_sym['T_Text'] - 0x8000
        shown = bytes(text[at:text.index(0, at)]).decode()
        h = wc.windows[1][5]
        self.assertEqual(h, shown.count('\r') + 3, 'высота — по строкам')
        # на экране: пустая строка, сообщение ярко-белым, подробности серым, пустая строка,
        # разделитель, «Any key» жёлтым
        scr = wc.screens[-1]
        x, y = window_at(56, h)
        rows = [cells(scr, x, y + i, 56) for i in range(h)]
        self.assertEqual(rows[1][0][1:-1], b' ' * 54)
        line = rows[2][0].index(b'The ESP firmware has no VDAC4 VFS.')
        self.assertEqual(set(rows[2][1][line:line + 34]), {0x2F})
        self.assertIn(b'Update the ESP: vdac4-0.1.99 or newer.', rows[3][0])
        self.assertEqual(rows[5][0][1:12], b'  Details: ')
        self.assertEqual(rows[5][1][3], 0x27)
        self.assertEqual(rows[6][0][1:7], b'  DRV ')
        self.assertTrue(any(r[0][1:8] == b'  SELF ' and r[1][3] == 0x27 for r in rows))
        self.assertEqual(rows[h - 3][0], bytes([0xC7]) + bytes([0xC4]) * 54 + bytes([0xB6]))
        self.assertEqual(rows[h - 4][0][1:-1], b' ' * 54)
        key = rows[h - 2][0].index(b'Any key - back to Wild Commander')
        self.assertEqual(set(rows[h - 2][1][key:key + 7]), {0x2E})
        self.assertEqual(set(rows[h - 2][1][key + 7:key + 32]), {0x2F})
        self.assertEqual(wc.screen(), background, 'любая клавиша — окно закрыто')

    def test_dos_swp_keeps_pages_ix_and_interrupts(self):
        for iff in (0, 1):
            wc = Wc()
            wc.install_resident()
            self.installed(wc)
            wc.map(3, 0x33)
            wc.poke(0x6003, 0x33)
            wc.map(0, 0xF1)
            wc.m.iff1 = wc.m.iff2 = iff
            wc.calls.clear()
            wc.run(0x4FF8, a=6, ix=0x1234)
            self.assertEqual(wc.m.ix, 0x1234)
            self.assertEqual(wc.window[3], 0x33)
            self.assertEqual((wc.m.iff1, wc.m.iff2), (iff, iff))
            self.assertEqual(wc.calls, [('SELDEV', 0)])
            wc.flush()
            image = bytes(wc.res_page[0x3000:0x3000 + wc.res_sym['D_END'] - 0x3800])
            got = bytes(wc.page(0xF1)[0x3800:0x3800 + len(image)])
            self.assertEqual(got[:wc.res_sym['D_PAGE'] - 0x3800], image[:wc.res_sym['D_PAGE'] - 0x3800])

    def driver(self, *, delay=0):
        wc = Wc()
        wc.install_resident()
        self.installed(wc)
        wc.map(0, 0xF1)
        wc.run(0x4FF8, a=6, ix=0)
        wc.reply_delay = delay
        wc.vdisk.reads.clear()
        return wc

    def test_reads_to_any_window_with_slow_esp(self):
        wc = self.driver(delay=5000)                # ответа ждать дольше одного вызова RES_IO
        waits = []
        wc.hooks[wc.res_sym['D_CALL']] = lambda: waits.append(wc.m.a)
        wc.m.set_breakpoint(wc.res_sym['D_CALL'])
        wc.map(3, 0x44)
        wc.run(0x3803)                              # DEVINI
        self.assertEqual(wc.m.f & 0x40, 0x40)
        wc.run(0x3809, hl=1000 & 0xFFFF, de=0)      # XPOZI
        wc.m.iff1 = wc.m.iff2 = 1
        wc.run(0x380F, a=3, hl=0xC100)              # RDDSE: 3 сектора в окно #C000
        self.assertEqual(wc.m.f & 0x40, 0x40)
        self.assertEqual(wc.m.hl, 0xC100 + 3 * 512)
        self.assertEqual(wc.window[3], 0x44)
        self.assertEqual((wc.m.iff1, wc.m.iff2), (1, 1))
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0x100:0x100 + 1536]),
                         Vdisk.sector(1000) + Vdisk.sector(1001) + Vdisk.sector(1002))
        self.assertEqual(wc.vdisk.reads, [(lba, ofs, n) for lba in (1000, 1001, 1002)
                                          for ofs, n in ((0, 248), (248, 248), (496, 16))])
        self.assertEqual(set(wc.vdisk.read_modes), {None})   # том VFS — запросы как у 0.1.99
        self.assertEqual(int.from_bytes(wc.mem[0x38D0:0x38D4], 'little'), 1003)
        self.assertEqual(wc.peek(0x384A), 0)
        self.assertIn(3, waits, 'медленная ESP: драйвер ждал повторными RES_WAIT')

    def test_series_reads_one_request_per_call(self):
        """Прошивка 0.1.127 (флаг READN): RDDSE на 5 секторов — один запрос READN, по сектору два
        кадра по 256 байт; READ по частям больше не идёт. Медленная ESP — то же ожиданием RES_WAIT."""
        for delay in (0, 5000):
            wc = self.driver(delay=delay)
            wc.vdisk.readn = True
            wc.run(0x3803)                              # DEVINI: INFO с флагом READN
            self.assertEqual(wc.m.f & 0x40, 0x40)
            wc.run(0x3809, hl=2000, de=0)
            wc.m.iff1 = wc.m.iff2 = 1
            wc.map(3, 0x44)
            wc.run(0x380F, a=5, hl=0xC100)              # 5 секторов в окно #C000
            self.assertEqual(wc.m.f & 0x40, 0x40, f'задержка {delay}')
            self.assertEqual(wc.m.hl, 0xC100 + 5 * 512)
            self.assertEqual((wc.m.iff1, wc.m.iff2), (1, 1))
            wc.flush()
            self.assertEqual(bytes(wc.page(0x44)[0x100:0x100 + 5 * 512]),
                             b''.join(Vdisk.sector(l) for l in range(2000, 2005)))
            self.assertEqual(wc.vdisk.readn_reqs, [(2000, 5, 0)])
            self.assertEqual(wc.vdisk.reads, [], 'READ по частям не нужен')
            self.assertEqual(int.from_bytes(wc.mem[0x38D0:0x38D4], 'little'), 2005)
            self.assertEqual(wc.peek(0x384A), 0)
            # второй вызов — новая серия с новой позиции; DOS_SWP кладёт образ драйвера заново —
            # флаг READN в образе остался
            wc.run(0x380F, a=2, hl=0xC100)
            self.assertEqual(wc.vdisk.readn_reqs[-1], (2005, 2, 0))

    def dma_driver(self, **kw):
        wc = self.driver(**kw)
        wc.vdisk.readn = wc.vdisk.readdma = True
        wc.run(0x3803)                                  # DEVINI: INFO с флагом READDMA
        self.assertEqual(wc.m.f & 0x40, 0x40)
        self.assertEqual(wc.peek(wc.res_sym['D_READN']), 0x30)
        return wc

    def test_dma_series_puts_sectors_straight_into_the_buffer(self):
        """Прошивка 0.1.128 (флаг READDMA): один READN с разрядом DMA, секторы — блоками DMA прямо в
        страницу вызывающего (окна #C000 и #8000), кадров и READ нет, прерывания на выходе прежние."""
        for window, page, hl in ((3, 0x44, 0xC100), (2, 0x45, 0x8000)):
            wc = self.dma_driver()
            wc.run(0x3809, hl=3000, de=0)
            wc.m.iff1 = wc.m.iff2 = 1
            wc.map(window, page)
            wc.poke(0x6000 + window, page)
            frames_before = wc.vdisk.max_payload
            wc.run(0x380F, a=7, hl=hl)
            self.assertEqual(wc.m.f & 0x40, 0x40, hex(hl))
            self.assertEqual(wc.m.hl, hl + 7 * 512)
            self.assertEqual((wc.m.iff1, wc.m.iff2), (1, 1))
            self.assertEqual(wc.window[window], page)
            wc.flush()
            base = hl & 0x3FFF
            self.assertEqual(bytes(wc.page(page)[base:base + 7 * 512]),
                             b''.join(Vdisk.sector(l) for l in range(3000, 3007)))
            self.assertEqual(wc.vdisk.readn_reqs, [(3000, 7, 0x80)])
            self.assertEqual(wc.vdisk.reads, [])
            self.assertEqual(wc.vdisk.max_payload, frames_before, 'секторы не шли кадрами')
            self.assertEqual(wc.peek(wc.res_sym['D_BOUNCED']), 0)
            self.assertEqual(int.from_bytes(wc.mem[0x38D0:0x38D4], 'little'), 3007)
            self.assertEqual(wc.peek(0x384A), 0)
            stats = wc.link.core
            self.assertEqual((stats.sector_blocks, stats.sector_bad), (7, 0))

    def test_dma_series_speed(self):
        """Тактов Z80 на сектор при мгновенной ESP: кадрами было ~89 000 (не быстрее ~79 КБ/с на 14 МГц)."""
        wc = self.dma_driver()
        wc.run(0x3809, hl=100, de=0)
        wc.map(3, 0x44)
        start = wc.ticks
        wc.run(0x380F, a=16, hl=0xC000)
        per = (wc.ticks - start) / 16
        self.assertEqual(wc.m.f & 0x40, 0x40)
        print(f'\nсерия DMA: {per:.0f} тактов Z80 на сектор (14 МГц — {14e6 / per / 2:.0f} КБ/с без ESP)')
        self.assertLess(per, 15_000)

    def test_dma_series_bounces_what_dma_cannot_place(self):
        # нечётный адрес; сектор через границу окон #8000/#C000 и следующий — уже в окне #C000
        wc = self.dma_driver()
        wc.run(0x3809, hl=500, de=0)
        wc.map(3, 0x44)
        wc.run(0x380F, a=2, hl=0xC101)
        self.assertEqual(wc.m.f & 0x40, 0x40)
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0x101:0x101 + 1024]), Vdisk.sector(500) + Vdisk.sector(501))
        wc.map(2, 0x45)
        wc.run(0x3809, hl=600, de=0)
        wc.run(0x380F, a=3, hl=0xBF00)
        self.assertEqual(wc.m.f & 0x40, 0x40)
        wc.flush()
        got = bytes(wc.page(0x45)[0x3F00:0x4000]) + bytes(wc.page(0x44)[0:0x500])
        self.assertEqual(got, Vdisk.sector(600) + Vdisk.sector(601) + Vdisk.sector(602))
        self.assertEqual(wc.link.core.sector_blocks, 5)

    def test_dma_series_slow_card_failure_and_bad_copy(self):
        # карта медленная: секторы приходят реже, чем Z80 спрашивает — ожидание с окнами прерываний
        wc = self.dma_driver()
        wc.vdisk.sector_gap = 3000
        waits = []
        wc.hooks[wc.res_sym['D_CALL']] = lambda: waits.append(wc.m.a)
        wc.m.set_breakpoint(wc.res_sym['D_CALL'])
        wc.run(0x3809, hl=40, de=0)
        wc.m.iff1 = wc.m.iff2 = 1
        wc.map(3, 0x44)
        wc.run(0x380F, a=3, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0x40)
        self.assertIn(3, waits, 'ждал повторными RES_WAIT')
        self.assertEqual((wc.m.iff1, wc.m.iff2), (1, 1))
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0:1536]), b''.join(Vdisk.sector(l) for l in (40, 41, 42)))
        # копия вернулась неверной — тот же сектор снова, данные верные
        wc.vdisk.sector_gap = 0
        wc.link.corrupt_blocks = 1
        wc.run(0x3809, hl=50, de=0)
        wc.run(0x380F, a=2, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0x40)
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0:1024]), Vdisk.sector(50) + Vdisk.sector(51))
        self.assertEqual(wc.link.core.sector_bad, 1)
        # источник не прочитал второй сектор: отказ, ABT; следующий вызов — снова как обычно
        wc.vdisk.fail_lba = {61}
        wc.run(0x3809, hl=60, de=0)
        wc.run(0x380F, a=3, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0)
        self.assertEqual(wc.peek(0x384A), 1)
        wc.vdisk.fail_lba = set()
        wc.run(0x3809, hl=70, de=0)
        wc.run(0x380F, a=4, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0x40)
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0:2048]), b''.join(Vdisk.sector(l) for l in range(70, 74)))

    def test_series_failure_midway_and_tang_mode(self):
        wc = self.driver()
        wc.vdisk.readn = True
        wc.run(0x3803)
        wc.vdisk.fail_lba = {11}
        wc.run(0x3809, hl=10, de=0)
        wc.run(0x380F, a=3, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0)              # NZ: отказ
        self.assertEqual(wc.peek(0x384A), 1)            # ABT
        self.assertEqual(wc.vdisk.readn_reqs, [(10, 3, 0)])

    def test_source_failure_and_old_firmware(self):
        wc = self.driver()
        wc.vdisk.fail_lba = {7}
        wc.run(0x3809, hl=7, de=0)
        wc.run(0x380F, a=1, hl=0xC000)
        self.assertEqual(wc.m.f & 0x40, 0)          # NZ
        self.assertEqual(wc.peek(0x384A), 1)        # ABT
        wc.vdisk.no_service = True
        start = wc.ticks
        wc.run(0x3803)
        self.assertEqual(wc.m.f & 0x40, 0)
        self.assertLess(wc.ticks - start, 50_000_000, 'отказ прошивки — без долгого ожидания')

    def test_empty_volume_refused(self):
        # Как на плате с 0.1.98: INFO с итогом 0, но без флага «том собран» — источник TANG не
        # попал в прошивку. Переключатель не ставит драйвер, самопроверка показывает NOTREADY.
        wc = Wc()
        wc.install_resident()
        wc.vdisk.flags = 0x02
        msg = wc.toggle('vfs')
        self.assertEqual(msg[0], 'The VFS volume has no sources.', msg)
        self.assertRegex(msg[4], r'^SELF SW0000 IO0002 INFO NOTREADY W0000 R02$')
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)

    def test_refusals(self):
        wc = Wc()
        wc.install_resident()
        wc.flush()
        wc.page(0x05)[0x5000 - 0x4000] ^= 1          # чужая сборка WC
        wc.mem[0x5000] ^= 1
        self.assertEqual(wc.toggle()[0], 'VDAC4 VFS needs Wild Commander')
        self.assertEqual(wc.core_bytes(0x4FE8, 16), bytes(16))
        wc2 = Wc(resident=False)
        self.assertEqual(wc2.toggle()[0], 'VFSRES.WMF is not loaded.')
        self.assertEqual(wc2.core_bytes(0x501C, 3), bytes([0x21, 0x5D, 0x53]))
        wc3 = Wc()
        wc3.install_resident()
        wc3.vdisk.no_service = True
        self.assertEqual(wc3.toggle('vfs')[0], 'The ESP firmware has no VDAC4 VFS.')
        self.assertEqual(wc3.core_bytes(0x501C, 3), bytes([0x21, 0x5D, 0x53]))
        # область #02 кто-то занял (08.12.2026): прежде — окно «SD2 has changed» и панели не трогались;
        # теперь её байты на время перелёта сохраняются и потом возвращаются, панели перемонтированы
        wc4 = Wc()
        wc4.install_resident()
        wc4.poke(WINDO2 + 0x1D, 6)
        wc4.map(2, 0x02)
        wc4.mem[0xAB60] ^= 0x55
        wc4.flush()
        before = bytes(wc4.page(0x02)[0x2B4F:0x3000])
        msg = self.installed(wc4)
        self.assertEqual(msg[0], '')
        self.assertIn(('DRACT', WINDO2), wc4.calls)
        self.assertEqual(wc4.peek(WINDO2 + 0x1D), DEV_SD2)
        self.assertEqual(bytes(wc4.page(0x02)[0x2B4F:0x3000]), before, 'чужие байты области — на месте')

    def test_usb_back_to_sd2_moves_panels_even_if_area_busy(self):
        """08.12.2026, пользователь: при возврате USB Flash -> SD-Card 2 панели, где был USB как диск 6:,
        должны уйти на загрузочный диск (1:), как с картой Tang. Обе панели на 6:, между включением и
        возвратом область перелёта в странице #02 занята чужими байтами (прежде — отказ: окно
        «SD2 has changed», панели оставались на 6:)."""
        wc = Wc()
        wc.install_resident()
        wc.poke(WINDOW + 0x1D, 6)
        wc.poke(WINDO2 + 0x1D, 6)
        self.assertEqual(wc.toggle('usb')[0], '')
        self.assertEqual((wc.peek(WINDOW + 0x1D), wc.peek(WINDO2 + 0x1D)), (DEV_SD2, DEV_SD2))
        wc.flush()
        area = wc.page(0x02)
        for i in range(0x2B4F, 0x3000):              # пока стоял USB, область кто-то занял
            area[i] = (i * 7 + 3) & 255
        if wc.window[2] == 0x02:
            wc.mem[0x8000:0xC000] = area
        before = bytes(area[0x2B4F:0x3000])
        wc.calls.clear()
        self.assertEqual(wc.toggle('sd')[0], '')
        self.assertEqual(wc.vdisk.modes[-1], 0, 'флешка — снова ESP')
        self.assertEqual((wc.peek(WINDOW + 0x1D), wc.peek(WINDO2 + 0x1D)), (DEV_SD1, DEV_SD1))
        self.assertEqual([c for c in wc.calls if c[0] == 'ORIGA'], [('ORIGA', WINDOW), ('ORIGA', WINDO2)])
        self.assertEqual(bytes(wc.page(0x02)[0x2B4F:0x3000]), before, 'чужие байты области — на месте')

    # --- SD2 = карта Tang с записью (0.1.100) ----------------------------------------------------
    def tang_driver(self):
        wc = Wc()
        wc.install_resident()
        msg = wc.toggle('tang')
        self.assertEqual(msg[0], '', msg)
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 2)
        self.assertEqual(wc.vdisk.modes, [0, 1])
        wc.map(0, 0xF1)
        wc.run(0x4FF8, a=6, ix=0)
        return wc

    def test_series_in_tang_mode(self):
        """SD2 = карта Tang с прошивкой 0.1.127: READN с байтом режима 1; флаг READN — из INFO
        при монтировании, и он переживает DOS_SWP (образ драйвера)."""
        wc = Wc()
        wc.vdisk.readn = True
        wc.install_resident()
        msg = wc.toggle('tang')
        self.assertEqual((msg[0], wc.page(RES_PAGE)[0x10A]), ('', 2), msg)
        wc.map(0, 0xF1)
        wc.run(0x4FF8, a=6, ix=0)
        wc.map(3, 0x44)
        wc.run(0x3809, hl=5000, de=0)
        wc.m.iff1 = wc.m.iff2 = 1
        wc.run(0x380F, a=4, hl=0xC100)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0x100:0x100 + 2048]),
                         b''.join(Vdisk.sector(l) for l in range(5000, 5004)))
        self.assertEqual(wc.vdisk.readn_reqs, [(5000, 4, 1)])
        self.assertEqual(wc.vdisk.reads, [])

    def test_tang_mode_writes_and_reads_back(self):
        wc = self.tang_driver()
        data = bytes((i * 37 + 5) & 255 for i in range(1024))
        wc.map(3, 0x44)
        wc.flush()
        wc.page(0x44)[0x100:0x100 + 1024] = data
        wc.mem[0xC100:0xC100 + 1024] = data
        wc.run(0x3809, hl=5000, de=0)               # XPOZI
        wc.m.iff1 = wc.m.iff2 = 1
        wc.run(0x3812, a=2, hl=0xC100)              # SDDSE: 2 сектора из окна #C000
        self.assertEqual(wc.m.f & 0x40, 0x40)       # Z — да
        self.assertEqual(wc.peek(0x384A), 0)
        self.assertEqual(wc.m.hl, 0xC100 + 1024)
        self.assertEqual((wc.window[3], wc.m.iff1), (0x44, 1))
        self.assertEqual(int.from_bytes(wc.mem[0x38D0:0x38D4], 'little'), 5002)
        self.assertEqual(wc.vdisk.writes, [5000, 5001])
        self.assertEqual(wc.vdisk.card[5000] + wc.vdisk.card[5001], data)
        self.assertEqual(wc.vdisk.max_request, 516)
        # читается записанное
        wc.run(0x3809, hl=5000, de=0)
        wc.run(0x380F, a=2, hl=0xC800)
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0x800:0x800 + 1024]), data)
        self.assertEqual(set(wc.vdisk.read_modes), {1})
        # ESP перезагрузилась (режим снова 0): чтение — отказ, а не сектор чужого тома
        wc.vdisk.raw = False
        wc.run(0x3809, hl=5000, de=0)
        wc.run(0x380F, a=1, hl=0xC800)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0, 1))
        wc.vdisk.raw = True
        # ошибка карты — ABT
        wc.vdisk.fail_lba = {6000}
        wc.run(0x3809, hl=6000, de=0)
        wc.run(0x3812, a=1, hl=0xC100)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0, 1))
        # выключение: карта Tang — снова ESP
        msg = wc.toggle('sd')
        self.assertEqual(msg[0], '', msg)
        self.assertEqual(wc.vdisk.modes, [0, 1, 0])
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)

    def test_writes_go_as_dma_blocks(self):
        """19.11.2026 (ESP 0.1.149, «Файл копируется медленно»): сектор WRITE — блоком DMA «ОЗУ → SPI»
        (LINK_F_PUT) из страницы резидента, а не обменами по 54 байта. Прошивка без приёма блоков и
        блок, трижды не сошедшийся, — прежним путём; кадр и данные у ESP везде те же. Тактов Z80 на
        сектор — заметно меньше прежнего."""
        data = bytes((i * 53 + 11) & 255 for i in range(8 * 512))

        def write(put=True, corrupt=0, sectors=8, lba=9000):
            wc = self.tang_driver()
            wc.link.put = put
            wc.link.corrupt_puts = corrupt
            wc.map(3, 0x44)
            wc.flush()
            wc.page(0x44)[0x100:0x100 + sectors * 512] = data[:sectors * 512]
            wc.mem[0xC100:0xC100 + sectors * 512] = data[:sectors * 512]
            wc.run(0x3809, hl=lba, de=0)
            start = wc.ticks
            wc.run(0x3812, a=sectors, hl=0xC100)
            per = (wc.ticks - start) / sectors
            self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
            self.assertEqual(wc.vdisk.writes, list(range(lba, lba + sectors)))
            self.assertEqual(b''.join(wc.vdisk.card[lba + i] for i in range(sectors)), data[:sectors * 512])
            self.assertEqual(wc.vdisk.max_request, 516)
            return wc, per

        wc, dma = write()
        self.assertEqual((wc.link.core.put_blocks, wc.link.core.put_bad), (8, 0))
        wc, frames = write(put=False)
        self.assertEqual(wc.link.core.put_blocks, 0)
        wc, _ = write(corrupt=1, sectors=2)
        self.assertEqual((wc.link.core.put_blocks, wc.link.core.put_bad), (2, 1))
        wc, _ = write(corrupt=3, sectors=2)        # блок первого сектора трижды неверен: он — обменами
        self.assertEqual((wc.link.core.put_blocks, wc.link.core.put_bad), (1, 3))
        print(f'\nзапись: {dma:.0f} тактов Z80 на сектор блоком DMA, {frames:.0f} — обменами по 54 байта')
        self.assertLess(dma, frames * 0.6)

    def test_series_writes_dma_from_wc_buffer(self):
        """19.11.2026 (ESP 0.1.150, флаг INFO #80, копирование 67 КБ/с): секторы одного вызова SDDSE —
        серией кадров [lba][флаги][сектор], сектор блоком DMA прямо из буфера WC (окна #C000 и #8000,
        чётный адрес) либо копией из D_BOUNCE (нечётный адрес); ответ ESP — один, на
        последний сектор. Отказ посреди серии — ABT и дальше не пишется. Прошивка без приёма блоков —
        те же кадры обычными обменами, и из окна #C000 вызывающего тоже. Тактов Z80 на сектор — меньше,
        чем у посекторной записи."""
        data = bytes((i * 71 + 29) & 255 for i in range(8 * 512))

        def series(hl, window, page, sectors=8, put=True, lba=12000, fail=()):
            wc = Wc()
            wc.vdisk.writen = True
            wc.install_resident()
            self.assertEqual(wc.toggle('tang')[0], '')
            wc.map(0, 0xF1)
            wc.run(0x4FF8, a=6, ix=0)
            self.assertEqual(wc.peek(wc.res_sym['D_READN']) & 0x80, 0x80, 'флаг серии — в драйвере')
            wc.link.put = put
            wc.vdisk.fail_lba = set(fail)
            wc.map(window, page)
            wc.flush()
            base = hl - window * 0x4000
            wc.page(page)[base:base + sectors * 512] = data[:sectors * 512]
            wc.mem[hl:hl + sectors * 512] = data[:sectors * 512]
            wc.run(0x3809, hl=lba, de=0)
            replies = wc.vdisk.write_replies
            start = wc.ticks
            wc.m.iff1 = wc.m.iff2 = 1
            wc.run(0x3812, a=sectors, hl=hl)
            per = (wc.ticks - start) / sectors
            self.assertEqual((wc.window[window], wc.m.iff1), (page, 1), 'страница и прерывания — прежние')
            return wc, per, wc.vdisk.write_replies - replies

        # окно #4000 в стенде — код WC, стек и заглушки: копию через D_BOUNCE проверяет нечётный адрес
        for hl, window, page in ((0xC100, 3, 0x44), (0x8000, 2, 0x45), (0xC101, 3, 0x44), (0x8001, 2, 0x45)):
            with self.subTest(hl=hex(hl)):
                wc, per, replies = series(hl, window, page)
                self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
                self.assertEqual(wc.m.hl, hl + 8 * 512)
                self.assertEqual(wc.vdisk.writes, list(range(12000, 12008)))
                self.assertEqual(b''.join(wc.vdisk.card[12000 + i] for i in range(8)), data)
                self.assertEqual((wc.vdisk.series_frames, replies), (8, 1), 'один ответ на серию')
                self.assertEqual(wc.link.core.put_blocks, 8)
                if hl == 0xC100:
                    direct = per
        # отказ посреди серии: ABT, дальше не пишется, ответ — один
        wc, _, replies = series(0xC100, 3, 0x44, fail=(12003,))
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0, 1))
        self.assertEqual((wc.vdisk.writes, replies), (list(range(12000, 12003)), 1))
        # следующая серия — с чистого итога
        wc.run(0x3809, hl=13000, de=0)
        wc.vdisk.fail_lba = set()
        wc.run(0x3812, a=2, hl=0xC100)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
        self.assertEqual(wc.vdisk.writes[-2:], [13000, 13001])
        # прошивка без приёма блоков: обычными обменами, и из окна #C000 вызывающего
        for hl, window, page in ((0xC100, 3, 0x44), (0x8000, 2, 0x45)):
            with self.subTest(put=False, hl=hex(hl)):
                wc, frames, replies = series(hl, window, page, sectors=3, put=False)
                self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
                self.assertEqual(b''.join(wc.vdisk.card[12000 + i] for i in range(3)), data[:3 * 512])
                self.assertEqual((wc.link.core.put_blocks, replies), (0, 1))
        # посекторно (прошивка 0.1.149) — для сравнения
        wc = self.tang_driver()
        wc.map(3, 0x44)
        wc.flush()
        wc.page(0x44)[0x100:0x100 + 8 * 512] = data
        wc.mem[0xC100:0xC100 + 8 * 512] = data
        wc.run(0x3809, hl=12000, de=0)
        start = wc.ticks
        wc.run(0x3812, a=8, hl=0xC100)
        single = (wc.ticks - start) / 8
        self.assertEqual(b''.join(wc.vdisk.card[12000 + i] for i in range(8)), data)
        print(f'\nсерия записи: {direct:.0f} тактов Z80 на сектор, посекторно — {single:.0f}')
        self.assertLess(direct, single * 0.7)

    def test_usb_flash_mode(self):
        """19.11.2026: режим USB Flash — SD2 = том флешки ESP с записью (прошивка 0.1.148, MODE 2).
        Состояние резидента 3, READ и READN — с байтом режима 2, WRITE принимается; ESP после
        перезагрузки (режим 0) отказывает в чтении; переходы во все режимы и обратно; без флешки —
        окно «No USB flash drive in the ESP.» и SD2 не меняется."""
        wc = Wc(real_ui=True)
        wc.vdisk.readn = True
        wc.install_resident()
        wc.poke(WINDOW + 0x1D, 6)
        msg = wc.toggle('usb')
        self.assertEqual(msg[0], '', msg)
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 3)
        self.assertEqual(wc.vdisk.modes, [0, 2])
        self.assertEqual(wc.peek(WINDOW + 0x1D), DEV_SD2, 'панель — на SD2 с новым томом')
        # окно выбора: метка «◄ now» — на USB Flash
        wc.screens.clear()
        wc.toggle('esc')
        self.assertEqual(self.selector(wc.screens[0]), (0, 3))
        # драйвер SD2: запись двух секторов, чтение их же (байт режима 2), серия READN — тоже 2
        wc.map(0, 0xF1)
        wc.run(0x4FF8, a=6, ix=0)
        data = bytes((i * 29 + 3) & 255 for i in range(1024))
        wc.map(3, 0x44)
        wc.flush()
        wc.page(0x44)[0x100:0x100 + 1024] = data
        wc.mem[0xC100:0xC100 + 1024] = data
        wc.run(0x3809, hl=7000, de=0)
        wc.m.iff1 = wc.m.iff2 = 1
        wc.run(0x3812, a=2, hl=0xC100)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0x40, 0))
        self.assertEqual(wc.vdisk.writes, [7000, 7001])
        wc.run(0x3809, hl=7000, de=0)
        wc.run(0x380F, a=2, hl=0xC800)
        wc.flush()
        self.assertEqual(bytes(wc.page(0x44)[0x800:0x800 + 1024]), data)
        self.assertTrue(wc.vdisk.readn_reqs and all(r[2] & 0x7F == 2 for r in wc.vdisk.readn_reqs),
                        wc.vdisk.readn_reqs)
        self.assertTrue(set(wc.vdisk.read_modes) <= {2}, wc.vdisk.read_modes)
        # ESP перезагрузилась: чтение — отказ, а не сектор тома VFS
        wc.vdisk.usb = False
        wc.run(0x3809, hl=7000, de=0)
        wc.run(0x380F, a=1, hl=0xC800)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0, 1))
        wc.vdisk.usb = True
        # USB Flash -> VFS -> USB Flash -> SD Tang -> USB Flash -> SD-Card 2
        self.assertEqual(wc.toggle('vfs')[0], '')
        self.assertEqual((wc.page(RES_PAGE)[0x10A], wc.vdisk.modes[-1]), (1, 0))
        self.assertEqual(wc.toggle('usb')[0], '')
        self.assertEqual(wc.toggle('tang')[0], '')
        self.assertEqual((wc.page(RES_PAGE)[0x10A], wc.vdisk.modes[-1]), (2, 1))
        self.assertEqual(wc.toggle('usb')[0], '')
        self.assertEqual((wc.page(RES_PAGE)[0x10A], wc.vdisk.modes[-1]), (3, 2))
        self.assertEqual(wc.toggle('sd')[0], '')
        self.assertEqual(wc.vdisk.modes[-1], 0, 'флешка — снова ESP')
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)
        self.assertEqual(wc.peek(WINDOW + 0x1D), DEV_SD1, 'возврат SD-Card 2: панель — на 1:')
        # флешки нет
        wc2 = Wc()
        wc2.install_resident()
        wc2.vdisk.no_usb = True
        self.assertEqual(wc2.toggle('usb')[0], 'No USB flash drive in the ESP.')
        self.assertEqual(wc2.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(wc2.core_bytes(0x4FE8, 16), bytes(16), 'SD2 не тронут')

    def test_vfs_mode_refuses_writes(self):
        wc = self.driver()
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 1)
        wc.run(0x3809, hl=10, de=0)
        wc.run(0x3812, a=1, hl=0xC000)
        self.assertEqual((wc.m.f & 0x40, wc.peek(0x384A)), (0, 1))
        self.assertEqual(wc.vdisk.writes, [])
        self.assertRegex(wc.toggle('sd')[2], r'^DRV .* WRITE RESULT W0000 R03$')

    def test_choice_cancel_and_tang_refusals(self):
        wc = Wc()
        wc.install_resident()
        self.assertEqual(wc.toggle('esc')[0], '')          # отмена — без окна итога
        self.assertEqual(wc.core_bytes(0x4FE8, 16), bytes(16))
        self.assertEqual(wc.vdisk.modes, [0])           # только освобождение при старте WC
        wc.vdisk.no_card = True
        self.assertEqual(wc.toggle('tang')[0], 'No Tang microSD card.')
        self.assertEqual(wc.core_bytes(0x501C, 3), bytes([0x21, 0x5D, 0x53]))
        wc2 = Wc()
        wc2.vdisk.no_mode = True                         # прошивка 0.1.99
        start = wc2.ticks
        wc2.install_resident()
        self.assertLess(wc2.ticks - start, 80_000_000, 'старт WC без MODE не ждёт долго')
        self.assertEqual(wc2.toggle('tang')[0], 'SD Tang needs ESP firmware')
        self.assertEqual(wc2.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(self.installed(wc2)[0], '')

    def test_release_without_answer_still_switches_off(self):
        wc = self.tang_driver()
        wc.vdisk.no_mode = True
        msg = wc.toggle('sd')
        self.assertEqual(msg[0], 'SD2 is the second SD card again.', msg)
        self.assertEqual(wc.page(RES_PAGE)[0x10A], 0)
        self.assertEqual(wc.core_bytes(0x4FE8, len(ORIGINAL)), ORIGINAL)

    def test_resident_start_releases_tang_card(self):
        wc = Wc()
        wc.vdisk.raw = True                              # прошлый сеанс WC оставил карту у себя
        wc.m.iff1 = wc.m.iff2 = 1
        wc.install_resident()
        self.assertEqual(wc.vdisk.modes, [0])
        self.assertFalse(wc.vdisk.raw)
        self.assertEqual((wc.m.iff1, wc.m.iff2), (1, 1))
        self.assertEqual(wc.window[3], 0x00)


if __name__ == '__main__':
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(Vfs))
    sys.exit(not result.wasSuccessful())
