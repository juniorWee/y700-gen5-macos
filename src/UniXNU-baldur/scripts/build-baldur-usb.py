#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the TB323FU USB host driver (package/BaldurUsb) into build/baldur-usb/libBaldurUsb.a. Needs libBaldurQcom.a at link time.

Two headers are generated into the build directory from the pinned kernel collection: the layout of the two Apple classes the driver uses, and
Apple's own driver rules for USB keyboards and pointers. Nothing of Apple's goes into the source tree."""
import hashlib
import struct
import subprocess
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path
from xml.sax.saxutils import escape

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
from baldur_hid_abi import find_kernelcache  # noqa: E402

XHCI = "com.apple.driver.usb.AppleUSBXHCI"
FAMILY = "com.apple.iokit.IOUSBHostFamily"
# The methods BaldurUsbHost.cpp replaces in AppleUSBXHCI: name in the header, whose method it is, its symbol.
METHODS = (
    ("METACLASS", XHCI, "__ZNK12AppleUSBXHCI12getMetaClassEv"),
    ("POWER_STATE", FAMILY, "__ZNK22AppleUSBHostController17defaultPowerStateEv"),
    ("READ64", XHCI, "__ZN12AppleUSBXHCI9regRead64Eyj"),
    ("WRITE64", XHCI, "__ZN12AppleUSBXHCI10regWrite64Eyjy"),
)
# Bundle and name of each rule in Apple's kernel collection. Interface class 3 with subclass 0 and 1, and the boot keyboard (it needs its own
# rule because a match on the protocol counts more), then the HID event drivers for keyboards and for pointers.
RULES = (
    ("com.apple.driver.usb.IOUSBHostHIDDeviceSafeBoot", "IOUSBHostHIDDevice0"),
    ("com.apple.driver.usb.IOUSBHostHIDDeviceSafeBoot", "IOUSBHostHIDDevice1"),
    ("com.apple.driver.usb.IOUSBHostHIDDevice", "Generic Keyboard"),
    ("com.apple.iokit.IOHIDEventDriver", "HID Keyboard Driver"),
    ("com.apple.iokit.IOHIDEventDriverSafeBoot", "HID Pointing/Consumer/System Control Driver"),
)
RULE_SCORE = 2000  # AppleUserHIDDrivers.dext has 1


def need(condition, message):
    if not condition:
        raise SystemExit(f"build-baldur-usb: {message}")


def class_layout(kc_image, data: bytes) -> str:
    top = kc_image.Image(data)
    images, names = {}, {}
    for bundle in (XHCI, FAMILY):
        need(bundle in top.entries, f"{bundle} is not in the kernel collection")
        images[bundle] = kc_image.Image(data, top.entries[bundle][1])
        names[bundle] = {name: va for va, all_names in images[bundle].symbols().items() for name in all_names}

    def symbol(bundle, name):
        need(name in names[bundle], f"{bundle} has no {name}")
        return names[bundle][name]

    fixups = top.fixups()

    def vtable(bundle, name):
        at, slots = symbol(bundle, name) + 16, []
        while (entry := fixups.get(at + 8 * len(slots))) and entry[1] and entry[4]:
            target, _, key, diversity, _ = entry
            need(key == 0 and diversity is not None, f"{name} method {len(slots)} is signed in an unknown way")
            slots.append((target, diversity))
        return at, slots

    def slot_of(slots, target, what):
        found = [i for i, slot in enumerate(slots) if slot[0] == target]
        need(len(found) == 1, f"{what} is in {len(found)} places of the method table")
        return found[0]

    xhci_at, xhci = vtable(XHCI, "__ZTV12AppleUSBXHCI")
    _, port = vtable(FAMILY, "__ZTV16AppleUSBHostPort")
    need(len(xhci) > 400 and len(port) > 300, f"method tables of {len(xhci)} and {len(port)} entries are too short")
    size = 0
    for (word,) in struct.iter_unpack("<I", images[XHCI].read(symbol(XHCI, "__ZN12AppleUSBXHCI9MetaClassC2Ev"), 128)):
        if word & 0xFFE0001F == 0x52800003:  # mov w3, #size: the third argument of OSMetaClass::OSMetaClass
            size = word >> 5 & 0xFFFF
            break
    need(size, "the size of AppleUSBXHCI is not in its metaclass constructor")
    floor = symbol(FAMILY, "__ZN16AppleUSBHostPort13setPowerFloorEm")
    floor_slot = slot_of(port, floor, "setPowerFloor")
    lines = [
        "#pragma once",
        "#include <stdint.h>",
        f"#define BALDUR_XHCI_METACLASS {symbol(XHCI, '__ZN12AppleUSBXHCI10gMetaClassE'):#x}ull",
        f"#define BALDUR_XHCI_VTABLE {xhci_at:#x}ull",
        f"#define BALDUR_XHCI_CONSTRUCTOR {symbol(XHCI, '__ZN12AppleUSBXHCIC2EPK11OSMetaClass'):#x}ull",
        f"#define BALDUR_XHCI_INSTANCE_SIZE {size:#x}u",
        f"#define BALDUR_XHCI_SLOTS {len(xhci)}u",
        *(f"#define BALDUR_XHCI_SLOT_{name} {slot_of(xhci, symbol(bundle, mangled), mangled)}u" for name, bundle, mangled in METHODS),
        f"#define BALDUR_PORT_METACLASS {symbol(FAMILY, '__ZN16AppleUSBHostPort10gMetaClassE'):#x}ull",
        f"#define BALDUR_PORT_POWER_FLOOR {floor:#x}ull",
        f"#define BALDUR_PORT_SLOT_POWER_FLOOR {floor_slot}u",
        f"#define BALDUR_PORT_SLOT_POWER_FLOOR_DIVERSITY {port[floor_slot][1]:#x}",
        f"static const uint16_t baldur_xhci_slot[{len(xhci)}] = {{{', '.join(f'{d:#x}' for _, d in xhci)}}};",
    ]
    return "\n".join(lines) + "\n"


def prelink_info(data: bytes):
    count, at = struct.unpack_from("<I", data, 16)[0], 32
    for _ in range(count):
        command, size = struct.unpack_from("<II", data, at)
        if command == 0x19 and data[at + 8:at + 24].rstrip(b"\0") == b"__PRELINK_INFO":
            offset, length = struct.unpack_from("<QQ", data, at + 40)
            return ElementTree.fromstring(data[offset:offset + length].rstrip(b"\0"))
        at += size
    raise SystemExit("build-baldur-usb: the kernel collection has no __PRELINK_INFO")


def driver_rules(data: bytes) -> str:
    root = prelink_info(data)
    shared = {node.get("ID"): node for node in root.iter() if node.get("ID")}

    def real(node):  # equal values are written once and referred to after that
        return shared[node.get("IDREF")] if node.get("IDREF") else node

    def pairs(node):
        children = list(real(node))
        return {children[i].text: children[i + 1] for i in range(0, len(children), 2)}

    def text(node):
        node = real(node)
        if node.tag == "dict":
            return "<dict>" + "".join(f"<key>{escape(key)}</key>{text(value)}" for key, value in pairs(node).items()) + "</dict>"
        if node.tag == "array":
            return "<array>" + "".join(text(child) for child in node) + "</array>"
        if node.tag in ("true", "false"):
            return f"<{node.tag}/>"
        need(node.tag in ("string", "integer", "data"), f"a rule has a <{node.tag}>")
        attributes = "".join(f' {name}="{value}"' for name, value in node.attrib.items() if name in ("size", "format"))
        return f"<{node.tag}{attributes}>{escape(node.text or '')}</{node.tag}>"

    kexts = {}
    for kext in real(pairs(root if root.tag == "dict" else root[0])["_PrelinkInfoDictionary"]):
        entry = pairs(kext)
        if "IOKitPersonalities" in entry and "CFBundleIdentifier" in entry:
            kexts[real(entry["CFBundleIdentifier"]).text] = pairs(entry["IOKitPersonalities"])
    rules = []
    for bundle, name in RULES:
        need(name in kexts.get(bundle, {}), f"no rule {name} of {bundle}")
        rule = {key: text(value) for key, value in pairs(kexts[bundle][name]).items() if key not in ("IOMatchDefer", "IOPersonalityPublisher")}
        rule["IOProbeScore"] = f'<integer size="32">{RULE_SCORE:#x}</integer>'
        if "IOUSBHostHIDDevice" in bundle:  # no "allow accessory to connect?" for the keyboard it would take to answer (as MiaM1ku's port)
            rule["Built-In"], rule["HIDRMDeviceState"] = "<true/>", "<string>Allowed</string>"
        rules.append("<dict>" + "".join(f"<key>{escape(key)}</key>{value}" for key, value in rule.items()) + "</dict>")
    xml = "<array>" + "".join(rules) + "</array>"
    need(xml.isascii(), "a rule has a character outside ASCII")
    quoted = "\n".join('    "' + xml[i:i + 120].replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t") + '"'
                       for i in range(0, len(xml), 120))
    return f"#pragma once\n#define BALDUR_USB_HID_RULES {len(rules)}u\nstatic const char baldur_usb_hid_rules_xml[] =\n{quoted};\n"


def generate(framework: Path, device: Path, lock: dict, output: Path) -> None:
    stamp = hashlib.sha256(lock["ipsw"]["kernelcache_sha256"].encode() + Path(__file__).read_bytes()).hexdigest()
    marker, headers = output / "generated.stamp", (output / "BaldurUsbAbi.h", output / "BaldurUsbHidRules.h")
    if marker.is_file() and marker.read_text() == stamp and all(header.is_file() for header in headers):
        return
    data = find_kernelcache(framework, device, lock).read_bytes()
    sys.path.insert(0, str(framework / "kits/XnuPrelink"))
    import kc_image

    headers[0].write_text(class_layout(kc_image, data))
    headers[1].write_text(driver_rules(data))
    marker.write_text(stamp)
    print("\n".join(line for line in headers[0].read_text().splitlines() if line.startswith("#define")))


def main() -> None:
    device, tree, framework, lock = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    source, output = device / "package/BaldurUsb", tree / "build/baldur-usb"
    output.mkdir(parents=True, exist_ok=True)
    generate(framework, device, lock, output)

    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    includes = [output, source, device / "package/BaldurQcom", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers", "-Wno-unused-function",
             "-Wno-unused-const-variable"]
    objects = []
    for name in ("BaldurUsb.cpp", "BaldurUsbHost.cpp", "BaldurUsbHid.cpp"):
        obj = output / (Path(name).stem + ".o")
        result = subprocess.run(build_compile_cmd(record, source / name, obj, includes, flags), cwd=record["directory"], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(result.stdout)
        need(result.returncode == 0, f"{name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), name)
        if name == "BaldurUsbHost.cpp":  # its class is registered when a host starts, not at boot
            late = output / "BaldurUsbHost.late.o"
            defer_constructor(obj, late, "__GLOBAL__sub_I_BaldurUsbHost.cpp")
            obj = late
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-usb")
    pack_archive_and_invalidate(tree, output / "libBaldurUsb.a", objects, "usb")


if __name__ == "__main__":
    main()
