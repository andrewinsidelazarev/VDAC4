#!/usr/bin/env python3
# Запасы времени на выводах SDRAM по файлу задержек разводки Gowin (22.12.2026).
#
# ЗАЧЕМ. Анализ времени Gowin считает пути между триггерами внутри ПЛИС. Что происходит на выводах памяти —
# успевает ли команда к фронту такта микросхемы, попадает ли приём данных в окно — он без особых описаний
# не проверяет. Здесь это считается напрямую по задержкам ячеек и цепей (pcVdac4.sdf, опция -gen_sdf).
#
# ОТСЧЁТ — фронт clk66 на выходе ФАПЧ. Такт микросхемы — clk66, перевёрнутый в ODDR: её фронт — через
# полпериода плюс путь до вывода. Времена микросхемы (W9864G2, −6): установка 1,5 нс, удержание 1 нс,
# данные при CL = 2 верны через 6 нс после фронта и держатся 2 нс после следующего.
#
# Запуск: python tools/sdram_pins.py ПАПКА_СБОРКИ [ещё…]
import re
import sys
from pathlib import Path

sys.stdout.reconfigure(encoding='utf-8')
T = 1000.0 / 61.875
TS, TH, TAC, TOH = 1.5, 1.0, 6.0, 2.0
TRIP = r'\(([\d.\-]+):([\d.\-]+):([\d.\-]+)\)'


def load(path):
    text = path.read_text(errors='replace').replace('\\/', '/')
    nets = {}
    for a, b, *v in re.findall(r'\(INTERCONNECT (\S+) (\S+) ' + TRIP + r'\)', text):
        nets[b] = (a, tuple(map(float, v)))
    cells = {}
    for inst, body in re.findall(r'\(INSTANCE (\S+)\)\s*\(DELAY\s*\(ABSOLUTE(.*?)\n\s*\)\s*\n\s*\)', text, re.S):
        cells[inst] = re.findall(r'\(IOPATH (\(\S+ \S+\)|\S+) (\S+) ' + TRIP, body)
    return nets, cells


def report(build):
    nets, cells = load(Path(build) / 'impl' / 'pnr' / 'pcVdac4.sdf')

    def cell(inst, out, c):
        """Задержка ячейки до выхода out (наибольшая из путей)."""
        d = [float(v[c]) for pin_in, pin_out, *v in cells.get(inst, []) if pin_out == out]
        return max(d) if d else 0.0

    def clock_at(pin, c):
        """Когда фронт clk66 приходит на вход такта pin; с ним — перевёрнут ли такт по дороге."""
        src, v = nets[pin]
        t, inverted = v[c], False
        while 'rpll_inst' not in src:                   # по дороге ячейка (инвертор такта): идём назад
            inst, out = src.rsplit('/', 1)
            t += cell(inst, out, c)
            inverted = not inverted
            ins = [k for k in nets if k.startswith(inst + '/')]
            src, v = nets[ins[0]]
            t += v[c]
        return t, inverted

    print(f'===== {build}')
    for c, label in ((0, 'быстро'), (2, 'медленно')):
        ck, _ = clock_at('core/ram/clk_ddr/CLK', c)
        s = T / 2 + ck + cell('core/ram/clk_ddr', 'Q0', c) + nets['O_sdram_clk_obuf/I'][1][c] + cell('O_sdram_clk_obuf', 'O', c)
        print(f' {label}: фронт такта микросхемы на выводе — {s:.2f} нс от фронта clk66 (полпериода {T / 2:.2f})')
        groups = {'адрес': [f'O_sdram_addr_{i}_obuf' for i in range(11)], 'банк': [f'O_sdram_ba_{i}_obuf' for i in range(2)],
                  'маска': [f'O_sdram_dqm_{i}_obuf' for i in range(4)],
                  'команда': ['O_sdram_cs_n_obuf', 'O_sdram_ras_n_obuf', 'O_sdram_cas_n_obuf', 'O_sdram_wen_n_obuf'],
                  'данные записи': [f'IO_sdram_dq_{i}_iobuf' for i in range(32)]}
        for kind, pads in groups.items():
            arrive, routes = [], []
            for pad in pads:
                if pad + '/I' not in nets:
                    continue
                src, v = nets[pad + '/I']
                ff = src.rsplit('/', 1)[0]
                t_ck, _ = clock_at(ff + '/CLK', c)
                arrive.append(t_ck + cell(ff, 'Q', c) + v[c] + cell(pad, 'O' if 'iobuf' not in pad else 'IO', c))
                routes.append(v[c])
            if arrive:
                print(f'   {kind:14} на выводе {min(arrive):5.2f}…{max(arrive):5.2f} нс (цепь до вывода до {max(routes):.2f}); '
                      f'запас установки {s - max(arrive) - TS:+.2f}, удержания {T + min(arrive) - s - TH:+.2f}')
        # включение выходов данных: к фронту микросхемы данные должны стоять уже tS
        oe = []
        for i in range(32):
            pin = f'IO_sdram_dq_{i}_iobuf/OEN'
            if pin in nets:
                src, v = nets[pin]
                inst = src.rsplit('/', 1)[0]
                t = v[c]
                if inst + '/CLK' not in nets:           # между триггером и выводом ячейка
                    ins = [k for k in nets if k.startswith(inst + '/')]
                    t += cell(inst, src.rsplit('/', 1)[1], c) + nets[ins[0]][1][c]
                    inst = nets[ins[0]][0].rsplit('/', 1)[0]
                t_ck, _ = clock_at(inst + '/CLK', c)
                oe.append(t_ck + cell(inst, 'Q', c) + t)
        if oe:
            print(f'   включение выходов данных: сигнал у вывода через {min(oe):.2f}…{max(oe):.2f} нс')
        # чтение: READ принят микросхемой на её фронте s; слово верно от s + T + tAC до s + 2T + tOH (на выводе)
        rows = []
        for i in range(32):
            pad = f'IO_sdram_dq_{i}_iobuf'
            dst = [(k, v) for k, (src, v) in nets.items() if src == pad + '/O']
            if not dst:
                continue
            k, v = dst[0]
            ff = k.rsplit('/', 1)[0]
            t_ck, inv = clock_at(ff + '/CLK', c)
            if 'iddr' in ff:                            # регистр IDDR в ячейке вывода: берём его слово по спаду (Q1)
                inv = True
            rows.append((cell(pad, 'O', c) + v[c], t_ck, inv, ff))
        if rows:
            # приём: спад clk66 через 2,5 такта после фронта, выдавшего READ (если такт приёма перевёрнут), иначе фронт через 3
            cap = [(2.5 if r[2] else 3.0) * T + r[1] for r in rows]
            setup = min(cp - (s + T + TAC + r[0]) for cp, r in zip(cap, rows))
            hold = min(s + 2 * T + TOH + r[0] - cp for cp, r in zip(cap, rows))
            where = 'в ячейке вывода (IDDR)' if 'iddr' in rows[0][3] else 'в логике'
            print(f'   чтение, приём {where}: путь от вывода до триггера {min(r[0] for r in rows):.2f}…{max(r[0] for r in rows):.2f} нс, '
                  f'такт приёма {"по спаду" if rows[0][2] else "по фронту"}, приходит через {min(r[1] for r in rows):.2f}…{max(r[1] for r in rows):.2f}; '
                  f'запас до приёма {setup:+.2f}, после приёма {hold:+.2f}')


for build in sys.argv[1:]:
    report(build)
