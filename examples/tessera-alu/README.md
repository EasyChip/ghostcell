# Four-bit ALU macro LEF

`alu.v` implements add, subtract, AND and XOR. The checked-in `alu.lef` is
Tessera's abstract of the placed and signal-routed design. It has a 24 × 24 µm
outline, 14 signal pins and routing obstructions. The example omits a power grid.

To regenerate the LEF, run the following from the GhostCell repository root
with Yosys on PATH and a built Tessera checkout at `~/tessera`.

```sh
export TESSERA_ROOT="$HOME/tessera"
example="$PWD/examples/tessera-alu"
mkdir -p build/alu
(cd build/alu && "$TESSERA_ROOT/build/bin/tessera" -threads 2 -no_init -exit "$example/write_alu.tcl")
```

To generate GhostCell's early-floorplan abstract from the same RTL and compare
the two, use the supplied layer-role profile with Tessera's Nangate45 technology LEF.

```sh
ghostcell gen all --rtl "$example/alu.v" --pdk-profile "$example/nangate45.yaml" \
  --tech-lef "$TESSERA_ROOT/test/Nangate45/Nangate45_tech.lef" \
  --out-dir build/alu/ghostcell --with-klayout --with-yosys
ghostcell compare lef build/alu/alu.lef build/alu/ghostcell/alu.lef --out-dir build/alu/compare
```

The signal interface agrees. Pin layers, locations and outline can differ
because GhostCell estimates geometry from the port list and routing pitches.
