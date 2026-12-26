#!/usr/bin/env python3
# Исходники ядра ПК для VDAC4 из исходников автора Nano386 (22.12.2026).
#
# ЧТО НА ВХОДЕ. Папка «подготовленных» исходников автора — то, что его сценарий Build.ps1 собирает перед
# синтезом из z386 (версия b8cd03f) и своих правок: уменьшенный процессор, VGA, таймер, контроллеры
# прерываний и верхний уровень nano386_top.sv. Как получить эту папку — README, раздел «Сборка».
#
# ЧТО НА ВЫХОДЕ (fpga/gen, руками не править):
#   процессор и блоки автора — копии; файлы с нашими правками (в начале каждого об этом сказано):
#     nano_video.sv     — строки режима как есть, по запросу блока растяжки (раздел 1г);
#     nano_pic.sv       — снятие запроса прерывания (раздел 1а);
#     nano_vga_regs.sv  — служебный порт 54Ch по байтам (1б);
#     z386.sv, l1_icache.sv — кэш процессора: линия A20, код ПЗУ, сверка адреса записи (1в);
#     prefetch.sv, paging_unit.sv — выборка цели перехода и отмена устаревшего запроса.
#   pc_core.sv — машина ПК для VDAC4: верхний уровень автора, из которого убрано всё, что у нас делает ESP
#   (карта SD, обмен с BL616, клавиатура, часы, приём звука, загрузочное ПЗУ, выход DVI), а вместо этого
#   подключены диспетчер портов (pc_iodisp.sv) и контроллер памяти на удвоенной частоте (pc_sdram.sv).
#
# Каждая правка ищет своё место по точному тексту и останавливает сценарий, если не нашла: так смена
# исходников автора не пройдёт незамеченной.
#
# Запуск: python tools/prepare.py [--staged ПАПКА] [--blind-snoop] [--speedups divp]
import argparse
import re
import shutil
from pathlib import Path
from pc_speed import optimize

ROOT = Path(__file__).resolve().parent.parent
args = argparse.ArgumentParser(description='Исходники ядра ПК для VDAC4 из исходников автора Nano386')
args.add_argument('--blind-snoop', action='store_true',
                  help='кэш кода — как у автора: запись снимает строку, не сверяя адрес (для сравнения скорости)')
args.add_argument('--staged', type=Path, default=Path(r'E:\zx\cache\tmp\i386\author_staged'),
                  help='подготовленные исходники автора (папка build\\b… его сборки)')
args.add_argument('--speedups', default='divp',
                  help='набор ускорений для сравнения с 0.13.3 (none, d — запись ОЗУ, i — кэш кода, v — VGA, p — переходы)')
args = args.parse_args()
if args.speedups == 'none':
    args.speedups = ''
elif not set(args.speedups) <= set('divp'):
    raise SystemExit('Ожидается none или сочетание букв d, i, v, p')
SRC = args.staged
GEN = ROOT / 'fpga' / 'gen'
GEN.mkdir(parents=True, exist_ok=True)

# ---------------------------------------------------------------- 1. копии без изменений
COPY = ['z386_pkg.sv', 'alu.sv', 'alu_alt.sv', 'biu.sv', 'decoder.sv', 'dsp_mul.sv', 'l1_cache.sv',
        'paging_tlb.sv', 'paging_unit.sv', 'paging_walker.sv', 'prefetch.sv',
        'pla_control.svh', 'pla_entry.svh', 'pla_entry_rom.hex', 'pla_layout_rom.hex',
        'ucode.hex',
        'nano_pit0.sv', 'nano_audio.sv',
        'font8x16.hex', 'palette.hex']
for name in COPY:
    if not (SRC / name).is_file():
        raise SystemExit(f'prepare.py: нет {SRC / name}')
    shutil.copyfile(SRC / name, GEN / name)
for name in sorted(p.name for p in SRC.glob('*.hex')):       # прочие таблицы, если блокам автора они нужны
    if name not in COPY and name not in ('boot_av.hex', 'mouse_x.hex', 'mouse_y.hex', 'tmds6.hex'):
        shutil.copyfile(SRC / name, GEN / name)

# ---------------------------------------------------------------- 1. микрокод: отказ посреди REP MOVS
# Микрокод 386 копирует строку, держа адреса и счётчик в своих рабочих регистрах (TMPB — откуда, TMPC — куда,
# COUNTR — сколько осталось), а в ESI, EDI и ECX пишет их только в конце. Если посреди копирования случался отказ
# (страницы нет в памяти, адрес за границей сегмента), регистры оставались какими были до команды, и после
# обработчика всё копирование шло сначала. Для перекрывающихся областей это порча данных: начало источника уже
# переписано. Настоящий 386 продолжает с места отказа. Здесь пять коротких подпрограмм в пустых словах микрокода:
# они дописывают регистры и переходят к обычному приёму отказа. Куда вести, решает z386.sv (movs_loop).
# Слово: источник для АЛУ, приёмник, источник, действие АЛУ, управление, шина. FF — «ничего».
def uword(alu_src=0x3F, dest=0x7F, src=0x3F, aluop=0x7F):
    return alu_src << 31 | dest << 24 | src << 18 | aluop << 11 | 0x7FF


U_ESI, U_EDI, U_ECX, U_TMPB, U_TMPC, U_COUNTR, U_SIGMA = 0x36, 0x37, 0x31, 0x0B, 0x0C, 0x14, 0x1E
U_IND = 0x2E                                                  # адрес, по которому шло обращение
U_DELTA, U_ONE, U_ADD, U_SUB, U_ZERO, U_LJUMP = 0x3B, 0x30, 0x0C, 0x0E, 0x15, 0x71      # шаг строки; 1; SIGMA = …


def ujump(to):
    return uword(to & 63, 0x7F, to >> 6, U_LJUMP)             # после перехода выполняется ещё одно слово


def movs_edge(to):                                            # чтение за границей сегмента: счётчик уже шагнул
    return [uword(U_ONE, src=U_COUNTR, aluop=U_ADD), uword(dest=U_ECX, src=U_SIGMA), uword(dest=U_ESI, src=U_IND),
            ujump(to), uword(dest=U_EDI, src=U_TMPC, aluop=U_ZERO)]


def movs_back(to, di):                                          # источник и счётчик уже шагнули — вернуть на шаг
    return [uword(U_DELTA, src=U_TMPB, aluop=U_SUB), uword(dest=U_ESI, src=U_SIGMA),
            uword(U_ONE, src=U_COUNTR, aluop=U_ADD), uword(dest=U_ECX, src=U_SIGMA),
            ujump(to), uword(dest=U_EDI, src=di, aluop=U_ZERO)]


def movs_back_all(to):                                        # шагнул и приёмник
    return [uword(U_DELTA, src=U_TMPB, aluop=U_SUB), uword(dest=U_ESI, src=U_SIGMA),
            uword(U_DELTA, src=U_TMPC, aluop=U_SUB), uword(dest=U_EDI, src=U_SIGMA),
            uword(U_ONE, src=U_COUNTR, aluop=U_ADD), ujump(to), uword(dest=U_ECX, src=U_SIGMA, aluop=U_ZERO)]


ucode = [int(x, 16) for x in (SRC / 'ucode.hex').read_text().split()]
# Первое слово подпрограмм отказа страницы — пустое: в этом такте процессор ещё обнуляет SIGMA (any_fault_r в
# z386.sv), и адрес источника пропадал — ESI становился нулём, а копирование после подгрузки страницы шло с начала
# источника. Так Windows 95 портила сегменты KRNL386 и выходила в DOS (sim/rom/page.S, 23.12.2026). При отказе по
# границе сегмента переход на такт позже, там пустое слово не нужно.
U_NOP = 0x1FFFFFFFFF
# Отказ страницы при выборке кода (см. ниже «нет страницы с кодом»): команды ещё нет, поэтому копии ESP и EIP, которые
# обычно снимает её начало, снимаем здесь.
U_TMPeSP, U_TMPeIP, U_ESP_SRC, U_EIP_SRC = 0x17, 0x16, 0x04, 0x08
code_fault = [uword(dest=U_TMPeSP, src=U_ESP_SRC), ujump(0x8E9), uword(dest=U_TMPeIP, src=U_EIP_SRC, aluop=U_ZERO)]
for at, words in ((0x9F0, code_fault), (0x9C8, movs_edge(0x85B)), (0x9D0, movs_edge(0x863)), (0x9D8, movs_back(0x85B, U_IND)),
                  (0x9E0, [U_NOP] + movs_back(0x8E9, U_TMPC)), (0x9E8, [U_NOP] + movs_back_all(0x8E9))):
    if any(w != U_NOP for w in ucode[at:at + len(words)]):
        raise SystemExit(f'prepare.py: слова микрокода {at:X}h заняты')
    ucode[at:at + len(words)] = words
# Порт под запретом. Подпрограмма 2C1h сверяется с картой портов в TSS; ответ проверки приходит через два такта, а
# команда порта к этому времени уже выполнялась: отказ возникал, но байт всё равно уходил в порт (чтение — забирало
# байт у клавиатуры). Окно DOS в Windows так сбивало бы контроллер прерываний. Конец подпрограммы (три слова: проверка,
# возврат, слово после возврата) перенесён в пустое место, и между проверкой и возвратом вставлено пустое слово.
port_end = ucode[0x2D3:0x2D6]
if any(w != U_NOP for w in ucode[0x9F4:0x9F8]):
    raise SystemExit('prepare.py: слова микрокода 9F4h заняты')
ucode[0x9F4:0x9F8] = [port_end[0], U_NOP, port_end[1], port_end[2]]
ucode[0x2D3:0x2D6] = [ujump(0x9F4), U_NOP, U_NOP]
# В реальном режиме карты портов нет: слово 2C3h прыгало прямо на «возврат» (2D4h). Возврат переехал — ведём туда же.
if ucode[0x2C3] != 0x087FFED7FF:
    raise SystemExit('prepare.py: слово микрокода 2C3h не то')
ucode[0x2C3] = ujump(0x9F6)
# Команды сопроцессора (коды D8h–DFh). Сопроцессора в ядре нет, но программы проверяют это сами: fninit, fnstcw — и смотрят,
# что записалось. У 386 такие команды обращаются к порту 800000F8h (код команды) и 800000FCh (данные). У автора вместо
# адреса 800000F8h стоял случайный результат прошлой команды (код 1Eh он занял под SIGMA), а сегмент «порты» не выбирался
# вовсе — и команда писала два байта в ПАМЯТЬ программы по случайному адресу. Чаще это незаметно, но установщик Windows 95
# падал: «SUWIN caused a General Protection Fault in module SYSDETMG.DLL at 0003:116E» (плата, 23.12.2026).
# Здесь адрес берётся 800000FCh (код 1Fh): порты F8h–FFh в ядре пустые, запись в них ничего не делает, чтение даёт FFh,
# как у ПК с пустым гнездом сопроцессора. Сегмент исправлен ниже (BUSOP_IND_ALU2).
fpu_port = [a for a in range(0x3C0, 0x580) if ucode[a] >> 31 & 63 == 0x1E and (ucode[a] & 63 == 0x24 or a == 0x4FE)]
if fpu_port != [0x3CF, 0x3E2, 0x403, 0x477, 0x4CC, 0x4FE, 0x51D, 0x565]:
    raise SystemExit('prepare.py: слова микрокода сопроцессора не те')
for a in fpu_port:
    ucode[a] |= 1 << 31
# FNSTCW и FNSTSW: ответ сопроцессора ядро из порта не читает вовсе (чтение слова у автора на порты не выходит), и в память или
# AX попадало число, оставшееся от прошлой команды. Программа могла принять его за настоящий ответ. Пишем то, что дал бы
# пустой порт, — все единицы: источник 3Fh («нет источника») читается как FFFFFFFFh.
if (ucode[0x3E7], ucode[0x3E9]) != (0x1FC0B7FF7F, 0x1FFFFFF859):
    raise SystemExit('prepare.py: слова микрокода FNSTCW не те')
ucode[0x3E7] = ucode[0x3E7] | 0x3F << 18                      # FNSTSW AX: AX = единицы
ucode[0x3E9] = ucode[0x3E9] & ~(0x7F << 24 | 0x3F) | 0x2D << 24 | 0x11          # в память: слово из единиц (OPR_W, запись слова)
(GEN / 'ucode.hex').write_text(''.join(f'{w:010x}\n' for w in ucode), encoding='ascii', newline='\n')

# ---------------------------------------------------------------- 1. шрифт текста: настоящий шрифт VGA, кодовая страница 866
# У автора шрифт свой: вертикали в одну точку, строчных латинских букв и стрелок нет. Тонкие вертикали мутнели:
# захват и телевизор передают цвет не каждой точки, а чётных, сгладив по соседям (1-2-1), и от зелёной линии в
# одну нечётную точку на сером фоне оставалась четверть цвета. У шрифта VGA вертикаль — две точки: остаётся
# три четверти (проверено по снимку экрана пользователя, 22.12.2026). fpga/font_cp866.hex — шрифт 8x16 страницы
# 866 из пакета FreeDOS CPIDOS (EGA3.CPX, лицензия GPL): кириллица, латиница, значки и рамки. Логика не меняется.
shutil.copyfile(ROOT / 'fpga' / 'font_cp866.hex', GEN / 'font8x16.hex')

