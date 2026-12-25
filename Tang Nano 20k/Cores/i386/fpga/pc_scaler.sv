// SPDX-License-Identifier: Apache-2.0
//
// HDMI 720×480, 59,94 Гц. В центре 640×480 (0.13.1) или 608×456 (0.13.2).
// При 95% из каждых 20 столбцов получаются 19, так же 480 строк переходят в 456.
// 350 и 400 строк интерполируются сразу до высоты окна без промежуточного кадра.
//
// ПАМЯТЬ СТРОК. Четыре последние строки картинки лежат в блочной памяти: строка r — в ячейке r mod 4.
// Память разбита на две половины, чётные строки и нечётные. Соседние строки A и B всегда разной чётности,
// поэтому каждая половина читается одним портом и обе строки приходят одновременно.
// Пишет память машина (такт vclk), читает развёртка HDMI (такт hclk): двухтактная память сама разводит такты.
//
// СТРОКА ПО ЗАПРОСУ. Машина рисует строку только по команде отсюда (v_go). Блок следит за двумя вещами:
//   1) строка картинки должна быть готова до строки кадра, которой она нужна. Проверка — раз в строку кадра,
//      на две строки вперёд (need): машина рисует строку за 800 своих тактов, это чуть меньше строки кадра;
//   2) новая строка ложится на место строки r − 4, поэтому рисовать можно не дальше строки A + 3.
// Пока есть место, строки рисуются заранее (не дальше A + 3), как только их данные подкачаны из SDRAM
// (v_ready). Так у подкачки появляется запас времени. Если данные опоздали, строка всё равно рисуется в срок,
// и машина покажет её чёрной — как делала всегда.
// 12 пустых строк кадра машины блок прогоняет сразу. Нулевую строку нового кадра он разрешает только когда
// кадр HDMI уже показан (идёт гашение): иначе новые строки легли бы поверх ещё нужных старых.
//
// ДВА ТАКТА. vclk 33,75 МГц, hclk 27 МГц.
// Между ними ходят: v_go (переворачивается, машина принимает через два триггера), v_wait и v_ready (выходы
// триггеров машины, здесь — через два триггера), номер следующей строки v_ny и число строк v_lines (читаются,
// только пока машина ждёт и не меняет их).
`default_nettype none
module pc_scaler(
    // --- сторона машины, такт vclk ---
    input  wire        vclk,
    input  wire [23:0] v_rgb,                    // точка строки
    input  wire        v_de,                     // 1 — точка видимая (640 подряд в строке)
    input  wire [9:0]  v_y,                      // номер строки, которую машина рисует
    input  wire [9:0]  v_ny,                     // номер следующей строки (верен, пока v_wait = 1)
    input  wire [9:0]  v_lines,                  // строк в картинке: 400, 350 или 480
    input  wire        v_wait,                   // машина дорисовала строку и ждёт команды
    input  wire        v_ready,                  // данные следующей строки уже подкачаны
    output reg         v_go = 1'b0,              // перевернуть — рисовать следующую строку
    // --- сторона HDMI, такт hclk ---
    input  wire        fit_request,              // LINK 21h, 1 = 95%, 0 = 100%
    input  wire        hclk,
    input  wire        hrun,                     // 0 — сброс развёртки
    output wire [23:0] o_rgb,
    output wire        o_de,
    output wire        o_hs, o_vs                // импульсы высоким уровнем, полярность меняется на входе hdmi_tx
);

    // ------------------------------------------------------------------ запись строк (такт vclk)
    // Цвет ПК — 6 бит на канал (ЦАП VGA), поэтому точка хранится в 18 битах без потерь.
    // Данные, адрес и разрешение записи сначала попадают в регистры и пишутся тактом позже: вход записи
    // блочной памяти прямо из логики давал мусорные точки в ядрах Next и Amiga.
    reg [17:0] even [0:2047] /* synthesis syn_ramstyle = "block_ram" */;   // строки 0, 2 (mod 4)
    reg [17:0] odd  [0:2047] /* synthesis syn_ramstyle = "block_ram" */;   // строки 1, 3 (mod 4)
    // Выбор для записи фиксируем до команды на нулевую строку.
    // Два регистра vclk успевают до начала её выдачи по v_go.
    reg next95 = 1'b1;
    reg [1:0] vfit = 2'b11 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;
    always @(posedge vclk) vfit <= {vfit[0], next95};

    // Для выходной точки j из 0..18 два входа j и j+1. Симметричная
    // кривая с более резким переходом в середине, сумма весов равна 16.
    // Первый и последний столбцы передаются точно. Одиночный штрих
    // в месте перехода сохраняет как минимум половину контраста.
    function automatic [4:0] weight(input [4:0] j);
        case (j)
            0,1,2: weight=0;
            3,4:   weight=1;
            5:     weight=2;
            6:     weight=3;
            7:     weight=4;
            8:     weight=6;
            9:     weight=8;
            10:    weight=10;
            11:    weight=12;
            12:    weight=13;
            13:    weight=14;
            14,15: weight=15;
            default: weight=16;
        endcase
    endfunction

    // Сжатие по X до записи. Первый такт группы заполняет левую точку.
    // Два такта просмотра вперёд и два назад распознают период ABABAB
    // в дизеринге. Только здесь берём полусумму независимо от фазы.
    wire [17:0] px = {v_rgb[23:18], v_rgb[15:10], v_rgb[7:2]};
    reg [17:0] d1=0, d2=0, d3=0;
    reg [1:0] de_pipe=0;
    reg [2:0] same=0;
    reg [4:0] group_x=0, wx_weight=0;
    reg [9:0] wx=0;
    reg [2:0] valid=0;
    reg [1:0] line_id=0;
    reg [10:0] wa=0;
    reg we_e=0, we_o=0;
    wire match2 = !v_de || !de_pipe[1] || px == d2;
    wire [17:0] wd;
    always @(posedge vclk) begin
        d1 <= px; d2 <= d1; d3 <= d2;
        de_pipe <= {de_pipe[0],v_de};
        same <= {same[1:0],match2};
        if (v_de) line_id <= v_y[1:0];
        group_x <= !de_pipe[1] || group_x == 19 ? 0 : group_x + 1'b1;
        // При 100% вес 16 выбирает только текущий пиксель d2, включая
        // первый в группе. Обход фильтра сохраняет фазу конвейера.
        wx_weight <= !vfit[1] ? 5'd16 : (&same && match2) ? 5'd8 : weight(group_x - 5'd1);
        valid <= {valid[1:0],de_pipe[1] && (!vfit[1] || group_x != 0)};
        if (valid[1]) wx <= wx + 1'b1;
        if (!de_pipe[1] && valid == 0) wx <= 0;
        wa <= {line_id[1],wx};
        we_e <= valid[1] && !line_id[0];
        we_o <= valid[1] && line_id[0];
        if (we_e) even[wa] <= wd;
        if (we_o) odd[wa] <= wd;
    end
    for (genvar n=0; n<3; n=n+1) begin: horizontal
        wire [5:0] a=d3[n*6+:6], b=d2[n*6+:6];
        reg signed [6:0] delta=0;
        reg signed [12:0] product /* synthesis syn_dspstyle = "dsp" */;
        reg [5:0] base=0, base2=0, result=0;
        wire signed [12:0] biased = product + 13'sd8;
        always @(posedge vclk) begin
            delta <= $signed({1'b0,b}) - $signed({1'b0,a});
            base <= a;
            product <= delta * $signed({1'b0,wx_weight});
            base2 <= base;
            result <= base2 + biased[9:4];
        end
        assign wd[n*6+:6]=result;
    end

    // ------------------------------------------------------------------ развёртка 720×480, VIC 2
    // От первой видимой точки 720 + 16 + 62 + 60. По вертикали 480 + 9 + 6 + 30.
    localparam [10:0] HA = 11'd720, HT = 11'd858, HS0 = 11'd736, HS1 = 11'd798;
    localparam [9:0]  VA = 10'd480, VT = 10'd525, VS0 = 10'd489, VS1 = 10'd495;
    localparam [10:0] LS = 11'd730;             // здесь строка кадра сменяется: последние точки уже прошли все ступени
    reg [10:0] ox = 11'd0;
    // Начинаем в гашении за строку до строки с фронтом VS. До первой
    // видимой точки пройдут полный VS, пакет AVI и подготовка p0/p1/p2.
    localparam [9:0] START_Y = VS0 - 10'd2;
    reg [9:0]  oy = START_Y;
    wire       line_end = ox == HT - 11'd1;
    always @(posedge hclk) begin
        if (!hrun) begin ox <= 11'd0; oy <= START_Y; end
        else if (line_end) begin ox <= 11'd0; oy <= oy == VT - 10'd1 ? 10'd0 : oy + 10'd1; end
        else ox <= ox + 11'd1;
    end
    // Конец текущей картинки фиксирует выбор для ОБОИХ доменов.
    // Первые строки VGA готовятся уже в гашении. Поэтому менять режим
    // записи только по VS было бы поздно. Для чтения меняем его в VS,
    // когда и 95%, и 100% заведомо вне изображения.
    reg [1:0] req = 2'b11 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;
    reg fit95 = 1'b1;
    wire [9:0] last_y = fit95 ? 10'd467 : 10'd479;
    wire vbl = oy > last_y;
    always @(posedge hclk) begin
        req <= {req[0], fit_request};
        if (ox == LS && oy == last_y) next95 <= req[1];
        if (ox == LS && oy == VS1) fit95 <= next95;
    end

    // ------------------------------------------------------------------ положение строк кадра в картинке
    // Положение — 9 бит целой части (номер строки картинки) и 12 бит дробной. Шаг на строку кадра —
    // строк картинки / высоту окна. Только при 480 → 456 дробная часть хранит фазу 0..18.
    // p0 — положение строки oy, p1 — строки oy + 1, p2 — строки oy + 2.
    reg [20:0] p0 = 21'd0, p1 = 21'd0, p2 = 21'd0;
    reg [12:0] step = 13'd3593;
    reg [9:0]  nl = 10'd400;                     // строк картинки в кадре, который сейчас показывается
    reg [9:0]  need = 10'd0;                     // эта строка картинки должна быть нарисована или уже рисоваться
    reg        need_v = 1'b0;
    reg [9:0]  lines_a = 10'd400 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;
    reg [9:0]  lines_s = 10'd400 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;
    always @(posedge hclk) begin
        lines_a <= v_lines; lines_s <= lines_a;
        if (!hrun) begin p0 <= 21'd0; p1 <= 21'd0; p2 <= 21'd0; need_v <= 1'b0; end
        else if (ox == LS) begin
            // Для скачка на две строки заполняем все ячейки A..A+3.
            need_v <= oy < last_y || oy >= VT - 10'd2;
            need   <= {1'b0, p1[20:12]} + (fit95 && nl == 480 ? 10'd3 : 10'd2);
            p0 <= p1; p1 <= p2;
            if (oy == VT - 10'd3) begin
                p2 <= 0; p1 <= 0; p0 <= 0;
                nl <= lines_s;
                if (fit95) step <= lines_s == 350 ? 13'd3144 : 13'd3593;
                else step <= lines_s == 480 ? 13'd4096 : lines_s == 350 ? 13'd2987 : 13'd3413;
            end else if (!fit95 || (oy >= 10 && oy < 466)) begin
                // При 100% расчёт начинается за 2 строки до начала кадра.
                // Для 95% первое приращение идёт за 2 строки до oy=12.
                if (fit95 && nl == 480) begin
                    if (p2[4:0] == 18) p2 <= {p2[20:12] + 9'd2,12'd0};
                    else p2 <= p2 + 21'd4097;
                end else p2 <= p2 + {8'd0,step};
            end
        end
    end

    // ------------------------------------------------------------------ команды машине
    // Сравнения сначала ложатся в регистры (blank, zero, eager, forced), и только потом из них собирается решение:
    // так на такте 27 МГц нет длинной цепочки «сумматор — сравнение — выбор». Ответ опаздывает на такт, поэтому
    // v_wait проходит четыре триггера: к этому времени номер строки v_ny уже прошёл и сравнения.
    // Триггеры, которые принимают сигналы из такта vclk, помечены: синтез не должен собирать их цепочки в сдвиговый
    // регистр на распределённой памяти — у настоящих триггеров сомнительный уровень успокаивается быстрее.
    reg [3:0] wait_s = 4'd0 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;   // v_wait в такте hclk
    reg [1:0] ready_s = 2'd0 /* synthesis syn_srlstyle = "registers" */ /* synthesis syn_preserve = 1 */;
    reg [9:0] ny = 10'd0 /* synthesis syn_preserve = 1 */;   // следующая строка машины
    reg       vnew = 1'b0;                       // машина уже начала новый кадр, а кадр HDMI ещё нет
    reg       sent = 1'b0;                       // команда ушла, машина её ещё не приняла
    reg [9:0] ahead = 10'd3;                     // дальше этой строки рисовать нельзя: нет места в памяти строк
    reg       blank = 1'b0, zero = 1'b0, eager = 1'b0, forced = 1'b0;
    wire      start = blank ? 1'b1 :                               // пустая строка кадра машины — сразу
                      zero  ? vbl && (eager || forced) :           // нулевая — только когда кадр HDMI показан
                      vbl   ? vnew && (eager || forced) : (eager || forced);
    always @(posedge hclk) begin
        wait_s  <= {wait_s[2:0], v_wait};
        ready_s <= {ready_s[0], v_ready};
        ny      <= v_ny;
        ahead   <= vbl ? 10'd3 : {1'b0, p0[20:12]} + 10'd3;
        blank   <= ny >= lines_s;
        zero    <= ny == 10'd0;
        eager   <= ready_s[1] && ny <= ahead;                      // данные есть и место есть — рисуем заранее
        forced  <= need_v && ny <= need;                           // строка нужна — рисуем, даже без данных
        if (!hrun) begin sent <= 1'b0; vnew <= 1'b0; end
        else begin
            if (!sent) begin
                if (wait_s[3] && start) begin
                    v_go <= ~v_go;
                    sent <= 1'b1;
                    if (zero) vnew <= 1'b1;
                end
            end else if (!wait_s[3]) sent <= 1'b0;                 // машина начала строку
            if (line_end && oy == VT - 10'd1) vnew <= 1'b0;        // начался новый кадр HDMI
        end
    end

    // ------------------------------------------------------------------ чтение двух строк и смешивание
    // Ступени: адрес (ox) → слова памяти → строки A и B → разность → произведение → цвет. Всего 5 тактов.
    // Номера строк A и B меняются раз в строку кадра, задолго до её первой точки, поэтому всё, что из них нужно
    // (ячейки памяти и кто из двух чётный), заранее лежит в регистрах: адрес памяти идёт прямо из регистров.
    // 608 или 640 столбцов в центре 720. Рамка входит в DE.
    wire [9:0] src_x = ox[9:0] - (fit95 ? 10'd56 : 10'd40);
    reg [4:0] picture_d = 0;
    wire [8:0] row_a  = p0[20:12];
    wire [8:0] row_b1 = row_a + 9'd1;
    wire [8:0] row_b  = {1'b0, row_b1} >= nl ? row_a : row_b1;     // за последней строкой — она же
    wire [8:0] row_e  = row_a[0] ? row_b : row_a;                  // чётная из двух
    wire [8:0] row_o  = row_a[0] ? row_a : row_b;                  // нечётная из двух
    reg        cell_e = 1'b0, cell_o = 1'b0;                       // ячейка в чётной и в нечётной половине
    reg        a_odd = 1'b0, b_odd = 1'b0;                         // строка A (B) — нечётная
    reg [4:0]  wgt = 5'd0;                                         // доля нижней строки, шестнадцатые
    reg [17:0] qe = 18'd0, qo = 18'd0, pa = 18'd0, pb = 18'd0;
    always @(posedge hclk) begin
        cell_e <= row_e[1]; cell_o <= row_o[1];
        a_odd  <= row_a[0]; b_odd  <= row_b[0];
        wgt    <= fit95 && nl == 480 ? weight(p0[4:0]) : {1'b0,p0[11:8]};
        qe <= even[{cell_e, src_x}];
        qo <= odd[{cell_o, src_x}];
        pa <= a_odd ? qo : qe;
        pb <= b_odd ? qo : qe;
    end
    wire [23:0] mix;
    genvar c;
    generate for (c = 0; c < 3; c = c + 1) begin : ch
        wire [5:0] a6 = pa[c * 6 +: 6], b6 = pb[c * 6 +: 6];
        wire [7:0] a8 = {a6, a6[5:4]}, b8 = {b6, b6[5:4]};         // 6 бит → 8 бит: 63 становится 255
        reg signed [8:0]  diff = 9'sd0;                            // B − A
        reg        [7:0]  base = 8'd0, base_d = 8'd0;              // A
        // Произведение — на аппаратном умножителе ПЛИС (блок DSP); пометка стоит только здесь, чтобы синтез не
        // унёс в блоки DSP ещё и счётчики развёртки.
        reg signed [13:0] prod /* synthesis syn_dspstyle = "dsp" */;   // (B − A) · доля · 16
        reg        [7:0]  out = 8'd0;
        wire signed [13:0] round = prod + 14'sd8;                  // + половина: округление, а не отбрасывание
        wire signed [9:0]  sum = $signed({2'b00, base_d}) + $signed(round[13:4]);
        always @(posedge hclk) begin
            diff   <= $signed({1'b0, b8}) - $signed({1'b0, a8});
            base   <= a8;
            prod   <= diff * $signed({1'b0, wgt});
            base_d <= base;
            out    <= sum[7:0];
        end
        assign mix[c * 8 +: 8] = out;
    end endgenerate

    // Сигналы развёртки идут те же 5 тактов, что и цвет.
    wire de0 = hrun && ox < HA && oy < VA;
    wire hs0 = ox >= HS0 && ox < HS1;
    wire vs0 = oy == VS0 - 10'd1 ? ox >= HS0 : oy == VS1 - 10'd1 ? ox < HS0 : oy >= VS0 && oy < VS1 - 10'd1;
    reg [4:0] de_d = 5'd0, hs_d = 5'd0, vs_d = 5'd0;
    always @(posedge hclk) begin
        picture_d <= {picture_d[3:0], fit95 ?
                       (ox >= 11'd56 && ox < 11'd664 && oy >= 12 && !vbl) :
                       (ox >= 11'd40 && ox < 11'd680)};
        de_d <= {de_d[3:0], de0};
        hs_d <= {hs_d[3:0], hs0};
        vs_d <= {vs_d[3:0], vs0};
    end
    // Последняя ступень цвета (out) совпадает с пятым тактом задержки — на выход всё идёт вместе.
    assign o_rgb = de_d[4] && picture_d[4] ? mix : 24'd0;       // mix = {красный, зелёный, синий}: каналы идут в порядке хранения
    assign o_de  = de_d[4];
    assign o_hs  = hs_d[4];
    assign o_vs  = vs_d[4];
endmodule
`default_nettype wire
