#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build libBaldurQcom.a: the Qualcomm transport helpers every TB323FU driver shares (package/BaldurQcom)."""
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (build_compile_cmd, coalesce_weak_for_fixup_chains, load_compile_record, load_helper,
                                 pack_archive_and_invalidate, resolve_context)


def main() -> None:
    device, tree, framework, _ = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    record = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    source, output = device / "package/BaldurQcom", tree / "build/baldur-qcom"
    output.mkdir(parents=True, exist_ok=True)
    objects = []
    for path in sorted(source.glob("*.c")):
        obj = output / (path.stem + ".o")
        cmd = build_compile_cmd(record, path, obj, [source, tree / ".cache/xnu-work/osfmk"],
                                ["-Os", "-ffreestanding", "-fno-builtin", "-Wno-unused-function"], c_only=True)
        result = subprocess.run(cmd, cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{path.name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), path.name)
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-qcom")
    pack_archive_and_invalidate(tree, output / "libBaldurQcom.a", objects, "qcom")


if __name__ == "__main__":
    main()
