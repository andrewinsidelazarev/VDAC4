// SPDX-License-Identifier: Apache-2.0
// Стенд блока растяжки fpga/pc_scaler.sv (24.12.2026).
//
// Вместо машины ПК — её упрощённая копия: рисует строку за 800 тактов vclk и ждёт команду v_go, как nano_video
// после правки tools/prepare.py. Цвет каждой точки — число от номера строки и номера точки, поэтому стенд сам
// считает, что должно получиться в каждой точке кадра 1280×720, и сверяет с выходом блока. Любая ошибка в
// расписании (строка не готова к сроку или затёрта, пока ещё нужна) даёт неверный цвет.
//
// Параметры: LINES — строк в картинке (400, 350, 480); READY — когда «данные строки подкачаны»:
// 0 — сразу, 1 — никогда (блок рисует только к сроку), 2 — с задержкой до 60 мкс; PH — сдвиг такта vclk, нс.
`timescale 1ns / 1ps
module tb_scaler;
    parameter LINES = 400;
    parameter READY = 0;
    parameter real PH = 0.0;
    reg hclk = 0, vclk = 0, hrun = 0;
    always #6.734 hclk = ~hclk;                       // 74,25 МГц
    initial begin #(PH); forever #13.468 vclk = ~vclk; end   // 37,125 МГц

    // цвет точки картинки: 6 бит на канал
    function [17:0] color(input [9:0] row, input [9:0] px);
        color = {row[5:0] ^ px[9:4], px[5:0], row[8:3] ^ {px[0], px[1], px[2], px[3], px[4], px[5]}};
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
        if (x == 0) late <= $urandom_range(0, 2200);                      // до 60 мкс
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
    pc_scaler dut(.vclk(vclk), .v_rgb(v_rgb), .v_de(v_de), .v_y(y), .v_ny(next_y), .v_lines(v_end),
        .v_wait(v_wait), .v_ready(v_ready), .v_go(v_go),
        .hclk(hclk), .hrun(hrun), .o_rgb(o_rgb), .o_de(o_de), .o_hs(o_hs), .o_vs(o_vs));

    // --- сверка ---
    localparam [11:0] STEP = LINES == 480 ? 12'd2731 : LINES == 350 ? 12'd1991 : 12'd2276;
    integer k = 0, px = 0, frames = 0, bad = 0, checked = 0, lines_in_frame = 0, ch;
    reg     de_q = 0, vs_q = 0;
    reg [20:0] pos;
    reg [8:0]  ra, rb;
    reg [3:0]  w;
    reg [17:0] ca, cb;
    reg [7:0]  a8, b8, want, got;
    reg signed [13:0] t;
    always @(posedge hclk) begin
        de_q <= o_de; vs_q <= o_vs;
        if (o_de) begin
            if (frames >= 2) begin                    // первый кадр — разгон: положение строк ещё не выставлено
                pos = k * STEP; ra = pos[20:12]; w = pos[11:8];
                rb = ra + 1 >= LINES ? ra : ra + 9'd1;
                ca = color({1'b0, ra}, px[10:1]); cb = color({1'b0, rb}, px[10:1]);
                for (ch = 0; ch < 3; ch = ch + 1) begin
                    a8 = {ca[ch * 6 +: 6], ca[ch * 6 + 4 +: 2]}; b8 = {cb[ch * 6 +: 6], cb[ch * 6 + 4 +: 2]};
                    t = ($signed({1'b0, b8}) - $signed({1'b0, a8})) * $signed({1'b0, w}) + 14'sd8;
                    want = a8 + t[11:4];
                    got = o_rgb[ch * 8 +: 8];
                    if (got !== want) begin
                        bad = bad + 1;
                        if (bad <= 6) $display("  не тот цвет: кадр %0d строка %0d точка %0d канал %0d: %0d, должно быть %0d", frames, k, px, ch, got, want);
                    end
                end
                checked = checked + 1;
            end
            px = px + 1;
        end
        if (de_q && !o_de) begin
            if (frames >= 1 && px != 1280) begin bad = bad + 1; if (bad <= 6) $display("  в строке %0d точек %0d", k, px); end
            k = k + 1; px = 0;
        end
        if (o_vs && !vs_q) begin
            if (frames >= 1 && k != 720) begin bad = bad + 1; $display("  в кадре строк %0d", k); end
            frames = frames + 1; k = 0;
            if (frames == 4) begin
                $display("строк картинки %0d, готовность %0d, сдвиг %0.1f нс: сверено точек %0d, ошибок %0d", LINES, READY, PH, checked, bad);
                if (bad == 0 && checked == 2 * 1280 * 720) $display("PASS tb_scaler"); else $display("FAIL tb_scaler");
                $finish;
            end
        end
    end
    initial begin #400 hrun = 1; end
    initial begin #200_000_000 $display("FAIL tb_scaler: время вышло, кадров %0d", frames); $finish; end
endmodule
