module alu(input [3:0] a, b, input [1:0] op, output reg [3:0] result);
  always @* begin
    case (op)
      2'b00: result = a + b;
      2'b01: result = a - b;
      2'b10: result = a & b;
      default: result = a ^ b;
    endcase
  end
endmodule
