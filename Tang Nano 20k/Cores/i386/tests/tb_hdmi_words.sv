// SPDX-License-Identifier: Apache-2.0
// Первые два импульса в гашении, AVI и активные строки на входе OSER10.
// Все три канала сравниваем с обычным кодером, фазы проверяем отдельно.
`timescale 1ns/1ps
module tb_hdmi_words;
    reg clk = 0, reset_n = 0;
    always #18.519 clk = !clk;
    reg [23:0] rgb = 0;
    reg de = 0, hs = 1, vs = 1;
    wire [9:0] b, g, r, rb, rg, rr;
    hdmi_tx #(.SHORT_TMDS(1), .HS_HIGH(0), .VS_HIGH(0), .VIC(2), .VIC_ALT(2), .PIC_AR(1)) dut (
        .pixel_clk(clk), .reset_n(reset_n), .vic_alt(1'b0),
        .r(rgb[23:16]), .g(rgb[15:8]), .b(rgb[7:0]), .de(de), .hs(hs), .vs(vs),
        .tmds_blue(b), .tmds_green(g), .tmds_red(r));
    hdmi_tx #(.SHORT_TMDS(0), .HS_HIGH(0), .VS_HIGH(0), .VIC(2), .VIC_ALT(2), .PIC_AR(1)) reference (
        .pixel_clk(clk), .reset_n(reset_n), .vic_alt(1'b0),
        .r(rgb[23:16]), .g(rgb[15:8]), .b(rgb[7:0]), .de(de), .hs(hs), .vs(vs),
        .tmds_blue(rb), .tmds_green(rg), .tmds_red(rr));

    integer i, x, y, t, words = 0, errors = 0;
    localparam [9:0] C0 = 10'h354, C1 = 10'h0ab, C2 = 10'h154, C3 = 10'h2ab;
    localparam [9:0] GB = 10'h133, VG = 10'h2cc, DG = 10'h271;
    task automatic check(input logic ok);
        if (ok !== 1'b1) begin
            errors = errors + 1;
            if (errors <= 5) $display("TMDS t=%0d B/G/R=%03h/%03h/%03h", t,b,g,r);
        end
    endtask

    // Независимое декодирование пакета после TMDS. Младший бит TERC4
    // каналов 1 и 2 несёт чётные и нечётные биты подпакета 0.
    // Остальные три подпакета (включая их контрольные биты) равны нулю.
    reg [31:0] header = 0;
    reg [63:0] payload = 0;
    integer packet_sum = 0, j, packets = 0;
    initial begin
        repeat (20) @(negedge clk);
        reset_n = 1;
        // Начало отсчёта — первый фронт HS+VS. До строки изображения 36 строк
        // и 122 точки. Длинные серии одинакового цвета и смены всех битов.
        for (i = 0; i < 47*858 + 11; i = i+1) begin
            x = i % 858; y = i / 858;
            hs = x >= 62; vs = y >= 6; de = y >= 36 && x >= 122 && x < 842;
            case (y)
                36: rgb = 24'hffffff;
                37: rgb = 24'h000000;
                38: rgb = {24{x[0]}};
                39: rgb = {x[7:0], ~x[7:0], x[7:0]};
                default: rgb = $urandom;
            endcase
            @(negedge clk);
            // Сравнение после обновления регистров, включая такт приёма точки.
            t = i - 10;
            if (t >= 0) begin
                check({b,g,r} == {rb,rg,rr});
                x = t % 858; y = t / 858;
                if (y == 0 && x >= 63 && x < 107) begin
                    if (x < 71) check({b,g,r} == {C1,C1,C1});
                    else if (x < 73 || x >= 105) check({b,g,r} == {DG,GB,GB});
                    else begin
                        // Заголовок в бите 2, первый символ с нулевым битом 3.
                        if (x == 73) check(b == 10'h263 || b == 10'h11e);
                        else check(b == 10'h139 || b == 10'h271);
                        check((g == 10'h29c || g == 10'h263) && (r == 10'h29c || r == 10'h263));
                        header[x-73] = b == 10'h11e || b == 10'h271;
                        payload[2*(x-73)] = g == 10'h263;
                        payload[2*(x-73)+1] = r == 10'h263;
                        if (x == 104) begin
                            // Старшие байты — остатки полиномиального деления
                            // на x^8+x^7+x^6+1, отдельно от реализации передатчика.
                            check(header == 32'he40d0282);
                            check(payload == 64'h1c000002881812bb);
                            for (j=0; j<3; j=j+1) packet_sum = packet_sum + header[j*8+:8];
                            for (j=0; j<7; j=j+1) packet_sum = packet_sum + payload[j*8+:8];
                            check(packet_sum[7:0] == 0);
                            $display("AVI %08h %016h checksum %02h",header,payload,packet_sum[7:0]);
                            packets = packets+1;
                        end
                    end
                end else if (y >= 36 && x >= 112 && x < 122) begin
                    if (x < 120) check({b,g,r} == {C3,C1,C0});
                    else check({b,g,r} == {VG,GB,VG});
                end else if (y < 36 || x < 122 || x >= 842) begin
                    check(b == (y < 6 ? (x < 62 ? C0 : C1) : (x < 62 ? C2 : C3)));
                    check(g == C0 && r == C0);
                end else words = words + 1;
            end
        end
        if (!errors && words == 11*720 && packets == 1) $display("PASS tb_hdmi_words: %0d pixels, AVI and sync",words);
        else $display("FAIL tb_hdmi_words: errors=%0d words=%0d",errors,words);
        $finish;
    end
endmodule
