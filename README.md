<p><a href="https://easychip.org"><img src="assets/easychip.svg" alt="EasyChip" height="34"></a> &nbsp; <img src="assets/logo.svg" height="44" alt="GhostCell mascot"></p>

# GhostCell

[User manual (PDF)](docs/GhostCell-User-Manual.pdf) · [Developer manual and PDK guide (PDF)](docs/GhostCell-Developer-Manual.pdf)

GhostCell turns a SystemVerilog module's ports into a macro LEF and a Liberty timing abstract for early floorplanning. It also compares two LEFs, reports changed pins and can write an ECO pin-placement file. The generated timing is synthetic or cloned from a donor cell. Use characterized data for signoff.

The same C++ executable runs batch jobs and opens the Qt desktop. From the repository root, start the local build.

```sh
build/native/ghostcell gui
```

Choose **Explore a sample comparison** to try the viewer without supplying any files. The sample has five findings. Under **Changed pins**, select `b` to see how its rectangle moved, then choose **Show on layout**. Use the **Comparison** tab to return to the findings.

![GhostCell showing the changed pin and its reference and candidate rectangles](docs/workspace.png)

To inspect your own macro, choose **Open file…**. You can also open the included routed ALU directly with `build/native/ghostcell gui examples/tessera-alu/alu.lef`. Type a name in **Find a pin** and double-click its row to zoom. Open **View → Command console** to control the same session with Tcl.

The desktop and manuals use the graphite surfaces, Archivo headings and IBM Plex Mono command text from the [EasyChip website](https://easychip.org). The purple mascot identifies GhostCell, and the EasyChip wordmark sits on black so it reads in both GitHub themes. Both PDFs are also available from the desktop **Help** menu.

## Get the executable

If you have the Linux Debian package, install it with `sudo apt install ./build/release/ghostcell_0.2.0_amd64.deb`. For an AppImage or relocatable archive, see the [package instructions](PACKAGING.md).

To build from source on Ubuntu 24.04, run the following from the repository root. CMake fetches the pinned slang SystemVerilog frontend if it cannot find an installed copy.

```sh
sudo apt install build-essential git cmake ninja-build pkg-config python3 qtbase5-dev libqt5svg5 tcl-dev libyaml-cpp-dev zlib1g-dev klayout yosys
cmake -S . -B build/native -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/native --parallel 2
ctest --test-dir build/native --output-on-failure
```

The walkthrough below uses `ghostcell` from the shell. For a source build, run `export PATH="$PWD/build/native:$PATH"` from the repository root in each terminal.

## Generate and validate a macro

This command generates both abstracts from the included RTL, checks the LEF with KLayout and checks the Liberty file with Yosys.

```sh
ghostcell gen all --rtl tests/fixtures/top.sv \
  --pdk sky130 --tech-lef techlibs/sky130/sky130_fd_sc_hd.tlef \
  --out-dir build/demo --with-klayout --with-yosys
```

This writes `build/demo/top.lef` for placement and routing and `build/demo/top.lib.gz` for timing-library readers. Use `gen lef` or `gen lib` when you need only one output. For your own design, supply your RTL and matching technology LEF. The bundled profiles are `sky130`, `gf180`, and `sg13g2`. Use `--pdk-profile profile.yaml` for a custom technology.

## Edit a pin from the GUI or terminal

In the first terminal, make a working copy of the generated LEF and open it in a named session.

```sh
cp build/demo/top.lef build/demo/edited.lef
ghostcell gui build/demo/edited.lef --session work
```

In a second terminal at the repository root, highlight a bus bit in the open window, then mark `clk` as a clock pin and save the edit.

```sh
ghostcell --session work ui select 'data_out[0]'
ghostcell --session work ui set-pin clk USE CLOCK
ghostcell --session work ui save
```

The equivalent GUI action is to select `clk`, click **Edit**, change **Use** to `CLOCK`, accept the dialog and click **Save**. The window’s console and the interactive terminal that launched it both accept Tcl. To select the same bus bit there, enter `gc ui select {data_out[0]}`. The braces keep Tcl from interpreting the brackets.

## Compare the original and edited LEFs

From the second terminal, send the comparison to the same window.

```sh
ghostcell --session work compare lef build/demo/top.lef build/demo/edited.lef \
  --out-dir build/demo/compare
```

Open the **Comparison** tab or run `ghostcell --session work ui tab comparison`. This example shows **FAIL**, **1 finding**, and **1 pin mismatch**. Under **Changed pins**, the row for `clk` lists `use` as the changed field. The tab also counts missing and extra pins and shows whether macro size and overlap match.

Comparison references are read-only. Select a finding to inspect the two values, use the filter to narrow the table, and activate a pin finding to zoom to it.

The command writes `build/demo/compare/compare_result.json`. Omit `--session work` to run headlessly. Add `--fail-on-difference` when a difference should give a CI job a nonzero exit code.

To compare Liberty interfaces, run `ghostcell compare lib reference.lib candidate.lib --cell top`. The interface report covers expanded bus pins, directions, supply roles and nominal voltage. Timing tables and characterization require a separate timing comparison.

[Command reference](TOOL_USAGE.md) · [Linux packages](PACKAGING.md) · [Tessera ALU example](examples/tessera-alu/README.md)

The native C++ and Qt implementation lives on `main`. The previous Python and Tauri implementation is available on the [legacy branch](https://github.com/EasyChip/GhostCell/tree/legacy).

## How to contribute

[Create a GitHub issue](https://github.com/EasyChip/ghostcell/issues/new) to report a bug, suggest a feature, or propose a code or documentation change. Pull requests are disabled.

- For a bug, include your GhostCell version, the command or steps to reproduce it, and what you expected to happen. If you can share a minimal RTL, LEF, or Liberty example, attach it to the issue.
- For a feature or proposed change, describe what you want to do and where the current workflow falls short.