# ---------------------------------------------------------------- 1а. контроллер прерываний: снятие запроса
# У автора запрос прерывания — импульс: раз пришёл, висит до обслуживания. У настоящего ПК линия клавиатуры
# падает, когда программа прочла байт, и запрос пропадает. Без этого программа, читающая клавиатуру опросом,
# позже получает ложное прерывание (нашла модель sim/). Добавлен вход irq_drop: импульс снимает запрос,
# если его ещё не начали обслуживать.
pic = (SRC / 'nano_pic.sv').read_text(encoding='utf-8').replace('\r\n', '\n')
for old, new in (
        ('module nano_pic #(parameter N=2)(input clk,reset_n,input [N-1:0] irq_event,',
         'module nano_pic #(parameter N=2)(input clk,reset_n,input [N-1:0] irq_event,irq_drop,'),
        ("   if(init_step==0)irr<=(irr & ~(service?selected:{N{1'b0}})) | irq_event;",
         "   if(init_step==0)irr<=(irr & ~(service?selected:{N{1'b0}}) & ~irq_drop) | irq_event;")):
    if pic.count(old) != 1:
        raise SystemExit(f'prepare.py: в nano_pic.sv место «{old[:60]}» найдено {pic.count(old)} раз')
    pic = pic.replace(old, new)
(GEN / 'nano_pic.sv').write_text('// Копия nano_pic.sv автора Nano386 с входом irq_drop (tools/prepare.py).\n' + pic, encoding='utf-8', newline='\n')

# ---------------------------------------------------------------- 1б. регистры VGA: служебный порт 54Ch по байтам
# Расширение VGA BIOS автора (bios/vbe_rom.S) командой outw пишет в порт 54Ch адрес прежнего обработчика
# INT 10h — два байта сразу. У автора шина процессора приносила их одним обращением, и регистр ждал оба
# байта вместе. Наш диспетчер портов (pc_iodisp.sv) отдаёт местным устройствам по одному байту за такт,
# поэтому регистр не запоминался: первый же INT 10h после VGA BIOS уходил по адресу C000:0000 и машина
# зависала (нашла модель с настоящим BIOS, 22.12.2026). Теперь каждый байт запоминается отдельно.
vga = (SRC / 'nano_vga_regs.sv').read_text(encoding='utf-8').replace('\r\n', '\n')
for old, new in (
        ("if(port_base==16'h054c && be[0] && be[1])legacy_handler<=dout[15:0];",
         "if(port_base==16'h054c && be[0])legacy_handler[7:0]<=dout[7:0];\n"
         "       if(port_base==16'h054c && be[1])legacy_handler[15:8]<=dout[15:8];"), ):
    if vga.count(old) != 1:
        raise SystemExit(f'prepare.py: в nano_vga_regs.sv место «{old[:60]}» найдено {vga.count(old)} раз')
    vga = vga.replace(old, new)
(GEN / 'nano_vga_regs.sv').write_text('// Копия nano_vga_regs.sv автора Nano386: порт 54Ch пишется по байтам (tools/prepare.py).\n' + vga,
                                      encoding='utf-8', newline='\n')

# ---------------------------------------------------------------- 1в. кэш процессора: линия A20 и код ПЗУ
# Автор порта пишет, что медленнее всего идут команды с памятью. Секундомер модели (sim/rom/speed.S,
# 22.12.2026) показал две причины в его коде, и обе правятся здесь.
#
# ЛИНИЯ A20. При выключенной линии бит 20 адреса гасится: адрес 10xxxxh — та же память, что 00xxxxh.
# У автора бит гасила машина, уже после процессора, а кэши внутри процессора сравнивали адреса до этого —
# для них 10xxxxh и 00xxxxh были разными строками. Чтобы кэш не отдал устаревшее, автор выключал его целиком,
# пока линия выключена (cache_ram_enable = a20): DOS без HIMEM и вся загрузка шли втрое медленнее.
# Теперь бит 20 гасится внутри процессора, перед обоими кэшами (вход a20_gate). Кэш всегда видит настоящий
# адрес памяти, и выключать его незачем. Машина бит больше не трогает (раздел 2).
#
# КОД ПЗУ. Кэш кода не брал область A0000h…FFFFFh вовсе, и код BIOS с VGA BIOS (вывод текста, обмен
# с диском) всегда шёл с выборкой каждой строки из SDRAM. Сегменты C000h и F000h у нас — ПЗУ в памяти:
# запись туда машина не пропускает, значит строка кэша устареть не может. Кэш кода теперь их берёт.
# Запись по таким адресам строку кэша не снимает (правило snoop не тронуто): память-то не изменилась.
def patch_copy(name, note, pairs):
    """Копия файла автора с точными заменами; каждое место должно найтись ровно один раз."""
    body = (SRC / name).read_text(encoding='utf-8').replace('\r\n', '\n')
    for old, new in pairs:
        if body.count(old) != 1:
            raise SystemExit(f'prepare.py: в {name} место «{old[:60]}» найдено {body.count(old)} раз')
        body = body.replace(old, new)
    (GEN / name).write_text(f'// Копия {name} автора Nano386: {note} (tools/prepare.py).\n' + body,
                            encoding='utf-8', newline='\n')


