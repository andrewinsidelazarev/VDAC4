#!/usr/bin/env python3
# Случайная проверка процессора: одна и та же программа идёт в модели ядра (z386) и в эмуляторе (sim/pc_fast.cpp), 23.12.2026.
#
# ЗАЧЕМ. Процессор ядра прошёл DOS и Doom, но программы защищённого режима (мини-Windows установщика) пользуются сочетаниями,
# которых там не было. Придумывать проверку на каждое сочетание вручную безнадёжно — их сочиняет эта программа.
#
# КАК. Каждый опыт: загрузить сегменты, флаги и восемь регистров известными числами, исполнить несколько случайных команд и записать
# регистры с флагами в память. Всё это — в третьем кольце, с 16-битными сегментами из LDT, как в мини-Windows. Таймер
# прерывает программу часто и в случайных местах: на результат это влиять не должно. Отказы защиты — тоже
# часть опыта. В конце память модели и эмулятора сравнивается; первый несовпавший опыт печатается с разбором команд.
#   python tests/cpu/cpu_random.py [--seed N] [--count N] [--jobs N] [--stage ПАПКА]
import argparse
import os
import random
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = Path(r'E:\zx\cache\tmp\i386\cpu')
LLVM = Path(r'E:\zx\llvm\bin')
FAST = Path(r'E:\zx\cache\tmp\i386\fast\pc_fast.exe')
DIS = Path(r'E:\zx\cache\tmp\dis-venv\Scripts\python.exe')      # Python с capstone — только для разбора команд в отчёте
P16, P32 = 0x66, 0x67
RES, REC = 0x200000, 64                 # записи опытов: 8 регистров, флаги, сегменты, сведения об отказе
CODE = 0x300000
MAXBLOCKS = 15000
MODE = 16                               # --code32: сегмент кода 32-битный
ONLY = ()                               # --kinds: только эти виды команд
SEL = {}                                # имена селекторов → число


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)

    def modrm(self, reg, seg=True, disp_only=None):
        """Операнд в памяти, 16-битный адрес: (приставки, байты modrm и смещения)."""
        r = self.r
        pre = b''
        if seg and r.random() < 0.15:
            pre = bytes([r.choice((0x26, 0x36, 0x3E, 0x64, 0x2E))])
        if disp_only is not None:
            return b'', bytes([reg << 3 | 6]) + struct.pack('<H', disp_only)
        mod, rm = r.choice((0, 1, 2)), r.randrange(8)
        d = b''
        if mod == 0 and rm == 6 or mod == 2:
            d = struct.pack('<H', r.randrange(65536))
        elif mod == 1:
            d = bytes([r.randrange(256)])
        return pre, bytes([mod << 6 | reg << 3 | rm]) + d

    def modrm32(self, reg):
        """Операнд с 32-битным адресом: сначала команды, которые делают регистры адреса небольшими."""
        r = self.r
        base = r.choice((0, 1, 2, 3, 5, 6, 7, 4, 4))            # 4 — ESP: у POP [ESP] адрес считается уже после снятия слова
        index = r.choice((0, 1, 2, 3, 5, 6, 7, 4))
        lead = b''
        for x in {base, index} - {4}:
            lead += bytes([P16, 0x81, 0xE0 | x]) + struct.pack('<I', r.choice((0x1FFF, 0x7FFF, 0x3FFC)))
        mod = r.choice((0, 1, 2))
        if base == 5 and mod == 0:
            mod = 1
        d = bytes([r.randrange(128)]) if mod == 1 else struct.pack('<I', r.randrange(0x4000)) if mod == 2 else b''
        if index == 4 and base != 4 and r.random() < 0.7:
            body = bytes([mod << 6 | reg << 3 | base]) + d
        else:
            # без индекса масштаб — только 1: с другим результат не определён (386 умножает базу, поздние процессоры — нет)
            body = bytes([mod << 6 | reg << 3 | 4, (0 if index == 4 else r.randrange(4)) << 6 | index << 3 | base]) + d
        pre = bytes([P32]) + (b'\x64' if r.random() < 0.4 else b'')
        return lead, pre, body

    def rm(self, reg, wide, dest=False, allow_reg=True):
        """Любой операнд r/m: (команды до, приставки, байты). dest — операнд меняется: SP трогать нельзя."""
        r = self.r
        k = r.random()
        if allow_reg and k < 0.4:
            x = r.choice([i for i in range(8) if not (wide and dest and i == 4)])
            return b'', b'', bytes([0xC0 | reg << 3 | x])
        if k < 0.85:
            pre, body = self.modrm(reg)
            return b'', pre, body
        return self.modrm32(reg)

    def g(self, wide=True):
        return self.r.choice((0, 1, 2, 3, 5, 6, 7) if wide else range(8))

    def norm(self):                     # сравнение задаёт все флаги: после команд, у которых часть флагов не определена
        return bytes([0x38, 0xC0 | self.r.randrange(64)])

    def imm(self, n):
        r = self.r
        v = r.choice((0, 1, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0x8000, 0x7FFF, 0xFFFF)) if r.random() < 0.3 else r.randrange(1 << 32)
        return (v & ((1 << (8 * n)) - 1)).to_bytes(n, 'little')

    def one(self, depth=0):
        r = self.r
        n = r.choice((1, 2, 4))         # размер операнда
        w = int(n != 1)
        o = bytes([P16]) if n == 4 else b''
        kinds = ('alu', 'alu', 'alu', 'alui', 'alui', 'mov', 'mov', 'mov', 'movi', 'incdec', 'pushpop', 'pushpop', 'shift', 'movx', 'lea', 'str', 'str',
                 'mul', 'bit', 'setcc', 'misc', 'xchg', 'moffs', 'shd', 'seg', 'seg', 'lfp', 'bcd', 'frame', 'pusha', 'intn', 'far', 'pushm', 'lar', 'test', 'ss', 'sti', 'sp', 'sp', 'esc')
        k = r.choice(ONLY or kinds + (() if depth else ('jcc', 'jcc', 'loop', 'call', 'farblk')))
        if k == 'alu':
            op = r.randrange(8); d = r.randrange(2)
            reg = self.g(w) if d else r.randrange(8)
            lead, pre, body = self.rm(reg, w, dest=not d and op != 7)
            return lead + pre + o + bytes([op << 3 | d << 1 | w]) + body
        if k == 'alui':
            op = r.randrange(8)
            if r.random() < 0.25:
                return o + bytes([op << 3 | 4 | w]) + self.imm(n)
            lead, pre, body = self.rm(op, w, dest=op != 7)
            if w and r.random() < 0.5:
                return lead + pre + o + b'\x83' + body + self.imm(1)
            return lead + pre + o + bytes([0x80 | w]) + body + self.imm(n)
        if k == 'mov':
            d = r.randrange(2)
            reg = self.g(w) if d else r.randrange(8)
            lead, pre, body = self.rm(reg, w, dest=not d)
            return lead + pre + o + bytes([0x88 | d << 1 | w]) + body
        if k == 'movi':
            if r.random() < 0.5:
                return o + bytes([(0xB8 if w else 0xB0) | self.g(w)]) + self.imm(n)
            lead, pre, body = self.rm(0, w, dest=True)
            return lead + pre + o + bytes([0xC6 | w]) + body + self.imm(n)
        if k == 'incdec':
            if w and r.random() < 0.6:
                return o + bytes([r.choice((0x40, 0x48)) | self.g()])
            lead, pre, body = self.rm(r.randrange(2), w, dest=True)
            return lead + pre + o + bytes([0xFE | w]) + body
        if k == 'pushpop':
            o = r.choice((b'', bytes([P16])))
            q = r.random()
            if q < 0.35:
                return o + bytes([0x50 | r.randrange(8)])
            if q < 0.75:
                return o + bytes([0x58 | self.g()])
            if q < 0.85:
                return o + b'\x6A' + self.imm(1)
            return o + b'\x68' + self.imm(4 if o else 2)
        if k == 'pushm':
            o = r.choice((b'', bytes([P16])))
            if r.random() < 0.6:
                lead, pre, body = self.rm(6, 1)
                return lead + pre + o + b'\xFF' + body
            lead, pre, body = self.rm(0, 1, dest=True)
            return lead + pre + o + b'\x8F' + body
        if k == 'shift':
            op = r.choice((0, 1, 2, 3, 4, 5, 7))
            lead, pre, body = self.rm(op, w, dest=True)
            q = r.randrange(3)
            if q == 0:
                return lead + pre + o + bytes([0xD0 | w]) + body
            if q == 1:
                return lead + pre + o + bytes([0xD2 | w]) + body + self.norm()
            return lead + pre + o + bytes([0xC0 | w]) + body + bytes([r.randrange(34)]) + self.norm()
        if k == 'movx':
            o = r.choice((b'', bytes([P16])))
            lead, pre, body = self.rm(self.g(), 1)
            return lead + pre + o + bytes([0x0F, r.choice((0xB6, 0xB7, 0xBE, 0xBF))]) + body
        if k == 'lea':
            o = r.choice((b'', bytes([P16])))
            if r.random() < 0.5:
                pre, body = self.modrm(self.g(), seg=False)
                return o + b'\x8D' + body
            lead, pre, body = self.modrm32(self.g())
            return o + bytes([P32]) + b'\x8D' + body
        if k == 'str':
            op = r.choice((0xA4, 0xA6, 0xAA, 0xAC, 0xAE)) | w
            s = r.choice((b'', b'', b'\xF3', b'\xF2')) if op & 0xF6 == 0xA6 else r.choice((b'', b'\xF3'))
            lead = b''
            if s:
                lead = b'\xB9' + struct.pack('<H', r.choice((0, 1, 2, 3, 5, 9, 17, 40)))
                if r.random() < 0.3:
                    lead += r.choice((b'\xFC', b'\xFD'))
            seg = r.choice((b'', b'', b'\x26', b'\x36')) if op & 0xFE in (0xA4, 0xA6, 0xAC) else b''
            return lead + seg + s + o + bytes([op])
        if k == 'mul':
            op = r.choice((4, 5, 6, 7))
            q = r.random()
            if q < 0.6:
                lead, pre, body = self.rm(op, w)
                return lead + pre + o + bytes([0xF6 | w]) + body + self.norm()
            o = r.choice((b'', bytes([P16])))
            lead, pre, body = self.rm(self.g(), 1)
            if q < 0.75:
                return lead + pre + o + b'\x0F\xAF' + body + self.norm()
            if q < 0.87:
                return lead + pre + o + b'\x6B' + body + self.imm(1) + self.norm()
            return lead + pre + o + b'\x69' + body + self.imm(4 if o else 2) + self.norm()
        if k == 'bit':
            o = r.choice((b'', bytes([P16])))
            q = r.random()
            if q < 0.4:
                lead, pre, body = self.rm(r.randrange(4, 8), 1, dest=True)
                return lead + pre + o + b'\x0F\xBA' + body + bytes([r.randrange(40)]) + self.norm()
            if q < 0.8:
                lead, pre, body = self.rm(r.randrange(8), 1, dest=True)
                return lead + pre + o + bytes([0x0F, r.choice((0xA3, 0xAB, 0xB3, 0xBB))]) + body + self.norm()
            lead, pre, body = self.rm(self.g(), 1)      # у нулевого источника приёмник не определён — делаем источник ненулевым
            x = self.g(); y = self.g()
            return o + bytes([0x83, 0xC8 | x, 1 << r.randrange(7)]) + o + bytes([0x0F, r.choice((0xBC, 0xBD)), 0xC0 | y << 3 | x]) + self.norm()
        if k == 'setcc':
            lead, pre, body = self.rm(0, 0, dest=True)
            return lead + pre + bytes([0x0F, 0x90 | r.randrange(16)]) + body
        if k == 'misc':
            return r.choice((b'\x98', b'\x66\x98', b'\x99', b'\x66\x99', b'\xF5', b'\xF8', b'\xF9', b'\xFC', b'\xFD', b'\x90', b'\xD7', self.norm() + b'\x9F', b'\x9E',
                             bytes([0xF6, 0xD0 | r.randrange(16)]), bytes([0x66, 0xF7, 0xD0 | self.g()]), bytes([0xF7, 0xD8 | self.g()])))
        if k == 'xchg':
            if w and r.random() < 0.3:
                return o + bytes([0x90 | self.g()])
            lead, pre, body = self.rm(self.g(w), w, dest=True)
            return lead + pre + o + bytes([0x86 | w]) + body
        if k == 'moffs':
            return o + bytes([0xA0 | r.randrange(2) << 1 | w]) + struct.pack('<H', r.randrange(65536))
        if k == 'shd':
            o = r.choice((b'', bytes([P16])))
            lead, pre, body = self.rm(r.randrange(8), 1, dest=True)
            top = 32 if o else 16
            return lead + pre + o + bytes([0x0F, r.choice((0xA4, 0xAC))]) + body + bytes([r.randrange(top)]) + self.norm()
        if k == 'seg':
            s = SEL[r.choice(('A', 'A', 'B', 'B', 'C', 'D', 'NULL', 'CODE', 'BAD', 'ABSENT'))]
            q = r.random()
            if q < 0.35:
                x = self.g()
                return bytes([0xB8 | x]) + struct.pack('<H', s) + bytes([0x8E, 0xC0 | r.choice((0, 3, 3, 0, 4)) << 3 | x])
            if q < 0.7:
                return b'\x68' + struct.pack('<H', s) + r.choice((b'\x07', b'\x1F', b'\x0F\xA1'))
            if q < 0.85:
                return r.choice((b'\x06', b'\x1E', b'\x0E', b'\x16', b'\x0F\xA0')) + bytes([0x58 | self.g()])
            if q < 0.93:                # в регистр; 32-битный получает ноль в старшей половине
                return r.choice((b'', bytes([P16]))) + bytes([0x8C, 0xC0 | r.choice((0, 1, 2, 3, 4)) << 3 | self.g()])
            lead, pre, body = self.rm(r.choice((0, 1, 2, 3, 4)), 1, dest=True, allow_reg=False)
            return lead + pre + b'\x8C' + body
        if k == 'lfp':                  # дальний указатель из таблицы в начале сегмента A или B
            o = r.choice((b'', bytes([P16])))
            i = r.randrange(32)
            return o + r.choice((b'\xC4', b'\xC5', b'\x0F\xB4')) + bytes([self.g() << 3 | 6]) + struct.pack('<H', i * 8 + (0x100 if o else 0))
        if k == 'bcd':
            return self.norm() + r.choice((b'\x27', b'\x2F', b'\x37', b'\x3F', b'\xD4' + bytes([r.randrange(12)]), b'\xD5\x0A')) + self.norm()
        if k == 'frame':
            q = r.random()
            if q < 0.6:
                return b'\xC8' + struct.pack('<HB', r.randrange(64) * 2, r.choice((0, 0, 0, 1, 2))) + b'\xC9'
            return b'\x55\x8B\xEC' + self.one(1) + b'\xC9'
        if k == 'pusha':
            return r.choice((b'\x60\x61', b'\x66\x60\x66\x61', b'\x60', b'\x61'))
        if k == 'intn':
            return b'\xCD\x30'
        if k == 'far':                  # дальний вызов подпрограммы в другом сегменте
            q = r.randrange(6)
            if q < 3:
                return b'\x9A' + struct.pack('<HH', q * 16, SEL['LIB'])
            if q == 3:
                return b'\x66\x9A' + struct.pack('<IH', 0x30, SEL['LIB'])
            if q == 4:                  # по указателю из таблицы
                return b'\x2E\xFF\x1E' + struct.pack('<H', r.randrange(3) * 4)
            return b'\x6A\x05' + b'\x9A' + struct.pack('<HH', 0x40, SEL['LIB'])
        if k == 'lar':
            s = SEL[r.choice(('A', 'B', 'C', 'D', 'NULL', 'CODE', 'BAD', 'ABSENT', 'RING0'))]
            o = r.choice((b'', bytes([P16])))
            x, y = self.g(), self.g()
            return bytes([0xB8 | x]) + struct.pack('<H', s) + r.choice((o + bytes([0x0F, r.choice((2, 3)), 0xC0 | y << 3 | x]), bytes([0x0F, 0, 0xC0 | r.choice((4, 5)) << 3 | x])))
        if k == 'test':
            lead, pre, body = self.rm(r.randrange(8), w)
            if r.random() < 0.5:
                return lead + pre + o + bytes([0x84 | w]) + body
            lead, pre, body = self.rm(0, w)
            return lead + pre + o + bytes([0xF6 | w]) + body + self.imm(n)
        if k == 'jcc':
            inner = b''.join(self.one(1) for _ in range(r.randrange(1, 4)))
            if len(inner) < 120 and r.random() < 0.7:
                return bytes([0x70 | r.randrange(16), len(inner)]) + inner
            return bytes([0x0F, 0x80 | r.randrange(16)]) + struct.pack('<H', len(inner)) + inner
        if k == 'loop':
            x = r.choice((0, 2, 3, 5, 6, 7))
            inner = r.choice((bytes([0x40 | x]), bytes([0x66, 0x01, 0xC0 | x << 3 | self.r.choice((0, 2, 3))]), bytes([0x50 | x]), b'\x8B\x07', b'\x89\x04', b'\xAD', b'\xAB',
                              b'\x66\x8B\x05\x46', b'\x26\x8A\x04\x02\xC2'))
            return b'\xB9' + struct.pack('<H', r.randrange(1, 9)) + inner + bytes([r.choice((0xE2, 0xE2, 0xE0, 0xE1)), (-len(inner) - 2) & 255])
        if k == 'ss':                   # смена стека на тот же самый; прерывание сразу после неё запрещено (handlers.S)
            return r.choice((b'\x8C\xD0\x8E\xD0', b'\x16\x17')) + bytes([0x40 | self.g()])
        if k == 'sp':
            # Стек с 32-битным ESP, как у программ Windows 95: память та же, но старшая половина ESP — 2. Команда меняет SP или ESP,
            # следующая сразу берёт стек. Потом — обратно на обычный стек.
            out = self.norm() + b'\x68' + struct.pack('<H', SEL['S32']) + b'\x17' + b'\x66\xBC' + struct.pack('<I', 0x2FD00 + r.randrange(64))
            for _ in range(r.randrange(1, 4)):
                x, m = self.g(), struct.pack('<H', r.randrange(65536))
                near = struct.pack('<H', r.randrange(0xFC00, 0xFE00))
                if r.random() < 0.15:                                       # после них часть флагов не определена: в стек их не класть
                    out += r.choice((b'\xD1\xE4', bytes([0x0F, 0xAF, 0xE0 | x]))) + bytes([r.choice((0x50, 0x58)) | x]) + self.norm()
                out += r.choice((b'\x83\xE4' + bytes([r.randrange(0xF0, 0x100)]), b'\x83' + r.choice((b'\xC4', b'\xEC')) + bytes([r.randrange(128)]), b'\x81\xE4\xF0\xFF',
                                 b'\x44', b'\x4C', b'\xBC' + near, b'\x8D\x26' + near, bytes([0x8B, 0xE0 | x]), bytes([0x03, 0xE0 | x]), bytes([0x0F, r.choice((0xB6, 0xBE)), 0xE0 | x]),
                                 bytes([0x0F, r.choice((0xB7, 0xBF)), 0xE0 | x]), b'\x8B\x26' + m, b'\x8D\x66\x05', b'\x5C', bytes([0x87, 0xE0 | x]), bytes([0x87, 0xC4 | x << 3]),
                                 b'\xF7\xD4', b'\xF7\xDC', b'\x68' + near + b'\x5C', b'\x66\x83\xE4\xF0', b'\x66\x83\xEC\x0C',
                                 b'\x66\x44', b'\x66\x4C', b'\x66\x67\x8D\x64\x24\xF8', b'\x67\x8D\x64\x24\x08'))
                out += r.choice((b'\x9C', b'\x66\x9C', bytes([0x50 | x]), bytes([0x66, 0x50 | x]), bytes([0x58 | x]), bytes([0x66, 0x58 | x]), b'\x6A' + bytes([r.randrange(256)]), b'\x66\x68' + m + m,
                                 b'\xE8\x00\x00' + bytes([0x58 | x]), b'\x66\xE8\x00\x00\x00\x00' + bytes([0x66, 0x58 | x]), b'\x60', b'\x66\x60', b'\x61', b'\xFF\x36' + m, b'\x8F\x06' + m, b'\x1E', b'\x0E',
                                 b'\xC8\x04\x00\x00', b'\x54', b'\x66\x54', b'\x55\x8B\xEC', b'\x66\x55\x66\x8B\xEC\xC9', b'\x66\x67\x8B' + bytes([0x44 | x << 3, 0x24, 4]), b'\x16'))
                if r.random() < 0.5:
                    out += bytes([0x66, 0x89, 0xE0 | self.g()])         # ESP — в обычный регистр, чтобы попал в запись
            return out + b'\x66\xBC' + struct.pack('<I', 0x2FD00) + b'\x68' + struct.pack('<H', SEL['S']) + b'\x17' + b'\x66\xBC' + struct.pack('<I', 0xFD00)
        if k == 'esc':
            # Команды сопроцессора, которого нет: регистровые не делают ничего, загрузки читают память, FNSTCW и FNSTSW пишут единицы. Среда и всё
            # состояние (D9 и DD, /4 и /6) не сравниваются: чем их заполнить без сопроцессора, нигде не сказано.
            op = r.randrange(0xD8, 0xE0); reg = r.randrange(8)
            if r.random() < 0.3:                                        # сама проверка сопроцессора: fninit, fnstcw / fnstsw
                return b'\xDB\xE3' + r.choice((b'\xD9\x3E', b'\xDD\x3E')) + struct.pack('<H', r.randrange(0xF000)) + r.choice((b'', b'\xDF\xE0'))
            if r.random() < 0.3 or (op, reg) in ((0xD9, 4), (0xDD, 4), (0xD9, 6), (0xDD, 6), (0xDB, 6)):
                return bytes([op, 0xC0 | r.randrange(64)])
            lead, pre, body = self.rm(reg, 1, allow_reg=False)
            if r.random() < 0.6:
                lead, (pre, body) = b'', self.modrm(reg, disp_only=r.randrange(0xF000))
            return lead + pre + bytes([op]) + body
        if k == 'sti':                  # пока прерывания запрещены, одно успевает накопиться; команда после STI не должна пострадать
            return b'\xFA\xB9' + struct.pack('<H', r.randrange(1, 60)) + b'\xE2\xFE\xFB' + r.choice((bytes([0x40 | self.g()]), bytes([0x50 | self.g(), 0x58 | self.g()]), bytes([0x8B, 0xC0 | self.g() << 3 | self.g()]), b'\xAD', b'\x8B\x07'))
        if k == 'call':                 # ближний вызов: call sub; jmp дальше; sub: команда, ret
            # внутри — только регистры, кроме SP: запись в память или стек могла бы испортить адрес возврата
            sub = r.choice((bytes([0x40 | self.g()]), bytes([r.choice((0x01, 0x03, 0x29, 0x31, 0x8B)), 0xC0 | self.g() << 3 | self.g()]),
                            bytes([P16, r.choice((0x01, 0x2B, 0x33)), 0xC0 | self.g() << 3 | self.g()]), b'\x55\x5D'))
            ret = r.choice((b'\xC3', b'\xC2\x04\x00'))
            return b'\xE8\x02\x00\xEB' + bytes([len(sub) + len(ret)]) + sub + ret
        inner = self.one(1)             # farblk: сразу после дальнего вызова — обычная команда
        return b'\x9A' + struct.pack('<HH', 0x10, SEL['LIB']) + inner


