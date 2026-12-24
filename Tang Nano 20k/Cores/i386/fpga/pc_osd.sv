// SPDX-License-Identifier: GPL-3.0-or-later
//
// Меню поверх картинки ПК VDAC4 (22.12.2026): окно с текстом, который пишет ESP (I386.ELF) через LINK.
// Сделано по nes_osd.sv остальных ядер VDAC4 (тот же текст, цвета, подсветка, подложки, разделители, полоса
// хода и тот же шрифт 5×7). Меню рисуется в сетке FW×FH точек. С 24.12.2026 кадр HDMI — 1280×720, сетка меню —
// 640×360, и точка меню занимает 2×2 точки кадра: обвязка подаёт половинные координаты.
//
// Текст: 512 слов (такт clk), строка r — слова r·16…r·16+15, по 4 знака на слово, младший байт — левый знак;
// байт — {цвет[1:0], знак ASCII − 20h [5:0]}; цвет 0 — белый, 1 — жёлтый, 2 — голубой, 3 — серый.
// Знак — ячейка 8×10 пикселей; окно COLS×ROWS знаков по центру кадра.
//   sel       — строка с подсветкой (вне 0…ROWS−1 — нет);
//   band_rows — строки на подложке (шапка, строка состояния);
//   rule_rows — строки с тонким разделителем;
//   bar_cfg   — полоса хода {вкл[31], строка[30:26], столбец[25:20], столбцов[19:14], заполнено пикселей[9:0]}.
//
// Вход — координаты видимой точки cx, cy (их считает обвязка по сигналу de) и такт начала строки line.
// Выходы относятся к точке, поданной три такта назад: обвязка на столько же задерживает картинку.
`default_nettype none
module pc_osd #(
    parameter FW = 640, FH = 480,                // сетка меню, точек
    parameter COLS = 56, ROWS = 30,
    parameter PAD = 8,                           // поле от рамки до текста
    parameter WW = 2 * PAD + COLS * 8 - 3,       // справа нет пустых трёх точек последнего знака
    parameter WH = 2 * PAD + ROWS * 10 - 3,      // снизу — пустых трёх строк последней строки
    parameter WX0 = (FW - WW) / 2, WY0 = (FH - WH) / 2
) (
    input  wire        clk,                      // такт LINK-регистров (процессора)
    input  wire        wr,
    input  wire [8:0]  wr_addr,
    input  wire [31:0] wr_data,
    input  wire        show,
    input  wire [5:0]  sel,
    input  wire [29:0] band_rows, rule_rows,
    input  wire [31:0] bar_cfg,
    input  wire        clk_pixel,
    input  wire [9:0]  cx, cy,                   // видимая точка
    input  wire        line,                     // такт: первая точка строки cy
    input  wire        frame,                    // такт: кадр кончился (значения меню берутся с нового кадра)
    output reg         box = 0,                  // точка внутри окна: картинку затемнить
    output reg         hl = 0,                   // точка на подсвеченной строке
    output reg         band = 0,                 // точка на строке-подложке
    output reg         text = 0,                 // точка знака, рамки, разделителя, полосы
    output reg  [23:0] text_rgb = 0
);
    localparam TX0 = WX0 + PAD, TY0 = WY0 + PAD;
    localparam [23:0] C_BORDER = 24'h7890D0;
    localparam [23:0] C_RULE = 24'h3E5A9C;       // разделители и рамка полосы хода
    localparam [23:0] C_BAR = 24'h70E0FF;        // заполненная часть полосы хода

    reg [31:0] tram [0:511] /* synthesis syn_ramstyle = "block_ram" */;
    always @(posedge clk) if (wr) tram[wr_addr] <= wr_data;

    // Значения меню приходят из другого такта: берём их с начала кадра, когда два снятых подряд равны.
    reg [1:0]  show_sync = 0;
    reg [5:0]  sel_a = 63, sel_b = 63, sel_row = 63;
    reg        on = 0;
    reg [29:0] band_a = 0, band_b = 0, band_r = 0, rule_a = 0, rule_b = 0, rule_r = 0;
    reg [31:0] bar_a = 0, bar_b = 0;
    reg        bar_on = 0;
    reg [4:0]  bar_row = 0;
    reg [9:0]  bar_x0 = 0, bar_x1 = 0, bar_end = 0;   // рамка [x0, x1), заполнено — до bar_end
    wire [9:0] cfg_x0 = TX0 + {1'b0, bar_b[25:20], 3'b0};
    wire [9:0] cfg_x1 = cfg_x0 + {1'b0, bar_b[19:14], 3'b0} - 10'd3;
    wire [9:0] cfg_end = cfg_x0 + 10'd2 + bar_b[9:0];
    always @(posedge clk_pixel) begin
        show_sync <= {show_sync[0], show};
        sel_a <= sel; sel_b <= sel_a;
        band_a <= band_rows; band_b <= band_a;
        rule_a <= rule_rows; rule_b <= rule_a;
        bar_a <= bar_cfg; bar_b <= bar_a;
        if (frame) begin
            on <= show_sync[1];
            sel_row <= sel_b;
            if (band_a == band_b) band_r <= band_b;
            if (rule_a == rule_b) rule_r <= rule_b;
            if (bar_a == bar_b) begin
                bar_on  <= bar_b[31] && bar_b[19:14] >= 6'd2;
                bar_row <= bar_b[30:26];
                bar_x0  <= cfg_x0;
                bar_x1  <= cfg_x1;
                bar_end <= cfg_end > cfg_x1 - 10'd2 ? cfg_x1 - 10'd2 : cfg_end;
            end
        end
    end

    // Строка текста и строка рисунка знака: счётчики идут по строкам кадра (деления на 10 нет).
    reg [3:0] yf = 0;
    reg [4:0] yr = 0;
    reg       yin = 0;
    always @(posedge clk_pixel) if (line) begin
        if (cy == TY0) begin yf <= 0; yr <= 0; yin <= 1; end
        else if (yin) begin
            if (yf != 9) yf <= yf + 1'b1;
            else begin
                yf <= 0;
                if (yr == ROWS - 1) yin <= 0; else yr <= yr + 1'b1;
            end
        end
        if (cy == 0) yin <= 0;
    end
    // строка, действующая для точек этой строки кадра: счётчики меняются на её первой точке
    wire        first = line && cy == TY0;
    wire [3:0]  yf_n = first ? 4'd0 : (line && yin) ? (yf != 9 ? yf + 4'd1 : 4'd0) : yf;
    wire [4:0]  yr_n = first ? 5'd0 : (line && yin && yf == 9 && yr != ROWS - 1) ? yr + 5'd1 : yr;
    wire        yin_n = first ? 1'b1 : (line && yin && yf == 9 && yr == ROWS - 1) ? 1'b0 : (cy == 0 ? 1'b0 : yin);
    // Столбец: вычитание постоянной
    wire [9:0]  tx = cx - TX0;
    wire        xin = cx >= TX0 && cx < TX0 + COLS * 8;
    wire [5:0]  xc = tx[8:3];
    wire [2:0]  xf = tx[2:0];

    // 1: слово текста, окно и рамка
    reg [31:0] word = 0;
    always @(posedge clk_pixel) word <= tram[{yr_n, xc[5:2]}];
    wire in_box  = cx >= WX0 && cx < WX0 + WW && cy >= WY0 && cy < WY0 + WH;
    wire edge_px = cx < WX0 + 1 || cx >= WX0 + WW - 1 || cy < WY0 + 1 || cy >= WY0 + WH - 1;
    wire in_line = in_box && !edge_px && yin_n && cx >= TX0 - 2 && cx < TX0 + COLS * 8 - 1;
    wire bar_line = bar_on && yin_n && yr_n == bar_row && cx >= bar_x0 && cx < bar_x1 && yf_n <= 7;
    reg a_box = 0, a_border = 0, a_on = 0, a_hl = 0, a_band = 0, a_rule = 0, a_bar_edge = 0, a_bar_fill = 0;
    reg [1:0] a_sub = 0;
    reg [2:0] a_xf = 0, a_yf = 0;
    always @(posedge clk_pixel) begin
        a_box      <= in_box;
        a_border   <= in_box && edge_px;
        a_on       <= xin && yin_n && xf < 5 && yf_n < 7;
        a_hl       <= in_line && {1'b0, yr_n} == sel_row;
        a_band     <= in_line && band_r[yr_n];
        a_rule     <= in_line && rule_r[yr_n] && yf_n == 4;
        a_bar_edge <= bar_line && (yf_n == 0 || yf_n == 7 || cx < bar_x0 + 10'd1 || cx >= bar_x1 - 10'd1);
        a_bar_fill <= bar_line && yf_n >= 2 && yf_n <= 5 && cx >= bar_x0 + 10'd2 && cx < bar_end;
        a_sub      <= xc[1:0];
        a_xf       <= xf;
        a_yf       <= yf_n[2:0];
    end

    // 2: знак из слова, строка его рисунка
    wire [31:0] word_sh = word >> {a_sub, 3'b000};
    wire [7:0]  ch_byte = word_sh[7:0];
    wire [4:0]  bits;
    nes_osd_font font_rom(.clk(clk_pixel), .ch(ch_byte[5:0]), .line(a_yf), .bits(bits));
    reg b_box = 0, b_border = 0, b_on = 0, b_hl = 0, b_band = 0, b_rule = 0, b_bar_edge = 0, b_bar_fill = 0;
    reg [1:0] b_color = 0;
    reg [2:0] b_xf = 0;
    always @(posedge clk_pixel) begin
        b_box <= a_box; b_border <= a_border; b_on <= a_on; b_hl <= a_hl; b_band <= a_band; b_rule <= a_rule;
        b_bar_edge <= a_bar_edge; b_bar_fill <= a_bar_fill;
        b_color <= ch_byte[7:6];
        b_xf <= a_xf;
    end

    // 3: точка
    wire dot = b_on && bits[3'd4 - b_xf];
    always @(posedge clk_pixel) begin
        box  <= on && b_box;
        hl   <= on && b_hl;
        band <= on && b_band;
        text <= on && (b_border || b_rule || b_bar_edge || b_bar_fill || (b_box && dot));
        text_rgb <= b_border ? C_BORDER : b_bar_fill ? C_BAR : (b_bar_edge || b_rule) ? C_RULE :
                    b_color == 0 ? 24'hFFFFFF : b_color == 1 ? 24'hFFD040 :
                    b_color == 2 ? 24'h70E0FF : 24'h909090;
    end
endmodule
`default_nettype wire
