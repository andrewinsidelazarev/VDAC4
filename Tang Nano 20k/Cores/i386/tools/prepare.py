#!/usr/bin/env python3
# Исходники ядра ПК для VDAC4 из исходников автора Nano386 (22.12.2026).
#
# ЧТО НА ВХОДЕ. Папка «подготовленных» исходников автора — то, что его сценарий Build.ps1 собирает перед
# синтезом из z386 (версия b8cd03f) и своих правок: уменьшенный процессор, VGA, таймер, контроллеры
# прерываний и верхний уровень nano386_top.sv. Как получить эту папку — README, раздел «Сборка».
#
# ЧТО НА ВЫХОДЕ (fpga/gen, руками не править):
#   процессор и блоки автора — копии; пять файлов с нашими правками (в начале каждого об этом сказано):
#     nano_video.sv     — картинка на всю высоту экрана (раздел 1г);
#     nano_pic.sv       — снятие запроса прерывания (раздел 1а);
#     nano_vga_regs.sv  — служебный порт 54Ch по байтам (1б);
#     z386.sv, l1_icache.sv — кэш процессора: линия A20, код ПЗУ, сверка адреса записи (1в);
#   pc_core.sv — машина ПК для VDAC4: верхний уровень автора, из которого убрано всё, что у нас делает ESP
#   (карта SD, обмен с BL616, клавиатура, часы, приём звука, загрузочное ПЗУ, выход DVI), а вместо этого
#   подключены диспетчер портов (pc_iodisp.sv) и контроллер памяти на удвоенной частоте (pc_sdram.sv).
#
# Каждая правка ищет своё место по точному тексту и останавливает сценарий, если не нашла: так смена
# исходников автора не пройдёт незамеченной.
#
# Запуск: python tools/prepare.py [--staged ПАПКА] [--blind-snoop]
import argparse
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
args = argparse.ArgumentParser(description='Исходники ядра ПК для VDAC4 из исходников автора Nano386')
args.add_argument('--blind-snoop', action='store_true',
                  help='кэш кода — как у автора: запись снимает строку, не сверяя адрес (для сравнения скорости)')
args.add_argument('--staged', type=Path, default=Path(r'E:\zx\cache\tmp\i386\author_staged'),
                  help='подготовленные исходники автора (папка build\\b… его сборки)')
args = args.parse_args()
SRC = args.staged
GEN = ROOT / 'fpga' / 'gen'
GEN.mkdir(parents=True, exist_ok=True)

