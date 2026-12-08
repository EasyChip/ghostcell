# GhostCell tool usage

Run batch commands and the Qt desktop using the same native executable. [Build and installation](PACKAGING.md)

## Inspect the installed engine

```bash
ghostcell version --json
ghostcell capabilities --json
```

The capability response lists bundled PDK profiles and reports the availability
of the KLayout reader and optional Yosys validator.

## Generate LEF and Liberty

```bash
ghostcell gen all \
  --rtl path/to/top.sv \
  --pdk sky130 \
  --tech-lef path/to/sky130_tech.lef \
  --out-dir out
```

Use `gen lef` or `gen lib` to emit only one format. Replace `--pdk NAME` with
`--pdk-profile profile.yaml` for a caller-owned profile. Add `--with-klayout` to exercise
KLayout’s native LEF reader or `--with-yosys` when yosys is installed externally.
Generated headers use input basenames. Liberty abstracts omit output logic
functions. Import them into Yosys as black boxes with `read_liberty -lib`.

The [four-bit ALU example](examples/tessera-alu/README.md) compares a GhostCell
abstract with the LEF written by Tessera after placement and signal routing.

## Validate existing output

```bash
ghostcell validate \
  --rtl path/to/top.sv \
  --pdk sky130 \
  --tech-lef path/to/sky130_tech.lef \
  --lef out/top.lef \
  --lib out/top.lib.gz
```

Validation checks missing pin geometry and same-layer overlaps. A published pin can extend beyond its placement outline. Standalone validation reports protrusions as warnings. Use `--strict-bounds` to reject them. Generated placements always use strict bounds. Liberty well roles are checked against the default supplies or the `--supply-map FILE` provided to `validate`.

## Compare two LEFs

```bash
ghostcell compare lef reference.lef candidate.lef --out-dir compare-out
```

The machine-readable result is `compare-out/compare_result.json` with schema
`ghostcell-lef-compare-v1`. A valid comparison exits zero even when its engineering status
is `FAIL`; use `--fail-on-difference` only when a CI process should fail on differences.
Use `--macro NAME` for multi-macro files and `--include-power` to include power pins.

ECO files use numeric routing-layer IDs. For numbered layers such as `met1`, `metal1`, and `M1`, GhostCell retains the existing convention of metal number plus one. Supply the target tool’s IDs for named layers, or override that convention, with repeatable options such as `--eco-layer wireA=7 --eco-layer wireB=8`. If a layer cannot be mapped unambiguously or a pin needs a non-rectangular PinBox, the comparison still writes the JSON findings and explains why it omitted the ECO. Rectilinear polygons are split into rectangles for export.

## Compare Liberty interfaces

```sh
ghostcell compare lib reference.lib.gz candidate.lib --cell top --out-dir compare-out
```

Open `lib_interface_result.json` in the GUI to inspect findings. Comparison expands bus definitions and inherited directions and checks pin names, direction, supply roles and nominal voltage. Single-cell libraries can omit `--cell`. Use `--fail-on-difference` for a CI gate. Timing tables, capacitance and timing arcs are outside this interface check.

## Conflict-safe LEF access

Read a LEF and capture its content hash:

```bash
ghostcell lef read macro.lef
```

Atomically replace it only if that hash is still current:

```bash
ghostcell lef write macro.lef \
  --content-file edited.lef \
  --expected-sha256 HASH_FROM_READ
```

For a new path, use `--create` instead of `--expected-sha256`. GhostCell fsyncs
a sibling temporary file, parses it with KLayout, and atomically publishes it. A stale hash changes
nothing and returns an error.

## Shared project state

```bash
ghostcell project init project-dir --id example --track project-dir/out/top.lef
ghostcell project status project-dir
ghostcell project watch project-dir --interval 0.5
```

`project watch` emits JSON lines whenever tracked file hashes or engine state change. This
is also how terminal processes can observe desktop saves.

## Control an open window

Start a named session, then send commands from another terminal in any working directory. Relative paths resolve in the calling terminal. The default session is named `default`.

