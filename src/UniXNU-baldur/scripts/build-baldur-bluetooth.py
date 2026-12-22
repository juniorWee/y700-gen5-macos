#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU Bluetooth archive (libBaldurBluetooth.a).

The controller's firmware is not in it: the driver reads it at run time from the tablet's own bluetooth_a/b and modem_a/b partitions.
libBaldurWifi.a must be linked too: it holds the power sequencer of the chip (BaldurWcnPower.cpp).

  build-baldur-bluetooth.py           the archive
  build-baldur-bluetooth.py --check   compile only, the archive and the kernel's link input stay as they are
"""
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
    source = device / "package/BaldurBluetooth"
    output = tree / "build/baldur-bluetooth"
    output.mkdir(parents=True, exist_ok=True)
    includes = [output, source, device / "package/BaldurWifi", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    c_flags = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-unused-function"]
    cxx_flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-implicit-int-conversion",
                 "-Wno-missing-field-initializers"]
    objects = []
    for record, name, flags, c_only in (
        (c, "BtDaemons.c", c_flags, True),
        (c, "BtFat.c", c_flags, True),
        (c, "BtFirmware.c", c_flags, True),
        (c, "BtTty.c", c_flags, True),
        (cxx, "BaldurBluetooth.cpp", cxx_flags, False),
    ):
        path = source / name
        obj = output / f"{path.stem}.o"
        result = subprocess.run(build_compile_cmd(record, path, obj, includes, flags, c_only=c_only), cwd=record["directory"], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{name} compile failed:\n{result.stdout[-6000:]}")
        if "warning:" in result.stdout:
            print(f"{name}: warnings, see {output / (path.stem + '.log')}")
        data = obj.read_bytes()
        target.check_object(data, name)
        if b"__mod_init_func" in data:
            raise SystemExit(f"{name}: a static constructor would run at every start of the kernel, also with baldur-bt=0")
        objects.append(obj)
    if "--check" in sys.argv[1:]:
        print(f"baldur-bluetooth: {len(objects)} objects compile")
        return
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-bluetooth")
    pack_archive_and_invalidate(tree, output / "libBaldurBluetooth.a", objects, "bluetooth")


if __name__ == "__main__":
    main()
