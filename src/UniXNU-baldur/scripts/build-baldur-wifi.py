#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the TB323FU Wi-Fi archive (libBaldurWifi.a): board driver, en0, the ath12k core from source, and the firmware.

The core is the Ath12kWifi module (Linux v7.0 ath12k + mac80211 + cfg80211 + MHI + QRTR + QMI on a small shim) at a fixed commit,
with the patches of package/BaldurWifi/ath12k (for Linux's part) and package/BaldurWifi/core (for the module's own src/; both have a
file "series"). Nothing is downloaded here: the checkout, its deps/ and Apple's
IONetworkingFamily headers must already be there (BALDUR_ATH12K_DIR, BALDUR_IONETWORKING_DIR; defaults below).

The radio firmware is the tablet's own (from its /vendor/firmware_mnt/image/peach). It is linked in from the private directory
BALDUR_WIFI_FW_DIR and is never committed.

How the core is compiled (flags, include trees, the renaming of its global names) follows UniXNU-sheng scripts/build-ath12k-wifi.py;
how the classes of en0 and awdl0 are bound to the kernelcache's IONetworkingFamily follows UniXNU-iceland package/build-iceland-legacy-display.py.

  build-baldur-wifi.py               the kernel archive
  build-baldur-wifi.py --core        only the ath12k core objects
  build-baldur-wifi.py OUT macos27   user space: the supplicant (wpa_supplicant 2.12 with the module's backend), signed ad hoc, its
                                     launchd job and an empty configuration, laid out as [payload.runtime] wifi_tool wants it. Without
                                     it the radio neither scans nor joins. No network name or password is ever put in here.
"""
from __future__ import annotations

import hashlib
import json
import os
import plistlib
import re
import shlex
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from baldur_archive_util import (
    build_compile_cmd,
    coalesce_weak_for_fixup_chains,
    defer_constructor,
    load_compile_record,
    load_helper,
    pack_archive_and_invalidate,
    resolve_context,
)

ATH12K_COMMIT = "1846d2db2bc0adba9ce5a3de7283a958544ef94c"
KERNELCACHE_BASE_SLOTS = 272
# File in the private directory, name of its symbol (BaldurWifi.cpp has the names the core asks for)
FIRMWARE = (
    ("amss20.bin", "amss"),
    ("phy_ucode20.elf", "m3"),
    ("aux_ucode20.elf", "aux"),
    ("bdwlan.elf", "bdf"),
    ("regdb.bin", "regdb"),
    ("qdss_trace_config_v2.cfg", "qdss"),
)
KEEP = {f"_nw_wifi_{n}" for n in (
    "start step stop stats set_events scan scan_frequencies bss_count bss_get connect disconnect teardown_pending tx status_get "
    "where power tx_packet tx_packet_ex link_state tx_reasons rx_state ring_state buffer_stats_get buffer_pool_configure "
    "buffer_pool_trim irq_mode irq_pending wait_ms poll set_platform control_transport_set control_attach control_detach "
    "control_receive control_writable control_stats_get awdl_set_events awdl_configure awdl_tx awdl_status_get awdl_set_chanseq "
    "awdl_sleep_quiesce awdl_tx_action awdl_set_service_tlvs awdl_presence rest_request rest_state").split()} | {"_nw_awdl_diag_rxcfg"}


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def need(condition: object, message: str) -> None:
    if not condition:
        raise SystemExit(f"baldur-wifi: {message}")


def llvm_tool(name: str) -> str:
    path = Path(os.environ.get("BALDUR_LLVM_BIN", "/opt/homebrew/opt/llvm/bin")) / name
    need(path.is_file(), f"{path} missing (set BALDUR_LLVM_BIN)")
    return str(path)


# ---- the ath12k core -------------------------------------------------------------------------------------------------------------

def prepare_core(module: Path, patches: Path) -> list[dict]:
    """tools/prepare.sh, then our patches. Skipped while neither the patches nor the patched files changed."""
    head = subprocess.run(["git", "-C", str(module), "rev-parse", "HEAD"], text=True, capture_output=True).stdout.strip()
    need(head == ATH12K_COMMIT, f"{module} is at {head or 'no commit'}, expected {ATH12K_COMMIT}")
    for name in ("linux", "freebsd"):
        need((module / "deps" / name).is_dir(), f"{module}/deps/{name} missing (run the module's tools/fetch-sources.sh once)")
    names = [l.strip() for l in (patches / "series").read_text().splitlines() if l.strip() and not l.startswith("#")]
    need(sorted(names) == sorted(p.name for p in patches.glob("*.patch")), "ath12k/series does not list exactly the *.patch files")
    record = [{"name": n, "sha256": digest(patches / n)} for n in names]
    tree, stamp = module / "out/ath12k-src", module / "out/baldur-wifi-patches.json"
    if stamp.is_file():
        old = json.loads(stamp.read_text())
        if old.get("commit") == head and old.get("patches") == record and all(
                (tree / f).is_file() and digest(tree / f) == d for f, d in old.get("files", {}).items()):
            return record
    stamp.unlink(missing_ok=True)
    result = subprocess.run(["bash", str(module / "tools/prepare.sh")], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    need(result.returncode == 0, f"prepare.sh failed:\n{result.stdout[-3000:]}")
    environment = {**os.environ, "GIT_CEILING_DIRECTORIES": str(module / "out")}
    touched: set[str] = set()
    for name in names:
        targets = re.findall(r"^\+\+\+ b/(\S+)", (patches / name).read_text(), re.M)
        need(targets, f"{name}: no target files")
        for target in targets:
            need(".." not in Path(target).parts and not target.startswith("/"), f"{name}: unsafe path {target}")
            path = tree / target
            need(path.is_file(), f"{name}: {target} not in the prepared tree")
            if path.is_symlink():   # never write through a link into deps/
                data = path.read_bytes()
                path.unlink()
                path.write_bytes(data)
            touched.add(target)
        result = subprocess.run(["git", "apply", "-p1", str(patches / name)], cwd=tree, env=environment, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        need(result.returncode == 0, f"{name} does not apply:\n{result.stdout}")
    stamp.write_text(json.dumps({"commit": head, "patches": record, "files": {t: digest(tree / t) for t in sorted(touched)}}, indent=1))
    return record


def patch_module_sources(module: Path, patches: Path, copies: Path) -> tuple[dict[str, Path], list[dict]]:
    """Copies of the module's own sources with package/BaldurWifi/core applied; the checkout itself stays as it was fetched."""
    names = [l.strip() for l in (patches / "series").read_text().splitlines() if l.strip() and not l.startswith("#")]
    need(sorted(names) == sorted(p.name for p in patches.glob("*.patch")), "core/series does not list exactly the *.patch files")
    fresh = copies.with_name(copies.name + ".new")
    shutil.rmtree(fresh, ignore_errors=True)
    fresh.mkdir(parents=True)
    replaced: dict[str, Path] = {}
    for name in names:
        targets = re.findall(r"^\+\+\+ b/(\S+)", (patches / name).read_text(), re.M)
        need(targets, f"{name}: no target files")
        for target in targets:
            need(re.fullmatch(r"(shim/)?src/[\w-]+\.c", target) and (module / target).is_file(), f"{name}: {target} is not one of the module's sources")
            if target not in replaced:
                (fresh / target).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(module / target, fresh / target)
                replaced[target] = copies / target
        result = subprocess.run(["git", "apply", "-p1", str(patches / name)], cwd=fresh, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, env={**os.environ, "GIT_CEILING_DIRECTORIES": str(fresh.parent)})
        need(result.returncode == 0, f"{name} does not apply:\n{result.stdout}")
    shutil.rmtree(copies, ignore_errors=True)
    fresh.rename(copies)
    return replaced, [{"name": n, "sha256": digest(patches / n)} for n in names]


def core_jobs(module: Path, raw: Path, replaced: dict[str, Path]) -> list[tuple[Path, Path, list[str]]]:
    out = module / "out"
    inc = lambda *paths: [a for p in paths for a in ("-I", str(p))]
    trees = {"ath12k": inc(out / "ath12k-src", out / "ath12k-src/wifi7"), "mhi": inc(out / "mhi-src"), "qmi": inc(out / "os-src"),
             "mac80211": inc(out / "mac80211"), "cfg80211": inc(out / "cfg80211"), "generated": inc(out / "cfg80211"),
             "crypto": inc(module / "shim/crypto", out / "crypto")}
    roots = {"ath12k": out / "ath12k-src", "mhi": out / "mhi-src", "qmi": out / "os-src", "mac80211": out / "mac80211",
             "cfg80211": out / "cfg80211", "crypto": out / "crypto", "generated": out}
    jobs = []
    for line in (module / "tools/sources.txt").read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        tree, _, name = line.partition(":") if ":" in line else ("", "", line)
        src = roots[tree] / name if tree else replaced.get(name, module / name)
        prefix = "w7_" if "/wifi7/" in str(src) else f"{tree}_" if tree else ""
        extra = list(trees.get(tree, trees["ath12k"] if name.startswith("src/") else []))
        if name.startswith("src/nw_cfg80211_") or name == "src/nw_awdl_bridge.c":
            extra = trees["cfg80211"]
        if name == "src/nw_fils.c":
            extra = trees["mac80211"]
        if name == "src/nw_crypto_mac80211.c":
            extra = trees["crypto"] + trees["mac80211"]
        if tree == "crypto" and name == "aes-siv.c":
            extra = [*extra, "-Daes_siv_encrypt=nw_aes_siv_encrypt", "-Daes_siv_decrypt=nw_aes_siv_decrypt"]
        jobs.append((src, raw / f"{prefix}{src.stem}.o", extra))
    need(len({o for _, o, _ in jobs}) == len(jobs), "two core sources have the same object name")
    need(set(replaced.values()) <= {s for s, _, _ in jobs}, "a patch in core/ is for a source that is not compiled")
    return jobs


def build_core(module: Path, package: Path, output: Path, triple: str) -> tuple[list[Path], list[dict]]:
    record = prepare_core(module, package / "ath12k")
    replaced, more = patch_module_sources(module, package / "core", output / "core-src")
    record += more
    raw, final = output / "core-raw", output / "core"
    raw.mkdir(parents=True, exist_ok=True)
    final.mkdir(parents=True, exist_ok=True)
    clang = subprocess.run(["xcrun", "-f", "clang"], check=True, capture_output=True, text=True).stdout.strip()
    resource = subprocess.run([clang, "-print-resource-dir"], check=True, capture_output=True, text=True).stdout.strip() + "/include"
    flags = ["-target", triple, "-mkernel", "-Os", "-g0", "-ffreestanding", "-fno-builtin", "-fno-common", "-fno-strict-aliasing",
             "-fwrapv", "-fno-stack-protector", "-Wno-incompatible-pointer-types", "-Wno-error", "-fno-delete-null-pointer-checks",
             "-mgeneral-regs-only", "-momit-leaf-frame-pointer", "-std=gnu11", "-w", f"-fmacro-prefix-map={module}=Ath12kWifi",
             "-DCONFIG_ATH12K_DEBUG", "-DCONFIG_CFG80211=1", "-DCONFIG_MAC80211=1", "-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0",
             '-DCONFIG_MAC80211_RC_DEFAULT=""', "-nostdinc", "-isystem", str(module / "shim/libc"), "-isystem", resource,
             "-include", "lx_pci.h", "-I", str(module / "shim/include"), "-I", str(module / "include"), "-I", str(module / "out/pinned"),
             "-I", str(module / "src"), "-I", str(module / "out"), *shlex.split(os.environ.get("BALDUR_ATH12K_FLAGS", ""))]
    jobs = core_jobs(module, raw, replaced)

    def build(job: tuple[Path, Path, list[str]]) -> bool:
        src, obj, extra = job
        dependencies, identity = obj.with_suffix(".d"), obj.with_suffix(".inputs.json")
        command = [clang, "-c", *extra, *flags, "-MD", "-MF", str(dependencies), str(src), "-o", str(obj)]
        if obj.is_file() and identity.is_file():
            old = json.loads(identity.read_text())
            if old["command"] == command and old["object"] == digest(obj) and all(
                    Path(p).is_file() and digest(Path(p)) == d for p, d in old["inputs"].items()):
                return False
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"core compile failed: {src}\n{result.stderr[-4000:]}")
        inputs = shlex.split(dependencies.read_text().replace("\\\n", "").partition(":")[2])
        identity.write_text(json.dumps({"command": command, "object": digest(obj),
                                        "inputs": {str(Path(p).absolute()): digest(Path(p)) for p in inputs}}))
        return True

    with ThreadPoolExecutor(8) as pool:
        built = sum(pool.map(build, jobs))
    # Its global names (sock_release, kernel_sendmsg, …) are common in a kernel: all get a prefix except the board's entry points.
    names: set[str] = set()
    for _, obj, _ in jobs:
        listing = subprocess.run([llvm_tool("llvm-nm"), "-g", "--defined-only", str(obj)], check=True, capture_output=True, text=True).stdout
        names |= {p[2] for p in (l.split() for l in listing.splitlines()) if len(p) == 3 and p[2] not in KEEP}
    mapping = output / "core-rename.txt"
    text = "".join(f"{n} _nwk{n}\n" for n in sorted(names))
    renamed_before = mapping.read_text() if mapping.is_file() else None
    mapping.write_text(text)
    objects = []
    for _, obj, _ in jobs:
        done = final / obj.name
        if built or renamed_before != text or not done.is_file():
            subprocess.run([llvm_tool("llvm-objcopy"), f"--redefine-syms={mapping}", str(obj), str(done)], check=True)
        objects.append(done)
    for stale in set(final.glob("*.o")) - set(objects):
        stale.unlink()
    print(f"baldur-wifi: core {len(objects)} objects ({built} compiled now), {len(names)} names prefixed, {len(record)} patches")
    return objects, record


