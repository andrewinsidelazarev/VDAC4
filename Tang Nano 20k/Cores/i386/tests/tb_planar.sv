// Проверка порта записи VGA в настоящем автомате pc_core. Внешние блоки
// отсоединены (-i), имитируем запросы CPU, raster-op и занятость SDRAM.
`timescale 1ns/1ps
module tb_planar;
    reg clk=0, reset_n=0;
    always #5 clk=~clk;
    pc_core dut(.clk(clk), .reset_n(reset_n), .esp_run(1'b1),
                .esp_reset(1'b0), .dma_req(1'b0));
    integer fast_mode, planes, bytes_en, delay_len, left, k, j, cycles, cases_run=0;
    integer single_time=0, full_time=0;
    reg [31:0] expected;
    reg [7:0] data_byte;
    reg [3:0] remain;
    reg valid=0;
    wire [7:0] raster = dut.selected_byte ^ (8'h11 << dut.raster_plane);
    wire [3:0] be=bytes_en[3:0], map_mask=planes[3:0];
    wire copy=fast_mode[0];
    initial begin
        force dut.be=be;
        force dut.vga_seq_map=map_mask;
        force dut.vga_fast_copy=copy;
        force dut.valid=valid;
        force dut.write=1;
        force dut.io=0;
        force dut.inta=0;
        force dut.addr=23'h02abcd;
        force dut.burst=1;
        force dut.dout=32'h87362514;
        force dut.video_fetch=0;
        force dut.video_mode=12;
        force dut.vga_chain4=0;
        force dut.vbe_active=0;
        force dut.vga_plane_data=raster;
        force dut.busy=0;
        force dut.refresh_due=0;
        repeat(3) @(negedge clk);
        reset_n=1;
        dut.state=0;
        dut.cpu_run=1;
        repeat(3) @(negedge clk);
        for(fast_mode=0;fast_mode<=1;fast_mode=fast_mode+1)
        for(planes=0;planes<16;planes=planes+1)
        for(bytes_en=0;bytes_en<16;bytes_en=bytes_en+1)
        for(delay_len=0;delay_len<=3;delay_len=delay_len+3) begin
            valid=1; #1;
            if(dut.ready!==1 || dut.planar_access!==1) $fatal(1,"FAIL accept");
            @(negedge clk);
            valid=0;
            remain=planes ? bytes_en : 0;
            left=0;
            cycles=1;
            while(dut.state!==0) begin
                if(dut.wr) begin
                    if(!remain || left) $fatal(1,"FAIL extra/busy write");
                    k=0;
                    while(!remain[k]) k=k+1;
                    remain[k]=0;
                    data_byte=32'h87362514 >> (8*k);
                    expected={4{data_byte}};
                    if(!fast_mode) for(j=0;j<4;j=j+1)
                        expected[8*j+:8]=data_byte ^ (8'h11 << j);
                    if(dut.mem_addr!=={5'b11110,14'h2bcd,k[1:0],2'b00} ||
                       dut.wide_mask!==planes[3:0] || dut.wide_data!==expected)
                        $fatal(1,"FAIL lane %d addr %h data %h mask %h",k,dut.mem_addr,dut.wide_data,dut.wide_mask);
                    left=delay_len;
                end
                @(negedge clk);
                if(left>0) begin force dut.busy=1; left=left-1; end
                else force dut.busy=0;
                cycles=cycles+1;
                if(cycles>64) $fatal(1,"FAIL stuck");
            end
            if(remain || left) $fatal(1,"FAIL incomplete");
            cases_run=cases_run+1;
            if(fast_mode && planes==15 && !delay_len) begin
                if(bytes_en==8) single_time=cycles;
                if(bytes_en==15) full_time=cycles;
            end
        end
        $display("PASS planar: %0d cases, fast byte %0d cycles, dword %0d cycles",cases_run,single_time,full_time);
        $finish;
    end
endmodule