# ---- регистр CS при входе в защищённый режим без смены сегмента кода (ошибка исходного z386) ----
# Уровень привилегий z386 берёт из двух младших битов регистра CS и при записи бита PE в CR0 обнуляет их.
# У настоящего 386 регистр CS при этом не меняется. Программы, которые входят в защищённый режим на миг,
# только чтобы загрузить сегменты данных с большим пределом («нереальный» режим), сегмент кода не трогают:
# так делает HimemX при каждом копировании в верхнюю память. Если его сегмент не кратен четырём
# (на нашем диске — 029Eh), CS становился 029Ch. Пока CS не сохраняют, это незаметно; но первое же
# прерывание таймера клало в стек 029Ch, возврат из прерывания грузил его обратно — и дальше HimemX читал
# свои данные на 20h байт раньше положенного, брал таблицу описателей из чужой памяти и получал отказ защиты.
# На плате это было зависание в SETUP.BAT (22.12.2026); модель воспроизвела его на 6,5 секунде машины.
# Правка: младшие биты CS запоминаются при входе в защищённый режим и возвращаются при выходе из него,
# если сегмент кода за это время не загружали. Обычный вход с дальним переходом идёт как раньше.
# Проверка — шаг 16 тестового ПЗУ (sim/rom/test.S).
#
# ---- ошибки исходного z386, найденные случайной проверкой процессора (tests/cpu/cpu_random.py, 23.12.2026) ----
# Одни и те же программы шли в модели ядра и в эмуляторе 386 (sim/pc_fast.cpp); расходились такие команды:
#   BSF. У числа с единицей в нулевом бите ответ — 0, а получалось FFFFh. Микрокод сам пишет в приёмник ноль, но в том же
#     такте схема копировала туда же рабочий регистр TMPC, и копия побеждала. Теперь копия — только если микрокод
#     приёмник не пишет.
#   MOVZX и MOVSX. Из памяти читалось столько байтов, сколько в приёмнике (2 или 4), а не сколько в источнике (1 или 2).
#     Лишние байты отбрасывались, но в конце сегмента (и страницы) выходил ложный отказ защиты.
#   MOVZX/MOVSX из слова в 16-битный регистр. Схема обхода (результат сразу идёт в адрес следующей команды) считала
#     приёмник 32-битным и обнуляла старшую половину: «movzx bx,[…]; mov eax,[ebx+…]» брало чужой адрес.
#   SHLD, SHRD, BT и AAD после обычного сдвига на число не меньше ширины операнда («shr ax,16»). Признак «сдвинуто всё,
#     ответ — ноль» остался с прошлой команды: в этих ветвях его не гасили, и результат следующего SHRD или BT
#     выходил нулём.
#   REPE/REPNE CMPS и SCAS. При отказе процессор обязан вернуть флаги, какими они были до команды, и схема хранит их копию
#     с начала команды. Прерывание посреди повторов шло тем же путём и тоже возвращало старые флаги — результат последнего
#     сравнения терялся, и цикл после возврата кончался с чужими флагами. У этих команд флаги меняются последним
#     действием, когда отказать уже нечему, поэтому копия им не нужна вовсе.
#   Копия флагов у остальных команд снималась в такте, когда прошлая команда ещё доделывала последний шаг. LAR, LSL и
#     другие ставят ZF именно в нём; если затем отказывала следующая команда, их ответ пропадал. Копия — на такт позже.
#   MOV SS и POP SS. Стек задают два регистра, и меняют их две команды подряд: «mov ss,cx; mov sp,ax». Прерывание между
#     ними легло бы в новый сегмент по старому смещению — в чужие данные. Поэтому 386 после MOV SS и POP SS ещё одну
#     команду прерываний не принимает (как и после STI). z386 придерживал их только после STI. Так ломалась установка
#     Windows 95: «General Protection Fault in module KRNL386.EXE», каждый раз по другому адресу.
#   Команда сразу после такой придержки. Когда прерывание уже ждёт, схема пропускает такт выдачи следующей команды:
#     вместо неё пойдёт приём прерывания. Если же прерывание придержано, приёма не будет, а команда, выданная тактом
#     позже, брала вместо своего регистра мусор («mov ss,ax; inc di» давало DI = FFD0h). Теперь такт пропускается, только
#     когда прерывание вправду принимают. После STI этого не видно: там запрос замечают уже после выдачи команды.
#
# ---- отказ страницы посреди команды (sim/rom/page.S, 23.12.2026) ----
# Windows 95 держит в памяти не все страницы: программа обращается к отсутствующей, процессор даёт отказ 14, Windows
# подставляет страницу и команда выполняется ещё раз. Проверка сравнивает такой повтор с обычным исполнением.
#   Нет страницы с кодом. z386 читает код заранее, поэтому об отказе выборки молчал (читал-то наперёд, может, и не
#     понадобится) — и ждал вечно, даже когда программа доходила до этого места. Теперь, если всё готовое исполнено, а
#     байтов команды нет, выборка один раз повторяется (страница могла появиться, пока шли прежние команды), и второй
#     отказ — настоящий: вход 9F0h микрокода, дальше обычный путь отказа 14. Адрес (CR2) — первый байт, которого нет.
#   CALL, когда нет страницы стека. Переход z386 начинает в первом же такте команды, не дожидаясь записи в стек, и
#     помечает, что второй раз переходить не надо. Отказ записи пометку не снимал, и переход на обработчик отказа
#     пропускался: процессор исполнял код программы с правами ядра.
#   Флаг RF. Он ставится в кадре отказа и обязан сняться, как только повторённая команда прошла; z386 не снимал.
patch_copy('z386.sv', 'бит 20 адреса гасится перед кэшами по входу a20_gate; исправлены CS после короткого входа в защищённый режим, BSF, MOVZX, REP CMPS, отказы страниц', (
    ("wire       interrupt_at_boundary = i_rni_delay && interrupt_pending && !single_step;\n",
     "// VDAC4: придержанное прерывание (после STI, MOV SS, POP SS) выдаче команды не мешает — см. tools/prepare.py\n"
     "wire       interrupt_at_boundary = i_rni_delay && !single_step &&\n"
     "                                   (nmi_request_active || tf_now || (intr_pending && EFLAGS[9] && !inhibit_interrupts));\n"),
    ("        if (!pipe_reloc_hold && i_rni && i.opcode == 8'hFB)\n",
     "        // VDAC4: и после MOV SS (8E /2) и POP SS (17) — см. tools/prepare.py\n"
     "        if (!pipe_reloc_hold && i_rni && !i.has_0f && (i.opcode == 8'hFB || i.opcode == 8'h17 ||\n"
     "                                                       (i.opcode == 8'h8E && i.modrm[5:3] == 3'd2)))\n"),
    ("wire n145_clzf_write = uc_aluop == ALUJMP_CLZF && i.has_0f &&\n",
     "wire n145_clzf_write = uc_aluop == ALUJMP_CLZF && uc_dest != DEST_SRCREG && i.has_0f &&\n"),
    ("    .update_stack     (pipe_addr_flags[3]),\n",
     "    .update_stack     (pipe_addr_flags[3]),\n"
     "    .update_ea        ((pipe_addr_flags[0] || pipe_addr_flags[1]) && (pipe_addr_flags[6] || pipe_addr_flags[7])),\n"),
    ("    else if (early_redirect)                 early_redirected <= 1'b1;\n",
     "    else if (any_fault_r)                    early_redirected <= 1'b0;   // VDAC4: отказ отменил команду (tools/prepare.py)\n"
     "    else if (early_redirect)                 early_redirected <= 1'b1;\n"),
    ("            // jcc_active moved to instruction signals block (single-driver)\n        end\n",
     "            // jcc_active moved to instruction signals block (single-driver)\n"
     "            // VDAC4: RF снимается, как только команда после возврата прошла\n"
     "            rf_used <= EFLAGS[16];\n"
     "            if (rf_used) EFLAGS[16] <= 1'b0;\n"
     "        end\n"),
    ("// EFLAGS update\nalways_ff @(posedge clk) begin\n",
     "// EFLAGS update\nreg rf_used;                             // VDAC4: с флагом RF одна команда уже выдана\nalways_ff @(posedge clk) begin\n"),
    ("        EFLAGS <= 32'h0000_0002;  // Bit 1 is always 1\n",
     "        EFLAGS <= 32'h0000_0002;  // Bit 1 is always 1\n        rf_used <= 1'b0;\n"),
    ("        if (i_pop && !halted) begin\n            clear_if_pending <= 1'b0;\n",
     "        if ((i_pop && !halted) || ifpf_raise) begin\n            clear_if_pending <= 1'b0;\n"),
    # выборка кода. Провода объявляются до первого употребления: иначе Gowin заводит вместо них свои, ни к чему не
    # подключённые, и молча (одним предупреждением EX1998) выбрасывает всю схему; модель при этом работает верно.
    ("wire        pf_fault;\n",
     "wire        pf_fault;\n"
     "wire        pf_stopped;             // VDAC4: выборка кода стоит после отказа страницы\n"
     "wire [31:0] pf_fault_linear;        // VDAC4: байт, которого не достать\n"
     "wire [2:0]  pf_fault_code;          // VDAC4: код этого отказа\n"
     "wire        ifpf_retry;             // VDAC4: повторить выборку\n"),
    ("    .pf_fault(pf_fault),\n    // Control\n",
     "    .pf_fault(pf_fault),\n    .pf_retry(ifpf_retry),\n    .pf_stopped(pf_stopped),\n    .pf_fault_linear(pf_fault_linear),\n    // Control\n"),
    ("    .pf_fault           (pf_fault),\n",
     "    .pf_fault           (pf_fault),\n    .pf_fault_code      (pf_fault_code),\n"),
    ("wire        any_fault = gp_fault_trigger || div_overflow || page_fault;\n",
     "// VDAC4: нет страницы с кодом (см. tools/prepare.py). Всё готовое исполнено, выборка стоит: повторить её один раз,\n"
     "// а если отказ снова — войти в отказ 14. Ждём 15 тактов: разбор ещё мог доедать принятые байты.\n"
     "// Сигнал входа ifpf_raise — из регистра: он идёт в адрес микрокода, а это самый долгий путь ядра.\n"
     "reg  [3:0]  ifpf_wait;\n"
     "reg         ifpf_retried, ifpf_raise;\n"
     "wire        ifpf_idle  = pf_stopped && !uc_active && decq_empty && !init_cycle && !halted && !interrupt_entry &&\n"
     "                         !fault_suppress_delay_slot && !mem_servicing && !ifpf_raise;\n"
     "wire        ifpf_done  = &ifpf_wait;\n"
     "assign      ifpf_retry = ifpf_done && !ifpf_retried;\n"
     "always_ff @(posedge clk) begin\n"
     "    ifpf_raise <= reset_n && ifpf_idle && ifpf_done && ifpf_retried;\n"
     "    ifpf_wait <= (!reset_n || !ifpf_idle || ifpf_done) ? 4'd0 : ifpf_wait + 4'd1;\n"
     "    if (!reset_n || i_pop || ifpf_raise) ifpf_retried <= 1'b0;\n"
     "    else if (ifpf_retry) ifpf_retried <= 1'b1;\n"
     "end\n\n"
     "wire        any_fault = gp_fault_trigger || div_overflow || page_fault;\n"),
    ("wire n84_normal = !gp_fault_r && !n84_nmi && !n84_irq;\n",
     "wire n84_normal = !gp_fault_r && !n84_nmi && !n84_irq && !n84_tf && !ifpf_raise;\n"),
    ("    uaddr_now = ({12{reset_n && n84_nmi}} & UADDR_NMI) |\n",
     "    uaddr_now = ({12{reset_n && ifpf_raise}} & 12'h9F0) |          // VDAC4: отказ выборки кода\n"
     "                ({12{reset_n && n84_tf}} & 12'h93E) |                     // VDAC4: шаг по TF\n"
     "                ({12{reset_n && n84_nmi}} & UADDR_NMI) |\n"),
    ("        // Interrupt recognition at instruction completion. MUST be last in the always_ff\n",
     "        // VDAC4: отказ страницы при выборке кода — вход, как у прерывания (tools/prepare.py)\n"
     "        if (ifpf_raise) begin\n"
     "            uc_active <= 1'b1;\n"
     "            interrupt_entry <= 1'b1;\n"
     "            init_cycle <= 1'b0;\n"
     "            gate_in_progress <= 1'b0;\n"
     "            instr_eip_written <= 1'b0;\n"
     "            latched_pf_code <= pf_fault_code;\n"
     "            latched_pf_addr <= pf_fault_linear;\n"
     "        end\n\n"
     "        // Interrupt recognition at instruction completion. MUST be last in the always_ff\n"),
    # VDAC4: ESP после отказа. Микрокод 386 берёт ESP для кадра отказа из TMPeSP — копии, снятой в начале команды: у
    # прерванной команды (PUSH, CALL, POPAD, ENTER) ESP ещё не должен измениться, её повторят целиком. У автора
    # копия снималась второй раз, уже при отказе, — со сдвинутым ESP, и повтор клал значение не туда. Windows
    # наращивает стеки именно такими отказами страницы (sim/rom/page.S, 23.12.2026).
    ("    if (any_fault_r)    // Deferred fault save: capture ESP one cycle after fault fires.\n        TMPeSP <= ESP;\n", ""),
    ("wire prot_redirect_taken = uc_exec && prot_result_now && prot_jump_valid;\n",
     "// VDAC4: отказ посреди REP MOVS (см. tools/prepare.py): сначала дописать ESI, EDI и ECX\n"
     "reg movs_loop, movs_wr, movs_gp_wr;\n"
     "always_ff @(posedge clk) begin\n"
     "    if (!reset_n || i_pop || any_fault_r || interrupt_entry) movs_loop <= 1'b0;\n"
     "    else if (uc_exec && uc_addr == 12'h1FF) movs_loop <= 1'b1;      // первая порция скопирована\n"
     "    else if (uc_exec && uc_addr == 12'h205) movs_loop <= 1'b0;      // цикл кончился\n"
     "    if (uc_exec && uc_is_mem_busop) movs_wr <= uc_is_write;\n"
     "    movs_gp_wr <= uc_is_write;\n"
     "end\n"
     "wire [11:0] fault_gp_entry = !movs_loop ? UADDR_GENERAL_FAULT1 : movs_gp_wr ? 12'h9D8 : 12'h9C8;\n"
     "wire [11:0] fault_ss_entry = !movs_loop ? UADDR_STACK_FAULT : 12'h9D0;\n"
     "wire [11:0] fault_pf_entry = !movs_loop ? UADDR_PAGE_FAULT : movs_wr ? 12'h9E8 : 12'h9E0;\n"
     "wire prot_redirect_taken = uc_exec && prot_result_now && prot_jump_valid;\n"),
    ("({12{reset_n && n84_gp && ss_fault_r}} & UADDR_STACK_FAULT)", "({12{reset_n && n84_gp && ss_fault_r}} & fault_ss_entry)"),
    ("({12{reset_n && n84_gp && !ss_fault_r}} & UADDR_GENERAL_FAULT1)", "({12{reset_n && n84_gp && !ss_fault_r}} & fault_gp_entry)"),
    ("({12{n136_pick[6]}} & UADDR_PAGE_FAULT)", "({12{n136_pick[6]}} & fault_pf_entry)"),
    ("wire [1:0] gp_access_adj = (op_size == 2'd0) ? 2'd0 : is_dword ? 2'd3 : 2'd1;\n",
     "// VDAC4: у MOVZX/MOVSX размер обращения — размер источника\n"
     "// (признак живёт, пока команда читает свой операнд: приёму отказа или прерывания он уже не нужен)\n"
     "reg        mem_is_movx;\n"
     "always_ff @(posedge clk) begin\n"
     "    if (!reset_n || any_fault || interrupt_entry) mem_is_movx <= 1'b0;\n"
     "    else if (i_pop) mem_is_movx <= i_bus.has_0f && i_bus.opcode[7:4] == 4'b1011 && i_bus.opcode[2:1] == 2'b11;\n"
     "end\n"
     "// VDAC4: обращения микрокода «слово» (селектор из памяти, карта портов в TSS) — два байта при любом размере команды:\n"
     "// иначе карта портов у самой границы TSS выглядела недоступной, и разрешённый порт давал отказ\n"
     "// (шаг адреса здесь не показатель: для портов 20h–27h номер байта карты сам равен 4)\n"
     "wire [1:0] gp_access_adj = uc_is_word_op ? {ind_delta_dword && mem_seg_sel != SEG_TR, 1'b1} : mem_is_movx ? {1'b0, i.opcode[0]} :\n"
     "                           (op_size == 2'd0) ? 2'd0 : is_dword ? 2'd3 : 2'd1;\n"),
    # Отказ в 16-разрядном коде возвращает ESP из копии, снятой до команды. Автор брал из копии 16 бит, и старшая
    # половина ESP после каждого отказа (даже обычной подгрузки страницы) становилась нулём. 386-й её хранит.
    ("        SRC_TMPeSP: read_uc_source = is_dword_src ? TMPeSP : {16'h0, TMPeSP[15:0]};  // Saved SP for fault",
     "        SRC_TMPeSP: read_uc_source = TMPeSP;                    // VDAC4: копия ESP — все 32 бита"),
    # Вход в более сильное кольцо через шлюз. Микрокод (5FDh) просит заменить уровень в селекторе из шлюза на уровень
    # нового сегмента и через такт берёт из этого селектора номер кольца, чтобы найти в TSS его стек. Автор менял
    # уровень только в копии для кэша описателей: если в шлюзе стояло RPL = 3, стек искался в строке кольца 3, где
    # пусто, и вызов кончался отказом 0Ah («плохой TSS»). Тоже нужно «Анализу оборудования» Windows 95.
    ("        PROTUN[1:0] <= arpl_rpl_latch;\n",
     "        PROTUN[1:0] <= arpl_rpl_latch;\n"
     "    end else if (write_rpl_s1) begin                          // VDAC4\n"
     "        PROTUN[1:0] <= desc_raw_hi[14:13];\n"),
    # Пока идёт переход в другое кольцо, его номер автор держал в младших битах рабочего регистра SLCTR. Тот же микрокод
    # кладёт туда селектор задачи и селектор стека — и проверки шли с чужим номером. Держим номер отдельно.
    ("assign     prot_cpl = cpl_transition ? SLCTR[1:0] : cpl;\n",
     "reg [1:0]  pending_cpl;                                        // VDAC4: кольцо, в которое переходим\n"
     "assign     prot_cpl = cpl_transition ? pending_cpl : cpl;\n"
     "always_ff @(posedge clk)\n"
     "    if (write_rpl_s2) pending_cpl <= desc_raw_hi[14:13];\n"
     "    else if (prot_result_now && prot_jump_valid && prot_jump_addr == 12'h686) pending_cpl <= SLCTR[1:0];\n"),
    # Адрес команды после отказа (894h) возвращается весь. Автор обрезал его до 16 бит по разрядности сегмента кода, а
    # дальний вызов к этому мигу мог уже подменить её: отказ на второй записи в стек терял старшую половину адреса.
    ("            if (D)\n                EIP <= alu_result;\n",
     "            if (D || uc_source == SRC_TMPeIP)                 // VDAC4: копия адреса — целиком\n"
     "                EIP <= alu_result;\n"),
    # Регистры отладки DR0…DR3. Микрокод выбирает их номером 70h + n в том же счётчике, которым POPA перебирает общие
    # регистры, и автор не различал эти случаи: MOV DR0,EAX портила EAX, MOV ECX,DR0 писала в EAX минус единицу, а сами
    # DR0…DR3 ничего не хранили. С ними работает ядро Windows (VMM). Точек останова по-прежнему нет: хранится только число.
    ("            DEST_IRF: if (COUNTR[5:3] != 3'b100)\n",
     "            DEST_IRF: if (COUNTR[5:3] != 3'b100 && COUNTR[6:3] != 4'b1110)      // VDAC4: 70h…77h — не общие\n"),
    ("                          (dly_is_irf_pre_r ? (COUNTR[5:3] != 3'b100) : dly_gpr_we_pre_r);\n",
     "                          (dly_is_irf_pre_r ? (COUNTR[5:3] != 3'b100 && COUNTR[6:3] != 4'b1110) : dly_gpr_we_pre_r);\n"),
    ("reg [31:0] DR6, DR7;",
     "reg [31:0] DR6, DR7;\n"
     "reg [31:0] dr03 [0:7] /* synthesis syn_ramstyle = \"distributed_ram\" */;   // VDAC4: DR0…DR3 и DR7\n"
     "reg [31:0] dr03_q;"),
    ("            BUSOP_LBAS: begin  // LBAS result from segmentation unit\n                    IND <= seg_lbas_result;\n",
     "            BUSOP_LBAS: begin  // LBAS result from segmentation unit\n"
     "                    IND <= seg_lbas_result | (dr03_q & {32{dly_is_irf_pre_r}});     // VDAC4: DR0…DR3\n"),
    # Перед каждым обращением к DRn микрокод (399h) проверяет бит 13 регистра DR7 — «доступ к DR закрыт». В dr03_q тут
    # лежит тот регистр, который читает команда, поэтому бит 13 отдаём, только если это сам DR7.
    ("        SRC_DR7: read_uc_source = DR7;\n",
     "        SRC_DR7: read_uc_source = {dr03_q[31:14], dr03_q[13] && i.modrm[5:3] == 3'd7, dr03_q[12:0]};    // VDAC4\n"),
    # Переключение задачи кончается перезапуском выборки команд (7D1h), а перед ним стоит переход «кода ошибки нет»
    # (7D0h). Автор после взятого перехода перезапуск отменяет — так устроены условные переходы и LOOP, — и новая
    # задача начинала с команд, прочитанных для старой.
    ("    uc_aluop != ALUJMP_JNOINT && uc_aluop != ALUJMP_JNBUSY) ||\n",
     "    uc_aluop != ALUJMP_JNERRC &&                               // VDAC4: см. tools/prepare.py\n"
     "    uc_aluop != ALUJMP_JNOINT && uc_aluop != ALUJMP_JNBUSY) ||\n"),
    # Переключение задачи на TSS 386: слово 756h ставит адрес чтения внутри новой TSS и называет её сегмент, а автор
    # для этой формы адреса сегмент не менял — новая задача читалась с нулевого адреса памяти. То же у команд
    # сопроцессора: без смены сегмента обращение к его порту уходило в память (см. fpu_port выше).
    ("            BUSOP_IND_PLUS_ALU,\n            BUSOP_IND_SRC: begin\n                seg_cmd = SEG_CMD_UPDATE_SEG;\n",
     "            BUSOP_IND_ALU2: if (uc_dest == DEST_DES_TR || uc_dest == DEST_DES_IO) begin     // VDAC4: новая TSS; порт сопроцессора\n"
     "                seg_cmd = SEG_CMD_UPDATE_SEG;\n"
     "                seg_cmd_data = 32'd0;\n"
     "            end\n"
     "            BUSOP_IND_PLUS_ALU,\n            BUSOP_IND_SRC: begin\n                seg_cmd = SEG_CMD_UPDATE_SEG;\n"),
    # Внутренние флаги MISC1 и MISC2 — пометки микрокода на время одной команды; чистит их начало следующей. Но отказ и
    # прерывание приходят вместо следующей команды. Загрузки сопроцессора ставят MISC2, а вход в прерывание понимает его как
    # «шлюз 16-битный»: адрес возврата ложился в стек половинками, и обработчик возвращался в никуда (cpu_random.py, вид esc,
    # 23.12.2026). Слово SINTHW стоит в начале входа в прерывание — чистим флаги там.
    ("                    interrupt_hw <= 1'b1;\n                end\n                ALUJMP_CLT: begin\n",
     "                    interrupt_hw <= 1'b1;\n"
     "                    misc1_flag <= 1'b0;                          // VDAC4: пометки прерванной команды\n"
     "                    misc2_flag <= 1'b0;\n"
     "                end\n                ALUJMP_CLT: begin\n"),
    # Пошаговое исполнение (флаг TF): после команды, начатой с TF = 1, — прерывание 1. Микрокод для него в ПЗУ есть
    # (93Eh), автор его не вызывал. Нужен отладчикам, распаковщикам и защитам. INT и вход в любое прерывание флаг
    # сбрасывают — тогда шага нет.
    ("reg inhibit_interrupts;     // STI shadow:",
     "reg  tf_armed;                                                 // VDAC4: команда начата с TF = 1\n"
     "wire tf_now = tf_armed && !inhibit_interrupts;\n"
     "always_ff @(posedge clk)\n"
     "    if (!reset_n || (uc_exec && uc_aluop == ALUJMP_CLT)) tf_armed <= 1'b0;\n"
     "    else if (i_first) tf_armed <= EFLAGS[8];\n"
     "always_ff @(posedge clk) begin                                 // VDAC4: DR0…DR3\n"
     "    if (uc_exec && ((uc_dest == DEST_IRF && uc_buscode == BUSOP_SBAS) || (uc_dest == 7'h19 && uc_source == SRC_SRCREG)))\n"
     "        dr03[i.modrm[5:3]] <= alu_dst;\n"
     "    if (i.has_0f && i.opcode == 8'h21) dr03_q <= dr03[i.modrm[5:3]];           // MOV регистр,DRn\n"
     "    else dr03_q <= 32'd0;\n"
     "end\n"
     "reg inhibit_interrupts;     // STI shadow:"),
    ("                           nmi_request_active && !single_step;\n",
     "                           nmi_request_active && !single_step && !tf_now;\n"),
    ("wire n84_nmi = n84_irq_boundary && nmi_request_active && !single_step;\n",
     "wire n84_tf = n84_irq_boundary && tf_now;                      // VDAC4: шаг — раньше прерываний\n"
     "wire n84_nmi = n84_irq_boundary && nmi_request_active && !single_step && !n84_tf;\n"),
    ("wire n84_irq = n84_irq_boundary && !n84_nmi &&", "wire n84_irq = n84_irq_boundary && !n84_nmi && !n84_tf &&"),
    ("wire n84_gp = gp_fault_r && !n84_nmi && !n84_irq;\n", "wire n84_gp = gp_fault_r && !n84_nmi && !n84_irq && !n84_tf;\n"),
    ("            if (nmi_request_active && !single_step) begin\n",
     "            if ((nmi_request_active || tf_now) && !single_step) begin\n"),
    # Деление на 80386 меняет флаги (по описанию — «не определены»), и по этому программы узнают, чей процессор: флаги
    # не тронуты — значит, Cyrix или NexGen, и дальше идут команды их настройки. Ставим то, что проверяют: ZF = 0, PF = 1.
    ("                    // AAM: ensure CF=0 before the ADC micro-op consumes it.\n",
     "                    EFLAGS[6] <= 1'b0;                          // VDAC4: след деления во флагах\n"
     "                    EFLAGS[2] <= 1'b1;\n"
     "                    // AAM: ensure CF=0 before the ADC micro-op consumes it.\n"),
    # Уровень новой задачи — два младших бита её CS из TSS. Автор при любой загрузке CS их не трогал (уровень меняют
    # другие шаги микрокода), и задача кольца 3 после переключения оставалась в кольце 0.
    ("                if (pe && !vm)\n                    CS[15:2] <= cs_value[15:2];\n",
     "                if (pe && !vm && uc_addr != 12'h76F)          // VDAC4: 76Fh — CS из TSS, с уровнем\n"
     "                    CS[15:2] <= cs_value[15:2];\n"),
    # Размер таблицы LDT бывает и в страницах (бит G) — так её заводит расширитель DOS фирмы Phar Lap.
    ("    ({12'h0, seg_cache[SEG_LDT].limit} < {4'h0, selector_desc_end}) :  // LDT: compare against LDTR limit\n",
     "    (seg_cache[SEG_LDT].G ? (seg_cache[SEG_LDT].limit[19:4] == 16'd0 &&          // VDAC4: предел в страницах\n"
     "                             seg_cache[SEG_LDT].limit[3:0] < selector_desc_end[15:12]) :\n"
     "     ({12'h0, seg_cache[SEG_LDT].limit} < {4'h0, selector_desc_end})) :  // LDT: compare against LDTR limit\n"),
    # порты в режиме V86: 80386 всегда смотрит карту разрешений в TSS, даже при IOPL = 3 (CLI, STI, PUSHF и прочие
    # проверяются по IOPL: их микрокод стоит по адресам 7xx, а команды портов — по 2xx). Без этого программа в окне DOS
    # обращалась к контроллеру прерываний и видеоплате мимо Windows.
    # POP в память по адресу от ESP: 386 считает адрес уже после снятия слова со стека, то есть на 4 (или 2) дальше.
    # Поправка у автора была, но следующие строки обнуляют смещение, когда у адреса его нет, — вместе с ней. Командой
    # «pop dword [esp]» KERNEL32 убирает номер функции из стека при каждом обращении к ядру Windows 95 (VxDCall): адрес
    # возврата ложился на старое место, и программа «возвращалась» по номеру функции — «Неустранимая ошибка 0D по адресу
    # 0137:002A0003» (модель, 23.12.2026). Теперь поправка — после обнуления.
    ("""        // POP r/m (8F) with ESP base: Intel 386 says EA uses post-increment ESP.
        if (i_bus.opcode == 8'h8F && i_bus.addr32 && i_bus.has_sib && i_bus.sib[2:0] == 3'b100) begin
            ea_dec_disp = ea_dec_disp + (i_bus.data32 ? 32'd4 : 32'd2);
        end
""", ""),
    ("""                // 16-bit: special rm is rm=110
                if (i_bus.modrm[2:0] != 3'b110)
                    ea_dec_disp = 32'h0;
            end
        end
""", """                // 16-bit: special rm is rm=110
                if (i_bus.modrm[2:0] != 3'b110)
                    ea_dec_disp = 32'h0;
            end
        end
        // POP r/m (8F) with ESP base: Intel 386 says EA uses post-increment ESP.          VDAC4: после обнуления смещения
        if (i_bus.opcode == 8'h8F && i_bus.addr32 && i_bus.has_sib && i_bus.sib[2:0] == 3'b100)
            ea_dec_disp = ea_dec_disp + (i_bus.data32 ? 32'd4 : 32'd2);
"""),
    # Запись в SP и сразу команда со стеком: следующая команда берёт новый ESP на ходу, раньше, чем он попал в регистр. Если
    # менялся только SP (16 бит), старшая половина — прежняя, а z386 брал и её из итога команды, где её нет. KERNEL32
    # выравнивает стек командой «and sp,-4», следом PUSHFD — и синий экран «Неустранимая ошибка 0C по адресу
    # 0137:BFFBB8B7» (модель, 23.12.2026). Размер записи уже посчитан для адресов памяти (dly_gpr_mode_pre_r) — берём его.
    ("""wire [31:0] forwarded_esp = delay_slot_writes_esp ? dest_value : ESP;
""", ""),
    ("""wire [1:0] dly_gpr_mode = dly_is_irf_pre_r ? (is_dword ? FWD_D : FWD_W) : dly_gpr_mode_pre_r;
""", """wire [1:0] dly_gpr_mode = dly_is_irf_pre_r ? (is_dword ? FWD_D : FWD_W) : dly_gpr_mode_pre_r;
// VDAC4: записан только SP — старшая половина ESP остаётся прежней
wire [31:0] forwarded_esp = {delay_slot_writes_esp && dly_gpr_mode_pre_r == FWD_D ? dest_value[31:16] : ESP[31:16],
                             delay_slot_writes_esp ? dest_value[15:0] : ESP[15:0]};
"""),
    # Переключение задач: два условия микрокода автор оставил «никогда». 54h (слово 74Ch) — уйти на подпрограмму, которая
    # сохраняет регистры уходящей задачи в её TSS: без неё CALL в другую задачу терял вызвавшую, и IRET возвращался по
    # адресу 0:0. 4Dh (755h, 787h) — задача не вложенная (вошли командой JMP или вернулись командой IRET): тогда не
    # писать обратную ссылку и не ставить флаг NT. Вызов командой CALL, прерывание и отказ — вложенные.
    ("        ALUJMP_JNT:     is_reljump_taken = EFLAGS[14];\n",
     "        ALUJMP_JNT:     is_reljump_taken = EFLAGS[14];\n"
     "        7'h54:          is_reljump_taken = 1'b1;                // VDAC4: сохранить уходящую задачу\n"
     "        7'h4D:          is_reljump_taken = task_alone;          // VDAC4: задача не вложенная\n"),
    # Команда за всё переключение не меняется, поэтому условие 4Dh — из регистра: путь к адресу микрокода и так самый долгий.
    ("// Relative jump condition evaluator: returns true when relative jump should be taken\n",
     "reg task_alone;                                                // VDAC4: вошли командой JMP или вернулись командой IRET\n"
     "always_ff @(posedge clk)\n"
     "    task_alone <= !interrupt_hw && (i.opcode == 8'hEA || i.opcode == 8'hCF || (i.opcode == 8'hFF && i.modrm[5:3] == 3'd5));\n\n"
     "// Relative jump condition evaluator: returns true when relative jump should be taken\n"),
    ("        ALUJMP_JIO_OK:  is_reljump_taken = !pe || cpl <= EFLAGS[13:12]; // JIO_OK: CPL <= IOPL\n",
     "        ALUJMP_JIO_OK:  is_reljump_taken = !pe || (cpl <= EFLAGS[13:12] && (!vm || uc_addr[10])); // VDAC4: порты в V86 — по карте\n"),
    ("                          uc_is_dword_op ? 2'd2 : op_size;\n",
     "                          uc_is_dword_op ? 2'd2 : mem_is_movx ? {1'b0, i.opcode[0]} : op_size;\n"),
    ("    end else if (i_pop && !halted) begin\n        flags_backup_active <= 1'b1;\n",
     "    end else if (i_pop && !halted) begin\n"
     "        // VDAC4: CMPS и SCAS — без копии флагов (см. tools/prepare.py)\n"
     "        flags_backup_active <= i_bus.has_0f || !(i_bus.opcode[7:1] == 7'h53 || i_bus.opcode[7:1] == 7'h57);\n"),
    ("        FLAGSB <= eflags_fwd;       // init FLAGSB at instruction start\n",
     "    end else if (i_first && flags_backup_active) begin\n"
     "        FLAGSB <= eflags_fwd;       // VDAC4: флаги до команды — уже с последним шагом прошлой\n"),
    ("                    mode = (op_size == 2'd1) ? FWD_W : FWD_D;\n                end\n            end\n            DEST_EAX, DEST_ECX,",
     "                    mode = (op_size == 2'd1 || movx_w16) ? FWD_W : FWD_D;      // VDAC4: см. movx_w16\n"
     "                end\n            end\n            DEST_EAX, DEST_ECX,"),
    ("function automatic [5:0] decode_dly_gpr(", 
     "// VDAC4: MOVZX/MOVSX из слова в 16-битный регистр: считает команда в 32 битах, а пишет только младшие 16\n"
     "wire movx_w16 = i.has_0f && i.opcode[7:4] == 4'b1011 && i.opcode[2:0] == 3'b111 && !i.data32;\n"
     "function automatic [5:0] decode_dly_gpr("),
    ("            shift_SET_Nzs <= 1;\n        end else begin\n",
     "            shift_SET_Nzs <= 1;\n"
     "            shift_overflow <= 0;            // VDAC4: признак прошлого сдвига сюда не относится\n"
     "        end else begin\n"),
    ("        shift_count <= alu_src[4:0] & (width - 1);\n    end\n",
     "        shift_count <= alu_src[4:0] & (width - 1);\n"
     "        shift_overflow <= 0;                // VDAC4: то же для BT/BTS/BTR/BTC и AAD\n    end\n"),
    ("wire [1:0] cpl = vm ? 2'd3 : !pe ? 2'd0 : CS[1:0];\n",
     "wire [1:0] cpl = vm ? 2'd3 : !pe ? 2'd0 : CS[1:0];\n"
     "// VDAC4: младшие биты CS, какими они были до входа в защищённый режим, и признак «их надо вернуть»\n"
     "reg [1:0] cs_low_saved;\n"
     "reg       cs_low_pending;\n"),
    ("        CS <= 16'hF000;\n", "        CS <= 16'hF000;\n        cs_low_pending <= 1'b0;\n"),
    ("                if (dest_value[0] && !CR0[0])\n"
     "                    CS[1:0] <= 2'b00;\n",
     "                if (dest_value[0] && !CR0[0]) begin\n"
     "                    CS[1:0] <= 2'b00;\n"
     "                    cs_low_saved <= CS[1:0];            // VDAC4: запомнить, что было в CS\n"
     "                    cs_low_pending <= 1'b1;\n"
     "                end\n"
     "                // VDAC4: выход из защищённого режима, а сегмент кода так и не загружали — вернуть биты\n"
     "                if (!dest_value[0] && CR0[0] && cs_low_pending) begin\n"
     "                    CS[1:0] <= cs_low_saved;\n"
     "                    cs_low_pending <= 1'b0;\n"
     "                end\n"),
    ("                if (pe && !vm && uc_addr != 12'h76F)          // VDAC4: 76Fh — CS из TSS, с уровнем\n"
     "                    CS[15:2] <= cs_value[15:2];\n",
     "                cs_low_pending <= 1'b0;                 // VDAC4: сегмент кода загружен — возвращать нечего\n"
     "                if (pe && !vm && uc_addr != 12'h76F)          // VDAC4: 76Fh — CS из TSS, с уровнем\n"
     "                    CS[15:2] <= cs_value[15:2];\n"),
    ('    input              cache_ram_enable,\n',
     '    input              cache_ram_enable,\n'
     '    input              a20_gate,           // VDAC4: 1 — линия A20 включена\n'),
    ('wire [127:0] icache_rdata;\n',
     'wire [127:0] icache_rdata;\n'
     '// VDAC4: адреса для кэшей — уже с маской линии A20. Бит 23 — «адрес выше 8 МБ» (там ПЗУ сброса),\n'
     '// его маска не касается: так же считала машина автора.\n'
     'wire [24:0] dcache_a20_addr = {dcache_req_phys_addr[24:21],\n'
     '                              dcache_req_phys_addr[20] && (a20_gate || dcache_req_phys_addr[23]),\n'
     '                              dcache_req_phys_addr[19:0]};\n'
     'wire [24:0] icache_a20_addr = {icache_req_phys_addr[24:21],\n'
     '                              icache_req_phys_addr[20] && (a20_gate || icache_req_phys_addr[23]),\n'
     '                              icache_req_phys_addr[19:0]};\n'),
    ('wire [24:0] icache_snoop_addr = snoop_valid ? n386_phys25(snoop_addr) : dcache_req_phys_addr;',
     'wire [24:0] icache_snoop_addr = snoop_valid ? n386_phys25(snoop_addr) : dcache_a20_addr;'),
    ('            icache_write_snoop_addr_r <= dcache_req_phys_addr;',
     '            icache_write_snoop_addr_r <= dcache_a20_addr;'),
    ('    .cpu_addr(dcache_req_phys_addr),', '    .cpu_addr(dcache_a20_addr),'),
    ('    .cpu_addr(icache_req_phys_addr),', '    .cpu_addr(icache_a20_addr),'),
    # Копии регистров для выбора операнда (23.12.2026). Размер операнда и поля микрокоманды нужны сотням мест сразу, и сигнал
    # полпериода едет по всей ПЛИС. Автор завёл для самой длинной ветви отдельные регистры-копии с пометкой (* preserve *), но её
    # понимает другой синтез, а Gowin одинаковые регистры молча слил: в собранном ядре b31a копий не было ни одной, у op_size
    # оказалось 199 приёмников, у битов микрокоманды — 380 и 609, и все худшие пути начинались с них. Пометка Gowin — syn_preserve.
    ("(* preserve *) reg [1:0] op_size_src;            // Local copy for generic source mux fanout\n",
     "reg [1:0] op_size_src /* synthesis syn_preserve=1 */;            // Local copy for generic source mux fanout\n"),
    ("(* preserve *) reg [1:0] srcreg_size_src;\n", "reg [1:0] srcreg_size_src /* synthesis syn_preserve=1 */;\n"),
    ("    reg_size = dst_sel ? (src_bus ? srcreg_size_src : op_size) :\n"
     "               src_sel ? (src_bus ? op_size_src : op_size) :\n",
     "    reg_size = dst_sel ? (src_bus ? srcreg_size_src : op_size_src) :          // VDAC4: копия всегда равна op_size\n"
     "               src_sel ? op_size_src :\n"),
))
# Выбор источника один держал 372 приёмника и давал самый длинный путь: syn_maxfan велит синтезу размножить его самому.
patch_copy('ucode_rom.sv', 'копии полей микрокоманды для выбора операнда помечены для синтеза Gowin (см. выше, op_size_src)', (
    ("(* preserve *) reg [5:0] q_shift_source_r;", 
     "reg [5:0] q_shift_source_r /* synthesis syn_preserve=1 */ /* synthesis syn_maxfan=120 */;"),
    ("(* preserve *) reg [5:0] q_shift_alu_src_r;", "reg [5:0] q_shift_alu_src_r /* synthesis syn_preserve=1 */;"),
    ("(* preserve *) reg [6:0] q_shift_aluop_r;", "reg [6:0] q_shift_aluop_r /* synthesis syn_preserve=1 */;"),
))
# ---------------------------------------------------------------- отказ страницы при выборке кода
# Кто решает, что отказ настоящий, — z386.sv (ifpf_*); здесь выборка сообщает, что стоит и на каком байте, а блок
# страниц — код отказа (бит 0 — страница есть, но программе нельзя; бит 2 — обращалась программа кольца 3).
patch_copy('prefetch.sv', 'сообщает об отказе выборки и умеет её повторить', (
    ("    input             pf_fault,      // page fault on this fetch (silently drop)\n",
     "    input             pf_fault,      // page fault on this fetch (silently drop)\n"
     "    input             pf_retry,      // VDAC4: повторить отказавшую выборку\n"
     "    output            pf_stopped,    // VDAC4: выборка стоит после отказа\n"
     "    output     [31:0] pf_fault_linear, // VDAC4: первый байт, которого не достать\n"),
    ("reg [31:0] pf_fetch_addr;            // Next LINEAR cache-line address to prefetch\n",
     "reg [31:0] pf_fetch_addr;            // Next LINEAR cache-line address to prefetch\n"
     "reg [3:0]  pf_first_low;             // VDAC4: сразу после перехода — младшие биты его адреса, дальше ноль\n"
     "assign pf_stopped = pf_suspended;\n"
     "assign pf_fault_linear = {pf_fetch_addr[31:4], pf_first_low};\n"),
    ("        pf_fetch_addr <= 32'hFFFF_FFF0;  // Reset vector, cache-line aligned\n",
     "        pf_fetch_addr <= 32'hFFFF_FFF0;  // Reset vector, cache-line aligned\n"
     "        pf_first_low <= 4'd0;\n"),
    ("        if (q_flush) begin\n            pf_fetch_addr <= {pf_flush_addr[31:4], 4'b0000};\n",
     "        if (pf_retry) pf_suspended <= 1'b0;\n"
     "        if (fill_commit) pf_first_low <= 4'd0;\n"
     "        if (q_flush) begin\n            pf_first_low <= pf_flush_addr[3:0];\n"
     "            pf_fetch_addr <= {pf_flush_addr[31:4], 4'b0000};\n"),
))
patch_copy('paging_unit.sv', 'код отказа страницы и для выборки команд; слово из памяти — без чужих байтов в старшей половине', (
    # Чтение слова клало в OPR_R четыре байта: старшая половина — что лежало в памяти следом. 16-разрядный RETF во
    # внешнее кольцо складывает это значение с числом параметров и пишет в ESP: туда попадал селектор стека.
    ("            OPR_R[j*8 +: 8] <= (j[2:0] < source_end) ? rotated[j*8 +: 8] : 8'd0;\n",
     "            OPR_R[j*8 +: 8] <= (j[2:0] < source_end && !(j >= 2 && opr_offset == 2'd0 && opr_bytes == 2'd1)) ?\n"
     "                               rotated[j*8 +: 8] : 8'd0;                   // VDAC4: слово — два байта\n"),
    ("    output reg          pf_fault,          // Page fault (silently drop, suspend)\n",
     "    output reg          pf_fault,          // Page fault (silently drop, suspend)\n"
     "    output reg   [2:0]  pf_fault_code,     // VDAC4: его код — см. tools/prepare.py\n"),
    ("                        ack_prefetch_fault();\n                    end else if (pf_tlb_match) begin\n",
     "                        ack_prefetch_fault();\n                        pf_fault_code <= 3'b101;\n"
     "                    end else if (pf_tlb_match) begin\n"),
    ("                        ack_prefetch_fault();\n                        state <= PG_IDLE;\n",
     "                        ack_prefetch_fault();\n                        pf_fault_code <= walk_fault_code;\n"
     "                        state <= PG_IDLE;\n"),
))
# ---------------------------------------------------------------- чтение через пустой селектор
# В DS, ES, FS и GS можно загрузить ноль — «сегмента нет». Обращение через такой регистр обязано кончиться отказом защиты.
# z386 отказывал только на записи (у пустого описателя нет права записи), а чтение пропускал: программа получала
# байты из чужого места памяти и работала с ними дальше. То же с сегментом кода, который можно исполнять, но нельзя
# читать. Теперь читать можно только обычный сегмент (S = 1), который не помечен «только исполнение».
# То же место решает, сколько бит в адресе. У «pop dword [ebp+4]» обращений два: к вершине стека (16 или 32 бита —
# как велит сегмент стека) и к операнду (как велит сама команда). Операнд через EBP тоже лежит в SS, и z386 принимал
# его за стек: при 16-битном стеке отрезал старшую половину адреса.
patch_copy('segmentation_unit.sv', 'отказ при чтении через пустой селектор; разрядность адреса у PUSH и POP с памятью', (
    ("    input              update_stack,\n",
     "    input              update_stack,\n"
     "    input              update_ea,          // VDAC4: обращение к операнду команды в памяти, а не к стеку\n"),
    ("((i_stack_op_r || stack_push_mode) && pe && seg_target == SEG_SS)",
     "((i_stack_op_r || stack_push_mode) && pe && seg_target == SEG_SS && !update_ea)"),
    ("wire write_fault = pe && is_write && !seg_writable && !is_dtable;\n",
     "wire write_fault = pe && is_write && !seg_writable && !is_dtable;\n"
     "// VDAC4: чтение через пустой селектор или из сегмента «только исполнение» — отказ\n"
     "function automatic rd_ok(input seg_desc_t d);\n"
     "    rd_ok = d.S && (!d.seg_type[3] || d.seg_type[1]);\n"
     "endfunction\n"
     "wire seg_readable = (seg_sel == SEG_ES) ? rd_ok(seg_cache[SEG_ES]) :\n"
     "                    (seg_sel == SEG_DS) ? rd_ok(seg_cache[SEG_DS]) :\n"
     "                    (seg_sel == SEG_FS) ? rd_ok(seg_cache[SEG_FS]) :\n"
     "                    (seg_sel == SEG_GS) ? rd_ok(seg_cache[SEG_GS]) : 1'b1;\n"
     "wire read_fault = pe && !vm && !is_write && !seg_readable && !is_dtable;\n"),
    ("(rm_limit_fault || pm_limit_fault || write_fault);", "(rm_limit_fault || pm_limit_fault || write_fault || read_fault);"),
))
#
# ---------------------------------------------------------------- права у LAR, LSL, VERR, VERW
# Команды LAR и LSL спрашивают у процессора права и предел сегмента, VERR и VERW — можно ли его читать и писать. Программе
# чужого кольца сегмент не показывают: если её уровень (CPL) или уровень в селекторе (RPL) хуже уровня сегмента (DPL),
# команда отвечает «нельзя» (ZF = 0). z386 сверял только RPL, и программа третьего кольца видела сегменты ядра системы.
# Windows 95 так проверяет указатели — и потом получала отказ защиты на сегменте, который процессор назвал годным.
# У VERR и VERW автор CPL уже сверял; теперь та же сверка у LAR и LSL. Согласованный код (x, ce) виден всем.
# СЕЛЕКТОР ЗА ГРАНИЦЕЙ ТАБЛИЦЫ. Селектор — номер строки в таблице описателей GDT или LDT; у таблицы есть длина.
# z386 сверял номер с длиной только в LAR, LSL, VERR и VERW. При загрузке сегмента (MOV DS, LES, дальние CALL, JMP и RET)
# он читал «описатель» из чужой памяти за концом таблицы: вместо отказа защиты #GP программа получала что попало —
# #NP или даже работающий сегмент. Теперь номер сверяется при каждой загрузке.
# ШЛЮЗЫ И СОГЛАСОВАННЫЙ КОД. Сегмент, куда ведёт шлюз вызова или прерывания, 386-й сверяет только с текущим уровнем
# (CPL); уровень, записанный в селекторе внутри шлюза (RPL), не важен. z386 сверял RPL и отказывал, если там стояло 3.
# Именно такой шлюз делает «Анализ оборудования» установщика Windows 95 (SYSDETMG.DLL): берёт селектор у
# AllocSelector, а тот всегда с RPL = 3. Прямой CALL или JMP в согласованный код тоже сверяется по CPL.
patch_copy('protection.sv', 'LAR и LSL сверяют и CPL; селектор за границей таблицы — отказ; RPL в шлюзах не важен', (
    ("            if (desc_s && desc_x && desc_ce)\n                p1_comb = (desc_dpl > selector_rpl);\n",
     "            if (test_const == TST_DES_CGDEST || test_const == TST_DES_JGDEST ||\n"
     "                ((test_const == TST_DES_CALL || test_const == TST_DES_JMP) && desc_s && desc_x && desc_ce))\n"
     "                p1_comb = (desc_dpl > cpl);              // VDAC4: RPL не важен\n"
     "            else if (desc_s && desc_x && desc_ce)\n                p1_comb = (desc_dpl > selector_rpl);\n"),
    ("logic [1:0] s1_desc_dpl;        // Pipelined descriptor DPL for CPL guards\n",
     "logic [1:0] s1_desc_dpl;        // Pipelined descriptor DPL for CPL guards\n"
     "logic       s1_oob;             // VDAC4: селектор за границей GDT или LDT (и не пустой)\n"),
    ("        s1_desc_dpl <= 2'b0;\n", "        s1_desc_dpl <= 2'b0;\n        s1_oob <= 1'b0;\n"),
    ("        s1_desc_dpl <= desc_dpl;\n",
     "        s1_desc_dpl <= desc_dpl;\n"
     "        s1_oob <= selector_oob && !selector_null && test_const != TST_SEL_LLVV && test_const != TST_SEL_ARPL &&\n"
     "                  test_const != TST_PORTIO_BIT && test_const != 6'h2B && (aluop_type == 4'hE || aluop_type == 4'hA);\n"),
    ("        s2_jump_addr <= pla_test_addr;\n"
     "        s2_jump_valid <= (pla_test_addr != 12'h000);\n"
     "        s2_flags <= pla_test_flags;\n",
     "        s2_jump_addr <= s1_oob ? 12'h85D : pla_test_addr;      // VDAC4: 85D — отказ с селектором в стеке\n"
     "        s2_jump_valid <= s1_oob || (pla_test_addr != 12'h000);\n"
     "        s2_flags <= s1_oob ? 4'b0000 : pla_test_flags;\n"),
    ("        TST_DES_LAR: begin\n            if (!p1 && u) begin\n",
     "        TST_DES_LAR: begin\n            if (s1_cpl > s1_desc_dpl && !(u && x && ce)) begin\n"
     "                // VDAC4: чужое кольцо — «нельзя» (ZF = 0)\n"
     "            end else if (!p1 && u) begin\n"),
    ("        TST_DES_LSL: begin  // TST_DES_LSL\n            if (!p1 && u) begin\n",
     "        TST_DES_LSL: begin  // TST_DES_LSL\n            if (s1_cpl > s1_desc_dpl && !(u && x && ce)) begin\n"
     "                // VDAC4: чужое кольцо — «нельзя» (ZF = 0)\n"
     "            end else if (!p1 && u) begin\n"),
))
#
# ЗАПИСЬ И КЭШ КОДА. Программа может менять свой код, поэтому кэш кода следит за каждой записью в память
# (snoop). У автора запись снимала строку кэша с тем же номером (биты 12…4 адреса), не сверяя остальной
# адрес: любая запись данных по адресу с «неудачными» младшими битами выбрасывала из кэша чужой код.
# В секундомере цикл с такой записью шёл 17 тактов вместо 4. Теперь сверка в два такта: в такте записи
# читается метка строки с этим номером, в следующем она сравнивается с адресом записи, и строка снимается,
# только если это и правда она. Оба такта кэш кода новых запросов не берёт (раньше — один такт).
# Если две записи идут подряд и метку прочесть не удалось (порт памяти меток занят первой), вторая
# снимает строку без сверки, как раньше: лишний промах не страшен, пропущенная запись в код — ошибка.
icache_pairs = [
    ('wire cacheable=cache_enable && !need_clear && eligible(addr_r);',
     '// VDAC4: ПЗУ в памяти — сегменты C000h (VGA BIOS) и F000h (BIOS); запись туда машина не пропускает.\n'
     'function automatic rom(input [24:0] a);\n'
     "    rom=(!a[24] && !a[23] && (a[22:16]==7'h0c || a[22:16]==7'h0f));\n"
     'endfunction\n'
     'wire cacheable=cache_enable && !need_clear && (eligible(addr_r) || rom(addr_r));'),
    ('wire lookup=accept && cache_enable && eligible(cpu_addr);',
     'wire lookup=accept && cache_enable && (eligible(cpu_addr) || rom(cpu_addr));'),
]
if not args.blind_snoop:
    icache_pairs += [
        ('wire snoop=snoop_valid && eligible(snoop_addr);\n',
         'wire snoop=snoop_valid && eligible(snoop_addr);\n'
         '// VDAC4: сверка адреса записи с меткой строки (второй такт после записи).\n'
         '//   sn_chk   — идёт второй такт: tag_q держит метку строки с номером записи;\n'
         '//   sn_blind — метку прочесть не удалось (запись пришла во втором такте прошлой): снять без сверки;\n'
         '//   sn_hit   — строку надо снять.\n'
         'reg sn_chk, sn_blind;\n'
         'reg [22:4] sn_addr_r;\n'
         'wire [SET_BITS-1:0] sn_ix=sn_addr_r[SET_BITS+3:4];\n'
         "wire sn_hit=sn_chk && (sn_blind || tag_q=={1'b1,sn_addr_r[22:SET_BITS+4]});\n"
         'always @(posedge clk) begin\n'
         '    if(reset) begin sn_chk<=0; sn_blind<=0; end\n'
         '    else begin\n'
         '        sn_chk<=snoop && state!=CLEAR;      // при очистке кэша снимать нечего\n'
         '        sn_blind<=snoop && sn_chk;\n'
         '    end\n'
         '    if(snoop) sn_addr_r<=snoop_addr[22:4];\n'
         'end\n'),
        ('assign cpu_ready=!reset && state==IDLE && !snoop && !(cache_enable && need_clear);',
         'assign cpu_ready=!reset && state==IDLE && !snoop && !sn_chk && !(cache_enable && need_clear);'),
        ('wire invalidate_slot=state==MISS && !snoop;', 'wire invalidate_slot=state==MISS && !snoop && !sn_chk;'),
        ('wire fill_tag=last_beat && cacheable && !poisoned && !snoop;',
         'wire fill_tag=last_beat && cacheable && !poisoned && !snoop && !sn_chk;'),
        ('wire tag_we=!reset && (state==CLEAR || snoop || invalidate_slot || fill_tag);',
         'wire tag_we=!reset && (state==CLEAR || sn_hit || invalidate_slot || fill_tag);'),
        ('wire [SET_BITS-1:0] tag_idx=state==CLEAR?clear_idx:snoop?snoop_ix:data_idx;',
         'wire [SET_BITS-1:0] tag_idx=state==CLEAR?clear_idx:sn_hit?sn_ix:snoop?snoop_ix:data_idx;'),
        ('                       else if(!snoop) state<=LOOK;', '                       else if(!snoop && !sn_chk) state<=LOOK;'),
        ('            MISS: if(!snoop) begin beat<=0; poisoned<=0; state<=ISSUE; end',
         '            MISS: if(!snoop && !sn_chk) begin beat<=0; poisoned<=0; state<=ISSUE; end'),
    ]