# ---- en0 and awdl0: the classes of the kernelcache's own IONetworkingFamily -------------------------------------------------------------------

def macho_sections(data: bytes) -> tuple[tuple, list[dict]]:
    need(struct.unpack_from("<I", data)[0] == 0xFEEDFACF, "not a 64-bit Mach-O object")
    symtab, sections, at = None, [], 32
    for _ in range(struct.unpack_from("<I", data, 16)[0]):
        command, size = struct.unpack_from("<II", data, at)
        if command == 2:
            symtab = struct.unpack_from("<4I", data, at + 8)
        if command == 0x19:
            for i in range(struct.unpack_from("<I", data, at + 64)[0]):
                s = at + 72 + 80 * i
                va, length = struct.unpack_from("<QQ", data, s + 32)
                offset, _, relocations, count = struct.unpack_from("<4I", data, s + 48)
                sections.append({"va": va, "size": length, "offset": offset, "relocations": relocations, "count": count})
        at += size
    need(symtab, "object without symbols")
    return symtab, sections


def object_symbols(data: bytes) -> list[tuple[str, int, int]]:
    (symbols, count, strings, _), _ = macho_sections(data)
    found = []
    for i in range(count):
        index, kind, _, _, va = struct.unpack_from("<IBBHQ", data, symbols + 16 * i)
        found.append((data[strings + index:data.index(b"\0", strings + index)].decode(), va, kind))
    return found


