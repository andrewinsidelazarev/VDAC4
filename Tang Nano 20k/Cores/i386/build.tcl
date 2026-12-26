# ПК 386 на VDAC4: сборка Gowin.
# Сборка идёт в плоской копии исходников (все файлы в одной папке): так таблицы $readmemh и вставки `include
# находятся без путей. Копию делает tools/stage.py ПАПКА (путь без пробелов и русских букв), затем в ней:
#   gw_sh build.tcl
set_device GW2AR-LV18QN88C8/I7 -device_version C
# процессор z386 в правке автора Nano386 и его блоки (создаёт tools/prepare.py)
foreach f {z386_pkg.sv alu.sv alu_alt.sv biu.sv decoder.sv dsp_mul.sv l1_cache.sv l1_icache.sv paging_tlb.sv
           paging_unit.sv paging_walker.sv prefetch.sv protection.sv segmentation_unit.sv ucode_rom.sv z386.sv
           nano_vga_regs.sv nano_video.sv nano_pit0.sv nano_pic.sv nano_audio.sv pc_core.sv} {
    add_file $f
}
# своё: диспетчер портов, память, LINK, растяжка картинки до кадра 480p, обвязка VDAC4
foreach f {pc_iodisp.sv pc_sdram.sv pc_opl_stub.sv nes_osd_font.sv pc_osd.sv pc_scaler.sv tmds_encoder.sv hdmi_tx.sv next_qspi.sv fb_sdspi.sv pc_link.sv
           cp_spi.sv next_cp.sv next_evo_reset.sv pc_pll.v pc_pll_hdmi.v pc_hdmi_start.sv pc_vdac4.sv pcVdac4.cst pcVdac4.sdc} {
    add_file $f
}
set_option -synthesis_tool gowinsynthesis
set_option -output_base_name pcVdac4
set_option -top_module pc_vdac4
set_option -verilog_std sysv2017
set_option -include_path [pwd]
set_option -rw_check_on_ram 1
set_option -ireg_in_iob 1
set_option -oreg_in_iob 1
set_option -ioreg_in_iob 1
set_option -use_mspi_as_gpio 0
set_option -use_sspi_as_gpio 1
set_option -user_code 0x56443408
set_option -multi_boot 1
set_option -place_option 1
set_option -route_option 0
set_option -correct_hold_violation 1
set_option -gen_text_timing_rpt 1
# задержки цепей и ячеек после разводки: по ним tools/sdram_pins.py считает запасы на выводах памяти
set_option -gen_sdf 1
run all