patch_copy('l1_icache.sv', 'кэш кода берёт ПЗУ в сегментах C000h и F000h; запись снимает строку после сверки адреса',
           icache_pairs)

# ---------------------------------------------------------------- 1г. видео: строки режима как есть, по запросу
# Кадр HDMI теперь 1280x720 (24.12.2026): 640x480 старый приёмник LG обрезал по краям, как все форматы ниже 720p.
# Растягивает картинку отдельный блок fpga/pc_scaler.sv. Ему нужны строки режима ПК в том виде, в каком их давала
# плата VGA: в тексте 400 строк (25 рядов по 16), у игр 200 строк — каждая дважды (400), ещё бывает 350 и 480.
# Прежняя растяжка до 480 строк повтором (раздел «картинка на всю высоту», 22.12.2026) убрана: два растяжения подряд
# портили бы буквы. Счёт строк у автора уже такой, как нужно; меняется только его обвязка:
#   КАДР МАШИНЫ. Картинка идёт с нулевой строки (top_y = 0) и занимает v_end строк: 400, 350 или 480. За ней 12
#   пустых строк. Места кадра, которые автор задавал числами для 525 строк, считаются от v_end: кадровый признак
#   порта 3DAh — строки v_end+2 и v_end+3 (было 490 и 491), новый режим принимается на строке v_end+8 (было 520),
#   нулевая строка запрашивается со строки v_end+10 (было 522). v_end меняется только на переходе к строке 0.
#   СТРОКА ПО ЗАПРОСУ. Дорисовав строку (x = 799), машина ждёт. Блок растяжки переворачивает v_go — машина рисует
#   следующую. Так блок сам решает, когда ему нужна строка: кадр HDMI идёт 60 раз в секунду, и за кадр машина
#   проходит ровно один свой кадр. v_go приходит из другого такта, поэтому идёт через два триггера (go1, go2).
#   ЧТО ВИДИТ БЛОК РАСТЯЖКИ. v_wait — машина ждёт; v_ny — номер следующей строки; v_lines — строк в картинке;
#   v_ready — данные следующей строки уже подкачаны из SDRAM (если блок может подождать, чёрной строки не будет).
#   v_wait и v_ready — выходы триггеров: в другой такт уходят только такие сигналы, иначе там поймают выброс логики.
#   ЗАПИСЬ СТРОЧНОГО БУФЕРА (23.12.2026). Слово из SDRAM шло в блочную память прямо через логику: выборку из буфера пачки,
#   разрешение и адрес. Такой же вход записи портил данные в ядрах Next (bank5) и Amiga (строчный буфер видео): отчёт о
#   времени был чист, а на экране — мусорные точки. Теперь слово, адрес и разрешение сначала попадают в регистры и
#   пишутся тактом позже. Подтверждение строки (ack_toggle) идёт через два триггера такта точек — запись раньше.
patch_copy('nano_video.sv', 'строки режима как есть (400, 350, 480), по запросу блока растяжки', (
    (" reg [31:0] lines[0:511] /* synthesis syn_ramstyle=\"block_ram\" */;\n",
     " reg [31:0] lines[0:511] /* synthesis syn_ramstyle=\"block_ram\" */;\n"
     " reg lw_we;reg [8:0] lw_addr;reg [31:0] lw_data;   // VDAC4: запись строчного буфера — из регистров\n"),
    ("   if(reset_n && fetching && ram_accept)lines[{active_bank,word_no}]<=ram_word;\n",
     "   lw_we<=reset_n && fetching && ram_accept;lw_addr<={active_bank,word_no};lw_data<=ram_word;\n"
     "   if(lw_we)lines[lw_addr]<=lw_data;\n"),
    ("output reg [23:0] rgb,output reg de,hs,vs);\n",
     "output reg [23:0] rgb,output reg de,hs,vs,\n"
     " input v_go,output reg v_wait,v_ready,output [9:0] v_y,v_ny,v_lines);   // VDAC4: связь с блоком растяжки\n"),
    (' wire [9:0] top_y=full_height?10\'d0:height350?10\'d65:10\'d40;\n'
     ' wire [9:0] end_y=full_height?10\'d480:height350?10\'d415:10\'d440;\n'
     ' wire [9:0] next_y=(y>=524)?10\'d0:y+10\'d1;\n',
     ' // VDAC4: картинка с нулевой строки, v_end строк; за ней 12 пустых строк кадра машины\n'
     ' reg [9:0] v_end;                         // строк картинки в этом кадре: 400, 350 или 480\n'
     ' wire [9:0] mode_end=full_height?10\'d480:height350?10\'d350:10\'d400;   // столько их у принятого режима\n'
     ' wire [9:0] top_y=10\'d0;\n'
     ' wire [9:0] end_y=v_end;\n'
     ' wire [9:0] next_y=(y>=v_end+10\'d11)?10\'d0:y+10\'d1;\n'
     ' reg go1 /* synthesis syn_srlstyle="registers" */ /* synthesis syn_preserve=1 */;\n'
     ' reg go2 /* synthesis syn_srlstyle="registers" */ /* synthesis syn_preserve=1 */;\n'
     ' reg go_seen;                             // последнее выполненное значение v_go\n'
     ' wire go_pend=go2!=go_seen;               // блок растяжки просит следующую строку\n'),
    (' wire next_row_valid=req_valid && ack2==req_toggle && req_row==scan_row && req_mode==frame_mode && req_start==frame_start;\n',
     ' wire next_row_valid=req_valid && ack2==req_toggle && req_row==scan_row && req_mode==frame_mode && req_start==frame_start;\n'
     ' // VDAC4: ряд данных следующей строки. Она готова, если это тот же ряд, что уже на экране (вторая строка пары,\n'
     ' // следующая строка знаков), или если её ряд подкачан из SDRAM.\n'
     ' wire [8:0] next_row=text_mode?{3\'b0,next_y[9:4]}:doubled?next_y[9:1]:next_y[8:0];\n'
     ' wire next_ready=(next_y!=0 && next_row==current_row && row_valid) ||\n'
     '     (req_valid && ack2==req_toggle && req_row==next_row && req_mode==frame_mode && req_start==frame_start);\n'
     ' assign v_y=y,v_ny=next_y,v_lines=v_end;\n'),
    ('   x<=0;y<=0;req_toggle<=0;', '   x<=0;y<=0;v_end<=10\'d400;go1<=0;go2<=0;go_seen<=0;v_wait<=0;v_ready<=0;req_toggle<=0;'),
    ('   cursor1<=cursor_cfg;cursor2<=cursor1;cursor3<=cursor2;\n',
     '   cursor1<=cursor_cfg;cursor2<=cursor1;cursor3<=cursor2;\n'
     '   go1<=v_go;go2<=go1;v_wait<=x==799 && !go_pend;v_ready<=next_ready;\n'),
    ('    x<=0;\n    y<=next_y;\n',
     '    if(go_pend)begin x<=0;y<=next_y;go_seen<=go2;if(next_y==0)v_end<=mode_end;end   // VDAC4: строка по запросу\n'),
    ('   if(x==0 && y==520)begin', '   if(x==0 && y==v_end+10\'d8)begin'),
    ('     if(y>=522 && (', '     if(y>=v_end+10\'d10 && ('),
    ('   status<={4\'b0,(y>=490 && y<492),2\'b0,!visible};', '   status<={4\'b0,(y>=v_end+10\'d2 && y<v_end+10\'d4),2\'b0,!visible};'),
    ('   de_d<=x<640&&y<480;', '   de_d<=x<640&&y<v_end;'),
    ('   vs_d<=!(y>=490&&y<492);', '   vs_d<=!(y>=v_end+10\'d2&&y<v_end+10\'d4);'),
))

