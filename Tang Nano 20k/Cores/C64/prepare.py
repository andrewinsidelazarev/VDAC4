# SPDX-License-Identifier: GPL-3.0-or-later
# Commodore 64 для VDAC4: fpga/core/fpga64_sid_iec.vhd из upstream/src/fpga64_sid_iec.vhd (C64Nano defe30e) с правками
# байтами — концы строк исходника сохраняются. Остальные файлы машины build.tcl берёт из upstream как есть.
#
# Правки (14.11.2026):
#  1. Звук синтезирует ESP: оба варианта sid_top (одиночный и двойной) убраны. Запись в регистр SID выходит наружу
#     (sid_wr_o, номер SID, адрес, байт) — верхний модуль кладёт её с меткой времени в кольцо событий для ESP;
#     чтение обратно (POT X/Y, OSC3, ENV3, остальное — последний записанный байт) отвечает sid_rb верхнего модуля.
#  2. Точка VIC-II наружу: номер цвета (16 цветов), строб точки и координаты растра — c64_video пишет кольцо строк
#     номерами цвета (4 бита на точку), палитра — на выходе HDMI.
#  3. Такты ввода-вывода (io_cycle) и на стоянке машины. У FPGA64 на паузе sysCycle стоит на CYCLE_EXT4, а
#     rfsh_cycle — на "00", и io_cycle не бывает вовсе: мост ESP к SDRAM (загрузка программ, пока открыто меню F1
#     и машина стоит) ждал бы вечно. На стоянке окно — EXT0..EXT3 по preCycle, который идёт всегда: ОЗУ машина в
#     это время не трогает (ramCE — только в тактах VIC0 и CPU), обновление SDRAM — в DMA3, вне окна.
# Запуск: python prepare.py [--c64nano ПАПКА] [--rom1541 ФАЙЛ]  (из папки ядра)
import argparse
import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent
args = argparse.ArgumentParser(description='Исходники ядра C64 для Gowin: правки VDAC4 и ПЗУ')
args.add_argument('--c64nano', type=Path, default=Path(r'E:\zx\C64Nano'),
                  help='копия github.com/vossstef/tang_nano_20k_c64, commit defe30e: оттуда берутся ПЗУ C64')
args.add_argument('--rom1541', type=Path, default=Path(r'E:\zx\c1541_rom\dos1541-325302-01+901229-05.bin'),
                  help='ПЗУ дисковода 1541, 16 КБ, dos1541-325302-01+901229-05.bin из VICE')
args = args.parse_args()

#  0. ПЗУ C64 (22.12.2026): BASIC, знакогенератор и KERNAL (DolphinDOS) — чужие программы, в репозитории VDAC4 их нет
#     (.gitignore). Нет их в upstream — берутся из копии C64Nano. Сумма — без \r: git меняет концы строк сам.
ROMS = {
    'gowin_prom/gowin_prom_basic.vhd': '2a2408250a959119203080141290b23c4ebbcb7b3a444f95463bde1e44703a16',
    'gowin_prom/gowin_prom_chargen.vhd': 'c48c9108a93b9991b26a50f3aee7f0b03072179d6c0d9370c9726511812d09b5',
    'gowin_sdpb/gowin_sdpb_kernal_8k.vhd': 'b122818ca67b844594347df01f768f9b0c5ea71a779cd758c6bde5cce881923e',
}
for name, sha in ROMS.items():
    dst = ROOT / 'upstream/src' / name
    if not dst.is_file():
        rom_src = args.c64nano / 'src' / name
        if not rom_src.is_file():
            raise SystemExit(f'prepare.py: нет {rom_src}. Нужна копия C64Nano:\n'
                             '  git clone https://github.com/vossstef/tang_nano_20k_c64\n'
                             '  git -C tang_nano_20k_c64 checkout defe30e\n'
                             'и ключ --c64nano ПАПКА')
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(rom_src.read_bytes())
        print('prepare.py: ПЗУ', name)
    if hashlib.sha256(dst.read_bytes().replace(b'\r', b'')).hexdigest() != sha:
        raise SystemExit(f'prepare.py: {dst} — не из commit defe30e C64Nano')

