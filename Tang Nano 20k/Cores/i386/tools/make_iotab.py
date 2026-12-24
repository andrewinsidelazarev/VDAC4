#!/usr/bin/env python3
# Карта портов ввода-вывода ПК для ядра VDAC4 (22.12.2026).
#
# Один источник для двух сторон:
#   fpga/pc_iotab.hex   — таблица диспетчера портов при включении ПЛИС (pc_iodisp.sv);
#   esp/main/pc_iotab.h — те же режимы для слоя ESP: он пишет таблицу заново при пуске и меняет её на ходу.
#
# Каждому порту 0…3FFh — режим чтения, режим записи и, если устройство в ПЛИС, его номер.
# Формат слова (18 бит) описан в начале pc_iodisp.sv.
#
# Запуск: python tools/make_iotab.py  (из папки ядра)
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Режимы чтения
R_NONE, R_TAB, R_TAB_EV, R_WAIT, R_LOCAL, R_BUF, R_DISK = range(7)
# Режимы записи
W_NONE, W_RING, W_WAIT, W_LOCAL, W_LOCAL_RING, W_BUF, W_CMD, W_RING_ECHO = range(8)
# Местные устройства (в ПЛИС)
DEV_PIC1, DEV_PIC2, DEV_PIT, DEV_SYS, DEV_VGA, DEV_OPL, DEV_PRIV = 1, 2, 3, 4, 5, 6, 7

table = [(0xFF, R_NONE, W_NONE, 0)] * 1024      # (ответ, чтение, запись, устройство)
notes = {}


def port(first, last, rmode, wmode, dev=0, val=0xFF, note=''):
    """Задать режим портам first…last включительно."""
    for p in range(first, last + 1):
        table[p] = (val, rmode, wmode, dev)
    notes[first] = (last, note)


# ---------------------------------------------------------------- в ПЛИС: ответ нужен сразу
port(0x020, 0x021, R_LOCAL, W_LOCAL, DEV_PIC1, note='контроллер прерываний 1')
port(0x0A0, 0x0A1, R_LOCAL, W_LOCAL, DEV_PIC2, note='контроллер прерываний 2')
port(0x040, 0x041, R_LOCAL, W_LOCAL, DEV_PIT, note='таймер, каналы 0 и 1')
port(0x042, 0x043, R_LOCAL, W_LOCAL_RING, DEV_PIT, note='таймер, канал 2 и режимы: ESP знает тон динамика')
port(0x061, 0x061, R_LOCAL, W_LOCAL_RING, DEV_SYS, note='порт B: динамик, такт регенерации')
port(0x092, 0x092, R_LOCAL, W_LOCAL, DEV_SYS, note='быстрая линия A20')
port(0x3B4, 0x3B5, R_LOCAL, W_LOCAL, DEV_VGA, note='VGA: CRTC (моно)')
port(0x3BA, 0x3BA, R_LOCAL, W_LOCAL, DEV_VGA, note='VGA: статус (моно)')
port(0x3C0, 0x3CF, R_LOCAL, W_LOCAL, DEV_VGA, note='VGA: атрибуты, секвенсор, палитра, графика')
port(0x3D4, 0x3D5, R_LOCAL, W_LOCAL, DEV_VGA, note='VGA: CRTC')
port(0x3DA, 0x3DA, R_LOCAL, W_LOCAL, DEV_VGA, note='VGA: статус')

