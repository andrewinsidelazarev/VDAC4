// SPDX-License-Identifier: GPL-3.0-or-later
// Картинка C64 на HDMI 720p для VDAC4 (14.11.2026) — без кадрового буфера, по образцу md_video ядра MD.
//
// VIC-II пишет строки в кольцо на 64 строки (BSRAM), развёртка 720p читает их. Кадры C64 и HDMI идут в ногу:
// машина на 33 МГц чуть быстрее (PAL — кадр 312 x 63 тактов, 19,06 мс против 20,00; NTSC — 263 x 65, 16,58 мс
// против 16,67), и, дописав первую видимую строку кадра, встаёт целиком — процессор, VIC, CIA, дисковод
// (sync_stall -> pause FPGA64 и 1541), пока развёртка не дойдёт до строки REL (746). Стоянка — около 0,94 мс на
// кадр в PAL и 0,09 мс в NTSC; кадр C64 — 50,00 / 60,00 Гц (настоящий — 50,12 / 59,83). Звук на ESP идёт по
// времени C64, оно на стоянке стоит вместе с машиной.
//
// Видимая часть (как «обычные бордюры» VICE): 384 точки — 40 столбцов текста с бордюром по 32 точки; строки PAL
// 16..287 (272: бордюр 35 и 37), NTSC 27..262 (236: 24 и 12). Текст у этого VIC — с x = 27 (x — debugX, rasterXDelay),
// поэтому окно начинается на XS = 5 точек раньше: последние 5 точек строки растра (x 499..503, у NTSC 515..519 —
// строка у VIC сменилась раньше, в гашении около x 408) — столбцы 0..4 окна, x 0..378 — столбцы 5..383
// (модель sim/, 14.11.2026: было 27 и 37 точек бордюра). Кольцо — номера цвета, 4 бита на точку: 64 x 384 = 24576 точек, шесть блоков BSRAM 4K x 4; палитра —
// на выходе (fpga64_rgbcolor, палитра 0 C64Nano).
//
// Отставание чтения от записи к концу кадра: PAL — до ~41 строки (запись строки 61 мкс, чтение — 2,65 строки
// HDMI по 26,7 мкс), NTSC — до ~17; кольцо — 64 строки.
//
// Масштаб — счётчиками Брезенхэма (как md_video): 384 x 272 / 236 — в окно 4:3 шириной 960/912/864, высотой
// 720/684/648 (размер 100/95/90 %, как SIZE TS-Config); 16:9 — ширина 1280/1216/1152. Окно по центру, вокруг —
// чёрное. Поверх — меню nes_osd.
`default_nettype none
module c64_video(
    // --- домен машины (33 МГц): точка VIC-II ---
    input  wire        clk,
    input  wire        pix,            // строб точки (enablePixel)
    input  wire [9:0]  x,              // растр VIC: точка и строка
    input  wire [8:0]  y,
    input  wire [3:0]  color,
    input  wire        ntsc,           // меняет развёртку (720p60 / 720p50) и окно
    input  wire        blank,          // сброс, загрузка: чёрный экран, без стоянок
    output reg         sync_stall=0,   // машина стоит: VIC дописал первую видимую строку, ждёт развёртку
    output wire        frame_toggle,   // меняется в начале кадра C64 (первая видимая строка) — счётчик кадров LINK
    // --- меню (домен clk_osd) ---
    input  wire        clk_osd,
    input  wire        osd_wr, input wire [8:0] osd_addr, input wire [31:0] osd_data,
    input  wire        osd_show, input wire [5:0] osd_sel,
    input  wire [29:0] osd_band, input wire [29:0] osd_rule, input wire [31:0] osd_bar,
    input  wire [29:0] osd_c64,                  // строки меню шрифтом C64 (имена PETSCII)
    input  wire [2:0]  picture_size,   // [1:0]: 0 — 100 %, 1 — 95 %, 2 — 90 %; [2] — 16:9
    // --- HDMI ---
    input  wire        hclk,           // 74,25 МГц
    input  wire        hclk5,          // 371,25 МГц
    input  wire        hreset,
    output wire        tmds_clk_p, tmds_clk_n,
    output wire [2:0]  tmds_d_p, tmds_d_n,
    output reg         locked=0,       // кадры C64 идут в ногу с развёрткой (домен hclk)
    output reg  [7:0]  hframes=0,      // кадры HDMI — диагностика
    output reg  [1:0]  hres_cnt=0,
    output reg  [1:0]  jump_cnt=0      // кадры C64, опоздавшие к развёртке (стоянка дольше 2 мс)
);
localparam [9:0] SW=10'd384;

// =====================================================================================
// Запись: VIC -> кольцо
// =====================================================================================
reg ntsc_m=0;
wire [8:0] YS=ntsc_m ? 9'd27 : 9'd16;
wire [8:0] SHn=ntsc_m ? 9'd236 : 9'd272;
reg [5:0] wl=0;                 // строка кольца
reg [14:0] wbase=0;             // wl*384
reg [8:0] y_d=0;
reg frame_tog=0, ntsc_frame=0;
reg [14:0] waddr=0;
reg [3:0] wdata=0;
reg wen=0;
wire in_y=y>=YS && y<YS+SHn;
localparam [9:0] XS=10'd5;
wire [9:0] LW=ntsc_m ? 10'd520 : 10'd504;                // точек в строке растра
wire w_in_x=x>=LW-XS || x<SW-XS;
wire [9:0] wx=x>=LW-XS ? x-(LW-XS) : x+XS;               // столбец окна
assign frame_toggle=frame_tog;
always @(posedge clk) begin
    wen<=0;
    if (pix) begin
        y_d<=y;
        if (y!=y_d) begin                                // новая строка растра
            if (y==YS) begin wl<=0; wbase<=0; frame_tog<=~frame_tog; ntsc_frame<=ntsc; end
            else if (y_d>=YS && y_d<YS+SHn) begin wl<=wl+6'd1; wbase<=(wl==6'd63) ? 15'd0 : wbase+15'd384; end
            if (y==9'd0) ntsc_m<=ntsc;                   // окно — на кадр
        end
        if (in_y && w_in_x) begin waddr<=wbase+{5'b0,wx}; wdata<=color; wen<=1; end
    end
end

// Синхронизация: конец первой видимой строки (столбец 384 окна — x 379) — машина встаёт; пуск — смена rel_t (строка REL
// развёртки), пришедшая после начала стоянки. Сброс машины (blank) — без стоянок.
reg rel_t=0;
reg [2:0] rel_s=0;
reg rel_seen=0, l0_done=0;
reg [16:0] stall_n=0;           // тактов машины стоянки (кадр HDMI — 660 000 тактов)
always @(posedge clk) begin
    rel_s<={rel_s[1:0],rel_t};
    if (y==9'd0) l0_done<=0;
    if (blank) begin sync_stall<=0; l0_done<=0; end
    else if (!sync_stall) begin
        if (!l0_done && pix && y==YS && x==SW-XS) begin
            sync_stall<=1; rel_seen<=rel_s[2]; l0_done<=1; stall_n<=0;
        end
    end else begin
        if (stall_n!=17'h1FFFF) stall_n<=stall_n+17'd1;
        if (rel_s[2]!=rel_seen) sync_stall<=0;
    end
end

// Шесть банков по 4096 точек x 4 бита
wire [14:0] raddr;
reg [2:0] rbank=0;
wire [3:0] bq [0:5];
genvar k;
generate for (k=0;k<6;k=k+1) begin : bank
    reg [3:0] m [0:4095];
    reg [3:0] q=0;
    always @(posedge clk) if (wen && waddr[14:12]==k) m[waddr[11:0]]<=wdata;
    always @(posedge hclk) q<=m[raddr[11:0]];
    assign bq[k]=q;
end endgenerate
always @(posedge hclk) rbank<=raddr[14:12];
wire [3:0] ring_q=bq[rbank];

// =====================================================================================
// Развёртка HDMI — CEA-861: 720p60 (VIC 4) и 720p50 (VIC 19), как md_video
// =====================================================================================
localparam [10:0] HA=11'd1280, HSYNC=11'd40;
localparam [9:0] VA=10'd720, VT=10'd750, VS0=10'd725, VS1=10'd730;
localparam [9:0] REL=10'd746;   // строка развёртки, с которой C64 пишет вторую видимую строку кадра
reg [2:0] pal_s=0, tog_s=0, blank_s=0;
reg [2:0] size_s=0;
always @(posedge hclk) begin
    pal_s<={pal_s[1:0],!ntsc_frame}; tog_s<={tog_s[1:0],frame_tog}; blank_s<={blank_s[1:0],blank};
    size_s<=picture_size;
end
reg pal_h=1;
wire [10:0] HT=pal_h ? 11'd1980 : 11'd1650;
wire [10:0] HS0=pal_h ? 11'd1720 : 11'd1390;
reg [10:0] hx=0;
reg [9:0] vy=0;
reg [2:0] quiet=0;
reg seen=0;
wire last_line=vy==VT-10'd1;
wire line_end=hx==HT-11'd1;
wire event_h=tog_s[2]^tog_s[1];

reg hrun=0, hres_d=0;
always @(posedge hclk) begin
    if (!hrun) begin hx<=0; vy<=0; pal_h<=1; locked<=0; quiet<=0; seen<=0; end
    else begin
        if (line_end) begin
            hx<=0;
            if (last_line) begin vy<=0; hframes<=hframes+8'd1; pal_h<=pal_s[2]; end
            else vy<=vy+10'd1;
        end else hx<=hx+11'd1;
        if (vy==REL && hx==11'd0) rel_t<=~rel_t;
        if (event_h) seen<=1;
        if (last_line && hx==11'd0) begin
            if (seen) begin locked<=1; quiet<=0; end
            else if (quiet!=3'd7) quiet<=quiet+3'd1;
            if (quiet>=3'd3) locked<=0;
            seen<=0;
        end
    end
end
always @(posedge hclk) begin
    if (!hreset) hrun<=1;
    hres_d<=hreset;
    if (hreset && !hres_d) hres_cnt<=hres_cnt+2'd1;
end
reg late_t=0, late_d=0;
always @(posedge clk) if (sync_stall && stall_n==17'd66000 && !late_d) begin late_t<=~late_t; late_d<=1; end
                      else if (!sync_stall) late_d<=0;
reg [2:0] late_s=0;
always @(posedge hclk) begin late_s<={late_s[1:0],late_t}; if (late_s[2]^late_s[1]) jump_cnt<=jump_cnt+2'd1; end

// =====================================================================================
// Окно и масштаб
// =====================================================================================
reg ntsc_h=0;
always @(posedge hclk) if (event_h) ntsc_h<=ntsc_frame;
reg [10:0] W=960, X0=160;
reg [9:0] H=720, Y0=0;
reg [8:0] SH=272;
always @(posedge hclk) if (vy==0 && hx==0) begin
    SH<=ntsc_h ? 9'd236 : 9'd272;
    case (size_s[1:0])
        2'd1: begin W<=size_s[2] ? 11'd1216 : 11'd912; X0<=size_s[2] ? 11'd32 : 11'd184; {H,Y0}<={10'd684,10'd18}; end
        2'd2: begin W<=size_s[2] ? 11'd1152 : 11'd864; X0<=size_s[2] ? 11'd64 : 11'd208; {H,Y0}<={10'd648,10'd36}; end
        default: begin W<=size_s[2] ? 11'd1280 : 11'd960; X0<=size_s[2] ? 11'd0 : 11'd160; {H,Y0}<={10'd720,10'd0}; end
    endcase
end

// по вертикали: строка источника sy для строки vy+1 — сразу после видимой части строки vy (hx 1280)
reg [8:0] sy=0;
reg [10:0] vacc=0;
reg win_y=0;
wire [9:0] vy_next=last_line ? 10'd0 : vy+10'd1;
always @(posedge hclk) if (hx==HA) begin
    if (vy_next==Y0) begin sy<=0; vacc<=0; win_y<=1; end
    else if (win_y) begin
        if (vy_next==Y0+H) win_y<=0;
        if ({1'b0,vacc}+{3'b0,SH}>={2'b0,H}) begin vacc<=vacc+{2'b0,SH}-{1'b0,H}; sy<=sy+9'd1; end
        else vacc<=vacc+{2'b0,SH};
    end
end
wire [5:0] rl=sy[5:0];
wire [14:0] rbase={1'b0,rl,8'b0}+{2'b0,rl,7'b0};      // rl*384

// по горизонтали: sx — точка источника для пикселя hx+1 (данные кольца приходят тактом позже, палитра — ещё тактом)
reg [8:0] sx=0;
reg [10:0] hacc=0;
wire [10:0] sx_start=X0==11'd0 ? HT-11'd3 : X0-11'd3;
always @(posedge hclk) begin
    if (hx==sx_start) begin sx<=0; hacc<=0; end
    else if (hacc+{1'b0,SW}>=W) begin hacc<=hacc+{1'b0,SW}-W; sx<=sx+9'd1; end
    else hacc<=hacc+{1'b0,SW};
end
assign raddr=rbase+{6'b0,sx};

// палитра C64 (fpga64_rgbcolor, палитра 0)
reg [23:0] pal_rgb=0;
always @(posedge hclk) case (ring_q)
    4'h0: pal_rgb<=24'h000000; 4'h1: pal_rgb<=24'hFFFFFF; 4'h2: pal_rgb<=24'h813338; 4'h3: pal_rgb<=24'h75CEC8;
    4'h4: pal_rgb<=24'h8E3C97; 4'h5: pal_rgb<=24'h56AC4D; 4'h6: pal_rgb<=24'h2E2C9B; 4'h7: pal_rgb<=24'hEDF171;
    4'h8: pal_rgb<=24'h8E5029; 4'h9: pal_rgb<=24'h553800; 4'hA: pal_rgb<=24'hC46C71; 4'hB: pal_rgb<=24'h4A4A4A;
    4'hC: pal_rgb<=24'h7B7B7B; 4'hD: pal_rgb<=24'hA9FF9F; 4'hE: pal_rgb<=24'h706DEB; default: pal_rgb<=24'hB2B2B2;
endcase

// меню: сигналы — к пикселю hx (nes_osd считает на 3 точки вперёд)
wire osd_box, osd_hl, osd_band_px, osd_text; wire [23:0] osd_rgb;
nes_osd osd(.clk(clk_osd), .wr(osd_wr), .wr_addr(osd_addr), .wr_data(osd_data),
    .show(osd_show), .sel(osd_sel), .band_rows(osd_band), .rule_rows(osd_rule), .bar_cfg(osd_bar), .c64_rows(osd_c64),
    .clk_pixel(hclk), .cx(hx), .cy(vy),
    .box(osd_box), .hl(osd_hl), .band(osd_band_px), .text(osd_text), .text_rgb(osd_rgb));

// =====================================================================================
// Пиксель и HDMI
// =====================================================================================
wire in_x=hx>=X0 && hx<X0+W;
wire show_pic=locked && !blank_s[2] && win_y && in_x;
wire [23:0] pic=show_pic ? pal_rgb : 24'h0;
reg [23:0] rgb=0;
reg de=0, hs=0, vs=0;
always @(posedge hclk) begin
    de<=hx<HA && vy<VA;
    hs<=hx>=HS0 && hx<HS0+HSYNC;
    vs<=vy==VS0-10'd1 ? hx>=HS0 : vy==VS1-10'd1 ? hx<HS0 : vy>=VS0 && vy<VS1-10'd1;
    rgb<=osd_text ? osd_rgb : osd_hl ? 24'h2C4C9C : osd_band_px ? 24'h1E3266 :
         osd_box ? {3'b0,pic[23:19],3'b0,pic[15:11],3'b0,pic[7:3]}+24'h080C28 : pic;
end

wire [9:0] tmds0, tmds1, tmds2;
hdmi_tx #(.HDMI(1'b1), .VS_HIGH(1'b1), .VIC(8'd4), .VIC_ALT(8'd19), .PIC_AR(2'b10)) tx(
    .pixel_clk(hclk), .reset_n(hrun), .vic_alt(pal_h), .r(rgb[23:16]), .g(rgb[15:8]), .b(rgb[7:0]), .de(de), .hs(hs), .vs(vs),
    .tmds_blue(tmds0), .tmds_green(tmds1), .tmds_red(tmds2));

wire [2:0] tmds_ser;
OSER10 oser0(.Q(tmds_ser[0]), .D0(tmds0[0]), .D1(tmds0[1]), .D2(tmds0[2]), .D3(tmds0[3]), .D4(tmds0[4]),
    .D5(tmds0[5]), .D6(tmds0[6]), .D7(tmds0[7]), .D8(tmds0[8]), .D9(tmds0[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
OSER10 oser1(.Q(tmds_ser[1]), .D0(tmds1[0]), .D1(tmds1[1]), .D2(tmds1[2]), .D3(tmds1[3]), .D4(tmds1[4]),
    .D5(tmds1[5]), .D6(tmds1[6]), .D7(tmds1[7]), .D8(tmds1[8]), .D9(tmds1[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
OSER10 oser2(.Q(tmds_ser[2]), .D0(tmds2[0]), .D1(tmds2[1]), .D2(tmds2[2]), .D3(tmds2[3]), .D4(tmds2[4]),
    .D5(tmds2[5]), .D6(tmds2[6]), .D7(tmds2[7]), .D8(tmds2[8]), .D9(tmds2[9]), .PCLK(hclk), .FCLK(hclk5), .RESET(1'b0));
ELVDS_OBUF tmds_buf [3:0] (.I({hclk,tmds_ser}), .O({tmds_clk_p,tmds_d_p}), .OB({tmds_clk_n,tmds_d_n}));

endmodule
`default_nettype wire