# ---------------------------------------------------------------- 2. машина ПК из верхнего уровня автора
text = (SRC / 'nano386_top.sv').read_text(encoding='utf-8').replace('\r\n', '\n')
lines = text.split('\n')


def find(part, start=0, only=True):
    """Номер строки с куском part (с строки start); only — такой кусок в файле один."""
    hits = [i for i in range(start, len(lines)) if part in lines[i]]
    if not hits or (only and len(hits) != 1):
        raise SystemExit(f'prepare.py: место «{part[:70]}» найдено {len(hits)} раз — исходники автора другие')
    return hits[0]


def cut(first, last, new, last_only=True):
    """Заменить строки от строки с first до строки с last включительно."""
    a = find(first)
    b = find(last, a, only=False) if not last_only else find(last, a, only=False)
    lines[a:b + 1] = new.split('\n') if new else []


def swap(old, new, count=1):
    """Заменить точный текст old внутри одной строки (count раз во всём файле)."""
    hits = [i for i, x in enumerate(lines) if old in x]
    total = sum(x.count(old) for x in lines)
    if total != count:
        raise SystemExit(f'prepare.py: текст «{old[:70]}» найден {total} раз вместо {count}')
    for i in hits:
        lines[i] = lines[i].replace(old, new)


def io_be(first, last):
    """В строках от first до last признаки байтов процессора (be) — на признаки диспетчера (iobe)."""
    a = find(first)
    b = find(last, a, only=False)
    for i in range(a, b + 1):
        lines[i] = re.sub(r'(?<![A-Za-z_])be\[', 'iobe[', lines[i])


