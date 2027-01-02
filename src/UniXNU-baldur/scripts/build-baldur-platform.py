#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU platform power archive (libBaldurPlatform.a): battery, buttons, restart and power-off, SysCfg, thermal levels and
the software Apple Credential Manager. No firmware goes into it.

Needs libBaldurQcom.a (GLINK, SMEM), libBaldurTouch.a (HID device, CPU temperature) and the kernel's own UniXNU archives at link time.
"""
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

# (file, late): the IOKit classes in a "late" file have Apple's names. Its constructor must not run at boot; the driver calls it after it
# has seen that no class of these names exists.
SOURCES = (
    ("BaldurPlatform.cpp", False),
    ("BaldurPowerOff.cpp", False),
    ("BaldurBattery.cpp", False),
    ("BaldurSmartBattery.cpp", True),
    ("BaldurSmc.cpp", True),
    ("BaldurButtons.cpp", False),
    ("BaldurStartCounter.cpp", False),
    ("BaldurLid.cpp", False),
    ("BaldurScreen.cpp", False),
    ("BaldurSysCfg.cpp", True),
    ("BaldurThermalLevel.cpp", True),
    ("acm/MinimalAppleACMRegistry.c", False),
    ("acm/MinimalAppleACM.cpp", True),
    ("acm/MinimalAppleACMProbe.cpp", False),
)


def compile_objects(device: Path, tree: Path, framework: Path, output: Path) -> list[Path]:
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    output.mkdir(parents=True, exist_ok=True)
    source = device / "package/BaldurPlatform"
    includes = [output, source, source / "acm", device / "package/BaldurQcom", device / "package/BaldurTouch",
                tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    c_flags = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-unused-function"]
    cxx_flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    objects = []
    for name, late in SOURCES:
        path = source / name
        is_c = path.suffix == ".c"
        record = c if is_c else cxx
        obj = output / (path.stem + ".o")
        result = subprocess.run(build_compile_cmd(record, path, obj, includes, c_flags if is_c else cxx_flags, c_only=is_c),
                                cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{path.name} compile failed:\n{result.stdout[-6000:]}")
        if result.stdout.strip():
            print(f"{path.name}: warnings, see {output / (path.stem + '.log')}")
        target.check_object(obj.read_bytes(), path.name)
        if late:
            deferred = obj.with_suffix(".late.o")
            defer_constructor(obj, deferred, f"__GLOBAL__sub_I_{path.name}")
            target.check_object(deferred.read_bytes(), deferred.name)
            obj = deferred
        elif b"__mod_init_func" in obj.read_bytes():
            raise SystemExit(f"{path.name}: has a static constructor, which would run at boot whatever the boot arguments say")
        objects.append(obj)
    return objects


def main() -> None:
    device, tree, framework, _ = resolve_context()
    output = tree / "build/baldur-platform"
    objects = compile_objects(device, tree, framework, output)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-platform")
    archive = output / "libBaldurPlatform.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "platform")
    else:
        # The helper also deletes the linked kernel, so that it is linked again. While no image links this archive, that would only take the
        # kernel away from whoever is using it.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")
    print(f"TB323FU platform: {len(objects)} objects, no firmware")


if __name__ == "__main__":
    main()
