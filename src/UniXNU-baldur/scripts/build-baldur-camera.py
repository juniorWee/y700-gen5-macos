#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The TB323FU's cameras.

  build-baldur-camera.py                  the kernel side, build/baldur-camera/libBaldurCamera.a (run by the image build in the tree)
  build-baldur-camera.py OUTDIR TARGET    the camera extension and its launchd job (TARGET: arm64e-apple-macos14.0):
                                          OUTDIR/files  goes to  /Library/Application Support/UniXNU/Camera
                                          OUTDIR/jobs   goes to  /Library/LaunchDaemons

Two things are not in this repository and are taken from the owner's copy of the Linux port for this tablet (joonhoekim/tb323fu-linux)
when building, BALDUR_CAMERA_LINUX (default: ref/joonhoekim_tb323fu-linux of the lab):
  the sensors' register tables   kernel/patches/0045-*.patch (GPL-2.0)  -> BaldurCameraTables.h
  colour and lens shading        userspace/platform/libcamera/ipa-patched/softisp/{gc08a8,s5kjns}.yaml (CC0)  -> BaldurCameraTuning.h
Without the first the driver only finds the sensors, without the second pictures get neutral colours and dark corners.
"""
from __future__ import annotations

import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
DEVICE = Path(os.environ.get("UNIXNU_DEVICE") or Path(__file__).resolve().parents[1])
SOURCE = DEVICE / "package/BaldurCamera"
LINUX = Path(os.environ.get("BALDUR_CAMERA_LINUX", "").strip() or DEVICE / "../../ref/joonhoekim_tb323fu-linux").resolve()
SERVICE = "BaldurCameraService.cpp"


# Linux' array, ms to wait after it; and registers every mode must hold, so that a changed patch is noticed here and not on the tablet.
TABLES = (
    ("front", 8, (("mode_table_common", 0), ("mode_3264x2448", 0)), {0x0340: 2548 >> 8, 0x0341: 2548 & 255}),
    ("rear", 16, (("s5kjns_reset_regs", 15), ("s5kjns_init_regs", 5), ("s5kjns_4080x3072_regs", 0)), {0x0340: 3184, 0x0342: 5840, 0x034c: 4080, 0x034e: 3072}),
)


def tables_header(output: Path) -> bool:
    header = output / "BaldurCameraTables.h"
    header.unlink(missing_ok=True)
    patches = sorted((LINUX / "kernel/patches").glob("0045-*S5KJNS*.patch")) if LINUX.is_dir() else []
    if len(patches) != 1:
        print(f"camera: no register tables ({LINUX}/kernel/patches/0045-*): the driver will find the sensors but not stream")
        return False
    text = patches[0].read_text()
    lines, cameras, total = ["// Private, made by build-baldur-camera.py from " + patches[0].name + " (GPL-2.0)", "#pragma once", "namespace {"], [], 0
    for camera, bits, parts, expected in TABLES:
        entries, last = [], {}
        for name, wait in parts:
            body = re.search(r"^\+static const struct cci_reg_sequence " + name + r"\[\] = \{\n(.*?)^\+\};", text, re.M | re.S)
            if not body:
                raise SystemExit(f"{patches[0].name}: no array {name}")
            rows = []
            for line in body.group(1).splitlines():
                row = re.fullmatch(r"\+\t\{ CCI_REG(8|16)\((0x[0-9a-f]{1,4})\), (0x[0-9a-f]{1,4}) \},", line)
                if row and int(row.group(1)) == bits and int(row.group(3), 16) < 1 << bits:
                    rows.append((int(row.group(2), 16), int(row.group(3), 16)))
                elif line.strip("+ \t") and not re.fullmatch(r"\+\s*(/\*.*\*/|//.*)", line):
                    raise SystemExit(f"{patches[0].name}: {name}: {line!r} is not understood")
            last.update(rows)
            array = f"kTable_{name}"
            lines.append(f"constexpr uint16_t {array}[][2] = {{" + ", ".join(f"{{{r:#06x}, {v:#x}}}" for r, v in rows) + "};")
            entries.append(f"{{{array}, {len(rows)}, {wait}}}")
            total += len(rows)
        for register, value in expected.items():
            if last.get(register) != value:
                raise SystemExit(f"{patches[0].name}: the {camera} camera's register {register:#06x} is {last.get(register)}, not {value}")
        cameras.append("{{" + ", ".join(entries) + "}}")
    lines += ["constexpr SensorTables kSensorTables[kBaldurCameraCount] = {" + ", ".join(cameras) + "};", "}  // namespace", ""]
    header.write_text("\n".join(lines))
    header.chmod(0o600)
    print(f"camera: {total} sensor registers from {patches[0].name}")
    return True


def kernel() -> None:
    from baldur_archive_util import (
        build_compile_cmd,
        coalesce_weak_for_fixup_chains,
        defer_constructor,
        load_compile_record,
        load_helper,
        pack_archive_and_invalidate,
        resolve_context,
    )

    device, tree, framework, _ = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    output = tree / "build/baldur-camera"
    output.mkdir(parents=True, exist_ok=True)
    tables_header(output)
    includes = [output, SOURCE, device / "package/BaldurQcom", device / "package", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers", "-Wno-unused-function",
             "-Wno-unused-const-variable"]
    objects = []
    for path in (SOURCE / "BaldurCamera.cpp", SOURCE / SERVICE):
        obj = output / (path.stem + ".o")
        command = build_compile_cmd(record, path, obj, includes, flags, c_only=False)
        result = subprocess.run(command, cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (output / f"{path.stem}.log").write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f"{path.name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), path.name)
        if path.name == SERVICE:                # its classes are registered by the driver, not among the kernel's constructors
            late = obj.with_suffix(".late.o")
            defer_constructor(obj, late, "__GLOBAL__sub_I_" + SERVICE)
            target.check_object(late.read_bytes(), SERVICE + " deferred")
            obj = late
        elif "__GLOBAL__sub_I_" in subprocess.run(["xcrun", "nm", "-U", str(obj)], capture_output=True, text=True, check=True).stdout:
            raise SystemExit(f"{path.name} has a static constructor: it would run long before the driver")
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-camera")

    archive = output / "libBaldurCamera.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "camera")
    else:
        # The helper also deletes the linked kernel so that it is linked again. As long as no image links this archive, that would only
        # pull the kernel away from a build that is running.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")


def tuning_header(output: Path) -> bool:
    """Colour gains, colour matrices and lens shading, as the software ISP of the Linux port has them."""
    header = output / "BaldurCameraTuning.h"
    header.unlink(missing_ok=True)
    folder = LINUX / "userspace/platform/libcamera/ipa-patched/softisp"
    files = [folder / f"{name}.yaml" for name in ("gc08a8", "s5kjns")]
    if not all(f.is_file() for f in files):
        print(f"camera: no colour tables ({folder}): neutral colours, dark corners")
        return False
    try:
        import yaml
    except ImportError:
        print(f"camera: WARNING: {sys.executable} has no yaml module: neutral colours, dark corners")
        return False

    cameras = []
    for path in files:
        blocks = {name: value for block in yaml.safe_load(path.read_text())["algorithms"] for name, value in block.items()}
        def nearest(entries, ct):
            return min(entries, key=lambda e: abs(e["ct"] - ct))
        gains = blocks["Awb"]["colourGains"][0]["gains"]
        matrices = [nearest(blocks["Ccm"]["ccms"], ct)["ccm"] for ct in (3000, 4050, 5000, 6500)]
        shade = [nearest(blocks["Lsc"]["sets"], 5000)[c] for c in "rgb"]
        if len(gains) != 2 or any(len(m) != 9 or abs(sum(m) - 3) > 0.1 for m in matrices) or any(len(t) != 289 or min(t) < 16 or max(t) > 255 for t in shade):
            raise SystemExit(f"{path}: not the expected tables")
        cameras.append("{{" + ", ".join(f"{g:f}f" for g in gains) + "},\n {" + ", ".join("{" + ", ".join(f"{v:f}f" for v in m) + "}" for m in matrices) + "},\n {" +
                       ", ".join("{" + ", ".join(str(int(v)) for v in t) + "}" for t in shade) + "}}")
    header.write_text("// Made by build-baldur-camera.py from gc08a8.yaml and s5kjns.yaml (CC0)\nenum { kTuned = 1 };\n"
                      "static const IspTuning kTuning[kBaldurCameraCount] = {\n" + ",\n".join(cameras) + "};\n")
    return True


def extension(out: Path, target: str) -> None:
    if not re.fullmatch(r"arm64e-apple-macos[0-9.]+", target):
        raise SystemExit(f"TARGET must be arm64e-apple-macosNN.N, got {target!r}")
    name, identifier = "BaldurCameraExtension", "org.baldur.camera.extension"
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    work = out / "work"
    work.mkdir(parents=True, exist_ok=True)
    tuning_header(work)
    bundle = out / "files" / f"{name}.systemextension"
    shutil.rmtree(bundle, ignore_errors=True)
    (bundle / "Contents/MacOS").mkdir(parents=True)
    frameworks = [word for f in ("CoreMediaIO", "CoreMedia", "CoreVideo", "CoreFoundation", "Foundation", "IOKit") for word in ("-framework", f)]
    subprocess.run(["xcrun", "clang", "-target", target, "-isysroot", sdk, "-O3", "-g0", "-fobjc-arc", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    "-I", str(work), "-I", str(SOURCE), "-I", str(SOURCE / "extension"), *frameworks, "-Wl,-segalign,0x4000",
                    str(SOURCE / "extension" / f"{name}.m"), "-o", str(bundle / "Contents/MacOS" / name)], check=True)
    (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps({
        "CFBundleDevelopmentRegion": "en", "CFBundleDisplayName": "Built-in Cameras", "CFBundleExecutable": name, "CFBundleIdentifier": identifier,
        "CFBundleInfoDictionaryVersion": "6.0", "CFBundleName": name, "CFBundlePackageType": "SYSX", "CFBundleShortVersionString": "1.0", "CFBundleVersion": "1",
        "CFBundleSupportedPlatforms": ["MacOSX"], "LSMinimumSystemVersion": target.rsplit("macos", 1)[1],
        "NSSystemExtensionUsageDescription": "The tablet's front and rear cameras.", "CMIOExtension": {"CMIOExtensionMachServiceName": identifier}}))
    # The first is ours; the others are what macOS' own UVCAssistant has: to be a provider, to ask for the user's permission on behalf of a
    # program, and to tell the menu bar that a camera is in use.
    rights = work / "entitlements.plist"
    rights.write_bytes(plistlib.dumps({
        "org.baldur.camera.client": True, "com.apple.private.cmio.extension.configuration": True,
        "com.apple.private.tcc.manager.check-by-audit-token": ["kTCCServiceCamera"], "com.apple.systemstatus.publisher.domains": ["media"]}))
    subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", "4096", "--identifier", identifier, "--entitlements", str(rights), str(bundle)], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(bundle)], check=True)
    job = out / "jobs" / f"{identifier}.plist"
    job.parent.mkdir(exist_ok=True)
    shutil.copyfile(SOURCE / "extension" / job.name, job)
    detail = subprocess.run(["codesign", "--display", "--verbose=4", str(bundle)], capture_output=True, text=True, check=True).stderr
    cdhash = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M).group(1)
    (out / "trust.json").write_text(json.dumps({"cdhash": cdhash}, indent=2) + "\n")
    print(f"{bundle} CDHash {cdhash}")


if __name__ == "__main__":
    if len(sys.argv) == 1:
        kernel()
    elif len(sys.argv) == 3:
        extension(Path(sys.argv[1]).resolve(), sys.argv[2])
    else:
        sys.exit(__doc__)
