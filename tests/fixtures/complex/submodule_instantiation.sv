module top (
    input  wire       clk,
    input  wire [7:0] data_in,
    output wire [7:0] data_out
);
  child u_child (
    .clk(clk),
    .data_in(data_in),
    .data_out(data_out)
  );
endmodule
