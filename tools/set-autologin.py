#!/usr/bin/env python3
"""Store the tablet's macOS account password for automatic login, on this Mac only (local/autologin.json, mode 600).

The password is typed in, checked against the account in work/seed/data-seed.img and never printed. usage: set-autologin.py
"""
import getpass, hashlib, json, os, plistlib, sys
from pathlib import Path

LAB = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(LAB / 'src/UniXNU/drivers/DarwinBoot/Test'))
import packed_ramdisk


def accounts():
    _, extents = packed_ramdisk.regions((LAB / 'work/seed/data-seed.img').read_bytes())
    for _, data in extents:
        data, at = bytes(data), 0
        while (at := data.find(b'bplist00', at)) >= 0:
            part = data[at:at + 8192]
            at += 8
            if b'ShadowHashData' not in part or b'realname' not in part:
                continue
            for end in range(200, len(part) + 1):
                try:
                    record = plistlib.loads(part[:end])
                except Exception:
                    continue
                if isinstance(record, dict) and 'name' in record and 'ShadowHashData' in record:
                    yield record['name'][0], plistlib.loads(record['ShadowHashData'][0])['SALTED-SHA512-PBKDF2']
                    break


found = dict(accounts())
if len(found) != 1:
    sys.exit(f'expected one account in the data seed, found {len(found)}')
(name, stored), = found.items()
for _ in range(5):
    password = getpass.getpass(f'Password of the macOS account {name} on the tablet (not shown): ')
    if hashlib.pbkdf2_hmac('sha512', password.encode(), stored['salt'], stored['iterations'], len(stored['entropy'])) == stored['entropy']:
        break
    print('Wrong, try again')
else:
    sys.exit('Not saved')
path = LAB / 'local/autologin.json'
fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
os.fchmod(fd, 0o600)
with os.fdopen(fd, 'w') as f:
    json.dump({'user': name, 'password': password}, f)
print('The password is right and is kept on this Mac for the automatic login. 密码正确，已保存在本机，自动登录会用到它')
