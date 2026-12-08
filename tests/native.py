"""Exercise the installed command surface and a live offscreen Qt window."""
import gzip
import hashlib
import json
import os
import pty
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

BINARY = Path(sys.argv.pop(1)).resolve()
ROOT = Path(__file__).resolve().parents[1]
FIX = ROOT / "tests/fixtures"
COMPARE = FIX / "compare"
TECH = {"sky130": ROOT / "techlibs/sky130/sky130_fd_sc_hd.tlef",
        "gf180": ROOT / "techlibs/gf180/gf180mcu_5LM_1TM_9K_7t_tech.lef"}


class Native(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.env = dict(os.environ, XDG_RUNTIME_DIR=temp.name, QT_QPA_PLATFORM="offscreen")

    def cli(self, *args, ok=True):
        p = subprocess.run([BINARY, *map(str, args)], cwd=self.work, env=self.env,
                           capture_output=True, text=True, timeout=40)
        self.assertEqual(p.returncode == 0, ok, (args, p.stdout, p.stderr))
        return p.stdout if ok else p.stderr

    def gen(self, *options, rtl=FIX/"top.sv", pdk="sky130", kind="all", ok=True):
        return self.cli("gen", kind, "--rtl", rtl, "--tech-lef", TECH[pdk], "--pdk", pdk,
                        "--out-dir", self.work, *options, ok=ok)

    def test_golden(self):
        for case in ("sky130_default", "gf180_default", "sky130_reflib"):
            with self.subTest(case=case):
                opts = ["--ref-lib", FIX/"donor.lib"] if case.endswith("reflib") else []
                self.gen(*opts, pdk=case.split("_")[0])
                golden = ROOT/"tests/golden"/case
                lef = (self.work/"top.lef").read_text()
                lib = gzip.decompress((self.work/"top.lib.gz").read_bytes()).decode()
                for content in (lef, lib):
                    self.assertNotIn(str(ROOT), content)
                self.assertEqual(re.sub(r"^#.*\n", "", lef, flags=re.M), (golden/"top.lef").read_text())
                self.assertEqual(re.sub(r"^/\*.*?\*/\n", "", lib, flags=re.S), (golden/"top.lib.txt").read_text())

    def test_rtl(self):
        for stem, signal in {"ascending_range":"data_in[0]", "wide_bus":"data_in[127]",
                             "clog2_width":"addr[7]", "signed_port":"sample_in[15]",
                             "nonansi_ports":"data_in[7]", "submodule_instantiation":"data_out",
                             "only_inputs":"", "only_outputs":""}.items():
            with self.subTest(stem=stem):
                result = self.gen(rtl=FIX/"complex"/(stem+".sv"))
                self.assertIn(signal, Path(re.search(r"^lef=(.*)$", result, re.M)[1]).read_text())
        self.assertIn("module=beta", self.gen("--module", "beta", rtl=FIX/"complex/multi_module.sv"))
        for stem in ("bad_width", "unpacked_array", "enum_port", "struct_port", "syntax_error"):
            with self.subTest(stem=stem):
                self.gen(rtl=FIX/"complex"/(stem+".sv"), ok=False)

    def test_validation(self):
        self.gen()
        args = ["validate", "--rtl", FIX/"top.sv", "--tech-lef", TECH["sky130"], "--pdk", "sky130"]
        lib = gzip.decompress((self.work/"top.lib.gz").read_bytes()).decode()
        lef = (self.work/"top.lef").read_text()
        self.cli(*args, "--lef", "top.lef", "--lib", "top.lib.gz", "--with-klayout")
        for old, new in (("nom_voltage : 1.8", "nom_voltage : 9"), ("pg_pin (VDD)", "pg_pin (OTHER)")):
            (self.work/"bad.lib").write_text(lib.replace(old, new))
            self.cli(*args, "--lef", "top.lef", "--lib", "bad.lib", ok=False)
        (self.work/"bad.lef").write_text(lef.replace("PIN clk\n", "PIN new\n").replace("END clk\n", "END new\n"))
        self.cli(*args, "--lef", "bad.lef", ok=False)
        candidate = self.work/"bad.lib"
        for malformed in (lib.rstrip()[:-1], lib + "\n}"):
            candidate.write_text(malformed)
            self.cli(*args, "--lib", candidate, ok=False)
        candidate.write_text('/* } { */\n' + lib + '\n// }')
        self.cli(*args, "--lib", candidate)
        if shutil.which("yosys"):
            self.cli(*args, "--lib", "top.lib.gz", "--with-yosys")
            candidate.write_text(lib.rstrip()[:-1])
            self.cli(*args, "--lib", candidate, "--with-yosys", ok=False)

    def test_compare(self):
        args = ["compare", "lef", COMPARE/"ref.lef"]
        report = self.work/"out/compare_result.json"
        self.cli(*args, COMPARE/"cmp_diff.lef", "--fail-on-difference", ok=False)
        fail = json.loads(report.read_text())
        self.assertEqual(fail["status"], "FAIL")
        self.assertEqual(len(fail["findings"]), 5)
        self.assertNotIn("VDD", fail["pins"]["reference"])
        eco = self.work/"out/block.ptn.pin"
        self.assertRegex(eco.read_text(), r"IOPin: b [^\n]+ E ")
        self.cli(*args, COMPARE/"cmp_diff.lef", "--include-power")
        self.assertIn("VDD", json.loads(report.read_text())["pins"]["reference"])
        self.cli(*args, COMPARE/"cmp_identical.lef")
        self.assertEqual(json.loads(report.read_text())["status"], "PASS")
        self.assertFalse(eco.exists())
        self.cli("compare", "lef", COMPARE/"two_macros.lef", COMPARE/"two_macros.lef", ok=False)

    def test_decimal_overlap(self):
        lef = (COMPARE/"ref.lef").read_text()
        rect = "RECT 0.0000 0.0000 10.0000 10.0000 ;"
        split = "RECT 0 0 5 10 ;\n    RECT 5.0 0 1.0e1 10 ;"
        def report(replacement):
            (self.work/"candidate.lef").write_text(lef.replace(rect, replacement, 1))
            self.cli("compare", "lef", COMPARE/"ref.lef", "candidate.lef")
            return json.loads((self.work/"out/compare_result.json").read_text())
        self.assertEqual(report(split)["status"], "PASS")
        self.assertFalse(report(split.replace("5.0 ", "5.00000000000000001 "))["overlap"]["match"])

    def test_lef_statements_and_polygon_pins(self):
        def macro(shape, direction="OUTPUT"):
            return (f"VERSION 5.8 ; MACRO block SIZE 20 BY 20 ; PIN VDD_OK "
                    f"DIRECTION {direction} ; USE SIGNAL ; PORT LAYER met1 ; {shape} ; "
                    "END END VDD_OK END block END LIBRARY\n")
        ref = macro("RECT 1 1 2 2")
        (self.work/"ref.lef").write_text(ref.replace(" ; ", " ;\n"))
        for text, fields in [(ref, []),
                             (macro("POLYGON 1 1 2 1 2 2 1 2"), []),
                             (macro("POLYGON 1 1 3 1 3 2 1 2"), ["geometry"]),
                             (macro("RECT 1 1 2 2", "OUTPUT TRISTATE"), ["direction"])]:
            (self.work/"edit.lef").write_text(text)
            self.cli("compare", "lef", "ref.lef", "edit.lef")
            report = json.loads((self.work/"out/compare_result.json").read_text())
            self.assertIn("VDD_OK", report["pins"]["reference"])
            self.assertEqual([(r["pin"], r["fields"]) for r in report["findings"]],
                             [("VDD_OK", fields)] if fields else [])

    def test_dense_generation_and_validation(self):
        rtl = self.work/"dense.sv"
        rtl.write_text("module dense(input [511:0] a, output z); assign z=^a; endmodule\n")
        for pdk in TECH:
            self.gen("--with-klayout", rtl=rtl, pdk=pdk, kind="lef")
            lef = (self.work/"dense.lef").read_text()
            boxes = []
            for body in re.findall(r"  PIN \S+\n(.*?)\n  END \S+\n", lef, re.S):
                if "USE SIGNAL" in body:
                    boxes.append(tuple(map(float, re.search(r"RECT ([^;]+);", body)[1].split())))
            self.assertEqual(len(boxes), 513)
            for i, (x,y,X,Y) in enumerate(boxes):
                self.assertFalse(any(min(X,U)>max(x,u) and min(Y,V)>max(y,v)
                                     for u,v,U,V in boxes[:i]), (pdk, i))
            rects = list(re.finditer(r"RECT [^;]+;", lef))
            bad = self.work/"bad.lef"
            for replacement, message in [("", "No conductive geometry"),
                                         (rects[0][0], "Overlapping pin geometry")]:
                bad.write_text(lef[:rects[1].start()] + replacement + lef[rects[1].end():])
                self.assertIn(message, self.cli("validate", "--rtl", rtl, "--pdk", pdk,
                              "--tech-lef", TECH[pdk], "--lef", bad, ok=False))

    def test_identifiers_timing_and_publish_failure(self):
        rtl = self.work/"chip.sv"
        rtl.write_text(r"module chip(input [-1:-8] a, output \data.ready ); endmodule" + "\n")
        self.gen("--max-related-pins-per-output", "2", "--with-klayout", rtl=rtl)
        lib = self.work/"chip.lib.gz"
        lef = self.work/"chip.lef"
        content = gzip.decompress(lib.read_bytes()).decode()
        self.assertEqual(re.findall(r'related_pin\s*:\s*"([^"]*)"', content), ["a[-1] a[-2]"])
        bad = self.work/"bad.lib"
        bad.write_text(content.replace("pg_type : nwell;", "pg_type : pwell;"))
        self.assertIn("pg_type", self.cli("validate", "--rtl", rtl, "--pdk", "sky130", "--tech-lef",
                      TECH["sky130"], "--lef", lef, "--lib", bad, ok=False))
        originals = [lef.read_bytes(), lib.read_bytes()]
        rtl.write_text("module chip(input VDD, output z); endmodule\n")
        self.gen(rtl=rtl, ok=False)
        self.assertEqual([lef.read_bytes(), lib.read_bytes()], originals)
        edited = self.work/"edit.lef"
        edited.write_bytes(originals[0]+b"# external edit\n")
        sha = hashlib.sha256(originals[0]).hexdigest()
        self.cli("lef", "write", lef, "--content-file", edited, "--expected-sha256", sha,
                 "--project", "unknown", ok=False)
        self.assertEqual(lef.read_bytes(), originals[0])
        # Fail after the LEF rename, during project recording, to exercise rollback.
        self.cli("project", "init", "project", "--id", "demo")
        (self.work/"project/.ghostcell/state.json").write_text("invalid state")
        self.cli("lef", "write", lef, "--content-file", edited, "--expected-sha256", sha,
                 "--project", "project", ok=False)
        self.assertEqual(lef.read_bytes(), originals[0])

    def test_large_eco_and_layer_mapping(self):
        def bank(x):
            pins = [f"PIN p{i} DIRECTION INPUT ; PORT LAYER wireA ; RECT {x} {i} 2 {i+1} ; "
                    f"LAYER wireB ; RECT 2 {i} 3 {i+1} ; END END p{i}" for i in range(501)]
            return "MACRO bank SIZE 5 BY 510 ;\n" + "\n".join(pins) + "\nEND bank\n"
        (self.work/"ref.lef").write_text(bank(0))
        (self.work/"edit.lef").write_text(bank(1))
        args = ["compare", "lef", "ref.lef", "edit.lef"]
        self.cli(*args, "--eco-layer", "wireA=7", "--eco-layer", "wireB=8")
        eco = self.work/"out/bank.ptn.pin"
        content = eco.read_text()
        self.assertEqual(content.count("IOPin:"), 501)
        self.assertEqual(content.count("-lyr 7"), 501)
        self.assertEqual(content.count("-lyr 8"), 501)
        self.assertIn("warning=ECO omitted", self.cli(*args))
        self.assertFalse(eco.exists())

    def test_inner_lane_eco(self):
        coords = {"west": (3, 1, 5, 1.5), "east": (15, 1, 17, 1.5),
                  "south": (1, 3, 1.5, 5), "north": (1, 15, 1.5, 17)}
        def make_lef(offset):
            lines = ["VERSION 5.8 ;", "MACRO inner", "  SIZE 20 BY 20 ;"]
            for name, rect in coords.items():
                box = " ".join(str(v + offset) for v in rect)
                lines.extend([f"  PIN {name}", "    DIRECTION INPUT ;", "    USE SIGNAL ;",
                              "    PORT", "      LAYER M3 ;", f"        RECT {box} ;",
                              "    END", f"  END {name}"])
            return "\n".join([*lines, "END inner", "END LIBRARY", ""])
        for name, offset in (("left.lef", 0), ("right.lef", .25)):
            (self.work/name).write_text(make_lef(offset))
        self.cli("compare", "lef", "left.lef", "right.lef")
        rows = [row.split() for row in (self.work/"out/inner.ptn.pin").read_text().splitlines()
                if row.startswith("IOPin:")]
        self.assertEqual({r[1]: r[4] for r in rows},
                         {"west": "W", "east": "E", "south": "S", "north": "N"})

    def test_custom_tech(self):
        (self.work/"tech.lef").write_text("""
LAYER wire-A type Routing ;
  DIRECTION HORIZONTAL ; PITCH .12 .24 ;
  SPACINGTABLE PARALLELRUNLENGTH 0 WIDTH .01 .02 ;
  PROPERTY note "WIDTH 9 ; # ; END wire-A" ; WIDTH .08 ;
END wire-A
LAYER wire.B TYPE ROUTING ; DIRECTION VERTICAL ; PITCH .16 .32 ; WIDTH .09 ; END wire.B
LAYER cut TYPE CUT ; WIDTH .5 ; END cut
""")
        (self.work/"custom.yaml").write_text("""
name: custom
nominal_voltage: 1.8
manufacturing_grid: .005
layer_roles:
  horizontal: [wire-A]
  vertical: [wire.B]
  io: [wire.B]
  obstruction: [wire-A]
""")
        self.cli("gen", "all", "--rtl", FIX/"top.sv", "--pdk-profile", "custom.yaml",
                 "--tech-lef", "tech.lef", "--out-dir", ".")
        text = (self.work/"top.lef").read_text()
        self.assertIn("LAYER wire.B ;", text)
        self.assertIn("LAYER wire-A ;", text)
        self.assertNotIn("LAYER cut", text)
        self.assertIn("RECT 0.0000 3.7950 1.9200 3.8850", text)

    def test_racing_saves(self):
        target = self.work/"target.lef"
        original = (COMPARE/"ref.lef").read_bytes()
        target.write_bytes(original)
        prior = hashlib.sha256(original).hexdigest()
        writers = []
        for name in ("one", "two"):
            staged = self.work/(name+".lef")
            staged.write_bytes(original + f"# {name}\n".encode())
            writers.append(subprocess.Popen([BINARY, "lef", "write", target, "--content-file", staged,
                                            "--expected-sha256", prior], env=self.env,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE))
        for writer in writers:
            writer.communicate(timeout=10)
        self.assertEqual(sorted(w.returncode for w in writers), [0, 1])
        self.assertIn(target.read_bytes(), [(self.work/(name+".lef")).read_bytes() for name in ("one", "two")])

    def test_file_and_project(self):
        f = self.work/"macro.lef"
        args = ["lef", "write", f, "--content-file"]
        self.cli("project", "init", ".", "--id", "native", "--track", f)
        self.cli(*args, COMPARE/"two_macros.lef", "--create", "--project", ".")
        self.cli(*args, COMPARE/"ref.lef", "--create", ok=False)
        doc = json.loads(self.cli("lef", "read", f))
        self.assertEqual(len(doc["macros"]), 2)
        sha = doc["sha256"]
        self.assertEqual(sha, hashlib.sha256(f.read_bytes()).hexdigest())
        corrupt = self.work/"bad.lef"
        corrupt.write_text(re.sub(r"RECT [^;]+;", "RECT 1 2 3 ;", doc["content"], count=1))
        self.assertIn("KLayout", self.cli(*args, corrupt, "--expected-sha256", sha, ok=False))
        self.assertEqual(f.read_text(), doc["content"])
        self.cli(*args, COMPARE/"ref.lef", "--expected-sha256", sha, "--project", ".")
        self.cli(*args, COMPARE/"cmp_diff.lef", "--expected-sha256", sha, ok=False)
        status = json.loads(self.cli("project", "status", "."))
        self.assertEqual(status["revision"], 2)
        self.assertEqual(status["files"]["macro.lef"]["sha256"], hashlib.sha256(f.read_bytes()).hexdigest())
        self.gen("--project", ".")
        status = json.loads(self.cli("project", "status", "."))
        self.assertEqual(status["files"]["top.lib.gz"]["sha256"],
                         hashlib.sha256((self.work/"top.lib.gz").read_bytes()).hexdigest())

    def test_published_bus_interfaces(self):
        rtl = self.work/"bus.v"
        rtl.write_text("module dut(input [1:0] A); endmodule\n")
        prefix = ('library(m) {nom_voltage:1.8; type(pair) {base_type:array; data_type:bit; '
                  'bit_width:2; bit_from:1; bit_to:0; downto:true;} cell(dut) {')
        path = self.work/"published.lib"
        flat = self.work/"flat.lib"
        flat.write_text(prefix + 'pin("A[1:0]"){direction:input;} } }')
        args = ["validate", "--rtl", rtl, "--tech-lef", TECH["sky130"], "--pdk", "sky130", "--lib", path]
        for members in ["", 'pin("A[1]"){} pin("A[1:0]"){capacitance:0.1;}',
                        'pin("A[1]"){direction:input;} pin("A[0]"){direction:input;}']:
            path.write_text(prefix + 'bus(A){bus_type:pair;direction:input;' + members + '}}}')
            self.cli(*args)
            self.cli("compare", "lib", flat, path, "--fail-on-difference")
        if shutil.which("yosys"):
            self.cli(*args, "--with-yosys")
        path.write_text(path.read_text().replace("direction:input", "direction:output"))
        self.cli(*args, ok=False)
        self.cli("compare", "lib", flat, path, "--fail-on-difference", ok=False)
        report = json.loads((self.work/"out/lib_interface_result.json").read_text())
        self.assertEqual({r["pin"] for r in report["findings"]}, {"A[0]", "A[1]"})

    def test_external_lef_and_supply_semantics(self):
        rtl = self.work/"chip.v"
        rtl.write_text("module chip(input a); endmodule\n")
        path = self.work/"p.lef"
        base = ('MACRO chip SIZE 20 BY 336.46 ; PIN a PORT LAYER met5 ; '
                'RECT 0 16.22 1 336.46 ; END END a '
                'PIN VPWR! DIRECTION INOUT ; USE POWER ; PORT LAYER met4 ; '
                'RECT 2 1 3 2 ; END END VPWR! END chip\n')
        path.write_text(base)
        args = ["validate", "--rtl", rtl, "--pdk", "sky130", "--tech-lef", TECH["sky130"], "--lef", path]
        self.cli(*args, "--strict-bounds")
        explicit = self.work/"explicit.lef"
        explicit.write_text(base.replace("PIN a PORT", "PIN a DIRECTION INPUT ; USE SIGNAL ; PORT"))
        self.cli("compare", "lef", path, explicit, "--fail-on-difference")
        path.write_text(base.replace("PIN a PORT", "PIN a USE CLOCK ; PORT").replace("met5", "met2"))
        self.assertNotIn("Unexpected layer", self.cli(*args))
        path.write_text(base.replace("1 336.46", "1 336.47"))
        self.assertIn("placement outline", self.cli(*args))
        self.cli(*args, "--strict-bounds", ok=False)
        lib = self.work/"chip.lib"
        lib.write_text('library(m){nom_voltage:1.8;cell(chip){pin(a){direction:input;} pin(VPWR){direction:inout;}}}')
        self.cli(*args, "--lib", lib, ok=False)
        self.cli(*args, "--lib", lib, "--supply-alias", "VPWR!=VPWR")
        lib.write_text(lib.read_text().replace("pin(VPWR)", "pin(UNEXPECTED)"))
        self.cli(*args, "--lib", lib, "--supply-alias", "VPWR!=VPWR", ok=False)

    def test_constrained_edges_and_rtl_supplies(self):
        rtl, child = self.work/"chip.v", self.work/"child.v"
        child.write_text("module child(input x, output y); assign y=x; endmodule\n")
        rtl.write_text("module chip(inout VDD, input VSS, input [1:0] d, output z); child c(d[0],z); endmodule\n")
        order = self.work/"pin_order.cfg"
        order.write_text("#BUS_SORT\n#N\nd\\[.*\\]\n#W\nz\n")
        args = ["--rtl", child, "--module", "chip", "--rtl-supply", "VSS", "--pin-order", order,
                "--outline", "25x32", "--side-layer", "N=met2", "--pin-pitch", "2"]
        self.gen(*args, rtl=rtl)
        lef = (self.work/"chip.lef").read_text()
        self.assertEqual(lef.count("  PIN VDD\n"), 1)
        self.assertIn("SIZE 25.0000 BY 32.0000", lef)
        pins = re.findall(r"PIN (d\[\d\]).*?LAYER met2 ;\s+RECT ([^;]+);", lef, re.S)
        self.assertEqual([n for n, box in pins], ["d[0]", "d[1]"])
        self.assertTrue(all(float(box.split()[3]) == 32 for n, box in pins))
        before = (self.work/"chip.lef").read_bytes()
        order.write_text("#W\nno_such_pin\n")
        self.gen(*args, rtl=rtl, ok=False)
        self.assertEqual((self.work/"chip.lef").read_bytes(), before)

    def test_live_gui(self):
        f = self.work/"local macro.lef"
        shutil.copy(COMPARE/"ref.lef", f)
        with (self.work/"window.log").open("w+") as logs:
            tty, slave = pty.openpty()
            self.addCleanup(os.close, tty)
            self.addCleanup(os.close, slave)
            proc = subprocess.Popen([BINARY, "gui", "--session", "demo"], stdin=slave, cwd=self.work,
                                    env=self.env, stdout=logs, stderr=logs)
            try:
                for trial in range(100):
                    if proc.poll() is not None:
                        logs.seek(0)
                        self.fail(logs.read())
                    if (self.work/"ghostcell-demo").exists():
                        break
                    time.sleep(.05)
                session = ["--session", "demo"]
                def ui(*args):
                    return json.loads(self.cli(*session, "ui", *args))
                def until(field, value):
                    for trial in range(80):
                        if ui("status")[field] == value:
                            return
                        time.sleep(.05)
                    self.fail(f"window did not reach {field}={value}")
                self.assertEqual(ui("status")["tab"], "start")
                self.assertEqual(ui("example")["tab"], "comparison")
                self.assertEqual(ui("status")["findings"], 5)
                self.assertEqual(ui("select", "b")["tab"], "layout")
                self.assertEqual(ui("open", f)["macro"], "block")
                os.write(tty, b"set pin z; gc ui select $pin\n")
                until("selected_pin", "z")
                self.assertTrue(ui("set-pin", "a", "DIRECTION", "OUTPUT")["dirty"])
                self.assertNotIn("PIN a\n    DIRECTION OUTPUT", f.read_text())
                self.assertFalse(ui("save")["dirty"])
                self.assertIn("PIN a\n    DIRECTION OUTPUT", f.read_text())
                sha = ui("status")["sha256"]
                self.cli("lef", "write", f, "--content-file", COMPARE/"ref.lef", "--expected-sha256", sha)
                until("sha256", hashlib.sha256(f.read_bytes()).hexdigest())
                ui("set-pin", "z", "USE", "CLOCK")
                f.write_text(f.read_text()+"\n# edited externally\n")
                until("conflict", True)
                self.cli(*session, "ui", "save", ok=False)
                self.assertTrue(ui("status")["dirty"])
                ui("reload", "--discard")
                (self.work/"commands.tcl").write_text("set p b\ngc ui select $p\n")
                self.assertEqual(ui("source", "commands.tcl")["selected_pin"], "b")
                self.cli(*session, "compare", "lef", f, COMPARE/"cmp_diff.lef", "--out-dir", "report")
                self.assertEqual(ui("tab", "comparison")["findings"], 5)
                original = f.read_bytes()
                self.cli(*session,"ui","set-pin","a","USE","CLOCK",ok=False)
                self.cli(*session,"ui","save",ok=False)
                self.assertEqual(f.read_bytes(),original)
                report = self.work/"report/compare_result.json"
                moved = report.rename(self.work/"moved.json")
                until("report", "")
                self.assertEqual(ui("status")["findings"], 0)
                ui("set-pin", "a", "USE", "CLOCK")
                self.cli(*session, "ui", "open", moved, ok=False)
                self.assertTrue(ui("status")["dirty"])
                ui("reload", "--discard")
                self.cli(*session, "ui", "tab", "unknown", ok=False)
                self.cli(*session, "gen", "all", "--rtl", FIX/"top.sv", "--pdk", "sky130",
                         "--tech-lef", TECH["sky130"], "--out-dir", "generated")
                self.assertEqual(ui("status")["path"], str(self.work/"generated/top.lef"))
                error = self.cli(*session, "gen", "all", "--rtl", FIX/"top.sv", "--pdk", "unknown",
                                 "--tech-lef", TECH["sky130"], ok=False)
                self.assertIn("Unknown PDK", error)
                library = self.work/"generated/top.lib.gz"
                self.cli(*session, "compare", "lib", library, library, "--out-dir", "interfaces")
                self.assertEqual(ui("status")["report"], str(self.work/"interfaces/lib_interface_result.json"))
                ui("close")
                self.assertEqual(proc.wait(timeout=10), 0)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()


if __name__ == "__main__":
    unittest.main(verbosity=2)