SRC = ROOT / 'upstream/src/fpga64_sid_iec.vhd'
DST = ROOT / 'fpga/core/fpga64_sid_iec.vhd'
src = SRC.read_bytes()
NL = b'\r\n' if src.count(b'\r\n') * 2 > src.count(b'\n') else b'\n'


def sub(old, new, count=1):
    global src
    o = old.encode('utf-8').replace(b'\n', NL)
    n = new.encode('utf-8').replace(b'\n', NL)
    k = src.count(o)
    if k != count:
        raise SystemExit(f'prepare.py: ожидалось {count}, найдено {k}: {old[:70]!r}')
    src = src.replace(o, n)


# 1. порты
sub("""\tcass_sense  : in  std_logic;
\tcass_read   : in  std_logic
);
end fpga64_sid_iec;""", """\tcass_sense  : in  std_logic;
\tcass_read   : in  std_logic;

\t-- VDAC4 (14.11.2026): SID синтезирует ESP. Запись — наружу, чтение обратно — ответ sid_rb верхнего модуля.
\tsid_wr_o    : out std_logic;                     -- запись в регистр SID (импульс такта clk32)
\tsid_num_o   : out std_logic;                     -- 0 — SID 1, 1 — SID 2 (второй по sid_mode)
\tsid_addr_o  : out unsigned(4 downto 0);
\tsid_data_o  : out unsigned(7 downto 0);
\tsid_cs_o    : out std_logic_vector(1 downto 0);  -- выбор для чтения: [0] SID 1, [1] SID 2 (как cs sid_top)
\tsid_ce_o    : out std_logic;                     -- такт SID 1 МГц (enableSid)
\tsid_reset_o : out std_logic;
\tsid_potx_o  : out std_logic_vector(7 downto 0);  -- POT X/Y SID 1 (джойстики-манипуляторы)
\tsid_poty_o  : out std_logic_vector(7 downto 0);
\tsid_rd_i    : in  unsigned(7 downto 0);          -- что читает процессор из SID
\t-- VDAC4: точка VIC-II для c64_video
\tvic_color_o : out unsigned(3 downto 0);
\tvic_pix_o   : out std_logic;                     -- строб точки (enablePixel)
\tvic_x_o     : out unsigned(9 downto 0);          -- растр: точка (rasterXDelay) и строка
\tvic_y_o     : out unsigned(8 downto 0)
);
end fpga64_sid_iec;""")

# 2. точка VIC наружу
sub("""\thsync => hSync,
\tvsync => vSync,
\tcolorIndex => vicColorIndex,
""", """\thsync => hSync,
\tvsync => vSync,
\tcolorIndex => vicColorIndex,
\tdebugX => vic_x_o,
\tdebugY => vic_y_o,
""")
sub("""c64colors: entity work.fpga64_rgbcolor""", """vic_color_o <= vicColorIndex;
vic_pix_o <= enablePixel;

c64colors: entity work.fpga64_rgbcolor""")

# 3. окно моста и на стоянке машины
sub("""\t(sysCycle >= CYCLE_EXT4 and sysCycle <= CYCLE_EXT7 and rfsh_cycle /= "00")
\telse '0';""", """\t(sysCycle >= CYCLE_EXT4 and sysCycle <= CYCLE_EXT7 and rfsh_cycle /= "00") or
\t(sysEnable = '0' and preCycle >= CYCLE_EXT0 and preCycle <= CYCLE_EXT3)   -- VDAC4: мост ESP на стоянке
\telse '0';""")