def object_vtable(data: bytes, found: list[tuple[str, int, int]], name: str, count: int) -> list:
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for section in macho_sections(data)[1]:
        if section["va"] <= va < section["va"] + section["size"]:
            for i in range(section["count"]):
                offset, bits = struct.unpack_from("<2I", data, section["relocations"] + 8 * i)
                if (bits >> 27) & 1 and ((bits >> 25) & 3) == 3 and (bits >> 28) == 11:   # ARM64_RELOC_AUTHENTICATED_POINTER
                    word = struct.unpack_from("<Q", data, section["offset"] + offset)[0]
                    entries[section["va"] + offset] = (found[bits & 0xFFFFFF][0], word)
    return [entries.get(va + 16 + 8 * i) for i in range(count)]


def bind_ethernet(output: Path, objects: dict[Path, tuple[tuple[str, str, str], ...]], abi: dict, assemble) -> list[Path]:
    """Addresses for every name of the family that our classes use (objects: which are in which file); each vtable slot is compared with the kernelcache's."""
    slide = int(abi["collection_slide"], 16)
    pure = int(abi["pure_target"], 16)
    family = tuple(f"{len(c)}{c}" for c in ("IONetworkController", "IOEthernetController", "IONetworkMedium", "IONetworkInterface",
                                            "IOEthernetInterface", "IOOutputQueue"))
    bindings = {n: int(v, 16) + slide for n, v in abi["bindings"].items()}
    contents = {obj: obj.read_bytes() for obj in objects}
    symbols = {obj: object_symbols(data) for obj, data in contents.items()}
    used = {n for found in symbols.values() for n, _, k in found if k == 1 and any(c in n for c in family)}
    classes = [(obj, *entry) for obj, entries in objects.items() for entry in entries]
    for obj, cls, base, key in classes:
        slots = [(int(t, 16), int(d, 16)) for t, d in abi[key]]
        table = f"__ZTV{len(cls)}{cls}"
        own = (f"__ZN{len(cls)}{cls}", f"__ZNK{len(cls)}{cls}")
        entries = object_vtable(contents[obj], symbols[obj], table, len(slots) + 1)
        need(all(entries[:len(slots)]) and not entries[len(slots)], f"{table}: not exactly {len(slots)} entries of {base}")
        overridden = {}
        for i, (name, word) in enumerate(entries[:len(slots)]):
            need((word >> 63) and ((word >> 48) & 1) and ((word >> 49) & 3) == 0 and ((word >> 32) & 0xFFFF) == slots[i][1],
                 f"{table} slot {i} ({name}): pointer signature differs from the kernelcache")
            if name.startswith(own):
                overridden[name[len(own[0]) if name.startswith(own[0]) else len(own[1]):]] = i
            elif any(c in name for c in family):
                need(slots[i][0] != pure, f"{table} slot {i}: {name} is abstract and not implemented")
                need(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide, f"{table}: two addresses for {name}")
            else:
                need(i < KERNELCACHE_BASE_SLOTS, f"{table} slot {i} ({name}): unexpected class")
        for name in sorted(used - set(bindings)):
            tail = next((name[len(q):] for q in (f"__ZN{len(base)}{base}", f"__ZNK{len(base)}{base}") if name.startswith(q)), None)
            if tail in overridden:
                bindings[name] = slots[overridden[tail]][0] + slide
        used |= {e[0] for e in entries[:len(slots)] if not e[0].startswith(own) and any(c in e[0] for c in family)}
    need(not used - set(bindings), f"no address for {sorted(used - set(bindings))}")
    code, addresses = ".text\n.p2align 2\n", ""
    for name in sorted(used):
        if name.endswith("10gMetaClassE") or name.startswith("__ZTV"):
            addresses += f".globl {name}\n.set {name}, {bindings[name]:#x}\n"
        else:
            addresses += f".globl {name}.original\n.set {name}.original, {bindings[name]:#x}\n"
            code += f".globl {name}\n{name}:\n bti c\n b {name}.original\n"
    (output / "eth-bindings.S").write_text(code)
    (output / "eth-addresses.S").write_text(addresses)
    print(f"baldur-wifi: en0 and awdl0 bound to the kernelcache: {len(used)} names, {', '.join(c[1] for c in classes)} vtables match")
    return [assemble(output / "eth-bindings.S"), assemble(output / "eth-addresses.S")]


