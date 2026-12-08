# Run in the output directory: tessera -no_init -exit /path/to/write_alu.tcl
set rtl [file join [file dirname [info script]] alu.v]
set pdk [file join $::env(TESSERA_ROOT) test Nangate45]
set lib [file join $pdk Nangate45_typ.lib]
exec yosys -Q -q -p "read_verilog \"$rtl\"; synth -top alu; abc -liberty \"$lib\"; clean; write_verilog -noattr -noexpr alu_mapped.v"

read_lef [file join $pdk Nangate45_tech.lef]
read_lef [file join $pdk Nangate45_stdcell.lef]
read_liberty $lib
read_verilog alu_mapped.v
link_design alu
initialize_floorplan -die_area {0 0 24 24} -core_area {2 2 22 22} \
    -site FreePDK45_38x28_10R_NP_162NW_34O
source [file join $pdk Nangate45.tracks]
place_pins -hor_layers metal3 -ver_layers metal2
global_placement -density 0.55
detailed_placement
check_placement
set_routing_layers -signal metal2-metal6
global_route
detailed_route
write_abstract_lef alu.lef
