# SPDX-License-Identifier: GPL-3.0-or-later
# C64.ELF (14.11.2026): звуковая часть SID — из SID.ELF (Sound/modules/sid/main/sid_source.c, коммит 80c4872, SID 1.9),
# без процессора C64: снимок отсчёта (регистры $00..$18 и огибающие), огибающие ADSR пакетом (adsr_run), волны с
# передискретизацией, фильтры и сведение (synth_sample), сброс (synth_reset). Куски переносятся строками как есть;
# сценарий сверяет их начала и концы, чтобы правка SID.ELF не перенеслась молча не тем куском.
# Запуск: python make_sid_synth.py  →  ../main/sid_synth.inc; рядом — копии synth_params.h и mahoney_dac.h SID.ELF
# (их включает перенесённый код).
import hashlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
SRC = HERE.parents[4] / 'ESP32 S3 Zero N8R8/Sound/modules/sid/main/sid_source.c'
DST = HERE.parent / 'main/sid_synth.inc'
lines = SRC.read_bytes().decode('utf-8').splitlines()
# (первая строка, последняя строка, начало первой, начало последней) — нумерация с 1
PARTS = [
    (126, 164, '/* Снимок отсчёта', '} Synth;'),
    (207, 214, '/* The waveform/filter state', '#define synth (*synth_state)'),
    (219, 224, 'typedef struct {', '} Adsr;'),
    (325, 336, 'static const uint8_t adsr_exponent', '                                         392,'),
    (339, 393, 'static INLINE void adsr_run', '}'),
    (531, 1037, 'enum {', '}'),
    (1048, 1070, 'static void synth_reset', '}'),
]
out = ['/* sid_synth.inc — СОЗДАН tools/make_sid_synth.py из SID.ELF (Sound/modules/sid/main/sid_source.c, SID 1.9),',
       ' * не править руками. sha256 источника: ' + hashlib.sha256(SRC.read_bytes()).hexdigest() + ' */']
for a, b, head, tail in PARTS:
    part = lines[a - 1:b]
    if not part[0].startswith(head) or not part[-1].startswith(tail):
        raise SystemExit(f'make_sid_synth.py: строки {a}-{b} источника не те: {part[0][:50]!r} … {part[-1][:50]!r}')
    out.append(f'/* --- sid_source.c, строки {a}-{b} --- */')
    out += part
DST.write_bytes(('\n'.join(out) + '\n').encode('utf-8'))
for name in ('synth_params.h', 'mahoney_dac.h'):          # их включает перенесённый код — копии как есть
    (DST.parent / name).write_bytes((SRC.parent / name).read_bytes())
print('make_sid_synth.py:', DST.name, len(out), 'строк')
