#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the TB323FU DisplayPort driver (package/BaldurDp) into build/baldur-dp/libBaldurDp.a. Needs libBaldurGopDisplay.a at link time.

The external display is a second object of the family class that drives the panel; its layout is generated from the same description
(scripts/legacy-display-26C5035r.json) by the same functions as for the panel's (scripts/build-baldur-gop-display.py)."""
import importlib.util
import json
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

CLASS = "BaldurDpDisplay"


def need(condition, message):
    if not condition:
        raise SystemExit(f"build-baldur-dp: {message}")


def check_methods(gop, abi: dict, data: bytes) -> dict:
    """Every method of the compiled class is signed as the family's callers expect, and the ones written here are exactly the described ones."""
    sections, symbols = gop.object_layout(data)
    entries = gop.object_vtable(data, sections, symbols, f"__ZTV{len(CLASS)}{CLASS}", len(abi["slots"]))
    need(all(entries), "the class's method table is not complete")
    owned, base = set(), {}
    labels = {abi["names"][name][0] if name in abi["names"] else name for name in abi["methods"]}  # they are declared under other names
    for slot, (symbol, diversity) in enumerate(entries):
        label, expected = gop.demangled_label(symbol, CLASS), int(abi["slots"][slot][1], 16)
        if slot < abi["base_slots"]:
            if label in gop.IOSERVICE_SLOTS:
                need(diversity == expected, f"{label} (entry {slot}) is signed {diversity:#x}, {expected:#x} is expected")
                base[label] = slot
            continue
        need(diversity == expected or slot in gop.REBOUND_SLOTS, f"entry {slot} is signed {diversity:#x}, {expected:#x} is expected")
        if label in labels:
            owned.add(slot)
    need(owned == set(abi["methods"].values()), f"own methods {sorted(owned)} are not the described ones {sorted(abi['methods'].values())}")
    need(set(base) == set(gop.IOSERVICE_SLOTS), f"base methods {sorted(base)}")
    return base


def main() -> None:
    device, tree, framework, lock = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    spec = importlib.util.spec_from_file_location("gop_display", device / "scripts/build-baldur-gop-display.py")
    gop = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gop)
    source, output = device / "package/BaldurDp", tree / "build/baldur-dp"
    output.mkdir(parents=True, exist_ok=True)
    abi = json.loads((device / "scripts" / gop.FIXTURE).read_text())
    need(abi["kernelcache_sha256"] == lock["ipsw"]["kernelcache_sha256"], "the class description is for another system")
    gop.generate_abi_header(output / "OriginalLegacyFramebufferABI.h", abi)
    by_label = {gop.IOSERVICE_SLOTS[i]: slot for i, slot in enumerate((190, 191, 22, 259, 245, 188))}  # checked against the compiled class below
    gop.generate_traits(output / "GopDisplayTraits.h", abi, sorted(abi["methods"].values()), by_label)
    (output / "GopDisplayTraits.cpp").unlink()  # its tables are in libBaldurGopDisplay.a

    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    includes = [output, source, framework / "drivers/GopFramebuffer", device / "package/BaldurGopDisplay", device / "package/BaldurBacklight",
                tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers", "-Wno-unused-function",
             "-Wno-unused-const-variable"]
    objects = []
    for name in ("BaldurDp.cpp", "BaldurDpDisplay.cpp", "BaldurDpFit.cpp"):
        obj = output / (Path(name).stem + ".o")
        command = build_compile_cmd(record, source / name, obj, includes, flags)
        if name == "BaldurDpDisplay.cpp":  # as the panel's class
            command = ["--target=arm64e-apple-ios27.0" if part.startswith("--target=") else part for part in command]
        if name == "BaldurDpFit.cpp":  # vector registers, as package/BaldurGopDisplay/PanelTurn.cpp
            command = [part for part in command if part != "-mgeneral-regs-only"] + ["-O2"]
        result = subprocess.run(command, cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(result.stdout)
        need(result.returncode == 0, f"{name} compile failed:\n{result.stdout[-8000:]}")
        target.check_object(obj.read_bytes(), name)
        if name == "BaldurDpDisplay.cpp":  # its class is registered when the display is made, not at boot
            need(check_methods(gop, abi, obj.read_bytes()) == by_label, "the base methods are at other places")
            late = output / "BaldurDpDisplay.late.o"
            defer_constructor(obj, late, "__GLOBAL__sub_I_BaldurDpDisplay.cpp")
            obj = late
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-dp")
    pack_archive_and_invalidate(tree, output / "libBaldurDp.a", objects, "dp")


if __name__ == "__main__":
    main()