# ---- firmware ---------------------------------------------------------------------------------------------------------------------

def firmware_source(directory: Path) -> tuple[str, list[str]]:
    lines, report = ["// generated: the tablet's own radio firmware, by .incbin from the private directory",
                     ".section __TEXT,__const"], []
    for name, symbol in FIRMWARE:
        path = directory / name
        need(path.is_file() and path.stat().st_size, f"{path} missing (docs/baldur-wifi.md, section Firmware)")
        need('"' not in str(path) and "\\" not in str(path), "unusual firmware path")
        size = path.stat().st_size
        lines += [".p2align 4", f".globl _baldur_wifi_fw_{symbol}", f"_baldur_wifi_fw_{symbol}:", f'.incbin "{path}"',
                  ".p2align 2", f".globl _baldur_wifi_fw_{symbol}_len", f"_baldur_wifi_fw_{symbol}_len:", f".long {size}",
                  f".long 0x{digest(path)[:8]}"]
        report.append(f"{name} {size} {digest(path)[:12]}")
    return "\n".join(lines) + "\n", report


# ---- user space --------------------------------------------------------------------------------------------------------------------

def build_userspace(module: Path, out: Path, target: str) -> None:
    """As UniXNU-sheng scripts/build-wifi-userspace.py for macos27, without its WCN7850 firmware and its test join file."""
    need(target == "macos27", f"no user space for {target}")
    prepare_core(module, Path(__file__).resolve().parents[1] / "package/BaldurWifi/ath12k")
    subprocess.run([sys.executable, str(module / "tools/build-supplicant.py"), "--target", "macos"], check=True)
    shutil.rmtree(out, ignore_errors=True)
    for name in ("bin", "etc/wifi", "daemons"):
        (out / name).mkdir(parents=True)
    binary, label = out / "bin/unixnu-wpa_supplicant", "org.unixnu.wifi.supplicant"
    shutil.copy2(module / "out/wpa-macos/bin/wpa_supplicant", binary)
    binary.chmod(0o755)
    subprocess.run(["codesign", "--force", "--sign", "-", "--pagesize", os.environ.get("UNIXNU_PAGE_SIZE", "4096"), "--identifier", label,
                    str(binary)], check=True)
    subprocess.run(["codesign", "--verify", "--strict", str(binary)], check=True)
    detail = subprocess.run(["codesign", "--display", "--verbose=4", str(binary)], check=True, capture_output=True, text=True).stderr
    cdhash = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
    need(cdhash, "the signed supplicant has no CDHash")
    (out / "etc/wifi/wpa_supplicant.conf").write_text("# Networks arrive from the native Wi-Fi control channel.\nap_scan=1\n")
    (out / f"daemons/{label}.plist").write_bytes(plistlib.dumps({
        "Label": label, "RunAtLoad": True, "KeepAlive": True, "ThrottleInterval": 3, "UserName": "root", "Umask": 0o77,
        "ProcessType": "Interactive", "ProgramArguments": [
            "/private/var/ngpu/bin/unixnu-wpa_supplicant", "-Dsheng", "-ien0", "-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf",
            "-q", "-s"]}))                                      # -s: to syslog, so that no log file grows
    files = {str(p.relative_to(out)): digest(p) for p in sorted(out.rglob("*")) if p.is_file()}
    (out / "report.json").write_text(json.dumps({"built": True, "target": target, "cdhash": cdhash[1], "hardware_verified": False,
                                                 "daemons_prefix": "Library/LaunchDaemons", "files": files}, indent=2) + "\n")
    print(f"baldur-wifi: supplicant in {out}, CDHash {cdhash[1]}")


