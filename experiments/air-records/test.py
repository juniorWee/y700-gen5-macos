#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare the AIR reader on generated stores and optional Apple line tables."""
import argparse
from pathlib import Path
import runpy
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
module = runpy.run_path(str(HERE / "modules.py"))["module"]


def check(ok, message):
    if not ok:
        raise SystemExit(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tree", type=Path, help="NativeMetal source tree after applying the desired patches")
    parser.add_argument("--before", action="store_true", help="require the day116 failures")
    parser.add_argument("--apple", action="store_true", help="also run the installed Apple Metal compiler")
    parser.add_argument("--llvm-dis", help="optional path to an installed llvm-dis")
    args = parser.parse_args()
    cpp = args.tree.resolve() / "cpp/air-to-nir"
    with tempfile.TemporaryDirectory(prefix="air-reader-") as directory:
        temp = Path(directory)
        reader = temp / "reader"
        sources = [cpp / "src" / (f + ".cpp") for f in ("bitcode_reader", "mtlb_parser", "air_metadata")]
        subprocess.run(["xcrun", "clang++", "-std=c++17", "-O1", "-Wall", "-Wextra",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I", cpp / "include", HERE / "reader.cpp", *sources, "-o", reader], check=True)

        def read(path, failure=None, count=1):
            result = subprocess.run([reader, path], capture_output=True, text=True)
            if failure is None:
                check(result.returncode == 0 and not result.stderr,
                      f"{path.name} failed: {result.stderr}")
            else:
                errors = result.stderr.splitlines()
                check(result.returncode == 1 and len(errors) == count and all(failure in s for s in errors),
                      f"{path.name}: expected {count} errors containing {failure!r}, got {result.stderr!r}")
            return result.stdout

        def sample(old, name, **options):
            file = temp / (name + ".bc")
            file.write_bytes(module(old, **options))
            return file

        comparisons = 0
        for forward in (False, True):
            for align in (0, 1, 3, 5, 32):
                for volatile in (0, 1):
                    kwargs = dict(forward=forward, align=align, volatile=volatile)
                    old = sample(True, "old", **kwargs)
                    new = sample(False, "new", **kwargs)
                    normal = read(new)
                    amount = (1 << (align - 1)) if align else 0
                    store = f"store align {amount} volatile {volatile} uses 3:2:L0 "
                    store += "15:1:L2" if forward else "3:1:L1"
                    check(normal.count(store) == 1, f"wrong operands or attributes for {kwargs}")
                    if args.before:
                        read(old, "record code 24 ")
                    else:
                        check(read(old) == normal, f"store mismatch for {kwargs}")
                    if args.llvm_dis and align == 3 and volatile:
                        for path in (old, new):
                            ir = subprocess.check_output([args.llvm_dis, path, "-o", "-"], text=True)
                            check("store volatile i32 " in ir and ", ptr %0, align 4" in ir, "unexpected IR")
                    comparisons += 1
        print(f"{comparisons} pairs of stores checked, including forward references")

        # These synthetic annotations test record dispatch and instruction
        # numbering. The Apple toolchain below provides full debug metadata.
        baseline = read(sample(False, "plain"))
        for code in (33, 35, 61, 62, 63, 64, 65, 66):
            record = (33,) if code == 33 else (code, 1, 2, 0, 0)
            path = sample(False, f"debug-{code}", records=[record])
            if args.before and code != 33:
                read(path, f"record code {code} ")
            else:
                check(read(path) == baseline, f"debug record {code} changed the instruction stream")
        read(sample(False, "blockaddr", records=[(60, 1)]), "record code 60 ")
        if not args.before:
            read(sample(True, "short", omit_flag=True), "INST_STORE_OLD expects")
            for old in (False, True):
                for value in (33, (1 << 32) + 1):
                    read(sample(old, "alignment", align=value), "alignment is not representable")
        print("debug record dispatch and rejection checks passed")
        if not args.apple:
            return
        summaries = []
        for label, flags in (("base", []), ("debug", ["-gline-tables-only", "-frecord-sources"])):
            air, lib = temp / (label + ".air"), temp / (label + ".metallib")
            subprocess.run(["xcrun", "metal", "-c", "-std=macos-metal2.4", *flags,
                            HERE / "stages.metal", "-o", air], check=True)
            subprocess.run(["xcrun", "metallib", air, "-o", lib], check=True)
            if label == "debug" and args.before:
                read(lib, "record code 35 ", 3)
            else:
                summaries.append(read(lib))
        if not args.before:
            check(summaries[0] == summaries[1], "line tables changed the per-entry instruction summaries")
        print("vertex, fragment and compute libraries checked with and without line tables")


if __name__ == "__main__":
    main()
