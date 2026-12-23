#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the TB323FU card slot driver (package/BaldurSd) into build/baldur-sd/libBaldurSd.a. Its disk is a subclass of the
IOBlockStorageDevice in libShengSourceStorage.a and is compiled against the same headers; libBaldurQcom.a has the requests to the power firmware."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (  # noqa: E402
    build_compile_cmd,
    coalesce_weak_for_fixup_chains,
    defer_constructor,
    load_compile_record,
    load_helper,
    pack_archive_and_invalidate,
    resolve_context,
)


def main() -> None:
    device, tree, framework, _ = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    storage = tree / "build/sheng-source-storage"
    abi = storage / "macos-target.h"  # without it the class of macOS 27 lacks three methods in the middle
    if not abi.is_file() or not (storage / "headers/include/IOKit/storage/IOBlockStorageDevice.h").is_file():
        raise SystemExit("build-baldur-sd: build/sheng-source-storage has no macOS headers; build that archive first")
    source, output = device / "package/BaldurSd", tree / "build/baldur-sd"
    output.mkdir(parents=True, exist_ok=True)
    includes = [storage / "headers/include", source, device / "package/BaldurQcom", tree / ".cache/xnu-work/osfmk"]
    flags = ["-Os", "-Dconstinit=", "-include", str(abi), "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers",
             "-Wno-unused-function", "-Wno-unused-const-variable"]
    objects = []
    for name in ("BaldurSd.cpp", "BaldurSdDisk.cpp"):
        obj = output / (Path(name).stem + ".o")
        result = subprocess.run(build_compile_cmd(record, source / name, obj, includes, flags), cwd=record["directory"], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{name} compile failed:\n{result.stdout[-8000:]}")
        if result.stdout.strip():
            print(result.stdout[-4000:])
        target.check_object(obj.read_bytes(), name)
        if name == "BaldurSdDisk.cpp":  # its class is registered when the driver starts, not at boot
            late = output / "BaldurSdDisk.late.o"
            defer_constructor(obj, late, "__GLOBAL__sub_I_BaldurSdDisk.cpp")
            obj = late
        elif b"__mod_init_func" in obj.read_bytes():
            raise SystemExit(f"{name} has something to construct at boot")
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-sd")
    pack_archive_and_invalidate(tree, output / "libBaldurSd.a", objects, "sd")


if __name__ == "__main__":
    main()