def desc(base, limit, access, flags=0):
    return struct.pack('<HHBBBB', limit & 0xFFFF, base & 0xFFFF, base >> 16 & 255, access, flags << 4 | limit >> 16 & 15, base >> 24)


def esc_size(b):
    """Длина команды сопроцессора: capstone не знает неописанных (D9 /1, DB /4…), а ядро их исполняет как пустые."""
    k = 0
    while b[k] in (0x66, 0x67, 0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65):
        k += 1
    assert 0xD8 <= b[k] <= 0xDF, b.hex()
    m = b[k + 1]; mod, rm = m >> 6, m & 7
    if mod == 3:
        return k + 2
    if 0x67 not in b[:k]:
        return k + 2 + (2 if mod == 2 or mod == 0 and rm == 6 else mod)
    sib = rm == 4; base = b[k + 2] & 7 if sib else rm
    return k + 2 + sib + (4 if mod == 2 or mod == 0 and base == 5 else mod)


def to32(code, rnd):
    """Перевести программу опыта из 16-битного сегмента в 32-битный (--code32): (байты, соответствие старых адресов новым).

    В 32-битном сегменте приставки 66h и 67h значат обратное: без них — 32 бита. Поэтому у каждой команды они меняются
    местами: была — убираем, не было — ставим. Часть команд нарочно остаётся без 66h и работает с 32 битами: опыту всё равно, что
    считать, лишь бы ядро и эмулятор считали одно и то же. Длины команд меняются, переходы пересчитываются."""
    from capstone import CS_ARCH_X86, CS_MODE_16, Cs
    legacy = (0x66, 0x67, 0x26, 0x2E, 0x36, 0x3E, 0x64, 0x65, 0xF0, 0xF2, 0xF3)
    md = Cs(CS_ARCH_X86, CS_MODE_16); items = []; at = 0
    while at < len(code):
        size = next((i.size for i in md.disasm(code[at:at + 16], at)), 0) or esc_size(code[at:at + 16])
        b = code[at:at + size]; k = 0
        while b[k] in legacy:
            k += 1
        pre, op = b[:k], b[k:]; rest = bytes(x for x in pre if x not in (0x66, 0x67))
        two = op[0] == 0x0F; c = op[1] if two else op[0]
        if two:
            modrm = c not in (0xA0, 0xA1, 0xA8, 0xA9) and c >> 4 != 8 and not 0xC8 <= c <= 0xCF; m = op[2] if modrm else 0xC0
            free = c in (0xA3, 0xAB, 0xAF) or 0xB0 <= c <= 0xBF or c >> 4 == 9
        else:
            modrm = c < 0x40 and c & 7 < 4 or 0x80 <= c <= 0x8F or c in (0x62, 0x63, 0x69, 0x6B, 0xC0, 0xC1, 0xC4, 0xC5, 0xC6, 0xC7, 0xF6, 0xF7, 0xFE, 0xFF) or 0xD0 <= c <= 0xD3 or 0xD8 <= c <= 0xDF
            m = op[1] if modrm else 0xC0
            free = (c < 0x40 and c & 7 < 4 or 0x40 <= c <= 0x5F and c & 7 not in (4, 5) or c in (0x6A, 0x6B, 0x80, 0x82, 0x83, 0x98, 0x99, 0xC0, 0xC1, 0xF6, 0xFE) or 0x84 <= c <= 0x8B or c in (0x8D, 0x8F)
                    or 0xA4 <= c <= 0xAF and c not in (0xA8, 0xA9) or 0xD0 <= c <= 0xD3 or c == 0xF7 and m >> 3 & 7 > 1 or c == 0xFF and m >> 3 & 7 in (0, 1, 6))
        mem = modrm and m >> 6 != 3 or not two and (0xA0 <= c <= 0xA7 or 0xAA <= c <= 0xAF or 0x6C <= c <= 0x6F or 0xE0 <= c <= 0xE3 or c == 0xD7)
        if (0x66 not in pre) if not (free and rnd.random() < 0.4) else (0x66 in pre):
            rest = b'\x66' + rest
        if mem and 0x67 not in pre:
            rest = b'\x67' + rest
        jump = None
        if not two and (c >> 4 == 7 or 0xE0 <= c <= 0xE3 or c == 0xEB):
            jump = at + size + struct.unpack('<b', op[1:2])[0]
            if c >> 4 == 7 and abs(jump - at) > 50:          # короткий переход может не дотянуться — берём длинный
                rest, op = b'\x66', bytes([0x0F, 0x80 | c & 15, 0, 0])
        elif two and c >> 4 == 8 or not two and c in (0xE8, 0xE9):
            wide = 4 if 0x66 in pre else 2
            jump = at + size + int.from_bytes(op[-wide:], 'little', signed=True)
        items.append([at, rest, op, jump]); at += size
    place = {}; pos = 0
    for a, rest, op, _ in items:
        place[a] = pos; pos += len(rest) + len(op)
    place[len(code)] = pos; out = b''
    for a, rest, op, jump in items:
        if jump is not None:
            n = 1 if len(op) == 2 else 4 if len(op) - (op[0] == 0x0F) == 5 else 2
            op = op[:-n] + (place[jump] - place[a] - len(rest) - len(op)).to_bytes(n, 'little', signed=True)
        out += rest + op
    return out, place


