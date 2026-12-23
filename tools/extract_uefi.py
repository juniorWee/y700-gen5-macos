#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Unpack a Qualcomm XBL UEFI image (uefi_a.img, ELF) into Mu-Silicium Binaries layout.

Output:
  <out>/QcomPkg/Drivers/<Name>/<Name>.efi, <Name>.depex (if any), <Name>.inf
  <out>/RawFiles/<UiName or GUID>   (RAW / FREEFORM files)
  <out>/manifest.json               (every FFS file in FV order, for building DXE.inc / APRIORI.inc)
"""
import json, lzma, pathlib, struct, sys, uuid

FFS_TYPES = {0x01: "RAW", 0x02: "FREEFORM", 0x03: "SECURITY_CORE", 0x04: "PEI_CORE", 0x05: "DXE_CORE",
             0x06: "PEIM", 0x07: "DRIVER", 0x08: "COMBINED_PEIM_DRIVER", 0x09: "APPLICATION",
             0x0A: "MM", 0x0B: "FV_IMAGE", 0xF0: "PAD"}
MODULE_TYPE = {0x05: "DXE_CORE", 0x07: "DXE_DRIVER", 0x09: "UEFI_APPLICATION", 0x06: "PEIM",
               0x03: "SEC", 0x04: "PEI_CORE"}
LZMA_GUID = uuid.UUID("EE4E5898-3914-4259-9D6E-DC7BD79403CF")
APRIORI_DXE = uuid.UUID("FC510EE7-FFDC-11D4-BD41-0080C73C8881")


def guid_at(b, o):
    return uuid.UUID(bytes_le=bytes(b[o:o + 16]))


def sections(data):
    """Yield (type, payload) for every leaf section, unwrapping GUID-defined / compressed / FV sections."""
    o = 0
    while o + 4 <= len(data):
        size = data[o] | data[o + 1] << 8 | data[o + 2] << 16
        stype = data[o + 3]
        hdr = 4
        if size == 0xFFFFFF:
            size = struct.unpack_from("<I", data, o + 4)[0]
            hdr = 8
        if size < hdr or o + size > len(data):
            break
        body = data[o + hdr:o + size]
        if stype == 0x02:  # GUID_DEFINED
            g = guid_at(body, 0)
            doff, _attr = struct.unpack_from("<HH", body, 16)
            inner = data[o + doff:o + size]
            if g == LZMA_GUID:
                inner = lzma.decompress(inner, format=lzma.FORMAT_ALONE)
            else:
                inner = None
            if inner is not None:
                yield from sections(inner)
            else:
                yield ("GUID:" + str(g), body)
        elif stype == 0x01:  # COMPRESSION (assume uncompressed type 0)
            ctype = body[4]
            if ctype == 0:
                yield from sections(body[5:])
            else:
                yield ("COMPRESSED", body)
        elif stype == 0x17:  # FV_IMAGE
            yield ("FV", body)
        else:
            yield (stype, body)
        o += (size + 3) & ~3


def walk_fv(fv, out_files):
    assert fv[40:44] == b"_FVH", "not a firmware volume"
    fvlen = struct.unpack_from("<Q", fv, 32)[0]
    hlen = struct.unpack_from("<H", fv, 48)[0]
    ext = struct.unpack_from("<H", fv, 52)[0]
    o = hlen
    if ext:
        ext_size = struct.unpack_from("<I", fv, ext + 16)[0]
        o = ext + ext_size
    o = (o + 7) & ~7
    while o + 24 <= min(fvlen, len(fv)):
        if fv[o:o + 24] == b"\xff" * 24:
            break
        name = guid_at(fv, o)
        ftype = fv[o + 18]
        attr = fv[o + 19]
        size = fv[o + 20] | fv[o + 21] << 8 | fv[o + 22] << 16
        hdr = 24
        if attr & 0x01:  # FFS_ATTRIB_LARGE_FILE
            size = struct.unpack_from("<Q", fv, o + 24)[0]
            hdr = 32
        if size < hdr:
            break
        body = fv[o + hdr:o + size]
        if ftype == 0xF0:
            pass
        elif ftype in (0x01,):
            out_files.append(dict(guid=str(name).upper(), type="RAW", raw=body, sections=[]))
        else:
            secs = list(sections(body))
            nested = [p for t, p in secs if t == "FV"]
            if ftype == 0x0B and nested:
                for n in nested:
                    walk_fv(n, out_files)
            else:
                out_files.append(dict(guid=str(name).upper(), type=FFS_TYPES.get(ftype, hex(ftype)),
                                      ftype=ftype, sections=secs))
        o = (o + size + 7) & ~7


def find_fvs(blob):
    i = 0
    while True:
        i = blob.find(b"_FVH", i)
        if i < 0:
            return
        start = i - 40
        if start >= 0:
            fvlen = struct.unpack_from("<Q", blob, start + 32)[0]
            if 0x1000 <= fvlen <= len(blob) - start:
                yield start, blob[start:start + fvlen]
                i = start + fvlen
                continue
        i += 4


def main(img, out):
    blob = open(img, "rb").read()
    out = pathlib.Path(out)
    files = []
    for start, fv in find_fvs(blob):
        print(f"FV at 0x{start:x}, {len(fv)} bytes")
        walk_fv(fv, files)
    drivers = out / "QcomPkg/Drivers"
    raw = out / "RawFiles"
    drivers.mkdir(parents=True, exist_ok=True)
    raw.mkdir(parents=True, exist_ok=True)
    manifest = []
    apriori = []
    for f in files:
        ui = next((p.decode("utf-16le").rstrip("\x00") for t, p in f["sections"] if t == 0x15), None)
        entry = dict(guid=f["guid"], type=f["type"], name=ui)
        if f["type"] == "FREEFORM" and f["guid"] == str(APRIORI_DXE).upper():
            rawp = next((p for t, p in f["sections"] if t == 0x19), b"")
            apriori = [str(uuid.UUID(bytes_le=bytes(rawp[i:i + 16]))).upper() for i in range(0, len(rawp) - 15, 16)]
            entry["apriori"] = apriori
        elif f["type"] in ("RAW", "FREEFORM"):
            data = f.get("raw") or next((p for t, p in f["sections"] if t == 0x19), b"")
            fname = ui or f["guid"]
            (raw / fname).write_bytes(data)
            entry["file"] = f"RawFiles/{fname}"
        else:
            pe = next((p for t, p in f["sections"] if t in (0x10, 0x12)), None)
            if pe is None:
                entry["note"] = "no PE32/TE section"
                manifest.append(entry)
                continue
            name = ui or f["guid"]
            d = drivers / name
            d.mkdir(exist_ok=True)
            (d / f"{name}.efi").write_bytes(pe)
            depex = next((p for t, p in f["sections"] if t == 0x13), None)
            lines = ["[Defines]", "  INF_VERSION                    = 0x0001001B",
                     f"  BASE_NAME                      = {name}",
                     f"  FILE_GUID                      = {f['guid']}",
                     f"  MODULE_TYPE                    = {MODULE_TYPE.get(f['ftype'], 'DXE_DRIVER')}",
                     "  VERSION_STRING                 = 1.0", "  ENTRY_POINT                    = EfiEntry", "",
                     "[Binaries.AARCH64]"]
            if depex is not None:
                (d / f"{name}.depex").write_bytes(depex)
                lines.append(f"  DXE_DEPEX|{name}.depex|*")
            lines.append(f"  PE32|{name}.efi|*")
            lines += ["", "[Depex]", "  TRUE", ""]
            (d / f"{name}.inf").write_text("\n".join(lines))
            entry["dir"] = f"QcomPkg/Drivers/{name}"
            entry["depex"] = depex is not None
        manifest.append(entry)
    (out / "manifest.json").write_text(json.dumps(dict(source=str(img), files=manifest, apriori=apriori), indent=1))
    mods = sum(1 for e in manifest if "dir" in e)
    raws = sum(1 for e in manifest if "file" in e)
    print(f"{len(manifest)} FFS files: {mods} modules, {raws} raw files, apriori {len(apriori)} entries")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
