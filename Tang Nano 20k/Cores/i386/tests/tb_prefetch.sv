// Регистр запроса должен держать адрес до подтверждения. Самый новый
// переход побеждает, даже в такте ответа или отказа старой выборки.
`timescale 1ns/1ps
module tb_prefetch;
    reg clk=0, reset_n=0;
    always #5 clk=~clk;
    reg [31:0] target=0;
    reg flush=0, ack=0, fault=0, suspend=0, retry=0;
    wire req, queued, empty, stopped;
    wire [31:0] addr, front, fault_addr;
    wire [5:0] count;
    integer i, clocks=0, max_wait=0, t0;
    prefetch pf(.clk(clk), .reset_n(reset_n), .pf_linear_addr(addr),
        .q_window(front),.q_pop_bytes(3'd0),.q_empty(empty),.pf_count(count),
        .q_flush(flush),.pf_flush_addr(target),.pf_req_toggle(req),.pf_redirect_queued(queued),
        .pf_ack_toggle(ack),.pf_rdata(128'h0f0e0d0c0b0a09080706050403020100),
        .pf_fault(fault),.pf_retry(retry),.pf_stopped(stopped),.pf_fault_linear(fault_addr),
        .pf_suspend(suspend),.halt_speculative(1'b0));
    always @(posedge clk) begin
        clocks<=clocks+1;
        if(clocks>1000) $fatal(1,"FAIL timeout");
    end
    task automatic branch(input [31:0] dest);
        begin
            target=dest; flush=1;
            @(negedge clk); flush=0;
            if(!empty || stopped) $fatal(1,"FAIL flush");
        end
    endtask
    task automatic expect_fetch(input [31:0] dest);
        begin
            while(req==ack) @(negedge clk);
            if(addr!=={dest[31:4],4'b0}) $fatal(1,"FAIL redirected to %h",addr);
        end
    endtask
    task automatic respond(input bad);
        begin
            ack=req; fault=bad;
            @(negedge clk); fault=0;
        end
    endtask
    initial begin
        repeat(2) @(negedge clk);
        reset_n=1;
        for(i=0;i<16;i=i+1) begin
            t0=clocks;
            branch(32'h12340+i);
            expect_fetch(target);
            if(clocks-t0>max_wait) max_wait=clocks-t0;
            respond(0);
            if(count!==16-i || front[7:0]!==i[7:0]) $fatal(1,"FAIL alignment %d",i);
        end
        @(negedge clk);
        expect_fetch(32'h12350);
        branch(32'h22105);
        branch(32'h34406);
        if(addr!==32'h12350 || req===ack) $fatal(1,"FAIL changed pending");
        respond(1);
        if(!empty || stopped) $fatal(1,"FAIL stale fault");
        expect_fetch(target);
        ack=req;
        branch(32'h54001);
        expect_fetch(target);
        respond(1);
        if(!stopped || !empty || fault_addr!==target) $fatal(1,"FAIL fault");
        retry=1; @(negedge clk); retry=0;
        expect_fetch(target);
        ack=req; fault=1;
        branch(32'h60000); fault=0;
        expect_fetch(target);
        respond(0);
        suspend=1;
        branch(32'h7fffe);
        repeat(3) @(negedge clk);
        if(req!==ack) $fatal(1,"FAIL suspended");
        suspend=0;
        expect_fetch(target);
        respond(0);
        if(count!==2 || front[7:0]!==14) $fatal(1,"FAIL resumed");
        $display("PASS prefetch: all offsets, redirect/ack/fault, flush to request %0d cycles",max_wait);
        $finish;
    end
endmodule