# --- заголовок: выводы платы автора — на связи с обвязкой VDAC4; ФАПЧ, кнопка и сброс уходят в обвязку
swap('`define NANO_COMPANION', '')
cut('module nano386_top (', 'always @(posedge clk) reset_n <= lock_sync[1]', '''module pc_core (
 input clk,                  // такт процессора, 33 МГц
 input clk2,                 // удвоенный такт для SDRAM
 input reset_n,              // 0 — сброс (в такт clk)
 input pixel_clk, pixel_locked,
 output O_sdram_clk, O_sdram_cke, O_sdram_cs_n, O_sdram_cas_n,
 output O_sdram_ras_n, O_sdram_wen_n,
 inout [31:0] IO_sdram_dq,
 output [10:0] O_sdram_addr, output [1:0] O_sdram_ba,
 output [3:0] O_sdram_dqm,
 // видео, такт pixel_clk: строки режима (640 точек; 400, 350 или 480 строк) по запросу блока pc_scaler.sv
 output [23:0] video_rgb, output video_de, video_hs, video_vs,
 input video_go, output video_wait, video_ready, output [9:0] video_y, video_ny, video_lines,
 // управление от ESP (LINK)
 input esp_run,              // 1 — процессор ПК отпущен (BIOS уже в памяти)
 input esp_reset,            // такт: сброс процессора ПК (команда контроллера клавиатуры)
 input kbc_a20,              // линия A20 от контроллера клавиатуры: он живёт на ESP
 input video_enabled,
 input [15:0] esp_irq,       // такт на запрос: прерывания устройств, которые живут на ESP
 input [15:0] esp_irq_drop,  // такт: запрос снят (программа уже забрала то, о чём он сообщал)
 output ram_ready,           // память после включения очищена
 // диспетчер портов, сторона ESP (pc_iodisp.sv)
 input tab_we, input [9:0] tab_wa, input [17:0] tab_wd,
 input link_rclk,
 input [8:0] ring_ra, output [31:0] ring_rd, output [8:0] ring_wp, input [8:0] ring_rp,
 output [31:0] wait_word, input resp_stb, input [7:0] resp_data, output [23:0] now,
 // буфер диска, сторона ESP (pc_blkbuf)
 input buf_ctl_we, input [31:0] buf_ctl_d, input buf_st_we, input [7:0] buf_st_d,
 input buf_mem_we, input [9:0] buf_mem_wa, input [15:0] buf_mem_wd,
 input [9:0] buf_ra, output [15:0] buf_rd, output [31:0] buf_state,
 // буфер сетевой карты: слова и адрес — те же провода, что у буфера диска, отличаются только стробы
 input net_ctl_we, input net_mem_we, output [15:0] net_rd,
 // мост памяти ESP: чтение — 8 слов на запрос, запись — слово; dma_done — такт на каждое слово
 input dma_req, dma_wr, input [22:0] dma_addr, input [31:0] dma_data,
 output dma_grant, dma_done, output [31:0] mem_word
);
 parameter FREQ = 30937500;
 parameter CACHE_SET_BITS = 9;''')