def build(seed, count, template, out, pit, top=8, code32=0):
    """Собрать «снимок» с программой проверки. Возвращает список (адрес кода, длина, запись)."""
    rnd = random.Random(seed ^ 0x5A5A)
    ram = bytearray(8 * 1024 * 1024)
    src = template.read_bytes()
    ram[:0x100000] = src[32:32 + 0x100000]
    # --- таблицы
    gdt = [b'\0' * 8, desc(0x104000, 0xFFFF, 0x9A), desc(0x100000, 0xFFFFF, 0x92, 0x8), desc(0x103000, 0xFFF, 0x92), desc(0x101000, 0x7FF, 0x82), desc(0x102000, 0x67, 0x89)]
    ldt = [b'\0' * 8]

    def add(name, d):
        SEL[name] = len(ldt) * 8 | 7
        ldt.append(d)
    SEL['NULL'], SEL['BAD'], SEL['RING0'] = 0, 0x7FF | 7, 0x10
    add('A', desc(0x110000, 0xFFFF, 0xF2)); add('B', desc(0x120000, 0xFFFF, 0xF2)); add('C', desc(0x130000, 0x7FFF, 0xF2)); add('D', desc(0x110000, 0x2FFFF, 0xF2, 4))
    add('S', desc(0x140000, 0xFFFF, 0xF2, 4 if code32 == 2 else 0)); add('RES', desc(0, 0xFFFFF, 0xF2, 8)); add('CODE', desc(0x2F0000, 0xFFFF, 0xFA)); add('LIB', desc(0x2F0000, 0xFFFF, 0xFA))
    add('ABSENT', desc(0x120000, 0xFFFF, 0x72)); add('S32', desc(0x120000, 0x3FFFF, 0xF2, 4))
    # --- подпрограммы в отдельном сегменте: по 16 байт
    lib = [b'\xCB', b'\x40\xCB', b'\x55\x8B\xEC\x66\xFF\x46\x08\x5D\xCB', b'\x43\x66\xCB', b'\x55\x8B\xEC\x8B\x46\x06\x5D\xCA\x02\x00']
    for i, x in enumerate(lib):
        ram[0x2F0000 + i * 16:0x2F0000 + i * 16 + len(x)] = x
    ram[0x100000 + 0x000:0x100000 + len(gdt) * 8] = b''.join(gdt)
    idt = [b'\0' * 8] * 0x40

    def gate(v, off, dpl=0):
        idt[v] = struct.pack('<HHBBH', off, 0x08, 0, 0x8E | dpl << 5, 0)
    for i, v in enumerate((0, 5, 6, 11, 12, 13, 1)):
        gate(v, i * 16)
    gate(0x08, 0x70); gate(0x30, 0x80, 3); gate(0x31, 0x90, 3)
    ram[0x100800:0x100800 + 0x200] = b''.join(idt)
    struct.pack_into('<II', ram, 0x102004, 0xFF0, 0x18); struct.pack_into('<H', ram, 0x102066, 0x68)
    h = (WORK / 'handlers.bin').read_bytes(); ram[0x104000:0x104000 + len(h)] = h
    for a in range(0x110000, 0x150000, 4):
        struct.pack_into('<I', ram, a, rnd.randrange(1 << 32))
    for base in (0x110000, 0x120000):           # таблицы дальних указателей: 16 и 32 бита
        for i in range(32):
            s = SEL[rnd.choice(('A', 'B', 'C', 'D', 'NULL', 'CODE', 'A', 'B'))]
            struct.pack_into('<HH', ram, base + i * 8, rnd.randrange(65536), s); struct.pack_into('<IH', ram, base + 0x100 + i * 8, rnd.randrange(0x10000), s)
    # --- опыты
    g = Gen(seed); blocks = []; seg = -1; at = 0x10000
    abs32 = lambda a: struct.pack('<I', a)
    for i in range(count):
        rec = RES + i * REC
        body = b'\x68' + struct.pack('<H', SEL[rnd.choice(('A', 'A', 'B', 'C'))]) + b'\x1F' + b'\x68' + struct.pack('<H', SEL[rnd.choice(('B', 'A', 'C'))]) + b'\x07'
        body += b'\x68' + struct.pack('<H', SEL['D']) + b'\x0F\xA1'
        body += b'\x66\x68' + struct.pack('<I', rnd.choice((0, 1, 0x40, 0x80, 0x800, 0x400, 0x8D5, 0xCD5, 0x4000)) | 0x202) + b'\x66\x9D'
        for x in (0, 1, 2, 3, 5, 6, 7):
            v = 0xFC00 + rnd.randrange(512) if x == 5 and code32 == 2 else rnd.randrange(1 << 32) if rnd.random() < 0.7 else rnd.choice((0, 1, 2, 0xFFFF, 0x7FFF, 0x8000, 0x10000, 0xFFFFFFFF, 0x80000000, 0x1234))
            body += bytes([P16, 0xB8 | x]) + struct.pack('<I', v)
        test = b''.join(g.one() for _ in range(rnd.randrange(1 if top < 3 else 3, top + 1)))
        tail = b''.join(b'\x65\x66\x67\x89' + bytes([x << 3 | 5]) + abs32(rec + 4 * x) for x in range(8))
        tail += b'\x66\xBC' + struct.pack('<I', 0xFF00) + b'\x66\x9C' + b'\x65\x66\x67\x8F\x05' + abs32(rec + 32)
        tail += b''.join(b'\x65\x67\x8C' + bytes([s << 3 | 5]) + abs32(rec + 36 + 2 * j) for j, s in enumerate((0, 3, 4, 2)))
        size = (40 + len(body) + len(test) + len(tail)) * (2 if code32 else 1)
        if at + size + 32 > 0xFFF0:             # следующий сегмент кода
            seg += 1
            add(f'T{seg}', desc(CODE + seg * 0x10000, 0xFFFF, 0xFA, 4 if code32 else 0))
            if seg:
                far = (b'\x66' if code32 else b'') + b'\xEA' + struct.pack('<HH', 0x10, SEL[f'T{seg}'])
                ram[base + at:base + at + len(far)] = far
            base = CODE + seg * 0x10000; at = 0x10
            for j in range(3):
                struct.pack_into('<HH', ram, base + j * 4, j * 16, SEL['LIB'])
        start = at
        # ESP, номер записи и адрес следующего опыта (для обработчика отказов)
        # Старшая половина ESP 16-битному стеку не нужна, но теряться не должна. Опыт мог кончиться отказом на другом стеке — сегмент
        # стека ставим заново.
        high = 0 if code32 == 2 else rnd.choice((0, 0, 0x1234, 0x8001, 0xFFFF)) << 16
        head = b'\xB8' + struct.pack('<H', SEL['S']) + b'\x8E\xD0' + b'\x66\xBC' + struct.pack('<I', high | 0xFE00) + b'\x65\x66\x67\xC7\x05' + abs32(0x105000) + abs32(rec - 0x100000) + b'\x65\x67\x8C\x0D' + abs32(0x105008)
        end = at + len(head) + 13 + len(body) + len(test) + len(tail)
        code = head + b'\x65\x66\x67\xC7\x05' + abs32(0x105004) + abs32(end) + body + test + tail
        assert at + len(code) == end
        skip, length = len(head) + 13 + len(body), len(test)
        if code32:
            keep = abs32(0x105004) + abs32(end)
            code, place = to32(code, rnd); end = at + len(code)
            code = code.replace(keep, abs32(0x105004) + abs32(end), 1); length = place[skip + length] - place[skip]; skip = place[skip]
        ram[base + at:base + at + len(code)] = code
        blocks.append((base + start, len(code), skip, length, rec))
        at = end
    ram[base + at:base + at + 4] = b'\xCD\x31\xEB\xFE'
    ram[0x101000:0x101000 + len(ldt) * 8] = b''.join(ldt)
    # --- пуск: snap.S с нашими таблицами и списком портов
    fast_stub = src[32 + 0xD0000:32 + 0xD0000 + 0x600]
    s = bytearray(0x2000); s[:0x600] = fast_stub
    struct.pack_into('<HI', s, 0x408, len(gdt) * 8 - 1, 0x100000); struct.pack_into('<HI', s, 0x410, 0x1FF, 0x100800)
    struct.pack_into('<HH', s, 0x418, 0x20, 0x28); struct.pack_into('<I', s, 0x420, 1)
    struct.pack_into('<4H', s, 0x430, 0, 0, SEL['RES'], SEL['A'])
    struct.pack_into('<5I', s, 0x460, 0x10, SEL['T0'], 0x3202, 0xFE00, SEL['S'])
    ports = [(0x92, 2)]
    for p, b in ((0x20, 0x08), (0xA0, 0x70)):
        ports += [(p, 0x11), (p + 1, b), (p + 1, 4 if p == 0x20 else 2), (p + 1, 1), (p + 1, 0xFE if p == 0x20 else 0xFF)]
    ports += [(0x43, 0x36), (0x40, pit & 255), (0x40, pit >> 8)]
    a = 0x600
    for p, v in ports:
        struct.pack_into('<HB', s, a, p, v); a += 3
    struct.pack_into('<H', s, a, 0xFFFF)
    ram[0xD0000:0xD2000] = s; ram[0xFFFF0:0xFFFF5] = b'\xEA\0\0\0\xD0'
    head = bytearray(src[:32]); struct.pack_into('<I', head, 16, 0); struct.pack_into('<I', head, 20, 1)
    sizes = struct.unpack_from('<4I', src)
    out.write_bytes(bytes(head) + ram + src[32 + len(ram):32 + len(ram) + 0x40000 + 0x1000 + sum(sizes[1:4])])
    return blocks


