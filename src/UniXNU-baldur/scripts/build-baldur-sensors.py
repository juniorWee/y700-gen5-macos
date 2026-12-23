#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The accelerometer and the light sensor of the TB323FU: build/baldur-sensors/libBaldurSensors.a.

  build-baldur-sensors.py                  the archive (run by the image build in the tree)
  build-baldur-sensors.py --pack OUT       only the pack of sensor files, to look at it (also done by the tests)

The DSP's sensor domain wants its configuration and this tablet's calibration, exactly as Android shows them to it. They are copied once from
the tablet into the private directory BALDUR_SENSORS_FW_DIR (default: local/sensors-fw of the lab), with the paths they have there:

  vendor/etc/sensors/                      config/*.json, sns_reg_config, ...                  needed
  mnt/vendor/persist/sensors/              registry/registry/*, registry/sns_reg_version, ...  needed (this tablet's calibration)
  odm/etc/sensor/                          Lenovo's own configuration                          taken when there
  sys/devices/soc0/                        soc_id, hw_platform, ...                            taken when there, else this model's values

They are linked in and never committed. Without them the archive still builds: the driver then says so and stays away from the sensors.
"""
from __future__ import annotations

import hashlib
import os
import struct
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
DEVICE = Path(os.environ.get("UNIXNU_DEVICE") or Path(__file__).resolve().parents[1])
SOURCE = DEVICE / "package/BaldurSensors"
MOST = 4 << 20
TREES = ("vendor/etc/sensors", "odm/etc/sensor", "mnt/vendor/persist/sensors", "sys/devices/soc0")
# What Android's /sys/devices/soc0 says on this model (MiaM1ku's tools/baldur-pack-sensors.c, joonhoekim's tb323fu-sensors-tree).
SOC0 = {"soc_id": "661", "revision": "2.0", "family": "Snapdragon", "machine": "Kaanapali", "hw_platform": "QRD", "platform_version": "131072",
        "platform_subtype_id": "0", "platform_subtype": "Default"}


def private() -> Path:
    return Path(os.environ.get("BALDUR_SENSORS_FW_DIR", "").strip() or DEVICE / "../../local/sensors-fw").resolve()


def collect(root: Path) -> dict[str, bytes | None]:
    """Path on the tablet -> bytes, None for a directory. Empty when the needed files are not there."""
    if not root.is_dir():
        return {}
    found: dict[str, bytes | None] = {}
    for tree in TREES:
        base = root / tree
        if not base.is_dir():
            continue
        for path in [base, *sorted(base.rglob("*"))]:
            name = "/" + path.relative_to(root).as_posix()
            if path.name == ".DS_Store" or path.name.startswith("._"):
                continue
            if tree.endswith("soc0") and path != base and path.name not in SOC0:
                continue                                # above all not the serial number: the DSP does not ask for it
            if path.is_symlink() and not path.resolve().is_relative_to(root):
                raise SystemExit(f"{path} is a link out of {root}: copy with links followed (tar -h)")
            if len(name) > 255 or not name.isascii():
                raise SystemExit(f"{path}: a name the driver cannot hold")
            if path.is_dir():
                found[name] = None
            elif path.is_file():
                found[name] = path.read_bytes()
    missing = [what for what, there in (
        ("vendor/etc/sensors/config/*.json", any(n.startswith("/vendor/etc/sensors/config/") and n.endswith(".json") for n in found)),
        ("vendor/etc/sensors/sns_reg_config", "/vendor/etc/sensors/sns_reg_config" in found),
        ("mnt/vendor/persist/sensors/registry/registry/*",
         any(n.startswith("/mnt/vendor/persist/sensors/registry/registry/") and data for n, data in found.items())),
    ) if not there]
    if missing:
        raise SystemExit(f"{root} is there but not complete, missing: " + ", ".join(missing))
    for name, value in SOC0.items():
        found.setdefault("/sys/devices/soc0/" + name, (value + "\n").encode())
    for name in list(found):                            # every directory above has an entry of its own: the DSP lists them
        while (name := name.rsplit("/", 1)[0]):
            found.setdefault(name, None)
    found["/"] = None
    return found


def pack(files: dict[str, bytes | None]) -> bytes:
    """SensorsPack.h: header, entries sorted by name, names, data."""
    if not files:
        return b""
    order = sorted(files, key=str.encode)
    names, at = b"", {}
    for name in order:
        at[name] = len(names)
        names += name.encode() + b"\0"
    names += b"\0" * (-len(names) % 8)
    table, data, begin = b"", b"", 32 + 24 * len(order) + len(names)
    for name in order:
        body = files[name]
        if body is None:
            table += struct.pack("<QQII", 0, 0, at[name], 1)
        else:
            table += struct.pack("<QQII", begin + len(data), len(body), at[name], 0)
            data += body + b"\0" * (-len(body) % 8)
    table += names
    whole = b"SSCPACK1" + struct.pack("<IIQII", len(order), len(names), begin + len(data), sum(table) & 0xffffffff, 0) + table + data
    if len(whole) > MOST:
        raise SystemExit(f"the sensor files make {len(whole)} bytes: that is not only what the DSP reads (most {MOST})")
    return whole


def main() -> None:
    from baldur_archive_util import (
        build_compile_cmd,
        coalesce_weak_for_fixup_chains,
        defer_constructor,
        load_compile_record,
        load_helper,
        pack_archive_and_invalidate,
        resolve_context,
    )
    from baldur_light_abi import emit_light_slots

    device, tree, framework, lock = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    files = collect(private())
    data = pack(files)

    output = tree / "build/baldur-sensors"
    output.mkdir(parents=True, exist_ok=True)
    emit_light_slots(framework, device, lock, output / "BaldurLightSlots.h")
    rows = "\n".join(",".join(str(b) for b in data[i:i + 32]) + "," for i in range(0, len(data), 32)) or "0,"
    (output / "BaldurSensorsPack.c").write_text(
        "#include <stdint.h>\n"
        "extern const uint8_t baldur_sensors_pack[];\nextern const uint32_t baldur_sensors_pack_len;\n"
        f"const uint32_t baldur_sensors_pack_len = {len(data)}u;\n"
        f"__attribute__((aligned(8))) const uint8_t baldur_sensors_pack[] = {{\n{rows}\n}};\n")

    includes = [output, SOURCE, device / "package/BaldurQcom", device / "package", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    c_flags = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-unused-function"]
    cxx_flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    objects = []
    for record, path in (
        *((c, SOURCE / f"{name}.c") for name in ("SensorsArena", "SensorsFixed", "SensorsPack", "SensorsPb", "SensorsRpc", "SensorsSsc")),
        (c, output / "BaldurSensorsPack.c"),
        (cxx, SOURCE / "BaldurSensors.cpp"),
        (cxx, SOURCE / "BaldurLight.cpp"),
    ):
        obj, c_only = output / (path.stem + ".o"), record is c
        command = build_compile_cmd(record, path, obj, includes, c_flags if c_only else cxx_flags, c_only=c_only)
        result = subprocess.run(command, cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{path.name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), path.name)
        if path.stem == "BaldurLight":                      # its class is registered when the first light value comes
            late = output / "BaldurLight.late.o"
            defer_constructor(obj, late, "__GLOBAL__sub_I_BaldurLight.cpp")
            obj = late
        if b"__mod_init_func" in obj.read_bytes() or b"__init_offsets" in obj.read_bytes():
            raise SystemExit(f"{path.name} has a static constructor: it would run before the kernel is ready for it")
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-sensors")

    archive = output / "libBaldurSensors.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "sensors")
    else:
        # The helper also deletes the linked kernel so that it is linked again. As long as no image links this archive, that would only
        # pull the kernel away from a build that is running.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")
    if data:
        print(f"TB323FU sensors: {len(files)} entries, {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]}")
    else:
        print(f"TB323FU sensors: WITHOUT the tablet's files ({private()} is not there): the driver will only look")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--pack":
        whole = pack(collect(private()))
        Path(sys.argv[2]).write_bytes(whole)
        print(f"{len(whole)} bytes")
    elif len(sys.argv) == 1:
        main()
    else:
        sys.exit(__doc__)