# --- память: наш контроллер на удвоенной частоте, без подбора фазы
swap(' wire busy, data_ready, mem_bist_fail;', ' wire busy, data_ready;')
cut(' wire [31:0] mem_word;', ' wire [31:0] mem_word;', '')
cut(' sdram #(.FREQ(FREQ)) ram(', '.SDRAM_DQM(O_sdram_dqm));', ''' pc_sdram ram(
   .clk(clk), .clk2(clk2), .resetn(reset_n),
   .rd(rd), .wr(wr), .refresh(refresh), .addr(mem_addr),
   .read_words(mem_read_words), .wide_data(wide_data), .wide_mask(wide_mask),
   .dout32(mem_word), .data_ready(data_ready), .busy(busy),
   .SDRAM_DQ(IO_sdram_dq), .SDRAM_A(O_sdram_addr), .SDRAM_BA(O_sdram_ba),
   .SDRAM_nCS(O_sdram_cs_n), .SDRAM_nWE(O_sdram_wen_n), .SDRAM_nRAS(O_sdram_ras_n),
   .SDRAM_nCAS(O_sdram_cas_n), .SDRAM_CLK(O_sdram_clk), .SDRAM_CKE(O_sdram_cke), .SDRAM_DQM(O_sdram_dqm));''')

# --- загрузочного ПЗУ нет: BIOS кладёт ESP, карта памяти сразу рабочая
swap(' reg external_boot;', ' wire external_boot=1\'b1;   // у автора — «BIOS уже загружен»; у нас так всегда')
# Пуск и остановка ПК со стороны ESP (esp_run) — это выключатель всей машины, а не одного процессора: вместе с ним
# сбрасываются контроллеры прерываний, таймер, таймеры AdLib, быстрая линия A20 и начатое обращение к порту.
# Иначе «RESET PC» из игры проходил не с первого раза (пользователь, 22.12.2026): процессор стартовал заново,
# а контроллер прерываний всё ещё считал прерывание таймера обслуживаемым и новых не давал.
# Сброс — один сигнал из регистра на всю машину: прежние два почти одинаковых (для процессора и для остального)
# занимали столько связей, что ядро не разводилось.
swap(' wire pc_reset_n = reset_n && !(|boot_reset_count);',
     ' reg pc_reset_n=1\'b0;\n always @(posedge clk) pc_reset_n<=reset_n && !(|boot_reset_count) && cpu_run && esp_run;')
swap('.reset_n(pc_reset_n && cpu_run)', '.reset_n(pc_reset_n)')
# Кэш процессора и линия A20 (см. раздел 1в): бит 20 гасит сам процессор, поэтому кэш включён всегда,
# машина адрес не трогает, а отложенная запись в память (у автора — только при включённой линии, вместе
# с кэшем) работает и при выключенной.
swap(' wire a20;', '')                               # объявление — выше, до процессора: он теперь берёт a20
swap(' wire cache_ram_enable;', ' wire cache_ram_enable, a20;')
swap('.cache_ram_enable(cache_ram_enable),', '.cache_ram_enable(cache_ram_enable),.a20_gate(a20),')
swap(' assign cache_ram_enable = external_boot && a20;', ' assign cache_ram_enable = external_boot;')
swap(' wire [22:0] physical_addr = {bus_addr[22:21], bus_addr[20] && (a20 || !low_ram_region), bus_addr[19:0]};',
     ' wire [22:0] physical_addr = bus_addr[22:0];    // бит 20 уже погашен в процессоре (вход a20_gate)')
swap(' wire pipe_ram_store = external_boot && a20 && !vga_aperture &&',
     ' wire pipe_ram_store = external_boot && !vga_aperture &&')
swap(' wire [31:0] rom_data;', ' wire [31:0] rom_data=32\'hffffffff;')
cut(' boot_rom rom(', ' boot_rom rom(', '')

# --- видео: такт пикселей и его ФАПЧ — в обвязке; общий сброс GSR и такты карты SD не нужны
cut(' wire pixel_clk,pixel_fast,pixel_locked,sd_ref;', ' wire reset_sd_n=sd_sys_run[2]&&sd_lock_run[2];',
    ''' reg [2:0] pix_reset = 0 /* synthesis syn_srlstyle="registers" */ /* synthesis syn_preserve=1 */;
 // Развёртка не зависит от сброса машины: монитор не должен терять сигнал
 always @(posedge pixel_clk) pix_reset <= {pix_reset[1:0],pixel_locked};''')
