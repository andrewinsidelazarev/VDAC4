// SPDX-License-Identifier: Apache-2.0
// На входе 640×480 с инверсией каждого пикселя по обеим осям.
// После 95% защита от муара должна давать однородное поле 608×456.
// Для RGB666 среднее 0 и 63 после округления даёт 32, т.е. 130 в RGB888.
`timescale 1ns / 1ps
module tb_checker_hdmi;
    localparam LINES = 480;
    parameter READY = 0;
    parameter real PH = 0.0;
    reg hclk = 0, vclk = 0, hrun = 0;
    always #18.519 hclk = ~hclk;                       // 27 МГц
    initial begin #(PH); forever #14.815 vclk = ~vclk; end   // 33,75 МГц

    // цвет точки картинки: 6 бит на канал
    function [17:0] color(input [9:0] row, input [9:0] px);
        color = {18{row[0] ^ px[0]}};
    endfunction

    // --- упрощённая машина ---
    reg [10:0] x = 0;
    reg [9:0]  y = 0, v_end = LINES;
    reg        go1 = 0, go2 = 0, go_seen = 0, v_wait = 0, v_ready = 0;
    wire       v_go;
    wire       go_pend = go2 != go_seen;
    wire [9:0] next_y = (y >= v_end + 11) ? 10'd0 : y + 10'd1;
    reg [3:0]  de_p = 0;
    reg [9:0]  xp [0:3];
    reg [23:0] v_rgb = 0;
    reg        v_de = 0;
    integer    since = 0, late = 0;
    wire [17:0] c = color(y, xp[3]);
    always @(posedge vclk) begin
        go1 <= v_go; go2 <= go1;
        v_wait <= x == 799 && !go_pend;
        since <= x == 799 ? since + 1 : 0;
        if (x == 0) late <= $urandom_range(0, 2025);                      // до 60 мкс
        v_ready <= READY == 0 ? 1'b1 : READY == 1 ? 1'b0 : since > late;
        if (x >= 799) begin
            if (go_pend) begin x <= 0; y <= next_y; go_seen <= go2; end
        end else x <= x + 1;
        de_p <= {de_p[2:0], x < 640 && y < v_end};
        xp[0] <= x[9:0]; xp[1] <= xp[0]; xp[2] <= xp[1]; xp[3] <= xp[2];
        v_de <= de_p[3];
        v_rgb <= de_p[3] ? {c[17:12], c[17:16], c[11:6], c[11:10], c[5:0], c[5:4]} : 24'd0;
    end

    wire [23:0] o_rgb;
    wire        o_de, o_hs, o_vs;
    reg fit_request=1;
    pc_scaler dut(.fit_request(fit_request), .vclk(vclk), .v_rgb(v_rgb), .v_de(v_de), .v_y(y), .v_ny(next_y), .v_lines(v_end),
        .v_wait(v_wait), .v_ready(v_ready), .v_go(v_go),
        .hclk(hclk), .hrun(hrun), .o_rgb(o_rgb), .o_de(o_de), .o_hs(o_hs), .o_vs(o_vs));


    wire [9:0] b, g, r;
    hdmi_tx #(.HDMI(1), .SHORT_TMDS(1), .HS_HIGH(0), .VS_HIGH(0),
              .VIC(2), .VIC_ALT(2), .PIC_AR(1)) tx(
        .pixel_clk(hclk), .reset_n(hrun), .vic_alt(1'b0),
        .r(o_rgb[23:16]), .g(o_rgb[15:8]), .b(o_rgb[7:0]),
        .de(o_de), .hs(!o_hs), .vs(!o_vs),
        .tmds_blue(b), .tmds_green(g), .tmds_red(r));

    function automatic [7:0] decode(input [9:0] code);
        reg [7:0] d;
        begin
            d = code[7:0] ^ {8{code[9]}};
            decode = {d[7:1] ^ d[6:0] ^ {7{!code[8]}}, d[0]};
        end
    endfunction

    reg [10:0] vs_d = 0;
    reg prev_vs = 0;
    integer tick = -1, frames = 0, col, row, count = 0, bad = 0;
    reg [7:0] expected;
    always @(posedge hclk) begin
        vs_d <= {vs_d[9:0], o_vs};
        prev_vs <= vs_d[10];
        if (vs_d[10] && !prev_vs) begin
            frames = frames+1;
            tick = 0;
            if (frames == 5) begin
                if (!bad && count == 3*720*480) $display("PASS tb_checker_hdmi: %0d pixels, 95/100/95",count);
                else $display("FAIL tb_checker_hdmi: errors=%0d checked=%0d",bad,count);
                $finish;
            end
        end
        // Положение точки от фронта VS. Сигнал DE DUT для отбора не используется.
        if (frames >= 2) begin
            row = tick/858 - 36;
            col = tick%858 - 122;
            if (row >= 0 && row < 480 && col >= 0 && col < 720) begin
                // Переключаем на границе последней строки каждого окна.
                if (frames == 2 && row==467 && col==300) fit_request <= 0;
                if (frames == 3 && row==479 && col==300) fit_request <= 1;
                if (frames == 3) expected = {8{col>=40 && col<680 && (col[0]^row[0])}};
                else expected = col>=56 && col<664 && row>=12 && row<468 ? 8'd130 : 0;
                if (decode(b) !== expected || decode(g) !== expected || decode(r) !== expected) begin
                    if (bad < 3) $display("at %0d,%0d expected %h got %h,%h,%h",col,row,expected,decode(r),decode(g),decode(b));
                    bad = bad+1;
                end
                count = count+1;
            end
        end
        tick = tick+1;
    end
    initial begin #400 hrun = 1; end
    initial begin #100_000_000 $display("FAIL tb_checker_hdmi timeout"); $finish; end
endmodule
