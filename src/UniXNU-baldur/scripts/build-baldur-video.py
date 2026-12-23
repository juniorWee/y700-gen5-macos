#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the TB323FU video decoder (package/BaldurVideo, Iris VPU 4.0) into build/baldur-video/libBaldurVideo.a.
Needs libBaldurQcom.a (QcomMdt) at link time.

The owner's firmware file (vpu40_2v.mbn, read from the tablet's /vendor/firmware) is put into the archive when it is in
$BALDUR_VIDEO_FW_DIR, by default local/video-fw of the lab. Without it the driver looks in /Library/Firmware/BaldurVideo."""
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (  # noqa: E402
    build_compile_cmd,
    coalesce_weak_for_fixup_chains,
    load_compile_record,
    load_helper,
    pack_archive_and_invalidate,
    resolve_context,
)

CXX = ("BaldurVideo.cpp", "vt/Sm8750VideoVTHost.cpp", "vt/Sm8750VideoVTParavirt.cpp", "vt/Sm8750VideoVTEncHost.cpp")
FIRMWARE = "vpu40_2v.mbn"
CARVEOUT = 8 << 20
TESTED = "2e6f3df02d75c3a912cab1721395a198f6946877fab25fa635804dbc60b5ce44"  # the build other people's kernels have run


def need(condition, message):
    if not condition:
        raise SystemExit(f"build-baldur-video: {message}")


def firmware_source(device: Path, output: Path) -> Path:
    """The image as a C array: the build then needs no section rules of the linker."""
    folder = Path(os.environ.get("BALDUR_VIDEO_FW_DIR") or device / "../../local/video-fw").expanduser()
    path = folder / FIRMWARE
    data = path.read_bytes() if path.is_file() else b""
    if data:
        need(data[:6] == b"\x7fELF\x01\x01" and len(data) <= CARVEOUT, f"{path} is not a 32-bit signed firmware image")
        digest = hashlib.sha256(data).hexdigest()
        print(f"firmware: {path} ({len(data)} bytes, sha256 {digest[:16]}{'' if digest == TESTED else ', NOT the known build'})")
    else:
        print(f"firmware: no {path}: the driver will look for /Library/Firmware/BaldurVideo/{FIRMWARE}")
    text = output / "BaldurVideoFirmware.c"
    rows = [",".join(map(str, data[i:i + 64])) for i in range(0, len(data), 64)] or ["0"]
    body = ("#include <stdint.h>\nextern const uint32_t baldur_video_fw_len;\nextern const uint8_t baldur_video_fw[];\n"
            f"const uint32_t baldur_video_fw_len = {len(data)};\n"
            "__attribute__((aligned(16))) const uint8_t baldur_video_fw[] = {\n" + ",\n".join(rows) + "\n};\n")
    if not text.is_file() or text.read_text() != body:
        text.write_text(body)
    os.chmod(text, 0o600)
    return text


def surface_calls(record: dict, framework: Path, source: Path, output: Path, objects: list) -> list:
    """The kernel link does not see Apple's IOSurface extension. Its functions stand at fixed places (the prelinked extensions keep theirs,
    moved by one distance), so each gets a two-instruction jump here, as build-baldur-adreno840.py does for IOAccelerator."""
    table = json.loads((source / "iosurface-26C5035r.json").read_text())
    functions, slide = table["functions"], int(table["collection_slide"], 16)
    cache = framework / "out/ipsw/26C5035r/kernelcache.decompressed"
    if cache.is_file():
        need(hashlib.sha256(cache.read_bytes()).hexdigest() == table["kernelcache_sha256"], "iosurface-26C5035r.json belongs to another kernelcache")
    wanted = set()
    for obj in objects:
        lines = subprocess.run(["xcrun", "nm", "-u", "-j", str(obj)], check=True, capture_output=True, text=True).stdout.split()
        wanted |= {name for name in lines if "IOSurface" in name}
    need(wanted <= set(functions), f"no address for {sorted(wanted - set(functions))}")
    text, places = ".text\n.p2align 2\n", ""
    for name in sorted(wanted):
        places += f".globl {name}.original\n.set {name}.original, {int(functions[name], 16) + slide:#x}\n"
        text += f".globl {name}\n{name}:\n bti c\n b {name}.original\n"
    words, assemble = record["arguments"], record["arguments"][:1]
    for at, word in enumerate(words[:-1]):
        if word in ("-target", "-isysroot", "-arch"):
            assemble += [word, words[at + 1]]
        elif word.startswith("--target=") or "version-min=" in word:
            assemble.append(word)
    made = []
    for stem, body in (("surface-calls", text), ("surface-places", places)):
        (output / f"{stem}.S").write_text(body)
        made.append(output / f"{stem}.o")
        subprocess.run(assemble + ["-c", str(output / f"{stem}.S"), "-o", str(made[-1])], check=True)
    return made


def main() -> None:
    device, tree, framework, _lock = resolve_context()
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    source, output = device / "package/BaldurVideo", tree / "build/baldur-video"
    output.mkdir(parents=True, exist_ok=True)
    os.chmod(output, 0o700)

    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    includes = [output, source, source / "support", source / "vt", device / "package/BaldurQcom",
                tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    common = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers", "-Wno-unused-function",
              "-Wno-unused-const-variable"]
    jobs = [(cxx, source / name, common + ["-Dconstinit="]) for name in CXX]
    jobs += [(c, source / "support/Sm8750Scm.c", common), (c, firmware_source(device, output), common)]
    objects = []
    for record, path, flags in jobs:
        obj = output / (path.stem + ".o")
        command = build_compile_cmd(record, path, obj, includes, flags, c_only=path.suffix == ".c")
        result = subprocess.run(command, cwd=record["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        obj.with_suffix(".log").write_text(result.stdout)
        need(result.returncode == 0, f"{path.name} compile failed:\n{result.stdout[-8000:]}")
        target.check_object(obj.read_bytes(), path.name)
        objects.append(obj)
    objects += surface_calls(c, framework, source, output, objects)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-video")
    pack_archive_and_invalidate(tree, output / "libBaldurVideo.a", objects, "video")


if __name__ == "__main__":
    main()
