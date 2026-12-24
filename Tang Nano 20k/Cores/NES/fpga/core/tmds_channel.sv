// VDAC4 (ядро 0.11): копия upstream/src/hdmi2/tmds_channel.sv, расчёт видеокода короче; коды те же.
// Implementation of HDMI Spec v1.4a Section 5.4: Encoding, Section 5.2.2.1: Video Guard Band, Section 5.2.3.3: Data Island Guard Bands.
// By Sameer Puri https://github.com/sameer

module tmds_channel
#(
    // TMDS Channel number.
    // There are only 3 possible channel numbers in HDMI 1.4a: 0, 1, 2.
    parameter int CN = 0
)
(
    input logic clk_pixel,
    input logic [7:0] video_data,
    input logic [3:0] data_island_data,
    input logic [1:0] control_data,
    input logic [2:0] mode,  // Mode select (0 = control, 1 = video, 2 = video guard, 3 = island, 4 = island guard)
    output logic [9:0] tmds = 10'b1101010100
);

// See Section 5.4.4.1
// Below is a direct implementation of Figure 5-7, using the same variable names.

// VDAC4: код тот же, что по рисунку 5-7, но цепочка логики короче — это самый длинный путь ядра на 74,25 МГц.
//  - Накопленное отклонение (acc) всегда чётное, поэтому хранится его половина: rd.
//  - Выбор XNOR — «среди битов 7:1 не меньше четырёх единиц»: бит 0 в условии стандарта сокращается.
//  - XNOR отличается от XOR лишь инверсией нечётных битов. Поэтому баланс единиц и нулей считается сразу для обоих
//    вариантов, а выбор делается последним.
logic signed [3:0] rd = 4'sd0;
wire [3:0] ones7 = ({3'd0, video_data[1]} + {3'd0, video_data[2]} + {3'd0, video_data[3]}) +
                   ({3'd0, video_data[4]} + {3'd0, video_data[5]} + {3'd0, video_data[6]} + {3'd0, video_data[7]});
wire xn = ones7 >= 4'd4;
wire [7:0] px = {^video_data[7:0], ^video_data[6:0], ^video_data[5:0], ^video_data[4:0],
                 ^video_data[3:0], ^video_data[2:0], ^video_data[1:0],  video_data[0]};
wire [2:0] even_ones = ({2'd0, px[0]} + {2'd0, px[2]}) + ({2'd0, px[4]} + {2'd0, px[6]});
wire [2:0] odd_ones  = ({2'd0, px[1]} + {2'd0, px[3]}) + ({2'd0, px[5]} + {2'd0, px[7]});
wire signed [3:0] bal_xor  = $signed({1'b0, even_ones}) + $signed({1'b0, odd_ones}) - 4'sd4;
wire signed [3:0] bal_xnor = $signed({1'b0, even_ones}) - $signed({1'b0, odd_ones});
wire signed [3:0] bal = xn ? bal_xnor : bal_xor;      // (единиц - нулей) / 2
wire [7:0] qm = px ^ (xn ? 8'hAA : 8'h00);

logic [9:0] video_coding;
logic signed [3:0] rd_next;
always_comb
begin
    if (rd == 4'sd0 || bal == 4'sd0)
    begin
        video_coding = {xn, !xn, xn ? ~qm : qm};
        rd_next = rd + (xn ? -bal : bal);
    end
    else if (rd[3] == bal[3])
    begin
        video_coding = {1'b1, !xn, ~qm};
        rd_next = rd + (xn ? 4'sd0 : 4'sd1) - bal;
    end
    else
    begin
        video_coding = {1'b0, !xn, qm};
        rd_next = rd - (xn ? 4'sd1 : 4'sd0) + bal;
    end
end

always_ff @(posedge clk_pixel) rd <= mode != 3'd1 ? 4'sd0 : rd_next;

// See Section 5.4.2
logic [9:0] control_coding;
always_comb
begin
    unique case(control_data)
        2'b00: control_coding = 10'b1101010100;
        2'b01: control_coding = 10'b0010101011;
        2'b10: control_coding = 10'b0101010100;
        2'b11: control_coding = 10'b1010101011;
    endcase
end

// See Section 5.4.3
logic [9:0] terc4_coding;
always_comb
begin
    unique case(data_island_data)
        4'b0000 : terc4_coding = 10'b1010011100;
        4'b0001 : terc4_coding = 10'b1001100011;
        4'b0010 : terc4_coding = 10'b1011100100;
        4'b0011 : terc4_coding = 10'b1011100010;
        4'b0100 : terc4_coding = 10'b0101110001;
        4'b0101 : terc4_coding = 10'b0100011110;
        4'b0110 : terc4_coding = 10'b0110001110;
        4'b0111 : terc4_coding = 10'b0100111100;
        4'b1000 : terc4_coding = 10'b1011001100;
        4'b1001 : terc4_coding = 10'b0100111001;
        4'b1010 : terc4_coding = 10'b0110011100;
        4'b1011 : terc4_coding = 10'b1011000110;
        4'b1100 : terc4_coding = 10'b1010001110;
        4'b1101 : terc4_coding = 10'b1001110001;
        4'b1110 : terc4_coding = 10'b0101100011;
        4'b1111 : terc4_coding = 10'b1011000011;
    endcase
end

// See Section 5.2.2.1
logic [9:0] video_guard_band;
generate
    if (CN == 0 || CN == 2)
        assign video_guard_band = 10'b1011001100;
    else
        assign video_guard_band = 10'b0100110011;
endgenerate

// See Section 5.2.3.3
logic [9:0] data_guard_band;
generate
    if (CN == 1 || CN == 2)
        assign data_guard_band = 10'b0100110011;
    else
        assign data_guard_band = control_data == 2'b00 ? 10'b1010001110
            : control_data == 2'b01 ? 10'b1001110001
            : control_data == 2'b10 ? 10'b0101100011
            : 10'b1011000011;
endgenerate

// Apply selected mode.
always @(posedge clk_pixel)
begin
    case (mode)
        3'd0: tmds <= control_coding;
        3'd1: tmds <= video_coding;
        3'd2: tmds <= video_guard_band;
        3'd3: tmds <= terc4_coding;
        3'd4: tmds <= data_guard_band;
    endcase
end

endmodule