swap(' wire [23:0] video_rgb;wire video_de,video_hs,video_vs,video_fetch;', ' wire video_fetch;')
cut(' reg video_enabled;', ' reg video_enabled;', '')
cut(' nano_dvi dvi(', ' nano_dvi dvi(', '')

# --- порты ввода-вывода: вместо разбора на месте — диспетчер портов
cut(' wire bus_io=valid && ready && io && !inta;', ' wire [15:0] port_base=bus_addr[15:0];',
    ''' // Диспетчер портов (VDAC4): по таблице решает, чей порт. Местным устройствам (VGA, таймер, контроллеры
 // прерываний, порты 61h и 92h, таймеры OPL) он даёт такт loc_stb с адресом слова и одним байтом в loc_be —
 // тот же вид, что был у автора на шине процессора, поэтому блоки автора не меняются.
 wire io_request=valid && io && !inta && pc_reset_n && cpu_run;
 wire io_fin;
 wire [31:0] io_rdata;
 wire loc_stb,loc_wr;
 wire [2:0] loc_dev;
 wire [15:0] loc_port;
 wire [3:0] loc_be;
 wire [31:0] loc_wdata;
 reg [31:0] loc_rdata;
 wire blk_stb,blk_wr,blk_sel,dbuf_last,nbuf_last,disk_cmd;
 wire [15:0] blk_wdata,dbuf_rdata,nbuf_rdata;
 wire [31:0] nbuf_state;
 wire [7:0] disk_status;
 pc_iodisp iodisp(.clk(clk),.rst_n(reset_n),.cpu_rst_n(pc_reset_n),
   .req(io_request),.ack(valid && ready && io && !inta),.req_wr(write),.req_port(bus_addr[15:0]),.req_be(be),
   .req_wdata(dout),.fin(io_fin),.rdata(io_rdata),
   .loc_stb(loc_stb),.loc_wr(loc_wr),.loc_dev(loc_dev),.loc_port(loc_port),.loc_be(loc_be),
   .loc_wdata(loc_wdata),.loc_rdata(loc_rdata),
   .buf_stb(blk_stb),.buf_wr(blk_wr),.buf_wdata(blk_wdata),.buf_sel(blk_sel),.buf_wait(blk_sel && !nbuf_state[31]),
   .buf_rdata(blk_sel?nbuf_rdata:dbuf_rdata),.buf_last(blk_sel?nbuf_last:dbuf_last),
   .disk_status(disk_status),.disk_cmd(disk_cmd),
   .tab_we(tab_we),.tab_wa(tab_wa),.tab_wd(tab_wd),
   .ring_rclk(link_rclk),.ring_ra(ring_ra),.ring_rd(ring_rd),.ring_wp(ring_wp),.ring_rp(ring_rp),
   .wait_word(wait_word),.resp_stb(resp_stb),.resp_data(resp_data),.now(now));
 pc_blkbuf diskbuf(.clk(clk),.rst_n(reset_n),.stb(blk_stb && !blk_sel),.wr(blk_wr),.wdata(blk_wdata),.rdata(dbuf_rdata),
   .last(dbuf_last),.cmd(disk_cmd),.status(disk_status),
   .ctl_we(buf_ctl_we),.ctl_d(buf_ctl_d),.st_we(buf_st_we),.st_d(buf_st_d),
   .mem_we(buf_mem_we),.mem_wa(buf_mem_wa),.mem_wd(buf_mem_wd),.mem_rclk(link_rclk),.mem_ra(buf_ra),.mem_rd(buf_rd),
   .state_word(buf_state));
 pc_blkbuf netbuf(.clk(clk),.rst_n(reset_n),.stb(blk_stb && blk_sel),.wr(blk_wr),.wdata(blk_wdata),.rdata(nbuf_rdata),
   .last(nbuf_last),.cmd(1'b0),.status(),.ctl_we(net_ctl_we),.ctl_d(buf_ctl_d),.st_we(1'b0),.st_d(8'd0),
   .mem_we(net_mem_we),.mem_wa(buf_mem_wa),.mem_wd(buf_mem_wd),.mem_rclk(link_rclk),.mem_ra(buf_ra),.mem_rd(net_rd),
   .state_word(nbuf_state));
 wire io_write=loc_stb && loc_wr;
 wire io_read=loc_stb && !loc_wr;
 wire [15:0] port_base=loc_port;
 wire [3:0] iobe=loc_be;''')
swap(' wire [7:0] io_byte=be[0]?dout[7:0]:be[1]?dout[15:8]:be[2]?dout[23:16]:dout[31:24];',
     ' wire [7:0] io_byte=iobe[0]?dout[7:0]:iobe[1]?dout[15:8]:iobe[2]?dout[23:16]:dout[31:24];')
swap('.io_write(io_write),.io_read(io_read),.port_base(port_base),.be(be),.dout(dout)',
     '.io_write(io_write),.io_read(io_read),.port_base(port_base),.be(iobe),.dout(dout)')

# --- карта SD, обмен с BL616, индикация, приём звука: всё это делает ESP
cut(' // 512h is reserved for the private bootstrap handoff, not an ATA port.',
    ' wire [22:0] dma_addr;wire [31:0] dma_data;', '')
cut(' nano_sd_disk native_disk(', '.dma_grant(dma_grant),.dma_done(dma_done),.mem_word(mem_word)', '')
cut(' wire [2:0] rgb_mode;', '.event_full(a_full),.active(a_active)',
    ''' wire [7:0] speaker_read;
 wire [15:0] speaker_divisor;
 // AdLib: звук синтезирует ESP по записям в порты; здесь — только таймеры и статус, по которым программы
 // узнают карту (как таймеры YM2612 в ядре Mega Drive).
 wire [7:0] opl_status;
 wire opl_port=port_base==16'h0388 || port_base==16'h0220 || port_base==16'h0228;
 pc_opl_stub opl(.clk(clk),.reset_n(pc_reset_n),.addr_we(io_write && opl_port && iobe[0]),
   .data_we(io_write && opl_port && iobe[1]),.data(io_byte),.status(opl_status));''')

# --- прерывания: устройства живут на ESP, их запросы приходят импульсами esp_irq
# Второй контроллер (IRQ 8…15) подключён к линии 2 первого. Его запрос может и погаснуть: программа сама забрала
# байт мыши, и прерывание больше не нужно. Тогда обязан погаснуть и запрос на линии 2 (вход irq_drop, бит 2).
# У автора он оставался висеть: процессор приходил за прерыванием, которого уже нет, и получал пустой номер —
# IRQ 15. DOS этого не замечает, а Windows 95 после такого навсегда считает себя внутри прерывания и встаёт на
# заставке: ждёт события с условием «не во время прерывания» (нашла модель 23.12.2026, шаг 19 тестового ПЗУ).
swap(' wire pit_tick,pit_irq,key_irq;', ' wire pit_tick,pit_irq;')
swap(' wire slave_intr,cascade_select,mouse_irq;', ' wire slave_intr,cascade_select;')
io_be(' nano_pit0 pit0(', ' wire key_valid;wire [7:0] key_data;wire [23:0] mouse_data;')
swap('nano_pic #(.N(3)) master_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event({slave_intr&&!slave_prev,key_irq,pit_irq}),',
     'nano_pic #(.N(8)) master_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event({esp_irq[7:3],slave_intr&&!slave_prev,esp_irq[1],pit_irq}),.irq_drop({esp_irq_drop[7:3],~slave_intr,esp_irq_drop[1],1\'b0}),')
swap('nano_pic #(.N(5)) slave_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event({mouse_irq,4\'b0}),',
     'nano_pic #(.N(8)) slave_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event(esp_irq[15:8]),.irq_drop(esp_irq_drop[15:8]),')

# --- контроллер клавиатуры и часы — на ESP; здесь остаётся линия A20 и сброс процессора
cut(' wire key_valid;wire [7:0] key_data;wire [23:0] mouse_data;', '.index_read(rtc_index),.data_read(rtc_data));',
    ''' // Линия A20: быстрый порт 92h — здесь, вторая половина — контроллер клавиатуры на ESP (kbc_a20).
 // Бит 0 порта 92h — сброс процессора.
 reg fast_a20;
 always @(posedge clk) begin
   if(!reset_n || !esp_run)fast_a20<=0;
   else if(io_write && port_base==16'h0090 && iobe[2])fast_a20<=io_byte[1];
 end
 assign a20=fast_a20 || kbc_a20;
 wire [7:0] a20_read={6'b0,a20,1'b0};
 wire cpu_reset_req=(io_write && port_base==16'h0090 && iobe[2] && io_byte[0]) || esp_reset;''')
io_be(' nano_video video(', '.rgb(video_rgb),.de(video_de)')
swap('.rgb(video_rgb),.de(video_de),.hs(video_hs),.vs(video_vs));',
     '.rgb(video_rgb),.de(video_de),.hs(video_hs),.vs(video_vs),\n'
     '   .v_go(video_go),.v_wait(video_wait),.v_ready(video_ready),.v_y(video_y),.v_ny(video_ny),.v_lines(video_lines));')
io_be(' nano_audio #(.FREQ(FREQ)) audio(', '.speaker_divisor(speaker_divisor));')
cut('`ifdef NANO_COMPANION', '`endif', '')

# --- очередь к памяти: пока процессор ждёт ответа порта, память он не занимает (видео и мост ESP идут)
swap(' wire cpu_request=valid && pc_reset_n && cpu_run;',
     ' wire cpu_request=valid && pc_reset_n && cpu_run && !(io_request && !io_fin);')
cut(' assign led = ', ' assign led = ', ''' assign ram_ready=cpu_run;
 // Ответы местных устройств на чтение — слово, как на шине процессора (диспетчер берёт из него свой байт).
 always @* case(port_base)
   16'h0020:loc_rdata={16'hffff,pic_mask,pic_cmd};
   16'h00a0:loc_rdata={16'hffff,slave_mask,slave_cmd};
   16'h0040:loc_rdata={24'hffffff,pit0_read};
   16'h0060:loc_rdata={16'hffff,speaker_read,8'hff};
   16'h0090:loc_rdata={8'hff,a20_read,16'hffff};
   16'h0388,16'h0220,16'h0228:loc_rdata={24'hffffff,opl_status};
   16'h050c:loc_rdata={ticks_high,ticks_low};
   16'h03c0,16'h03cc,16'h03d4,16'h03b4,16'h0540,16'h0544,16'h0548,16'h054c:loc_rdata=vga_io_data;
   16'h03c4:loc_rdata={dac_state,8'hff,vga_io_data[15:0]};
   16'h03c8:loc_rdata={16'hffff,dac_read_data,dac_write_index};
   16'h03d8,16'h03b8:loc_rdata={8'hff,vstat2,16'hffff};
   default:loc_rdata=32'hffffffff;
 endcase''')

# --- автомат шины: сброс процессора и ответ ввода-вывода
swap('    external_boot<=0; boot_reset_count<=0; reset_fetch_seen<=0;', '    boot_reset_count<=0; reset_fetch_seen<=0;')
swap(' din<=0; post<=0; video_enabled<=0; refresh_timer<=0;', ' din<=0; post<=0; refresh_timer<=0;')
cut('    if (boot_switch) begin', '      external_boot<=1; boot_reset_count<=5\'d31;', '''    if (cpu_reset_req) begin
      boot_reset_count<=5'd31; reset_fetch_seen<=0;''')
a = find('          end else if (io) begin')
b = find('          end else if (wc_candidate && !pipe_direct_store) begin', a)
lines[a:b] = '''          end else if (io) begin
            // Ввод-вывод уже выполнил диспетчер портов; здесь — только отдать ответ чтения.
            if (!write) begin din<=io_rdata; resp_valid<=1; end'''.split('\n')

out = '\n'.join(lines)
for word in ('sd_clk', 'sd_cmd', 'mcu_', 'audio_bclk', 'tmds_', 'uart_txp', 'key_irq', 'mouse_irq', 'boot_switch',
             'sys_clk', 'button_sync', 'native_', 'usb_', 'rgb_mode', 'a_active', 'kbc_data', 'rtc_'):
    if word in out:
        raise SystemExit(f'prepare.py: после правок осталось «{word}» — правка не закрыла какое-то место')
head = '''// СОЗДАНО tools/prepare.py из nano386_top.sv автора Nano386 — руками не править.
// Машина ПК для VDAC4: процессор z386 (уменьшенный автором), память, VGA, таймер, контроллеры прерываний.
// Что изменено против автора — в комментариях prepare.py и в местах правок ниже (они на русском).
'''
(GEN / 'pc_core.sv').write_text(head + out, encoding='utf-8', newline='\n')
# В режиме --blind-snoop у кэша нет второго такта проверки адреса.
features = args.speedups.replace('i', '') if args.blind_snoop else args.speedups
optimize(GEN, features)
print(f'prepare.py: fpga/gen — {len(list(GEN.iterdir()))} файлов, ускорения {features or "none"}')