def compare(a, b, blocks, seed, brief=0):
    """Первый несовпавший опыт: что ожидали и что получилось."""
    late = struct.unpack_from('<I', b, 0x105010)[0]
    if late:
        print(f'  зерно {seed}: прерывание сразу после MOV SS или POP SS — {late} раз')
    names = ['eax', 'ecx', 'edx', 'ebx', 'esp', 'ebp', 'esi', 'edi', 'флаги', 'es/ds', 'fs/ss', '-', 'отказ', 'код', 'адрес', '-']
    bad = 0; first = None; lines = []
    for i, (at, size, skip, length, rec) in enumerate(blocks):
        x, y = struct.unpack_from('<16I', a, rec), struct.unpack_from('<16I', b, rec)
        x, y = list(x), list(y)
        for v in (x, y):
            v[8] &= 0x4EC5
            for k in (9, 10):                   # пустой селектор: ядро обнуляет и два младших бита (0002 -> 0000), это безвредно
                v[k] = sum((v[k] >> h & 0xFFFF) << h for h in (0, 16) if (v[k] >> h & 0xFFFF) > 3)
            if v[12]:                           # отказ: в записи — регистры из PUSHAD, ESP там кольца 0
                v[:8] = v[7::-1]; v[4] = 0
        if x != y:
            bad += 1
            lines.append((at + skip, length, bytes(a[at + skip:at + skip + length]).hex(), ' '.join(f'{names[k]}={x[k]:X}/{y[k]:X}' for k in range(16) if x[k] != y[k])))
            if first is None:
                first = (i, at, skip, length, x, y)
    if first is None:
        d = [k for k in range(0x110000, 0x150000) if a[k] != b[k]]
        print(f'  зерно {seed}: опытов {len(blocks)}, расхождений нет' + (f'; но данные отличаются в {len(d)} байтах, первый {d[0]:X}' if d else ''))
        return not d and not late
    if brief:
        script = ('from capstone import *;import sys;m=Cs(CS_ARCH_X86,CS_MODE_%d)\nfor l in sys.stdin:\n f=l.split(None,3);'
                  'print("   %X:"%int(f[0]),f[3].strip(),"|"," ; ".join(i.mnemonic+" "+i.op_str for i in m.disasm(bytes.fromhex(f[2]),int(f[0]))))').replace('CS_MODE_%d', f'CS_MODE_{MODE}')
        text = '\n'.join('%d %d %s %s' % v for v in lines[:brief])
        print(f'  зерно {seed}: расхождений {bad} из {len(blocks)}\n' + subprocess.run([str(DIS), '-X', 'utf8', '-c', script], input=text, capture_output=True, text=True, encoding='utf-8').stdout)
        return False
    i, at, skip, length, x, y = first
    print(f'  зерно {seed}: РАСХОЖДЕНИЙ {bad} из {len(blocks)}; первое — опыт {i}, код {at + skip:X}, {length} байт')
    for k in range(16):
        if x[k] != y[k]:
            print(f'    {names[k]:6} эмулятор {x[k]:08X}   модель ядра {y[k]:08X}')
    code = bytes(a[at:at + skip + length])
    script = ('from capstone import *;import sys;b=bytes.fromhex(sys.argv[1]);m=Cs(CS_ARCH_X86,CS_MODE_' f'{MODE});'
              '[print("      %04X %-22s %s %s"%(i.address,i.bytes.hex(),i.mnemonic,i.op_str)) for i in m.disasm(b,int(sys.argv[2],16))]')
    print(subprocess.run([str(DIS), '-c', script, code.hex(), f'{at & 0xFFFF:X}'], capture_output=True, text=True).stdout)
    return False


