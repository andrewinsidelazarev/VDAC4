#!/usr/bin/env python3
# Запуск выхода HDMI в готовой сборке (24.12.2026): в какой миг сериализаторы переписывают слово.
#   python tools/hdmi_reset.py ПАПКА_СБОРКИ
# Зачем отдельный расчёт: отчёт Gowin не знает, сколько быстрый такт едет от ФАПЧ до делителя, и ошибается здесь на
# 0,3–0,4 нс. Этот сценарий берёт настоящие задержки цепей и блоков из файла pcVdac4.sdf (он есть у каждой сборки).
#
# Ход запуска (подробно — в fpga/pc_hdmi_start.sv): по спаду такта точек четыре триггера снимают сброс, каждый со своего
# сериализатора. Сериализатор замечает это на ближайшем фронте быстрого такта и через четыре быстрых такта впервые
# переписывает слово, дальше — каждый пятый. Проверяем для наименьших, обычных и наибольших задержек:
#   1) все четыре сериализатора замечают сброс на одном и том же фронте, с запасом не меньше 0,5 нс;
#   2) слово переписывается не ближе 7 нс к фронтам такта точек.
import re
import sys
from pathlib import Path

TF = 1000.0 / 135.0                       # период быстрого такта, нс
TP = 5 * TF                             # период такта точек
HIGH = 3 * TF                           # делитель на 5 держит такт точек высоким три быстрых такта (модель CLKDIV)
EDGE, SAFE = 0.5, 7.0

text = (Path(sys.argv[1]) / 'impl/pnr/pcVdac4.sdf').read_text(encoding='latin-1').replace('\\', '')
nums = lambda s: [float(x) for x in re.findall(r'\d+\.\d+', s)][:3]
wire = {(a, b): nums(d) for a, b, d in re.findall(r'\(INTERCONNECT\s+(\S+)\s+(\S+)\s+(\([^)]*\))', text)}
to = {b: (a, d) for (a, b), d in wire.items() if re.search(r'oser\w/(RESET|PCLK|FCLK)$|div5/HCLKIN$|hstart/srst\S*/CLK$', b)}
bad = 0
# В 0.12 буфер пина 4 ведёт только CLKIN левой ФАПЧ. При возврате на
# прежний маршрут через BL максимальная задержка вырастает до 3,468 нс.
ref = [(b, d) for (a, b), d in wire.items() if a == 'clk_27m_ibuf/O']
if len(ref) != 1 or ref[0][0] != 'pll_hdmi/rpll_inst/CLKIN' or len(ref[0][1]) != 3 or max(ref[0][1]) > 2.0:
    print('Проверить маршрут опоры 27 МГц к ФАПЧ HDMI', ref)
    bad += 1
else:
    print('Задержка опоры 27 МГц до ФАПЧ HDMI (нс)', ref[0][1])
for k, name in enumerate(('наименьшие', 'обычные', 'наибольшие')):
    div = to['div5/HCLKIN'][1][k]
    marks = []
    for ser in ('oser0', 'oser1', 'oser2', 'oserc'):
        fclk, pclk = to[ser + '/FCLK'][1][k], div + to[ser + '/PCLK'][1][k]
        q, route = to[ser + '/RESET']
        ff = q.rsplit('/', 1)[0]
        cell = re.search(r'\(INSTANCE ' + re.escape(ff) + r'\s*\).*?IOPATH CLK Q (\([^)]*\))', text, re.S)
        arrive = div + to[ff + '/CLK'][1][k] + HIGH + nums(cell.group(1))[k] + route[k]   # от фронта ФАПЧ до входа RESET
        n = int((arrive - fclk) // TF) + 1                      # на каком по счёту фронте быстрого такта замечен сброс
        gap = min(arrive - fclk - (n - 1) * TF, n * TF + fclk - arrive)
        copy = (n * TF + fclk + 4 * TF - pclk) % TP             # миг «переписать слово» от фронта такта точек
        marks.append(n)
        ok = gap >= EDGE and SAFE <= copy <= TP - SAFE
        bad += not ok
        print(f'{name:11s} {ser}: дорога сброса {route[k]:.3f} нс, до ближайшего быстрого фронта {gap:.2f} нс, '
              f'слово переписывается через {copy:.2f} нс из {TP:.2f}{"" if ok else "  ПЛОХО"}')
    if len(set(marks)) > 1:
        bad += 1
        print(f'{name}: сериализаторы стартуют на разных тактах {marks}  ПЛОХО')
print('hdmi_reset:', 'НЕ ГОДИТСЯ' if bad else 'годится')
sys.exit(bool(bad))
