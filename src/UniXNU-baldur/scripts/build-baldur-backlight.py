#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU screen brightness archive (libBaldurBacklight.a). No firmware and no private input."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (
    build_compile_cmd,
    coalesce_weak_for_fixup_chains,
    defer_constructor,
    load_compile_record,
    load_helper,
    pack_archive_and_invalidate,
    resolve_context,
)


def compile_objects(device: Path, tree: Path, framework: Path, output: Path) -> list[Path]:
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    package = device / "package/BaldurBacklight"
    includes = [output, package, tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    source, obj, late = package / "BaldurBacklight.cpp", output / "BaldurBacklight.o", output / "BaldurBacklight.late.o"
    result = subprocess.run(build_compile_cmd(record, source, obj, includes, flags), cwd=record["directory"], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (output / "BaldurBacklight.log").write_text(result.stdout)
    if result.returncode:
        raise SystemExit(f"{source.name} compile failed:\n{result.stdout[-6000:]}")
    target.check_object(obj.read_bytes(), source.name)
    # The service class is registered by baldur_backlight_start, not with the kernel's own classes.
    defer_constructor(obj, late, "__GLOBAL__sub_I_BaldurBacklight.cpp")
    return [late]


def main() -> None:
    device, tree, framework, _ = resolve_context()
    output = tree / "build/baldur-backlight"
    output.mkdir(parents=True, exist_ok=True)
    objects = compile_objects(device, tree, framework, output)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-backlight")
    pack_archive_and_invalidate(tree, output / "libBaldurBacklight.a", objects, "backlight")


if __name__ == "__main__":
    main()
