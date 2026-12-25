// Стенд HDMI 720p60 / 720p50 (VDAC4 0.12), верх для Verilator; проверки — в hdmi_720p_test.cpp.
//  ref60, ref50 — исходный модуль hdmi с кодами 4 и 19 (развёртки CEA-861, по которым работают все мониторы);
//  dut60 — наш hdmi_720p, 60 Гц; dut50 — он же, но с первого кадра 50 Гц (hdmi_720p_50: копия в стадии, где
//  начальное значение fifty_now — 1); live — он же, развёртку переключает сценарий.
module hdmi_720p_test(
    input clk_pixel, input clk_audio, input live_fifty, input [23:0] rgb, input [15:0] sample,
    output same60, same50,
    output [10:0] live_cx, output [9:0] live_cy, output live_hs, live_vs, live_50, output [7:0] live_vic
);
    wire [15:0] audio [1:0];
    assign audio[0] = sample, audio[1] = ~sample;
    wire [10:0] cx60, cxa, cxb; wire [11:0] cx50; wire [9:0] cy60, cya, cy50, cyb;
`define COMMON .clk_pixel_x5(1'b0), .clk_pixel(clk_pixel), .clk_audio(clk_audio), .reset(1'b0), .rgb(rgb), .audio_sample_word(audio)
`define PAR .DVI_OUTPUT(0), .VIDEO_REFRESH_RATE(R), .IT_CONTENT(1), .AUDIO_RATE(48000), .AUDIO_BIT_WIDTH(16)
    localparam real R = 60.0;
    hdmi #(.VIDEO_ID_CODE(4), `PAR) ref60(`COMMON, .cx(cx60), .cy(cy60));
    hdmi #(.VIDEO_ID_CODE(19), `PAR) ref50(`COMMON, .cx(cx50), .cy(cy50));
    hdmi_720p #(.VIDEO_ID_CODE(4), `PAR) dut60(`COMMON, .cx(cxa), .cy(cya), .fifty(1'b0));
    hdmi_720p_50 #(.VIDEO_ID_CODE(4), `PAR) dut50(`COMMON, .cx(cxb), .cy(cyb), .fifty(1'b1));
    hdmi_720p #(.VIDEO_ID_CODE(4), `PAR) live(`COMMON, .cx(live_cx), .cy(live_cy), .fifty(live_fifty), .fifty_now(live_50));
    assign same60 = cxa == cx60 && cya == cy60 && dut60.tmds_internal[0] == ref60.tmds_internal[0] &&
        dut60.tmds_internal[1] == ref60.tmds_internal[1] && dut60.tmds_internal[2] == ref60.tmds_internal[2];
    assign same50 = {1'b0, cxb} == cx50 && cyb == cy50 && dut50.tmds_internal[0] == ref50.tmds_internal[0] &&
        dut50.tmds_internal[1] == ref50.tmds_internal[1] && dut50.tmds_internal[2] == ref50.tmds_internal[2];
    assign live_hs = live.hsync, live_vs = live.vsync;
    assign live_vic = live.true_hdmi_output.packet_picker.avi_info_frame.packet_bytes[4];
endmodule
