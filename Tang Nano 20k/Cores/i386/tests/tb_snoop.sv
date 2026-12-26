// Сверка записи в RAM с выполняемым кодом. Соседняя строка, та же
// ячейка с другой меткой, самозапись и две записи подряд.
`timescale 1ns/1ps
module tb_snoop;
    reg clk=0, reset=1;
    always #5 clk=~clk;
    reg [24:0] addr, sn_addr;
    reg req=0, sn=0;
    wire ready, done, issue;
    wire [127:0] line;
    wire [24:0] mem_addr;
    reg [31:0] model[0:31];
    reg [24:0] fetching;
    integer beat=4, reads=0, clocks=0, t0, i, fast_hit, next_hit;
    localparam [24:0] A=25'h1010, B=25'h1020, C=25'h1110;
    l1_icache #(.SET_BITS(4)) cache(.clk(clk), .reset(reset), .cache_enable(1'b1),
        .cpu_addr(addr), .cpu_valid(req), .cpu_ready(ready), .cpu_resp_valid(done), .cpu_line(line),
        .snoop_valid(sn), .snoop_addr(sn_addr), .snoop_patch(1'b0), .snoop_data(32'd0), .snoop_be(4'hf),
        .mem_addr(mem_addr), .mem_valid(issue), .mem_ready(1'b1), .mem_busy(1'b0),
        .mem_resp_valid(beat<4), .mem_dout(model[fetching[8:4]]+beat), .mem_be(), .mem_burstcount());

    always @(posedge clk) begin
        clocks<=clocks+1;
        if(clocks>5000) $fatal(1,"FAIL timeout");
        if(sn) model[sn_addr[8:4]] <= model[sn_addr[8:4]] + 32'h10000;
        if(issue) begin
            if(beat<4) $fatal(1,"FAIL overlap");
            fetching<=mem_addr; beat<=0; reads<=reads+1;
        end else if(beat<4) beat<=beat+1;
    end
    task automatic read_line(input [24:0] target, input [24:0] concurrent_store);
        integer b;
        begin
            addr=target; req=1;
            #1;
            while(!ready) @(negedge clk);
            @(negedge clk);
            req=0;
            if(concurrent_store) begin sn=1; sn_addr=concurrent_store; end
            #1;
            while(!done) begin @(negedge clk); sn=0; #1; end
            for(b=0;b<4;b=b+1)
                if(line[32*b+:32] !== model[target[8:4]]+b)
                    $fatal(1,"FAIL stale code at %h",target);
            @(negedge clk); sn=0;
        end
    endtask
    task automatic store(input [24:0] target);
        begin
            sn=1; sn_addr=target;
            @(negedge clk); sn=0;
        end
    endtask
    initial begin
        for(i=0;i<32;i=i+1) model[i]=i*4;
        repeat(2) @(negedge clk);
        reset=0;
        read_line(A,0); read_line(B,0);
        t0=clocks;
        read_line(A,C);
        fast_hit=clocks-t0;
        if(reads!=2) $fatal(1,"FAIL false miss");
        t0=clocks;
        read_line(A,0);
        next_hit=clocks-t0;
        if(reads!=2) $fatal(1,"FAIL alias");
        read_line(A,A);
        if(reads!=3) $fatal(1,"FAIL code not refetched");
        store(B);
        read_line(B,0);
        if(reads!=4) $fatal(1,"FAIL simultaneous tag write");
        store(A);
        store(B);
        read_line(B,0); read_line(A,0);
        if(reads!=6) $fatal(1,"FAIL back-to-back");
        for(i=0;i<128;i=i+1) begin
            if(i%3==0) store(i%2 ? A : C);
            read_line(i%2 ? A : B,i%5 ? C : B);
        end
        $display("PASS snoop: hit with unrelated write %0d cycles, next hit %0d cycles",fast_hit,next_hit);
        $finish;
    end
endmodule
