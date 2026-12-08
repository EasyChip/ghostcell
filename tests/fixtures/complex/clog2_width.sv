module fifo #(
    parameter DEPTH = 256
) (
    input  wire                        clk,
    input  wire [$clog2(DEPTH)-1:0]    addr,
    output wire [$clog2(DEPTH)-1:0]    count
);
endmodule
