# SPDX-License-Identifier: GPL-3.0-or-later
# Модель C64 VDAC4 (14.11.2026): только синтез машины FPGA64 (VHDL-2008) в netlist Gowin (.vg) — Verilator VHDL не
# читает, а netlist из LUT, триггеров и блоков памяти Gowin он берёт с моделями sim/gowin_prims.v. Остальное ядро
# (sdram8, c64_link, c64_video, звук) модель берёт исходниками. Запуск — sim/run_model.py (папка стадии на E:).
set_device GW2AR-LV18QN88C8/I7 -device_version C
add_file upstream/src/t65/T65_Pack.vhd
add_file upstream/src/t65/T65_ALU.vhd
add_file upstream/src/t65/T65_MCode.vhd
add_file upstream/src/t65/T65.vhd
add_file upstream/src/cpu_6510.vhd
add_file upstream/src/gowin_prom/gowin_prom_basic.vhd
add_file upstream/src/gowin_prom/gowin_prom_chargen.vhd
add_file upstream/src/gowin_sdpb/gowin_sdpb_kernal_8k.vhd
add_file upstream/src/gowin_sp/gowin_sp_cram.vhd
add_file upstream/src/fpga64_buslogic.vhd
add_file upstream/src/fpga64_keyboard.vhd
add_file upstream/src/fpga64_rgbcolor.vhd
add_file upstream/src/video_vicII_656x.vhd
add_file upstream/src/mos6526.v
add_file fpga/core/fpga64_sid_iec.vhd
set_option -synthesis_tool gowinsynthesis
set_option -output_base_name machine
set_option -top_module fpga64_sid_iec
set_option -verilog_std sysv2017
set_option -vhdl_std vhd2008
set_option -rw_check_on_ram 1
run syn
