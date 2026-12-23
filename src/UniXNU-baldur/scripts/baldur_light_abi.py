#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""BaldurLightSlots.h: Apple's class IOHIDEventService as it is in the pinned kernel collection (as baldur_hid_abi.py does for IOHIDDevice)."""
from __future__ import annotations

import struct
import sys
from pathlib import Path

from baldur_hid_abi import find_kernelcache

KEXT = "com.apple.iokit.IOHIDFamily"
ADDRESSES = {
    "BALDUR_LIGHT_METACLASS_VA": "__ZN17IOHIDEventService10gMetaClassE",
    "BALDUR_LIGHT_C2_VA": "__ZN17IOHIDEventServiceC2EPK11OSMetaClass",
    "BALDUR_LIGHT_MAKE_EVENT_VA": "__ZN10IOHIDEvent23ambientLightSensorEventEyjjjjjj",
}
SLOTS = {
    "BALDUR_LIGHT_SLOT_GET_METACLASS": "__ZNK17IOHIDEventService12getMetaClassEv",
    "BALDUR_LIGHT_SLOT_DISPATCH": "__ZN17IOHIDEventService13dispatchEventEP10IOHIDEventj",
    "BALDUR_LIGHT_SLOT_COPY_EVENT": "__ZN17IOHIDEventService9copyEventEjP10IOHIDEventj",
    "BALDUR_LIGHT_SLOT_COPY_MATCHING": "__ZN17IOHIDEventService17copyMatchingEventEP12OSDictionary",
}


def emit_light_slots(framework: Path, device: Path, lock: dict, header: Path) -> None:
    path = find_kernelcache(framework, device, lock)
    sys.path.insert(0, str(framework / "kits/XnuPrelink"))
    import kc_image  # type: ignore

    data = path.read_bytes()
    image = kc_image.Image(data)
    if KEXT not in image.entries:
        raise SystemExit(f"{KEXT} is not in the kernel collection")
    names = {name: va for va, found in kc_image.Image(data, image.entries[KEXT][1]).symbols().items() for name in found}
    wanted = [*ADDRESSES.values(), *SLOTS.values(), "__ZTV17IOHIDEventService", "__ZN17IOHIDEventService9MetaClassC2Ev"]
    if missing := [name for name in wanted if name not in names]:
        raise SystemExit(f"{KEXT} has no {', '.join(missing)}")

    # MetaClass::MetaClass() hands the instance size to OSMetaClass's constructor as its fourth argument: movz w3, #size.
    at = image.offset(names["__ZN17IOHIDEventService9MetaClassC2Ev"], 128)
    sizes = [word >> 5 & 0xffff for (word,) in struct.iter_unpack("<I", data[at:at + 128]) if word & 0xffe0001f == 0x52800003]
    if not sizes:
        raise SystemExit("no instance size in IOHIDEventService::MetaClass's constructor")

    table, fixups, targets, diversities = names["__ZTV17IOHIDEventService"] + 16, image.fixups(), [], []
    while (entry := fixups.get(table + 8 * len(targets))) is not None:
        target, signed, key, diversity, by_address = entry
        if not (signed and by_address and key == 0 and diversity is not None):
            raise SystemExit(f"IOHIDEventService, entry {len(targets)}: not signed as a table entry")
        targets.append(target)
        diversities.append(diversity)
    lines = ["#pragma once", "#include <stdint.h>"]
    lines += [f"#define {macro} {names[name]:#x}ULL" for macro, name in ADDRESSES.items()]
    lines += [f"#define BALDUR_LIGHT_VTABLE_VA {table:#x}ULL", f"#define BALDUR_LIGHT_INSTANCE_SIZE {sizes[0]}U",
              f"#define BALDUR_LIGHT_SLOT_COUNT {len(targets)}U"]
    for macro, name in SLOTS.items():
        if targets.count(names[name]) != 1:
            raise SystemExit(f"{name} is not once in the table")
        lines.append(f"#define {macro} {targets.index(names[name])}U")
    lines.append(f"static const uint16_t kBaldurLightDiversity[] = {{{', '.join(hex(d) for d in diversities)}}};")
    header.write_text("\n".join(lines) + "\n")
    print(f"IOHIDEventService: {len(targets)} entries, {sizes[0]} bytes")
