# ПК 386 VDAC4 (22.12.2026). SDRAM (66 МГц) и процессор (33 МГц) — одна ФАПЧ (CLKOUT, CLKOUTD /2, фронты
# совпадают): переходы между ними считаются. HDMI, LINK и BL616 — свои домены.
create_clock -name clk_27m -period 37.037 [get_ports {clk_27m}]
create_generated_clock -name clk66 -source [get_ports {clk_27m}] -multiply_by 22 -divide_by 9 [get_pins {pll_sys/rpll_inst/CLKOUT}]
create_generated_clock -name clk33 -source [get_pins {pll_sys/rpll_inst/CLKOUT}] -divide_by 2 [get_pins {pll_sys/rpll_inst/CLKOUTD}]
create_clock -name hclk5 -period 7.9365 [get_pins {pll_hdmi/rpll_inst/CLKOUT}]
create_generated_clock -name hclk -source [get_pins {pll_hdmi/rpll_inst/CLKOUT}] -divide_by 5 [get_pins {div5/CLKOUT}]
create_clock -name link_sck -period 25.000 [get_ports {link_sck}]
create_clock -name cp_sck -period 33.333 [get_ports {cp_sck}]
set_clock_groups -asynchronous -group [get_clocks {clk66 clk33}] -group [get_clocks {hclk hclk5}] -group [get_clocks {link_sck}] -group [get_clocks {cp_sck}]
set_false_path -from [get_ports {link_cs_n link_io[*] cp_cs_n cp_mosi btn[*] m_sel}]
report_timing -setup -max_paths 40
report_timing -hold -max_paths 20
