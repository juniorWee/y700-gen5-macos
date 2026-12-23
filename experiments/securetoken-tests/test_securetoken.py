#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Host tests: python3 test_securetoken.py   (Mac only; no kernel, no device, changes nothing outside build/)

1. pure.cpp: NativeKeyStoreSecureToken.h against hashlib and against a second implementation of the blob format written here in Python.
2. client.cpp: the patched NativeKeyStoreEvents.cpp and AppleKeyStoreHooks.cpp from open() to externalMethod(), switch off and on.
3. UniXNU's own test_closed_boundary.py, unchanged, on the patched NativeKeyStoreEvents.cpp.
All C++ with the address and undefined behaviour sanitizers.
"""
import hashlib, hmac, os, shutil, struct, subprocess, sys, time
from pathlib import Path

here = Path(__file__).resolve().parent
root = here.parents[1]
build = here / "build"
aks, svc = root / "src/UniXNU/drivers/AppleKeyStoreState", root / "src/UniXNU-baldur/package/BaldurMacos27Services"
build.mkdir(parents=True, exist_ok=True)
checks = 0


def check(condition, what):
    global checks
    checks += 1
    if not condition:
        raise SystemExit("FAILED: " + what)


def compile(out, *sources, extra=()):
    subprocess.run(["c++", "-std=gnu++20", "-O2", "-g", "-Wall", "-Wextra", "-Werror", "-fno-sanitize-recover=all", "-fsanitize=address,undefined",
                    *extra, "-I", str(aks), *map(str, sources), "-o", str(build / out)], check=True)


compile("pure", here / "pure.cpp")
driver = subprocess.Popen([str(build / "pure")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)


def ask(*words):
    driver.stdin.write(" ".join(w.hex() or "-" if isinstance(w, bytes) else str(w) for w in words) + "\n")
    driver.stdin.flush()
    line = driver.stdout.readline()
    if not line:
        raise SystemExit("FAILED: the driver stopped (sanitizer report above)")
    return line.split()


unhex = lambda s: b"" if s == "-" else bytes.fromhex(s)

# ---- hashes and KDF ----
for name in ("sha256", "sha512"):
    for n in (*range(0, 260), 1000, 5000):
        m = os.urandom(n)
        check(ask(name, m)[0] == hashlib.new(name, m).hexdigest(), f"{name} of {n} bytes")
for k in (0, 1, 32, 63, 64, 65, 200):
    key, m = os.urandom(k), os.urandom(77)
    check(ask("hmac256", key, m)[0] == hmac.new(key, m, "sha256").hexdigest(), f"HMAC-SHA-256 with a {k} byte key")
for pw, salt, rounds, n in ((b"password", b"salt", 1, 64), (b"password", b"salt", 2, 64), (b"", b"s", 3, 32), (b"p" * 127, b"s" * 32, 5, 32), (b"p" * 128, b"s" * 32, 5, 130),
                            (b"p" * 129, b"s" * 32, 5, 33), (b"p" * 1024, b"s" * 200, 3, 64), ("pässwörd".encode(), os.urandom(32), 100000, 32)):
    check(ask("pbkdf2", pw, salt, rounds, n)[0] == hashlib.pbkdf2_hmac("sha512", pw, salt, rounds, n).hex(), f"PBKDF2 {len(pw)} {rounds} {n}")
# a published vector as well (PBKDF2-HMAC-SHA512, password/salt, 1 round)
check(ask("pbkdf2", b"password", b"salt", 1, 64)[0].startswith("867f70cf1ade02cff3752599a3a53dc4af34c7a669815ae5d513554e1c8cf252"), "PBKDF2 published vector")

# ---- second implementation of the format ----
device = os.urandom(32)
ask("key", device)
mac = lambda key, *parts: hmac.new(key, b"".join(parts), "sha256").digest()
xor = lambda a, b: bytes(x ^ y for x, y in zip(a, b))
OK, BAD, AUTH, ERROR, UNSUPPORTED, NOOWNER, DENIED = "0", "e00002c2", "e00002ce", "e00002bc", "e00002c7", "e00002e6", "e00002e2"


def seal(magic, kind, flags, ident, kid, salt, key, domain, secret, dev=None):
    head = magic + struct.pack("<3I", kind, flags, 1) + ident + kid + salt + xor(secret, mac(key, b"FV-XOR", salt))
    head += mac(key, domain, head)[:16]
    return head + mac(dev or device, b"FV-DMAC", head)[:16]


def password_key(pw, ident, salt, dev=None):
    return hashlib.pbkdf2_hmac("sha512", pw, mac(dev or device, b"FV-SALT", ident, salt), 100000, 32)


def open_verifier(blob, pw):
    key = password_key(pw, blob[16:32], blob[48:64])
    check(hmac.compare_digest(mac(key, b"FV-VTAG", blob[:96])[:16], blob[96:112]), "verifier does not open in the second implementation")
    check(blob == seal(b"EFV1", 2, 0, blob[16:32], blob[32:48], blob[48:64], key, b"FV-VTAG", xor(blob[64:96], mac(key, b"FV-XOR", blob[48:64]))), "verifier layout")
    return xor(blob[64:96], mac(key, b"FV-XOR", blob[48:64]))


def tlv(tag, body):
    n = len(body)
    return bytes([tag]) + (bytes([n]) if n < 128 else bytes([0x81, n]) if n < 256 else b"\x82" + struct.pack(">H", n)) + body


seq = lambda *items: tlv(0x30, b"".join(tlv(4, i) for i in items))
params = bytes(24)


def run(selector, der, a=0, b=0):
    rc, out, size, acm = ask("run", selector, a, b, der)
    check(rc == OK or out == "-", "output next to an error")
    return rc, unhex(out), int(size), unhex(acm)


def blob_of(answer):
    check(answer[0] == OK and answer[1][:6] == bytes([0x30, 0x81, 131, 0x04, 0x81, 128]) and len(answer[1]) == 134, f"blob answer {answer}")
    return answer[1][6:]


user, token, pw, wrong, handle = os.urandom(16), os.urandom(16), b"correct horse", b"correct hors", os.urandom(16)
start = time.time()
verifier = blob_of(run(76, seq(params, pw, user)))
print(f"   one password check here, with sanitizers: {time.time() - start:.2f} s")
check(verifier[:4] == b"EFV1" and verifier[16:32] == user, "verifier header")
kek = open_verifier(verifier, pw)
check(blob_of(run(76, seq(params, pw, user)))[32:] != verifier[32:], "two verifiers of one password have to differ")

unbound = blob_of(run(74, seq(params, b"", b"", token)))
check(unbound[:16] == b"EFT1" + struct.pack("<3I", 1, 1 << 27, 1) and unbound[16:32] == token, "unbound token header")
key = mac(device, b"FV-UNBD", b"", token, unbound[32:48])
vek = xor(unbound[64:96], mac(key, b"FV-XOR", unbound[48:64]))
check(unbound == seal(b"EFT1", 1, 1 << 27, token, unbound[32:48], unbound[48:64], key, b"FV-UTAG", vek), "unbound token layout")
bound = blob_of(run(84, seq(params, pw, verifier, unbound), 3))
key = mac(device, b"FV-BIND", kek, token, bound[32:48])
check(bound == seal(b"EFT1", 1, 0, token, unbound[32:48], bound[48:64], key, b"FV-BTAG", vek), "bound token: same key, same key UUID, new salt")
direct = blob_of(run(74, seq(params, pw, verifier, token)))
check(run(74, seq(params, pw, b"", token))[0] == BAD, "a password without a verifier")
for secret in (kek, vek):
    check(all(secret not in b for b in (verifier, unbound, bound, direct)), "a key in the clear")

# ---- the check itself ----
good = seq(params, pw, verifier, bound, handle)
rc, out, _, acm = run(75, good)
check(rc == OK and out == b"\x30\x00" and acm == handle + user + token + b"\0", "right password")
check(run(75, seq(params, pw, verifier, direct, b""))[::3] == (OK, b""), "right password, no handle: the credential manager is not asked")
made_here = seal(b"EFV1", 2, 0, user, os.urandom(16), salt := os.urandom(16), password_key(pw, user, salt), b"FV-VTAG", kek)
check(run(75, seq(params, pw, made_here, bound, b""))[0] == OK, "a verifier made by the second implementation")
for name, p in (("shorter", wrong), ("empty", b""), ("longer", pw + b"x"), ("a byte in front", b"\0" + pw), ("other case", pw.upper()), ("1024 bytes", b"x" * 1024)):
    rc, out, _, acm = run(75, seq(params, p, verifier, bound, handle))
    check(rc == AUTH and not acm, f"wrong password, {name}: {rc}")
# Known and kept: HMAC pads its key with zeros, so NUL bytes behind a password do not count (PBKDF2 everywhere, the system's ShadowHash too).
check(hashlib.pbkdf2_hmac("sha512", pw, b"s", 2) == hashlib.pbkdf2_hmac("sha512", pw + b"\0", b"s", 2) and
      run(75, seq(params, pw + b"\0", verifier, bound, b""))[0] == OK, "NUL bytes behind the password")
empty_v = blob_of(run(76, seq(params, b"", user)))
empty_t = blob_of(run(74, seq(params, b"", empty_v, token)))
check(run(75, seq(params, b"", empty_v, empty_t, handle))[3] == handle + user + token + b"\1", "an account without a password is reported as such")
check(run(75, seq(params, pw, empty_v, empty_t, handle))[0] == AUTH, "a password for an account without one")
ask("acm", "e00002e2")
check(run(75, good)[0] == "e00002e2", "the credential manager's refusal is the answer")
ask("acm", "0")

# ---- blobs of another device, swapped, unbound, changed ----
foreign_dev = os.urandom(32)
fkey = password_key(pw, user, salt, foreign_dev)
foreign = seal(b"EFV1", 2, 0, user, os.urandom(16), salt, fkey, b"FV-VTAG", kek, foreign_dev)
check(run(75, seq(params, pw, foreign, bound, handle))[0] == ERROR, "a verifier of another device")
check(run(75, seq(params, pw, verifier, unbound, handle))[0] == AUTH, "an unbound token says nothing about the password")
check(run(75, seq(params, pw, bound, verifier, handle))[0] == ERROR, "verifier and token swapped")
other_v = blob_of(run(76, seq(params, b"mallory", os.urandom(16))))
check(run(75, seq(params, b"mallory", other_v, bound, handle))[::3] == (AUTH, b""), "another user's password with this user's token")
check(run(84, seq(params, pw, verifier, bound), 3)[0] == ERROR, "binding a token that is bound already")
for which, position in ((verifier, 2), (bound, 3)):
    for byte in range(128):
        changed = bytearray(which); changed[byte] ^= 1 << (byte % 8)
        items = [params, pw, verifier, bound, handle]; items[position] = bytes(changed)
        rc, _, _, acm = run(75, seq(*items))
        check(rc != OK and not acm, f"blob {position}, byte {byte} changed: {rc}")
for n in (0, 1, 16, 64, 127, 129, 256):
    check(run(75, seq(params, pw, (verifier * 2)[:n], bound, handle))[0] == ERROR, f"a verifier of {n} bytes")
    check(run(75, seq(params, pw, verifier, (bound * 2)[:n], handle))[0] == ERROR, f"a token of {n} bytes")

# ---- malformed requests: every length cut, one byte too many, wrong tags, long and indefinite lengths ----
valid = {74: seq(params, b"", b"", token), 75: good, 76: seq(params, pw, user), 77: seq(params, pw, verifier, user, b"new"), 78: seq(params),
         84: seq(params, pw, verifier, unbound), 85: seq(params, verifier)}
for selector, der in valid.items():
    op = 3 if selector == 84 else 2
    for n in range(len(der)):
        check(run(selector, der[:n], op)[0] == BAD, f"selector {selector} cut to {n} bytes")
    check(run(selector, der + b"\0", op)[0] == BAD, f"selector {selector}, one byte behind the end")
    check(run(selector, b"\x31" + der[1:], op)[0] == BAD, f"selector {selector}, not a SEQUENCE")
    check(run(selector, der + bytes(4097 - len(der)), op)[0] == ERROR, f"selector {selector}, more than 4096 bytes")
    check(run(selector, tlv(0x30, der[len(der) - len(b"".join([der])) + (2 if der[1] < 128 else 3 if der[1] == 0x81 else 4):] + tlv(4, b"")), op)[0] == BAD,
          f"selector {selector}, one item too many")
for bad in (b"\x30\x80\x04\x00\x00\x00", b"\x30\x81\x02\x04\x00", b"\x30\x82\x00\x02\x04\x00", b"\x30\x84\xff\xff\xff\xff\x04\x00", b"\x30\x02\x04\x7f", b"\x30\x03\x04\x82\xff"):
    check(run(78, bad, 1)[0] == BAD, "length form " + bad.hex())
check(run(76, seq(params + b"\0", pw, user))[0] == BAD, "25 byte parameters")
check(run(76, seq(b"", pw, user))[0] == OK, "short parameters count as zeros")
check(run(76, seq(params, b"x" * 1025, user))[0] == BAD, "a password of 1025 bytes")
check(run(75, seq(bytes(8) + b"\4" + bytes(15), pw, verifier, bound, handle))[0] == UNSUPPORTED, "passcode given as ACM handle")
for h in (bytes(16), handle[:15], handle + b"\0", b"\1"):
    check(run(75, seq(params, pw, verifier, bound, h))[::3] == (BAD, b""), f"handle of {len(h)} bytes")
ask("random", 0)
for selector in (74, 76, 77):
    check(run(selector, valid[selector])[0] == ERROR, f"selector {selector} without random bytes")
ask("random", 1)
check(int(ask("noise", 400000)[0]) == 0, "noise got through")

# ---- the rest ----
new = blob_of(run(77, seq(params, pw, verifier, user, b"new")))
check(open_verifier(new, b"new") == kek and run(75, seq(params, b"new", new, bound, b""))[0] == OK, "after a password change the token stays valid")
check(run(75, seq(params, pw, new, bound, b""))[0] == AUTH and run(77, seq(params, wrong, verifier, user, b"new"))[0] == AUTH, "the old password")
check([run(84, seq(params, b"", b"", b""), op)[0] for op in (16, 17, 0, 4)] == [NOOWNER, NOOWNER, ERROR, ERROR], "ownership and unknown operations")
check(run(84, valid[84], 3, 1)[0] == BAD, "bind with flags")
check(run(78, seq(params), 1)[2] == run(78, seq(params), 2)[2] == 128 and run(78, seq(params), 0)[0] == BAD, "sizes")


def entries(der):
    check(der[0] == 0x31, "SET")
    at, end = (3, 3 + der[2]) if der[1] == 0x81 else (2, 2 + der[1])
    check(end == len(der), "SET length")
    out = {}
    while at < end:
        n = der[at + 1]; body = der[at + 2:at + 2 + n]; at += 2 + n
        k = body[2:2 + body[1]]; v = body[2 + body[1]:]
        check(body[0] == 0x0c and v[1] == len(v) - 2, "entry")
        out[k.decode()] = int.from_bytes(v[2:], "big", signed=True) if v[0] == 2 else v[2:]
    return out


zeros = dict.fromkeys(("sfa", "sfao", "mua", "sb", "sbo", "vgsg"), 0)
check(entries(run(85, seq(params, verifier))[1]) == {"kt": 2, "kid": verifier[32:48], "id": user, "f": 0, "kv": 1, "sr": verifier[48:56], **zeros}, "state of a verifier")
check(entries(run(85, seq(params, unbound))[1]) == {"kt": 1, "kid": unbound[32:48], "id": token, "f": 1 << 27, "kv": 1, "sr": unbound[48:56], **zeros}, "state of an unbound token")

# who may call
check([ask("caps", r, f, d)[0] for r in (0, 1) for f in (0, 1) for d in (0, 1)] == list("00000013"), "root and entitlement, both")
shapes = {74: ([4096, 20], 0), 75: ([4096, 20, 0], 0), 76: ([0, 4096, 20], 0), 77: ([4096, 20], 0), 78: ([2], 1), 84: ([3, 0, 4096, 20], 0), 85: ([], 0)}
for selector, (scalars, outs) in shapes.items():
    check(ask("check", selector, 0, outs, *scalars)[0] == ask("check", selector, 2, outs, *scalars)[0] == DENIED, f"selector {selector} without the entitlement")
    check(ask("check", selector, 1, outs, *scalars)[0] == OK, f"selector {selector} with it")
    check(ask("check", selector, 1, outs + 1, *scalars)[0] == ask("check", selector, 1, outs, *scalars, 1)[0] == BAD, f"selector {selector}, wrong counts")
    if 20 in scalars:
        for n in (0, 4097, 1 << 32, (1 << 64) - 1):
            check(ask("check", selector, 1, outs, *(n if v == 20 else v for v in scalars))[0] == BAD, f"selector {selector}, length {n}")
check(ask("check", 75, 1, 0, 4096, 20, 2)[0] == DENIED and ask("check", 75, 3, 0, 4096, 20, 2)[0] == OK, "console domain")
check(all(ask("check", s, 3, 0)[0] == UNSUPPORTED for s in (0, 9, 73, 79, 83, 86)), "other selectors")

# the message to AppleCredentialManager, field by field
cmd, who = map(unhex, ask("scrd", handle + user + token + b"\0"))
check(cmd == b"DRCS" + bytes([5, 0, 0, 2]) + handle + struct.pack("<8I", 10, 0, 0, 0xffffffff, 0, 0, 0, 52) + bytes(4) + user + token + bytes(16) + struct.pack("<I", 1), "SCRD add credential")
check(who == struct.pack("<iQB", -2, 0, 5) + bytes(16), "SCRD caller")

driver.stdin.close()
check(driver.wait() == 0, "driver exit")
print(f"ok pure: {checks} checks")

# ---- the user client ----
compile("client", here / "client.cpp", svc / "AppleKeyStoreHooks.cpp", extra=["-isystem", str(here / "fake"), "-DXNU_TARGET_OS_OSX=1", "-Wno-builtin-macro-redefined"])
subprocess.run([str(build / "client")], check=True)

# ---- switch off, old test: unchanged ----
old = build / "closed-boundary"
shutil.rmtree(old, ignore_errors=True)
shutil.copytree(aks, old, ignore=shutil.ignore_patterns(".git"))
subprocess.run([sys.executable, "-B", str(old / "test_closed_boundary.py")], check=True)
print("ALL PASSED")
