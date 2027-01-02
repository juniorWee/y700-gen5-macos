#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU idle archive (libBaldurIdle.a): core retention, the GPU's vote on a dark panel, the preparation of a system sleep."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (
    build_compile_cmd,
    coalesce_weak_for_fixup_chains,
    load_compile_record,
    load_helper,
    pack_archive_and_invalidate,
    resolve_context,
)


def main() -> None:
    device, tree, framework, _ = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    output = tree / "build/baldur-idle"
    output.mkdir(parents=True, exist_ok=True)
    source = device / "package/BaldurIdle"
    includes = [source, device / "package/BaldurPlatform", device / "package/BaldurQcom", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    c_flags = ["-O2", "-Wno-sign-conversion"]
    cxx_flags = ["-O2", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    objects = []
    for name in ("BaldurIdle.cpp", "BaldurSleep.cpp", "BaldurWakeLine.cpp", "BaldurDepth.cpp", "BaldurWakers.cpp", "BaldurIdleDefaults.c"):
        path = source / name
        is_c = path.suffix == ".c"
        record = c if is_c else cxx
        obj = output / (path.stem + ".o")
        result = subprocess.run(build_compile_cmd(record, path, obj, includes, c_flags if is_c else cxx_flags, c_only=is_c),
                                cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{name} compile failed:\n{result.stdout[-6000:]}")
        if result.stdout.strip():
            print(f"{name}: warnings, see {output / (path.stem + '.log')}")
        target.check_object(obj.read_bytes(), name)
        if b"__mod_init_func" in obj.read_bytes():
            raise SystemExit(f"{name}: has a static constructor, which would run at boot whatever the boot arguments say")
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-idle")
    archive = output / "libBaldurIdle.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "idle")
    else:
        # The helper also deletes the linked kernel, so that it is linked again. While no image links this archive, leave it alone.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")


if __name__ == "__main__":
    main()