```sh
ghostcell gui examples/tessera-alu/alu.lef --session work
# In another terminal
ghostcell --session work ui status
ghostcell --session work ui tab comparison
ghostcell --session work ui select 'result[0]'
ghostcell --session work ui set-pin 'result[0]' USE SIGNAL
ghostcell --session work ui save
ghostcell --session work compare lef original.lef candidate.lef --out-dir report
```

Start with **Explore a sample comparison** or send `ghostcell --session work ui example` to an open session. New comparisons open on the findings table. Choose **Show on layout** to inspect the selected difference. Use **Find a pin** in the layout sidebar to filter by name. Double-click a pin row to zoom. Click a pin or rectangle to highlight it, scroll to zoom and drag to pan. **Macro properties** edits class, size and obstructions. **Edit** below the pin list changes a pin's name, use, direction and port rectangles. **LEF source** supports text edits and undo. Activate a pin finding in **Comparison** to locate it on the overlay.

Open **View → Command console** for the command dock. The dock and the interactive terminal that launched the GUI both run Tcl in the same interpreter. For example, `gc ui select {result[0]}` selects a bus bit. Scripts can call `gen`, `validate`, `compare`, `lef`, `project` and `ui`. Use `ghostcell --session work ui source script.tcl` to execute a script in the window.

Use `ui open FILE` to load a LEF or comparison and `ui screenshot FILE.png` to capture the window. A clean LEF reloads when a terminal process changes it. If the document has unsaved edits, **Save as** preserves both versions. Use `ui reload --discard` to accept the on-disk version.

## Generation options

Use `--module NAME` to select the RTL module and `--supply-map FILE` for a YAML supply map. Donor timing uses `--ref-lib LIB` and optionally `--donor-cell NAME` and `--donor-output-pin NAME`. Their defaults are `BUF_X1` and `Z`. The related-pin limit defaults to four. Use `--max-related-pins-per-output 0` for all inputs. `--no-validate` skips the post-generation check.

Custom YAML profiles declare `name`, `nominal_voltage`, `manufacturing_grid` and `layer_roles`. Each role lists routing-layer candidates in preference order. Vertical and horizontal roles can fall back to the first corresponding routing direction. The I/O layer must exist. The power role defaults to the horizontal layer. Obstructions use the listed layers present in the technology LEF. [Example profile](examples/tessera-alu/nangate45.yaml)

### Multiple sources and supplies

Repeat `--rtl FILE` in compilation order and use `--module NAME` to select the top. Bundled profiles are `sky130`, `gf180`, and `sg13g2`. Supply the matching technology LEF for each.

A scalar RTL `inout` matching a configured supply is emitted as one rail. For a netlist declaring a supply as an input, pass `--rtl-supply VPWR` and define VPWR in your supply map. Other signal-to-rail name collisions are errors. When validating a published Liberty that declares supplies using ordinary `pin()`, pass its matching LEF or supply map. For cross-view global names use explicit aliases, for example `--supply-alias 'VDD!=VDD'` with both `--lef` and `--lib`.

### Constrain physical pins

```sh
ghostcell gen lef --rtl tests/fixtures/top.sv --pdk sky130 \
  --tech-lef techlibs/sky130/sky130_fd_sc_hd.tlef --outline 80x100 \
  --pin-pitch 4 --side-layer N=met2 --out-dir out
```

Supplying an outline, pitch, pin-order file or side layer selects edge placement. Dimensions and center-to-center pitch are in microns. If the outline is omitted, GhostCell sizes it for the edge assignments. If a supplied outline cannot fit the pins, generation reports the affected edge. Repeat `--side-layer SIDE=LAYER` for W, S, E or N. Supplies occupy the macro interior.

Pass `--pin-order FILE` with sections `#N`, `#E`, `#S`, and `#W` and one full-pin-name regular expression per line. For example, `data_in\[.*\]` selects all bits of data_in. `#BUS_SORT` orders matches numerically. Other pins use available edge capacity. Without constraints GhostCell retains its automatic ring placement.

### Review large comparisons

The overlay identifies the reference and candidate. The Layers menu controls visibility, and View can fit either outline. Select a table row for values and full pin geometry, or activate it to zoom to the pin. Reference editing and Save are disabled during comparison. For LEFs larger than 2 MiB, the initial layout shows pins and defers obstruction geometry. Enable **Obstructions** to load it or open **LEF source** to populate the text editor.