def main() -> None:
    device, tree, framework, lock = resolve_context()
    lab = device.parents[1]
    words = [w for w in sys.argv[1:] if not w.startswith("-")]
    if words:
        need(len(words) == 2, "usage: build-baldur-wifi.py OUT macos27")
        core = Path(os.environ.get("BALDUR_ATH12K_DIR", lab / "work/drivers/wifi/Ath12kWifi")).resolve()
        return build_userspace(core, Path(words[0]).resolve(), words[1])
    target = load_helper("kernel_target", framework / "scripts/kernel_target.py")
    source = device / "package/BaldurWifi"
    module = Path(os.environ.get("BALDUR_ATH12K_DIR", lab / "work/drivers/wifi/Ath12kWifi")).resolve()
    family = Path(os.environ.get("BALDUR_IONETWORKING_DIR", lab / "work/drivers/wifi/IONetworkingFamily-188")).resolve()
    firmware = Path(os.environ.get("BALDUR_WIFI_FW_DIR", lab / "local/wifi-fw")).resolve()
    output = tree / "build/baldur-wifi"
    output.mkdir(parents=True, exist_ok=True)

    objects, patches = build_core(module, source, output, target.TRIPLE)
    if "--core" in sys.argv:
        return

    cxx = load_compile_record(tree, "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json")
    abi = json.loads((device / "scripts/net-ether-26C5035r.json").read_text())
    need(abi["kernelcache_sha256"] == lock["ipsw"]["kernelcache_sha256"], "net-ether-26C5035r.json is for another kernelcache")
    need((family / "IONetworkController.h").is_file(), f"{family}: Apple's IONetworkingFamily-188 headers missing")
    include = output / "include/IOKit"
    include.mkdir(parents=True, exist_ok=True)
    link = include / "network"
    if link.is_symlink() or link.exists():
        if link.resolve() != family:
            link.unlink()
    if not link.exists():
        link.symlink_to(family)

    def log_and_check(result: subprocess.CompletedProcess, obj: Path, name: str) -> Path:
        obj.with_suffix(".log").write_text(result.stdout)
        need(result.returncode == 0, f"{name} compile failed:\n{result.stdout[-6000:]}")
        target.check_object(obj.read_bytes(), name)
        return obj

    def assemble(path: Path) -> Path:
        obj = path.with_suffix(".o")
        command = ["xcrun", "clang", "-target", target.TRIPLE, "-mkernel", "-Wno-incompatible-sysroot", "-c", str(path), "-o", str(obj)]
        return log_and_check(subprocess.run(command, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT), obj, path.name)

    includes = [source, module / "include", device / "package/BaldurQcom", output / "include", tree / ".cache/xnu-work/osfmk",
                tree / ".cache/xnu-work/libkern", tree / ".cache/xnu-work/bsd"]
    flags = ["-Os", "-Dconstinit=", "-DXNU_TARGET_OS_OSX=1", "-Wno-sign-conversion", "-Wno-shorten-64-to-32",
             "-Wno-missing-field-initializers", "-Wno-unused-function", "-Wframe-larger-than=3000",
             f"-DBALDUR_WIFI_CONTROLLER_SIZE={abi['instance_size']}", f"-DBALDUR_WIFI_INTERFACE_SIZE={abi['interface_instance_size']}"]
    # Their classes are registered by the driver itself, once IONetworkingFamily is loaded: the constructor is taken out of __mod_init_func.
    ethernet = {"BaldurWifiEther.cpp": (("BaldurWifiController", "IOEthernetController", "slots"),
                                        ("BaldurWifiInterface", "IOEthernetInterface", "interface_slots")),
                "BaldurWifiAwdlEther.cpp": (("BaldurAwdlController", "IOEthernetController", "slots"),
                                            ("BaldurAwdlInterface", "IOEthernetInterface", "interface_slots"))}
    bound = {}
    for name in ("BaldurWcnPower.cpp", "BaldurWifi.cpp", "BaldurWifiPcie.cpp", "BaldurWifiDma.cpp", "BaldurWifiNet.cpp", "BaldurWifiAwdl.cpp",
                 *ethernet):
        obj = output / (Path(name).stem + ".o")
        log_and_check(subprocess.run(build_compile_cmd(cxx, source / name, obj, includes, flags), cwd=cxx["directory"], text=True,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT), obj, name)
        if name in ethernet:
            bound[obj] = ethernet[name]
            late = output / (Path(name).stem + ".late.o")
            defer_constructor(obj, late, f"__GLOBAL__sub_I_{name}")
            obj = late
        objects.append(obj)
    objects += bind_ethernet(output, bound, abi, assemble)
    text, report = firmware_source(firmware)
    (output / "BaldurWifiFirmware.S").write_text(text)
    objects.append(assemble(output / "BaldurWifiFirmware.S"))

    coalesce_weak_for_fixup_chains(tree, output, objects, "baldur-wifi")
    pack_archive_and_invalidate(tree, output / "libBaldurWifi.a", objects, "wifi")
    (output / "build-report.json").write_text(json.dumps({"ath12k_commit": ATH12K_COMMIT, "patches": patches, "firmware": report}, indent=2) + "\n")
    print("TB323FU Wi-Fi firmware: " + "; ".join(report))


if __name__ == "__main__":
    main()
