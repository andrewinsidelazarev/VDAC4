set_device GW2AR-LV18QN88C8/I7 -device_version C
# машина FPGA64 из C64Nano (upstream/src, VHDL-2008) и правка prepare.py (fpga/core)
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
add_file upstream/src/sdram8.v
add_file upstream/src/sid/sid_dac.sv
add_file upstream/src/sid/sid_envelope.sv
add_file upstream/src/sid/sid_voice.sv
add_file fpga/core/fpga64_sid_iec.vhd
# дисковод 1541 (c1541_sd C64Nano; правки и ПЗУ — prepare.py, fpga/core)
add_file upstream/src/c1541/via6522.vhd
add_file upstream/src/c1541/mist_sd_card.sv
add_file upstream/src/gowin_sp/gowin_sp_2k.vhd
add_file upstream/src/gowin_dpb/gowin_dpb_trkbuf.v
add_file upstream/src/gowin_dpb/gowin_dpb_track_buffer_b.v
add_file fpga/core/c1541_logic.vhd
add_file fpga/core/gcr_floppy.vhd
add_file fpga/core/c1541_sd.vhd
add_file fpga/core/c1541_rom.v
add_file fpga/core/c64_osd_chargen.v
# обвязка VDAC4
add_file fpga/sid_rb.sv
add_file fpga/c64_snd_events.sv
add_file fpga/nes_osd_font.sv
add_file fpga/nes_osd.sv
add_file fpga/tmds_encoder.sv
add_file fpga/hdmi_tx.sv
add_file fpga/c64_video.sv
add_file fpga/next_qspi.sv
add_file fpga/fb_sdspi.sv
add_file fpga/c64_link.sv
add_file fpga/cp_spi.sv
add_file fpga/next_cp.sv
add_file fpga/next_evo_reset.sv
add_file fpga/c64_pll.v
add_file fpga/gowin_pll_hdmi.v
add_file fpga/c64_vdac4.sv
add_file fpga/c64Vdac4.cst
add_file fpga/c64Vdac4.sdc

set_option -synthesis_tool gowinsynthesis
set_option -output_base_name c64Vdac4
set_option -top_module c64_vdac4
set_option -verilog_std sysv2017
set_option -vhdl_std vhd2008
set_option -rw_check_on_ram 1
set_option -ireg_in_iob 1
set_option -oreg_in_iob 1
set_option -ioreg_in_iob 1
set_option -use_mspi_as_gpio 0
set_option -use_sspi_as_gpio 1
set_option -user_code 0x56443407
set_option -multi_boot 1
set_option -place_option 2
set_option -route_option 1
set_option -gen_text_timing_rpt 1
# модель sim/run_model.py — по netlist после разводки (netlist синтеза в Gowin Education зашифрован)
set_option -gen_verilog_sim_netlist 1
run all