# ---------------------------------------------------------------- на ESP
port(0x000, 0x00F, R_WAIT, W_RING, note='DMA 1 (8 бит): чтение счётчиков идёт парами байтов — ждём ESP')
port(0x080, 0x08F, R_TAB, W_RING_ECHO, note='страницы DMA, порт 80h — коды POST')
port(0x0C0, 0x0DF, R_WAIT, W_RING, note='DMA 2 (16 бит)')
port(0x060, 0x060, R_WAIT, W_WAIT, note='клавиатура: данные')
port(0x064, 0x064, R_TAB, W_WAIT, val=0x1C, note='клавиатура: статус (ответ держит ESP), команды')
port(0x070, 0x070, R_NONE, W_RING, note='CMOS: номер ячейки')
port(0x071, 0x071, R_WAIT, W_RING, note='CMOS: ячейка, часы')
port(0x1F0, 0x1F0, R_BUF, W_BUF, note='IDE: данные (буфер в ПЛИС)')
port(0x1F1, 0x1F1, R_TAB, W_RING, val=0x00, note='IDE: чтение — ошибка, запись — свойства')
port(0x1F2, 0x1F5, R_TAB, W_RING_ECHO, val=0x00, note='IDE: счётчик и адрес — что записал, то и прочтёшь')
port(0x1F6, 0x1F6, R_TAB, W_WAIT, val=0xA0, note='IDE: выбор устройства — ждём, пока ESP сменит ответы')
port(0x1F7, 0x1F7, R_DISK, W_CMD, note='IDE: статус (живой) и команда')
port(0x3F6, 0x3F6, R_DISK, W_RING, note='IDE: второй статус, сброс')
port(0x3F7, 0x3F7, R_TAB, W_NONE, val=0xFF, note='IDE: адрес устройства')
# Канал IDE у машины один. Порт без устройства читается как FFh, а в регистре статуса это «занято»:
# драйвер компакт-дисков UDVD2 перебирает четыре стандартных канала (1F0h, 170h, 1E8h, 168h) и на каждом
# пустом ждал до истечения своего срока — секунды при каждой загрузке DOS (нашла модель, 22.12.2026).
# Поэтому пустые каналы читаются нулём: «не занято, никого нет».
port(0x170, 0x177, R_TAB, W_NONE, val=0x00, note='второй канал IDE: пусто, читается нулём')
port(0x376, 0x376, R_TAB, W_NONE, val=0x00, note='второй канал IDE: второй статус')
port(0x1E8, 0x1EF, R_TAB, W_NONE, val=0x00, note='третий канал IDE: пусто, читается нулём')
port(0x3EE, 0x3EE, R_TAB, W_NONE, val=0x00, note='третий канал IDE: второй статус')
port(0x168, 0x16F, R_TAB, W_NONE, val=0x00, note='четвёртый канал IDE: пусто, читается нулём')
port(0x36E, 0x36E, R_TAB, W_NONE, val=0x00, note='четвёртый канал IDE: второй статус')
port(0x388, 0x388, R_LOCAL, W_LOCAL_RING, DEV_OPL, note='AdLib: статус и адрес (таймеры — в ПЛИС)')
port(0x389, 0x389, R_NONE, W_LOCAL_RING, DEV_OPL, note='AdLib: данные')
port(0x38A, 0x38B, R_NONE, W_RING, note='OPL3: второй набор регистров')
port(0x220, 0x220, R_LOCAL, W_LOCAL_RING, DEV_OPL, note='Sound Blaster: OPL, как 388h')
port(0x221, 0x221, R_NONE, W_LOCAL_RING, DEV_OPL)
port(0x222, 0x223, R_NONE, W_RING, note='Sound Blaster: OPL3, второй набор')
port(0x224, 0x224, R_NONE, W_RING, note='Sound Blaster: номер регистра микшера')
port(0x225, 0x225, R_WAIT, W_RING, note='Sound Blaster: регистр микшера')
port(0x226, 0x226, R_NONE, W_WAIT, note='Sound Blaster: сброс — ответ AAh должен быть готов сразу')
port(0x228, 0x228, R_LOCAL, W_LOCAL_RING, DEV_OPL, note='Sound Blaster: OPL2, как 388h')
port(0x229, 0x229, R_NONE, W_LOCAL_RING, DEV_OPL)
port(0x22A, 0x22A, R_WAIT, W_NONE, note='Sound Blaster: данные от DSP')
port(0x22C, 0x22C, R_TAB, W_RING, val=0x7F, note='Sound Blaster: команды; ответ — «готов принять»')
port(0x22E, 0x22E, R_TAB_EV, W_NONE, val=0x7F, note='Sound Blaster: есть ли данные; чтение снимает прерывание')
port(0x22F, 0x22F, R_TAB_EV, W_NONE, val=0xFF, note='Sound Blaster 16: снять прерывание 16 бит')
# Порты сетевой карты 300h…31Fh здесь пустые: их режимы пишет сама карта, когда она подключена (esp/main/pc_net.c),
# — у неё под одними номерами три страницы регистров, и режимы меняются на ходу.
port(0x330, 0x330, R_WAIT, W_RING, note='MPU-401: данные')
port(0x331, 0x331, R_TAB, W_RING, val=0xBF, note='MPU-401: статус и команды')
port(0x378, 0x378, R_TAB, W_RING_ECHO, val=0xFF, note='LPT1: данные (Covox)')
port(0x379, 0x379, R_TAB, W_NONE, val=0xDF, note='LPT1: статус')
port(0x37A, 0x37A, R_TAB, W_RING, val=0xE0, note='LPT1: управление')


