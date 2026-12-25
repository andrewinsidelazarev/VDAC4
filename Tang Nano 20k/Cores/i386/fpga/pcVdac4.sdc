# ПК 386 VDAC4 (22.12.2026). SDRAM и процессор — одна ФАПЧ (CLKOUT, CLKOUTD /2, фронты совпадают): переходы
# между ними считаются. HDMI, LINK и BL616 — свои домены.
# 0.13. HDMI 720x480, hclk5 135 МГц, hclk 27 МГц, vclk 33,75 МГц.
# Память 61,875 МГц, процессор 30,9375 МГц.
# их знают сценарии проверки сборок. vclk и hclk — от одной ФАПЧ, но делители разные и фронты не привязаны: между ними только память строк
# и сигналы через два триггера (fpga/pc_scaler.sv), поэтому это отдельные группы.
create_clock -name clk_27m -period 37.037 [get_ports {clk_27m}]
# Опора ФАПЧ памяти — такт vclk (fpga/pc_pll.v). Такт памяти задан своим настоящим периодом, а не выведен из hclk5:
# период hclk5 ниже задан строже настоящего, и процессору достался бы такой же лишний запрос.
create_clock -name clk66 -period 16.161 [get_pins {pll_sys/rpll_inst/CLKOUT}]
create_generated_clock -name clk33 -source [get_pins {pll_sys/rpll_inst/CLKOUT}] -divide_by 2 [get_pins {pll_sys/rpll_inst/CLKOUTD}]
# hclk5 135 МГц (7,407 нс), для запаса проверяем при 7 нс.
create_clock -name hclk5 -period 7.0 [get_pins {pll_hdmi/rpll_inst/CLKOUT}]
create_generated_clock -name vclk -source [get_pins {pll_hdmi/rpll_inst/CLKOUT}] -divide_by 4 [get_pins {pll_hdmi/rpll_inst/CLKOUTD}]
# Делитель на 5 держит hclk высоким три такта hclk5 и низким два (модель CLKDIV из библиотеки Gowin): заполнение 60 %.
create_generated_clock -name hclk -source [get_pins {pll_hdmi/rpll_inst/CLKOUT}] -divide_by 5 -duty_cycle 60 [get_pins {div5/CLKOUT}]
create_clock -name link_sck -period 25.000 [get_ports {link_sck}]
create_clock -name cp_sck -period 33.333 [get_ports {cp_sck}]
set_clock_groups -asynchronous -group [get_clocks {clk66 clk33}] -group [get_clocks {hclk hclk5}] -group [get_clocks {vclk}] -group [get_clocks {link_sck}] -group [get_clocks {cp_sck}]
# Сброс сериализаторов HDMI (fpga/pc_hdmi_start.sv, 24.12.2026): снимается по спаду hclk, ловит его быстрый такт hclk5.
# Отчёт этот путь верно посчитать не может: он не знает, сколько hclk5 едет до делителя, и требует успеть ещё и к спаду
# hclk5, который здесь ни при чём. Поэтому путь исключён, а проверяет его tools/hdmi_reset.py — по файлу задержек каждой
# сборки. Других путей hclk → hclk5 в ядре нет.
set_false_path -from [get_clocks {hclk}] -to [get_clocks {hclk5}]
set_false_path -from [get_ports {link_cs_n link_io[*] cp_cs_n cp_mosi btn[*] m_sel}]
report_timing -setup -max_paths 40
report_timing -hold -max_paths 20