# ---------------------------------------------------------------- 1. копии без изменений
COPY = ['z386_pkg.sv', 'alu.sv', 'alu_alt.sv', 'biu.sv', 'decoder.sv', 'dsp_mul.sv', 'l1_cache.sv',
        'paging_tlb.sv', 'paging_unit.sv', 'paging_walker.sv', 'prefetch.sv', 'protection.sv', 'segmentation_unit.sv',
        'ucode_rom.sv', 'pla_control.svh', 'pla_entry.svh', 'pla_entry_rom.hex', 'pla_layout_rom.hex',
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
patch_copy('z386.sv', 'бит 20 адреса гасится перед кэшами по входу a20_gate; регистр CS цел после короткого входа в защищённый режим', (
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
    ("                if (pe && !vm)\n"
     "                    CS[15:2] <= cs_value[15:2];\n",
     "                cs_low_pending <= 1'b0;                 // VDAC4: сегмент кода загружен — возвращать нечего\n"
     "                if (pe && !vm)\n"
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

# ---------------------------------------------------------------- 1г. картинка на всю высоту экрана
# Кадр HDMI — 480 строк, а у большинства режимов ПК их меньше: в тексте 25 рядов по 16 точек, у игр 200 строк.
# Автор показывал их как есть (200 — каждую дважды) посередине кадра, сверху и снизу оставались чёрные полосы
# по 40 строк, и картинка выглядела сплюснутой (пользователь, 22.12.2026). Монитор VGA растягивал любой режим
# на весь экран; теперь так же и здесь.
#   ГРАФИКА. На каждой строке экрана к накопителю прибавляется число строк режима N; набралось 480 — пора брать
#   следующую строку картинки. Получается ровно «строка = экранная строка * N / 480» без умножений и делений:
#   у 200 строк каждая повторяется то 2, то 3 раза, у 240 — дважды, у 480 — по разу.
#   ТЕКСТ. Так растягивать буквы нельзя: у одних штрихи стали бы вдвое толще, чем у других. Поэтому ряд знаков
#   занимает 19 строк вместо 16: повторены строки 0, 1 и 15 знака — у букв там пусто, а вертикальные линии рамок
#   остаются сплошными. 25 рядов — 475 строк, сверху 2 и снизу 3 пустые.
patch_copy('nano_video.sv', 'картинка растянута на все 480 строк экрана', (
    (' wire [9:0] top_y=full_height?10\'d0:height350?10\'d65:10\'d40;\n'
     ' wire [9:0] end_y=full_height?10\'d480:height350?10\'d415:10\'d440;\n',
     ' // VDAC4: все режимы — на всю высоту. scan_row и line_acc — на каждой строке экрана (см. конец строки, x = 799)\n'
     ' wire [9:0] top_y=text_mode?10\'d2:10\'d0;\n'
     ' wire [9:0] end_y=text_mode?10\'d477:10\'d480;\n'
     ' reg [8:0] scan_row;                      // строка картинки (в тексте — ряд знаков)\n'
     ' reg [9:0] line_acc;                      // накопитель: сколько набрано до следующей строки картинки\n'
     ' reg [4:0] text_line;                     // строка внутри ряда знаков, 0…18\n'
     ' wire [9:0] mode_lines={1\'b0,last_row}+10\'d1;            // строк в режиме\n'
     ' wire [9:0] line_sum=line_acc+mode_lines;\n'
     ' wire [3:0] glyph_line=(text_line<5\'d2) ? 4\'d0 : (text_line<5\'d4) ? 4\'d1 : (text_line<5\'d17) ? (text_line[3:0]-4\'d2) : 4\'d15;\n'),
    (' wire [9:0] local_x=x[9:0],local_y=y-top_y;\n', ' wire [9:0] local_x=x[9:0];\n'),
    (' wire [8:0] scan_row=text_mode?{3\'b0,local_y[9:4]}:doubled?local_y[9:1]:local_y[8:0];\n', ''),
    ('     cursor_cell==cursor_frame_offset && {1\'b0,local_y[3:0]}>=cursor_frame_start &&\n'
     '     {1\'b0,local_y[3:0]}<=cursor_frame_end;\n',
     '     cursor_cell==cursor_frame_offset && {1\'b0,glyph_line}>=cursor_frame_start &&\n'
     '     {1\'b0,glyph_line}<=cursor_frame_end;\n'),
    ('    x<=0;\n    y<=next_y;\n',
     '    x<=0;\n    y<=next_y;\n'
     '    if(next_y==top_y)begin scan_row<=0;line_acc<=0;text_line<=0;end\n'
     '    else if(text_mode)begin\n'
     '     if(text_line==5\'d18)begin text_line<=0;scan_row<=scan_row+1\'b1;end else text_line<=text_line+1\'b1;\n'
     '    end else if(line_sum>=10\'d480)begin line_acc<=line_sum-10\'d480;scan_row<=scan_row+1\'b1;end\n'
     '    else line_acc<=line_sum;\n'),
    ('glyph_row<=local_y[3:0];', 'glyph_row<=glyph_line;'),
    ('   x<=0;y<=0;req_toggle<=0;', '   x<=0;y<=0;scan_row<=0;line_acc<=0;text_line<=0;req_toggle<=0;'),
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
 // видео, такт pixel_clk: 640x480, 60 Гц
 output [23:0] video_rgb, output video_de, video_hs, video_vs,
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
 // мост памяти ESP: чтение — 8 слов на запрос, запись — слово; dma_done — такт на каждое слово
 input dma_req, dma_wr, input [22:0] dma_addr, input [31:0] dma_data,
 output dma_grant, dma_done, output [31:0] mem_word
);
 parameter FREQ = 33000000;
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
 always @(posedge pixel_clk) pix_reset <= {pix_reset[1:0],reset_n && pixel_locked};''')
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
 wire dbuf_stb,dbuf_wr,dbuf_last,disk_cmd;
 wire [15:0] dbuf_wdata,dbuf_rdata;
 wire [7:0] disk_status;
 pc_iodisp iodisp(.clk(clk),.rst_n(reset_n),.cpu_rst_n(pc_reset_n),
   .req(io_request),.ack(valid && ready && io && !inta),.req_wr(write),.req_port(bus_addr[15:0]),.req_be(be),
   .req_wdata(dout),.fin(io_fin),.rdata(io_rdata),
   .loc_stb(loc_stb),.loc_wr(loc_wr),.loc_dev(loc_dev),.loc_port(loc_port),.loc_be(loc_be),
   .loc_wdata(loc_wdata),.loc_rdata(loc_rdata),
   .buf_stb(dbuf_stb),.buf_wr(dbuf_wr),.buf_wdata(dbuf_wdata),.buf_rdata(dbuf_rdata),.buf_last(dbuf_last),
   .disk_status(disk_status),.disk_cmd(disk_cmd),
   .tab_we(tab_we),.tab_wa(tab_wa),.tab_wd(tab_wd),
   .ring_rclk(link_rclk),.ring_ra(ring_ra),.ring_rd(ring_rd),.ring_wp(ring_wp),.ring_rp(ring_rp),
   .wait_word(wait_word),.resp_stb(resp_stb),.resp_data(resp_data),.now(now));
 pc_blkbuf diskbuf(.clk(clk),.rst_n(reset_n),.stb(dbuf_stb),.wr(dbuf_wr),.wdata(dbuf_wdata),.rdata(dbuf_rdata),
   .last(dbuf_last),.cmd(disk_cmd),.status(disk_status),
   .ctl_we(buf_ctl_we),.ctl_d(buf_ctl_d),.st_we(buf_st_we),.st_d(buf_st_d),
   .mem_we(buf_mem_we),.mem_wa(buf_mem_wa),.mem_wd(buf_mem_wd),.mem_rclk(link_rclk),.mem_ra(buf_ra),.mem_rd(buf_rd),
   .state_word(buf_state));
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
swap(' wire pit_tick,pit_irq,key_irq;', ' wire pit_tick,pit_irq;')
swap(' wire slave_intr,cascade_select,mouse_irq;', ' wire slave_intr,cascade_select;')
io_be(' nano_pit0 pit0(', ' wire key_valid;wire [7:0] key_data;wire [23:0] mouse_data;')
swap('nano_pic #(.N(3)) master_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event({slave_intr&&!slave_prev,key_irq,pit_irq}),',
     'nano_pic #(.N(8)) master_pic(.clk(clk),.reset_n(pc_reset_n),.irq_event({esp_irq[7:3],slave_intr&&!slave_prev,esp_irq[1],pit_irq}),.irq_drop({esp_irq_drop[7:3],1\'b0,esp_irq_drop[1],1\'b0}),')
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
print(f'prepare.py: fpga/gen — {len(list(GEN.iterdir()))} файлов, pc_core.sv {len(lines)} строк')