# 4. SID — на ESP: вместо двух вариантов sid_top — выводы наружу
start = src.index(b'-- single SID build')
end = src.index(b'end generate;', src.index(b'-- dual SID build')) + len(b'end generate;')
src = src[:start] + ("""-- VDAC4 (14.11.2026): SID синтезирует ESP по записям в его регистры (c64_snd_events в верхнем модуле).
-- Двойной SID: при sid_mode = 0 обе половины получают одни и те же записи — наружу идёт одна, как SID 1.
sid_wr_o    <= pulseWr_io and (sid_sel_l or sid_sel_r);
sid_num_o   <= not sid_sel_l;
sid_addr_o  <= cpuAddr(4 downto 0);
sid_data_o  <= cpuDo;
sid_cs_o    <= sid_sel_r & sid_sel_l;
sid_ce_o    <= enableSid;
sid_reset_o <= reset;
sid_potx_o  <= pot_x1 and pot_x2;
sid_poty_o  <= pot_y1 and pot_y2;
sid_do      <= sid_rd_i;
audio_l     <= (others => '0');
audio_r     <= (others => '0');""").encode('utf-8').replace(b'\n', NL) + src[end:]

DST.parent.mkdir(parents=True, exist_ok=True)
DST.write_bytes(src)
print('prepare.py:', DST.relative_to(ROOT))


# --- Дисковод 1541 (15.11.2026): c1541_sd C64Nano (Dar, MiST; c1541_logic — Mark McDougall, Stefan Voss) ---
#  5. Стоянка машины. Раз в кадр C64 стоит (подстройка под кадр HDMI, sysEnable = 0). Дисковод должен стоять с ним
#     вместе: быстрые загрузчики передают биты по счёту тактов C64 и 1541. В c1541_logic счётчик фазы стоит при
#     pause, но строб фазы (p2_h_r, p2_h_f) — расшифровка счётчика, и на стоянке он держался бы: процессор 1541
#     выполнял бы команду каждый такт 33 МГц. Стробы — только без pause. В gcr_floppy диск без pause вращался бы
#     дальше, и процессор, стоящий вместе с C64, пропускал бы байты дорожки: счёт битов диска тоже стоит.
#  6. Дополнительные 8 КБ ОЗУ DolphinDOS в дисководе (Gowin_SP_8k, 4 блока BSRAM) не нужны: ПЗУ 1541 обычное,
#     ext_en = 0 — чтение $8000–$9FFF даёт FF, как у Gowin_SP_8k с ce = 0.
#  7. c1541_sd отдаёт наружу дорожку (половинки) и мотор — состояние дисковода для LINK 5C; с ядра 0.5 (22.11.2026) —
#     и «дорожка изменена, в образ ещё не выгружена» (track_modified или идёт выгрузка): C64.ELF ждёт её конца,
#     прежде чем писать образ на карту.
#  8. ПЗУ DOS 1541 (16 КБ) — fpga/core/c1541_rom.v: 8 блоков pROM по 2 КБ, INIT из файла ПЗУ (C64Nano брал его
#     из флеша платы с $200000, у VDAC4 этот флеш — слоты ядер). Файл ПЗУ не публикуется.
ROM1541 = args.rom1541


def patch(name, subs, extra=None):
    global src, NL
    s = ROOT / 'upstream/src/c1541' / name
    src = s.read_bytes()
    NL = b'\r\n' if src.count(b'\r\n') * 2 > src.count(b'\n') else b'\n'
    for old, new in subs:
        sub(old, new)
    d = ROOT / 'fpga/core' / name
    d.write_bytes(src)
    print('prepare.py:', d.relative_to(ROOT))