def word(entry):
    val, rmode, wmode, dev = entry
    return val | rmode << 8 | wmode << 11 | dev << 14


def main():
    hex_path = ROOT / 'fpga' / 'pc_iotab.hex'
    hex_path.write_text(''.join(f'{word(e):05x}\n' for e in table), encoding='ascii', newline='\n')

    lines = ['// Карта портов ввода-вывода ПК: создано tools/make_iotab.py, руками не править.',
             '// Слово таблицы диспетчера портов (pc_iodisp.sv): [7:0] ответ, [10:8] режим чтения,',
             '// [13:11] режим записи, [16:14] номер местного устройства.',
             '#ifndef PC_IOTAB_H', '#define PC_IOTAB_H', '#include <stdint.h>', '']
    for name in ('R_NONE', 'R_TAB', 'R_TAB_EV', 'R_WAIT', 'R_LOCAL', 'R_BUF', 'R_DISK',
                 'W_NONE', 'W_RING', 'W_WAIT', 'W_LOCAL', 'W_LOCAL_RING', 'W_BUF', 'W_CMD', 'W_RING_ECHO',
                 'DEV_PIC1', 'DEV_PIC2', 'DEV_PIT', 'DEV_SYS', 'DEV_VGA', 'DEV_OPL', 'DEV_PRIV'):
        lines.append(f'#define PC_IO_{name} {globals()[name]}')
    lines += ['', '#define PC_IO_WORD(val, rmode, wmode, dev) \\',
              '    ((uint32_t)(val) | (uint32_t)(rmode) << 8 | (uint32_t)(wmode) << 11 | (uint32_t)(dev) << 14)',
              '', '// Таблица при пуске: то же, что зашито в ПЛИС (fpga/pc_iotab.hex).',
              'static const uint32_t pc_iotab_default[1024] = {']
    for base in range(0, 1024, 8):
        row = ', '.join(f'0x{word(table[p]):05x}' for p in range(base, base + 8))
        note = notes.get(base)
        lines.append(f'    {row},' + (f'  // {base:03X}h: {note[1]}' if note and note[1] else f'  // {base:03X}h'))
    lines += ['};', '', '#endif', '']
    h_path = ROOT / 'esp' / 'main' / 'pc_iotab.h'
    h_path.write_text('\n'.join(lines), encoding='utf-8', newline='\n')
    used = sum(1 for e in table if e[1] != R_NONE or e[2] != W_NONE)
    print(f'make_iotab.py: {hex_path.relative_to(ROOT)}, {h_path.relative_to(ROOT)}; портов с устройством: {used}')


if __name__ == '__main__':
    main()
