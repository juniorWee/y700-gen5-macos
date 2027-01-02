#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU torch archive (build/baldur-torch/libBaldurTorch.a). No firmware and no private input."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True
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
    record = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    package, output = device / "package/BaldurTorch", tree / "build/baldur-torch"
    output.mkdir(parents=True, exist_ok=True)
    includes = [package, device / "package/BaldurQcom", tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    flags = ["-Os", "-Dconstinit=", "-Wno-sign-conversion", "-Wno-shorten-64-to-32", "-Wno-missing-field-initializers"]
    source, obj = package / "BaldurTorch.cpp", output / "BaldurTorch.o"
    result = subprocess.run(build_compile_cmd(record, source, obj, includes, flags, c_only=False), cwd=record["directory"], text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (output / "BaldurTorch.log").write_text(result.stdout)
    if result.returncode:
        raise SystemExit(f"{source.name} compile failed:\n{result.stdout[-6000:]}")
    if result.stdout.strip():
        print(f"{source.name}: warnings, see {output / 'BaldurTorch.log'}")
    target.check_object(obj.read_bytes(), source.name)
    if b"__mod_init_func" in obj.read_bytes():
        raise SystemExit(f"{source.name}: has a static constructor, which would run at boot whatever the boot arguments say")
    objects = [obj]
    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-torch")
    archive = output / "libBaldurTorch.a"
    if Path(__file__).name in (device / "board.toml").read_text():
        pack_archive_and_invalidate(tree, archive, objects, "torch")
    else:
        # The helper also deletes the linked kernel, so that it is linked again. While no image links this archive, leave it alone.
        archive.unlink(missing_ok=True)
        subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objects)], check=True)
        print("not listed in board.toml: archive packed, kernel left alone")


if __name__ == "__main__":
    main()