patch('c1541_logic.vhd', [
    ("""    if count = "00000" then p2_h_r <= '1'; else p2_h_r <='0' ; end if;
    if count = "10000" then p2_h_f <= '1'; else p2_h_f <='0' ; end if;""",
     """    -- VDAC4: на стоянке стробов нет (счётчик стоит, а расшифровка его держалась бы весь простой)
    if count = "00000" and pause = '0' then p2_h_r <= '1'; else p2_h_r <='0' ; end if;
    if count = "10000" and pause = '0' then p2_h_f <= '1'; else p2_h_f <='0' ; end if;"""),
    ("""ram_8kinst :  entity work.Gowin_SP_8k
port map (
    dout => extram_do,
    clk => clk_32M,
    oce => '1',
    ce => ext_en,
    reset => reset,
    wre => extram_wr,
    ad => cpu_a(12 downto 0),
    din => cpu_do
);""", """-- VDAC4: ПЗУ 1541 обычное (ext_en = 0) — ОЗУ DolphinDOS не нужно, 4 блока BSRAM свободны
extram_do <= (others => '1');"""),
])
patch('gcr_floppy.vhd', [
    ("""\tram_ready   : in  std_logic;
\t
\tdbg_sector  : out std_logic_vector(4 downto 0)""", """\tram_ready   : in  std_logic;
\tpause       : in  std_logic := '0';               -- VDAC4: стоянка вместе с C64 — диск не вращается
\t
\tdbg_sector  : out std_logic_vector(4 downto 0)"""),
    ("""\t\tmode_r1 <= mode;

\t\tbit_clk_en <= '0';
\t\traw_bit_clk_en <= '0';
\t\tbyte_n <= '1';
\t\tif (mode_r1 xor mode) = '1' then -- read <-> write change""", """\t\tbit_clk_en <= '0';
\t\traw_bit_clk_en <= '0';
\t\tif pause = '0' then   -- VDAC4: на стоянке счёт битов стоит, byte_n держится
\t\tmode_r1 <= mode;
\t\tbyte_n <= '1';
\t\tif (mode_r1 xor mode) = '1' then -- read <-> write change"""),
    ("""\t\t\t\t\tbyte_n <= '0';
\t\t\t\tend if;
\t\t\tend if;
\t\tend if;
\tend if;
end process;""", """\t\t\t\t\tbyte_n <= '0';
\t\t\t\tend if;
\t\t\tend if;
\t\tend if;
\t\tend if;  -- VDAC4: pause
\tend if;
end process;"""),
])
patch('c1541_sd.vhd', [
    ("""\tled            : out std_logic;
""", """\tled            : out std_logic;
\tdbg_track      : out std_logic_vector(6 downto 0);  -- VDAC4: дорожка (половинки) и мотор — для LINK 5C
\tdbg_mtr        : out std_logic;
\tdbg_dirty      : out std_logic;                     -- VDAC4: дорожка изменена, в образ ещё не выгружена
"""),
    ("""\tram_ready  => not sd_busy,
\t\t
\tdbg_sector  => open""", """\tram_ready  => not sd_busy,
\tpause      => pause,
\t\t
\tdbg_sector  => open"""),
    ("""led <= act;""", """led <= act;
dbg_track <= std_logic_vector(track_num_dbl);
dbg_mtr <= mtr;
dbg_dirty <= '1' when track_modified = '1' or save_track_stage /= to_unsigned(0, save_track_stage'length) else '0';"""),
])

# 8. ПЗУ 1541
if not ROM1541.is_file():
    raise SystemExit(f'prepare.py: нет ПЗУ 1541 {ROM1541} (16 КБ, dos1541-325302-01+901229-05.bin из VICE)')
rom = ROM1541.read_bytes()
if len(rom) != 16384 or rom[0x3FFC:0x3FFE] != b'\xa0\xea':
    raise SystemExit(f'prepare.py: {ROM1541} — не ПЗУ 1541 (16 КБ, сброс $EAA0)')
v = ["// SPDX-License-Identifier: GPL-3.0-or-later",
     "// ПЗУ DOS 1541 (16 КБ, $C000–$FFFF; $8000–$BFFF — зеркало) — создано prepare.py из " + ROM1541.name + ".",
     "// Не публикуется (ПЗУ Commodore). 8 блоков pROM по 2 КБ; INIT_RAM_nn — байты nn*32…nn*32+31, байт 0 — младший.",
     "// Чтение — каждый такт: адрес процессора 1541 стоит с фронта p2_h_f, данные берутся через 16 тактов.",
     "`default_nettype none",
     "module c1541_rom(input wire clk, input wire [13:0] addr, output wire [7:0] q);",
     "reg [2:0] sel=0;",
     "always @(posedge clk) sel<=addr[13:11];",
     "wire [31:0] d [0:7];"]
