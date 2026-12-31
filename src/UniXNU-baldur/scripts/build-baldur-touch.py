#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU touch screen, CPU clock and memory path archive (libBaldurTouch.a).

The controller has no flash: the tablet's own novatek_ts_fw.bin (from its /vendor/firmware) is linked in from the private directory
in BALDUR_TOUCH_FW_DIR, and is never committed.
"""
from __future__ import annotations

import hashlib
import os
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
from baldur_hid_abi import emit_hid_slots, emit_pointer_slots


def main() -> None:
    device, tree, framework, lock = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    directory = os.environ.get("BALDUR_TOUCH_FW_DIR", "").strip()
    firmware = Path(directory) / "novatek_ts_fw.bin"
    if not directory or not firmware.is_file():
        raise SystemExit("Set BALDUR_TOUCH_FW_DIR to the private directory with this tablet's novatek_ts_fw.bin")
    data = firmware.read_bytes()

    output = tree / "build/baldur-touch"
    output.mkdir(parents=True, exist_ok=True)
    emit_hid_slots(framework, device, lock, output / "BaldurHidSlots.h")
    emit_pointer_slots(framework, device, lock, output / "BaldurPointerAbi.h")
    rows = "\n".join(",".join(str(b) for b in data[i:i + 32]) + "," for i in range(0, len(data), 32))
    (output / "BaldurTouchFirmware.c").write_text(
        "#include <stdint.h>\n"
        "extern const uint8_t baldur_touch_fw[];\nextern const uint32_t baldur_touch_fw_len;\n"
        f"const uint32_t baldur_touch_fw_len = {len(data)}u;\nconst uint8_t baldur_touch_fw[] = {{\n{rows}\n}};\n")

    source = device / "package/BaldurTouch"
    includes = [output, source, tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    c_flags = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-unused-function"]
    cxx_flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    objects = []
    for record, path, flags, c_only in (
        (c, source / "BaldurNvtProtocol.c", c_flags, True),
        (c, output / "BaldurTouchFirmware.c", c_flags, True),
        (cxx, source / "BaldurGpiSpi.cpp", cxx_flags, False),
        (cxx, source / "BaldurHidDevice.cpp", cxx_flags, False),
        (cxx, source / "BaldurTouch.cpp", cxx_flags, False),
        (cxx, source / "BaldurMouse.cpp", cxx_flags, False),
        (cxx, source / "BaldurPointer.cpp", cxx_flags, False),
        (cxx, device / "package/BaldurPower/BaldurCpuFreq.cpp", cxx_flags, False),
        (cxx, device / "package/BaldurPower/BaldurMemory.cpp", cxx_flags, False),
        (cxx, device / "package/BaldurPower/BaldurLlcc.cpp", cxx_flags, False),
        (cxx, device / "package/BaldurPower/BaldurMorePages.cpp", cxx_flags, False),
    ):
        obj = output / (path.stem + ".o")
        result = subprocess.run(build_compile_cmd(record, path, obj, includes, flags, c_only=c_only), cwd=record["directory"],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{path.name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), path.name)
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-touch")
    pack_archive_and_invalidate(tree, output / "libBaldurTouch.a", objects, "touch")
    print(f"TB323FU touch: firmware {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]}")


if __name__ == "__main__":
    main()
