// Верх лёгкого стенда PAL (nes_pal_test.cpp с макросом LIGHT): приставка и темп, память — массив в C++.
module nes_pal_light(
    input clk, reset_nes, clkref, region_pal, hdmi_frame, pace_off, pause_req, output paused_out, pace_taken_out,
    input [31:0] mapper_flags,
    output [21:0] cpumem_addr, ppumem_addr, output cpumem_read, cpumem_write, ppumem_read, ppumem_write,
    input [7:0] cpumem_din, ppumem_din, output [7:0] cpumem_dout, ppumem_dout,
    output [5:0] color, output [8:0] cycle, scanline);
wire ask;
NES nes(.clk(clk), .reset_nes(reset_nes), .cold_reset(1'b0), .pausecore(pause_req), .corepaused(paused_out), .clkref(clkref),
    .pace_ask(ask && !pace_off), .pace_taken(pace_taken_out), .ss_addr(10'b0), .ss_wdata(32'b0), .ss_we(1'b0),
    .sys_type({1'b0, region_pal}), .mapper_flags({32'b0, mapper_flags}), .joypad1_data(5'b1), .joypad2_data(5'b1),
    .fds_busy(1'b0), .fds_eject(1'b0), .diskside(2'b0), .audio_channels(5'b11111), .bram_din(8'b0),
    .cpumem_addr(cpumem_addr), .cpumem_read(cpumem_read), .cpumem_din(cpumem_din), .cpumem_write(cpumem_write), .cpumem_dout(cpumem_dout),
    .ppumem_addr(ppumem_addr), .ppumem_read(ppumem_read), .ppumem_din(ppumem_din), .ppumem_write(ppumem_write), .ppumem_dout(ppumem_dout),
    .color(color), .cycle(cycle), .scanline(scanline), .int_audio(1'b1), .ext_audio(1'b0), .gg(1'b0), .gg_code(129'b0), .gg_reset(1'b0));
nes_pal_pace pace(.clk(clk), .pal(region_pal), .running(!paused_out && !reset_nes), .hdmi_frame(hdmi_frame),
    .scanline(scanline), .taken(pace_taken_out), .ask(ask));
endmodule
