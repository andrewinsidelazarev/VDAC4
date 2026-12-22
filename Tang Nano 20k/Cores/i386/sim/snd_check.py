#!/usr/bin/env python3
# Разбор звука, записанного моделью ПК (22.12.2026). Запись — PC_MODEL_SND=ПУТЬ при запуске sim/run_model.py.
# Запуск: python sim/snd_check.py ПУТЬ      (рядом лежат ПУТЬ.raw, ПУТЬ.txt, ПУТЬ.dac)
# Делает ПУТЬ.wav — можно послушать — и считает:
#   команды карты и DMA (как программа играет звук); дыры в потоке Sound Blaster; куски, повторённые через круг буфера
#   (программа не успела положить новый — на слух щелчок); долю времени, когда звук упирается в ограничитель.
import array
import collections
import struct
import sys
import wave
from pathlib import Path

base = sys.argv[1]
pcm = array.array('h', Path(base + '.raw').read_bytes())
with wave.open(base + '.wav', 'wb') as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000); w.writeframes(pcm.tobytes())
loud = max((abs(x) for x in pcm), default=0)
top = sum(1 for x in pcm if abs(x) > 0.885 * 32767)
print(f'звук: {len(pcm) / 48000:.1f} с, пик {loud / 32768:.2f}, у ограничителя {100 * top / max(1, len(pcm)):.2f} % отсчётов')

dsp = collections.Counter(); dma = []; opl = 0; irq = 0; args = 0; tc = block = None; last = []
NEED = {0x10: 1, 0x40: 1, 0xE0: 1, 0xE2: 1, 0xE4: 1, 0x38: 1, 0x14: 2, 0x16: 2, 0x17: 2, 0x24: 2, 0x48: 2, 0x74: 2, 0x75: 2, 0x76: 2, 0x77: 2, 0x80: 2}
for line in Path(base + '.txt').read_text(encoding='utf-8').splitlines():
    if len(line.split()) != 4: continue             # прогон ещё идёт: последняя строка записана не вся
    ms, what, port, value = line.split(); port, value = int(port, 16), int(value, 16)
    if what == 'прерывание': irq += 1
    elif what == 'запись' and port == 0x22C:
        if args: args -= 1; last.append(value)
        else: dsp[value] += 1; args = NEED.get(value, 0); last = [value]
        if not args and last[0] == 0x40: tc = last[1]
        if not args and last[0] in (0x48, 0x14): block = last[1] | last[2] << 8
    elif what == 'запись' and port in (2, 3, 0x83, 0x0B, 0x0A): dma.append((float(ms), port, value))
    elif what == 'запись' and port in (0x389, 0x229, 0x221): opl += 1
print('команды карты:', ', '.join(f'{c:02X}h x{n}' for c, n in dsp.most_common()) or 'нет')
print('первые записи DMA:', ' '.join(f'{p:X}={v:02X}' for _, p, v in dma[:14]))
if tc is not None: print(f'частота {1e6 / (256 - tc):.0f} Гц, блок {(block or 0) + 1} байт; прерываний {irq}; записей AdLib {opl}')

raw = Path(base + '.dac').read_bytes(); dac = [struct.unpack_from('<Ii', raw, k) for k in range(0, len(raw) // 8 * 8, 8)]
steps = collections.Counter(b[0] - a[0] for a, b in zip(dac, dac[1:]))
usual = steps.most_common(1)[0][0] if steps else 0
gaps = [(a[0], b[0] - a[0]) for a, b in zip(dac, dac[1:]) if b[0] - a[0] > usual + 2]
print(f'отсчётов карты {len(dac)}, обычный шаг {usual}, дыр {len(gaps)}:', ' '.join(f'{at / 49716:.2f}с+{n / 49.716:.1f}мс' for at, n in gaps[:12]))
if block:
    v = [x for _, x in dac]; n = block + 1
    for ring in (2, 4):
        same = [k for k in range(ring * n, len(v) - n, n) if v[k:k + n] == v[k - ring * n:k - ring * n + n] and max(v[k:k + n]) - min(v[k:k + n]) > 3]
        print(f'блоков, повторивших звук {ring} блока назад: {len(same)} из {len(v) // n}')