for b in range(8):
    blk = rom[b * 2048:(b + 1) * 2048]
    inits = ',\n    '.join(f".INIT_RAM_{n:02X}(256'h{blk[n * 32:(n + 1) * 32][::-1].hex().upper()})" for n in range(64))
    v.append(f"pROM #(.READ_MODE(1'b0), .BIT_WIDTH(8), .RESET_MODE(\"SYNC\"),\n    {inits})\n"
             f"  b{b}(.DO(d[{b}]), .CLK(clk), .OCE(1'b1), .CE(1'b1), .RESET(1'b0), .AD({{addr[10:0],3'b000}}));")
v += ["assign q=d[sel][7:0];", "endmodule", "`default_nettype wire", ""]
d = ROOT / 'fpga/core/c1541_rom.v'
d.write_bytes('\n'.join(v).encode('utf-8'))
print('prepare.py:', d.relative_to(ROOT))

#  9. Знаки C64 для меню (15.11.2026): имена в образах D64/T64 — PETSCII, у каталогов «картинки» из графических знаков;
#     меню рисует такие строки шрифтом C64. Знакогенератор машины занят VIC — копия первого набора (прописные и графика,
#     экранные коды 0…127, 1 КБ) из INIT gowin_prom_chargen C64Nano: два pROM по 4 бита (inst_0 — младшая тетрада).
import re
chg = (ROOT / 'upstream/src/gowin_prom/gowin_prom_chargen.vhd').read_text(encoding='utf-8', errors='replace')
nib = []
for inst in ('prom_inst_0: pROM', 'prom_inst_1: pROM'):
    body = chg[chg.index(inst):]
    body = body[:body.index('port map')]
    bits = 0
    for n, h in re.findall(r'INIT_RAM_([0-9A-F]{2}) => X"([0-9A-F]{64})"', body):
        bits |= int(h, 16) << (256 * int(n, 16))
    nib.append([(bits >> (4 * i)) & 15 for i in range(4096)])
font = bytes(nib[0][i] | nib[1][i] << 4 for i in range(1024))
if font[:8] != bytes.fromhex('3c666e6e60623c00'):
    raise SystemExit('prepare.py: знакогенератор C64Nano — не тот (знак @)')
inits = ',\n    '.join(f".INIT_RAM_{n:02X}(256'h{font[n * 32:(n + 1) * 32][::-1].hex().upper()})" for n in range(32))
v = ["// SPDX-License-Identifier: GPL-3.0-or-later",
     "// Знаки C64 для меню (экранные коды 0…127 первого набора: прописные и графика) — создано prepare.py из",
     "// gowin_prom_chargen C64Nano. Адрес {код[6:0], строка[2:0]}, байт — строка знака, бит 7 — левая точка.",
     "`default_nettype none",
     "module c64_osd_chargen(input wire clk, input wire [9:0] addr, output wire [7:0] q);",
     "wire [31:0] d;",
     f"pROM #(.READ_MODE(1'b0), .BIT_WIDTH(8), .RESET_MODE(\"SYNC\"),\n    {inits})\n"
     "  b0(.DO(d), .CLK(clk), .OCE(1'b1), .CE(1'b1), .RESET(1'b0), .AD({1'b0,addr,3'b000}));",
     "assign q=d[7:0];", "endmodule", "`default_nettype wire", ""]
d = ROOT / 'fpga/core/c64_osd_chargen.v'
d.write_bytes('\n'.join(v).encode('utf-8'))
print('prepare.py:', d.relative_to(ROOT))
