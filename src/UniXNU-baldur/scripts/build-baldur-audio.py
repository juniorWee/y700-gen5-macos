#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Sound for the TB323FU's built-in speakers.

  build-baldur-audio.py                  the kernel side, build/baldur-audio/libBaldurAudio.a (run by the image build in the tree)
  build-baldur-audio.py OUTDIR TARGET    the audio server's plug-in, OUTDIR/ShengAudio.driver (TARGET: arm64e-apple-macos27.0)

The amplifiers get exactly what they get under Android: the tablet's own parameter file, aw882xx_acf.bin (from its /vendor/firmware),
is linked in from the private directory BALDUR_AUDIO_FW_DIR (default: local/audio-fw of the lab) and is never committed. The DSP's own
firmware is not needed here: the driver reads it from the tablet's modem partition.
"""
from __future__ import annotations

import hashlib
import json
import os
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
DEVICE = Path(os.environ.get("UNIXNU_DEVICE") or Path(__file__).resolve().parents[1])
SOURCE = DEVICE / "package/BaldurAudio"
SERVICE = "ShengAudioService.cpp"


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
    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    c = load_compile_record(tree, "bsd/DEVELOPMENT/bsd_init.o.json")
    private = Path(os.environ.get("BALDUR_AUDIO_FW_DIR", "").strip() or device / "../../local/audio-fw").resolve()
    parameters = private / "aw882xx_acf.bin"
    if not parameters.is_file():
        raise SystemExit(f"{parameters} is missing: set BALDUR_AUDIO_FW_DIR to the private directory with this tablet's aw882xx_acf.bin")
    data = parameters.read_bytes()

    output = tree / "build/baldur-audio"
    output.mkdir(parents=True, exist_ok=True)
    rows = "\n".join(",".join(str(b) for b in data[i:i + 32]) + "," for i in range(0, len(data), 32))
    (output / "BaldurAudioParameters.c").write_text(
        "#include <stdint.h>\n"
        "extern const uint8_t baldur_audio_acf[];\nextern const uint32_t baldur_audio_acf_len;\n"
        f"const uint32_t baldur_audio_acf_len = {len(data)}u;\nconst uint8_t baldur_audio_acf[] = {{\n{rows}\n}};\n")

    tuning_header(output)

    includes = [output, SOURCE, device / "package/BaldurQcom", device / "package", tree / ".cache/xnu-work/osfmk",
                tree / ".cache/xnu-work/libkern"]
    c_flags = ["-Os", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-unused-function"]
    cxx_flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    objects = []
    for record, path in (
        (c, SOURCE / "BaldurAcf.c"),
        (c, SOURCE / "BaldurAudioAmp.c"),
        (c, SOURCE / "BaldurAudioFirmware.c"),
        (c, SOURCE / "BaldurAudioReach.c"),
        (c, SOURCE / "BaldurAudioMicHw.c"),
        (c, output / "BaldurAudioParameters.c"),
        (cxx, SOURCE / "BaldurAudioI2c.cpp"),
        (cxx, SOURCE / "BaldurAudioPas.cpp"),
        (cxx, SOURCE / "BaldurAudioMic.cpp"),
        (cxx, SOURCE / "BaldurAudioDp.cpp"),
        (cxx, SOURCE / "BaldurAudio.cpp"),
        (cxx, SOURCE / SERVICE),
    ):
        obj, c_only = output / (path.stem + ".o"), record is c
        command = build_compile_cmd(record, path, obj, includes, c_flags if c_only else cxx_flags, c_only=c_only)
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
        objects.append(obj)
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-audio")

    archive = output / "libBaldurAudio.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "audio")
    else:
        # The helper also deletes the linked kernel so that it is linked again. As long as no image links this archive, that would only
        # pull the kernel away from a build that is running.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")
    print(f"TB323FU audio: parameter file {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]}")


def tuning_header(output: Path) -> None:
    """The vendor's correction for these speakers, from the tablet's own Android settings (private; without them there is none)."""
    tuning = Path(os.environ.get("BALDUR_AUDIO_TUNING_DIR", "").strip() or DEVICE / "../../local/audio-tuning").resolve() / "dax-default.xml"
    (output / "SpeakerTuning.h").unlink(missing_ok=True)
    if tuning.is_file():
        subprocess.run([sys.executable, "-I", str(DEVICE / "scripts/fit-speaker-tuning.py"), str(tuning), str(output / "SpeakerTuning.h")], check=True)
    else:
        print("speaker correction: none (no dax-default.xml in", str(tuning.parent) + ")")


def plug_in(out: Path, target: str) -> None:
    version = re.fullmatch(r"arm64e-apple-macos([0-9.]+)", target)
    if not version:
        raise SystemExit(f"TARGET must be arm64e-apple-macosNN.N, got {target!r}")
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    bundle = out / "ShengAudio.driver"
    shutil.rmtree(bundle, ignore_errors=True)
    (bundle / "Contents/MacOS").mkdir(parents=True)
    tuning_header(out)
    subprocess.run(["xcrun", "clang", "-target", target, "-isysroot", sdk, "-I", str(DEVICE / "package"), "-I", str(out), "-O2", "-g0", "-Wall", "-Wextra",
                    "-Werror", "-bundle", "-fvisibility=hidden", "-framework", "CoreFoundation", "-framework", "IOKit",
                    str(SOURCE / "hal/ShengAudioPlugIn.c"), "-o", str(bundle / "Contents/MacOS/ShengAudio")], check=True)
    info = plistlib.loads((SOURCE / "hal/Info.plist").read_bytes())
    info["LSMinimumSystemVersion"] = version.group(1)
    (bundle / "Contents/Info.plist").write_bytes(plistlib.dumps(info))
    subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", "16384", "--identifier", info["CFBundleIdentifier"], str(bundle)], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(bundle)], check=True)
    detail = subprocess.run(["codesign", "--display", "--verbose=4", str(bundle)], capture_output=True, text=True, check=True).stderr
    cdhash = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M).group(1)
    (out / "trust.json").write_text(json.dumps({"cdhash": cdhash}, indent=2) + "\n")
    print(f"{bundle} CDHash {cdhash}")


if __name__ == "__main__":
    if len(sys.argv) == 1:
        kernel()
    elif len(sys.argv) == 3:
        plug_in(Path(sys.argv[1]).resolve(), sys.argv[2])
    else:
        sys.exit(__doc__)
