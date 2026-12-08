typedef enum logic [1:0] {IDLE, RUN, DONE} state_t;

module top (
    input  wire    clk,
    input  state_t state,
    output wire    valid
);
endmodule