def one(seed, a):
    work = WORK / (f's{seed}' if a.count == 2000 else f's{seed}_{a.count}'); work.mkdir(parents=True, exist_ok=True)
    snap = work / 'test.snap'
    SEL.clear()
    blocks = build(seed, a.count, a.template, snap, a.pit, a.len, a.code32)
    return seed, blocks, work, snap


def run(job, a):
    seed, blocks, work, snap = job
    env = dict(os.environ, TMP=str(WORK), TEMP=str(WORK), PC_MODEL_SNAP=str(snap), PC_MODEL_DUMP=str(work / 'rtl.bin'), PC_MODEL_CD='-')
    rom = [str(ROOT / 'release' / 'PC' / x) for x in ('BIOS.ROM', 'VGABIOS.ROM')]
    empty = WORK / 'empty.img'
    for old in ('fast.bin', 'rtl.bin'):     # чтобы не сравнить с итогом прошлого запуска, если программа не дошла до конца
        (work / old).unlink(missing_ok=True)
    f = subprocess.Popen([str(FAST), str(work), '1', str(empty), f'bios={rom[0]}', f'vga={rom[1]}', 'cd=-', f'load={snap}', 'post=AA', f'dump={work / "fast.bin"}', 'faults=5'],
                         stdout=(work / 'fast.log').open('wb'), stderr=subprocess.STDOUT)
    if a.fast_only:
        f.wait(); return
    m = subprocess.Popen([str(a.stage / 'pc_model.exe'), 'boot', str(work), '400000000', str(a.lat), *rom, str(empty), '-'], cwd=a.stage / 'src', env=env,
                         stdout=(work / 'rtl.log').open('wb'), stderr=subprocess.STDOUT)
    f.wait(); m.wait()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--runs', type=int, default=1, help='сколько зёрен подряд')
    ap.add_argument('--count', type=int, default=3000, help='опытов в одном зерне')
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--lat', type=int, default=6)
    ap.add_argument('--pit', type=int, default=97, help='период прерываний таймера в его тактах (по 27,7 такта процессора)')
    ap.add_argument('--stage', type=Path, default=Path(r'E:\zx\cache\tmp\i386\model_cpu'))
    ap.add_argument('--template', type=Path, default=Path(r'E:\zx\cache\tmp\i386\fast\snap\s30.bin'), help='любой снимок эмулятора: из него берутся BIOS и заготовка пуска')
    ap.add_argument('--len', type=int, default=8, help='сколько команд в опыте самое большее')
    ap.add_argument('--list', type=int, default=0, help='напечатать столько расхождений коротко, по строке на команду')
    ap.add_argument('--code32', type=int, default=0, help='1 — программа в 32-битном сегменте кода; 2 — и стек 32-битный (нужен Python с capstone)')
    ap.add_argument('--kinds', default='', help='только эти виды команд, через запятую (см. Gen.one)')
    ap.add_argument('--fast-only', action='store_true')
    a = ap.parse_args()
    global ONLY, MODE
    MODE = 32 if a.code32 else 16
    ONLY = tuple(filter(None, a.kinds.split(',')))
    WORK.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, TMP=str(WORK), TEMP=str(WORK))
    stub, tmp = WORK / 'handlers.bin', WORK / f'h{os.getpid()}'       # свои имена: проверки могут идти рядом
    subprocess.run([str(LLVM / 'clang.exe'), '--target=i386-unknown-none-elf', '-c', str(ROOT / 'tests/cpu/handlers.S'), '-o', f'{tmp}.o'], env=env, check=True)
    subprocess.run([str(LLVM / 'ld.lld.exe'), '--image-base=0', '-Ttext=0', '--oformat', 'binary', '-e', 'start', '-o', f'{tmp}.bin', f'{tmp}.o'], env=env, check=True)
    if not stub.exists() or stub.read_bytes() != Path(f'{tmp}.bin').read_bytes():
        os.replace(f'{tmp}.bin', stub)
    if not (WORK / 'empty.img').exists():
        (WORK / 'empty.img').write_bytes(bytes(1 << 20))
    jobs = [one(s, a) for s in range(a.seed, a.seed + a.runs)]
    with ThreadPoolExecutor(a.jobs) as pool:
        list(pool.map(lambda j: run(j, a), jobs))
    good = 0
    for seed, blocks, work, snap in jobs:
        tail = (work / 'fast.log').read_text(encoding='utf-8', errors='replace')
        if 'POST AA' not in tail:
            print(f'  зерно {seed}: эмулятор не дошёл до конца:', tail[-1500:]); continue
        if a.fast_only:
            print(f'  зерно {seed}: эмулятор дошёл до конца'); good += 1; continue
        if not (work / 'rtl.bin').exists():
            print(f'  зерно {seed}: модель не дошла до конца'); continue
        good += compare((work / 'fast.bin').read_bytes(), (work / 'rtl.bin').read_bytes(), blocks, seed, a.list)
    print('ИТОГ: PASS' if good == len(jobs) else f'ИТОГ: FAIL — сошлось {good} из {len(jobs)}')
    sys.exit(0 if good == len(jobs) else 1)


if __name__ == '__main__':
    main()
