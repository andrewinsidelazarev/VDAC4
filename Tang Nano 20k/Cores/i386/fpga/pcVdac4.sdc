# ПК 386 VDAC4 (22.12.2026). SDRAM (66 МГц) и процессор (33 МГц) — одна ФАПЧ (CLKOUT, CLKOUTD /2, фронты
# совпадают): переходы между ними считаются. HDMI, LINK и BL616 — свои домены.
# 24.12.2026: HDMI 1280x720 — hclk5 371,25 МГц, hclk 74,25 МГц; vclk 37,125 МГц — такт, в котором машина рисует
# строки. vclk и hclk — от одной ФАПЧ, но делители разные и фронты не привязаны: между ними только память строк
# и сигналы через два триггера (fpga/pc_scaler.sv), поэтому это отдельные группы.
create_clock -name clk_27m -period 37.037 [get_ports {clk_27m}]
create_generated_clock -name clk66 -source [get_ports {clk_27m}] -multiply_by 22 -divide_by 9 [get_pins {pll_sys/rpll_inst/CLKOUT}]
create_generated_clock -name clk33 -source [get_pins {pll_sys/rpll_inst/CLKOUT}] -divide_by 2 [get_pins {pll_sys/rpll_inst/CLKOUTD}]
# Настоящий период hclk5 — 2,6936 нс (371,25 МГц), такт точек hclk — 74,25 МГц. Здесь задано строже: 2,5 нс, то есть
# 80 МГц на точку. Так у путей такта точек остаётся запас около 1 нс (24.12.2026): при запасе 0,015 нс картинка под
# нагрузкой процессора портилась, хотя отчёт о времени был чист.
create_clock -name hclk5 -period 2.5 [get_pins {pll_hdmi/rpll_inst/CLKOUT}]
create_generated_clock -name vclk -source [get_pins {pll_hdmi/rpll_inst/CLKOUT}] -divide_by 10 [get_pins {pll_hdmi/rpll_inst/CLKOUTD}]
create_generated_clock -name hclk -source [get_pins {pll_hdmi/rpll_inst/CLKOUT}] -divide_by 5 [get_pins {div5/CLKOUT}]
create_clock -name link_sck -period 25.000 [get_ports {link_sck}]
create_clock -name cp_sck -period 33.333 [get_ports {cp_sck}]
set_clock_groups -asynchronous -group [get_clocks {clk66 clk33}] -group [get_clocks {hclk hclk5}] -group [get_clocks {vclk}] -group [get_clocks {link_sck}] -group [get_clocks {cp_sck}]
set_false_path -from [get_ports {link_cs_n link_io[*] cp_cs_n cp_mosi btn[*] m_sel}]
report_timing -setup -max_paths 40
report_timing -hold -max_paths 20
