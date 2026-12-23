# "Open Anyway": a SecureToken in software

**Written, tested on a Mac, never run on the tablet. Off by default.** Switch: `baldur-securetoken=1` in `baldur-boot-args`.

## What is missing today

When macOS blocks a program that Apple has not checked, System Settings > Privacy & Security offers "Open Anyway" and asks for an administrator's
password. On this port that ends with an error whatever is typed. The request carries a handle of AppleCredentialManager, and for such a request
opendirectoryd accepts one answer only: the key store's own check of a user who has a SecureToken. Our user has none, and our key store answered
"unsupported".

## What the switch does

The key store learns the calls that make a SecureToken and check a password against it (selectors 74 to 78, 84 and 85). The rest is macOS's own work: at
the next successful ordinary password check of an administrator, opendirectoryd asks for a token and stores it. Nothing has to be typed anywhere new, and
no part of this port sees or keeps the password.

- Wrong password: refused, and AppleCredentialManager is told nothing.
- Only root with the entitlement `com.apple.keystore.filevault` may call, as with Apple's own driver.
- System Integrity Protection, Gatekeeper and AMFI stay as they are. "Open Anyway" remains a decision for one program at a time.
- Without the switch, or with 0 or 2, these calls are answered as before.

## Read this before you switch it on

1. **It writes to the Data volume**: an unlock record of APFS and one small file. This was not tried with this build. Copy what you cannot lose first.
2. **Once the token exists, changing the password needs the switch.** Without it the change fails, because the token has to be wrapped again.
3. **Do not turn on FileVault.** The key store never gives out a volume key, so it should simply fail. Nobody has tried.
4. There is no clean way to remove the token again. Going back completely means restoring the copy.
5. It is software. The device key is made from a number that programs can read, and there is no counter for wrong attempts. Whoever is root can copy the
   record and guess at leisure, as with the password hash that macOS keeps anyway. Nothing is encrypted with these keys.

Automatic login, the login window, the lock screen, the keychain and the Apple Account use the same calls as before.

## Trying it

1. Start once without the switch: everything as before.
2. Start with it. In the kernel's log `secure token call 78` comes first, then 84, 76 and 74, each with `0x0` (84 with operation 17 answers `0xe00002e6`:
   there is no device owner, which is right).
   `diskutil apfs listUsers /System/Volumes/Data` now names one user.
   If not, log out and in, or run `dscl . -authonly "$(whoami)"`.
3. "Open Anyway" with a **wrong** password: must be refused, `call 75: 0xe00002ce`.
4. With the right one: accepted, `call 75: 0x0`, the program opens.
5. Restart, lock and unlock. Then restart without the switch: login still works.

A log of opendirectoryd or coreauthd can contain the user's name: look before you share it.

## Tests

`experiments/securetoken-tests/test_securetoken.py` (a Mac, about a minute, sanitizers on) runs the very sources that go into the kernel: hashes and key
derivation against Python's, each stored record rebuilt by a second implementation, who may call, cut and random requests, and the switch.

Not proven by them: that APFS keeps the record on our volume, that AppleCredentialManager accepts the message in this build, and that automatic login is
enough to make the token.

## Sources

| What | From |
| --- | --- |
| Layout of the records, key derivation, the message for AppleCredentialManager | `KeyStoreStandIn.cpp` of [MiaM1ku/Y700-5th-Gen-macOS](https://github.com/MiaM1ku/Y700-5th-Gen-macOS), BSD-2-Clause-Patent. Reported to work there, on the same tablet |
| The service it extends | UniXNU, `AppleKeyStoreState`, same licence |
| Numbers of the calls, their arguments and entitlements | read from macOS 27.3; no Apple code is included |

Different from MiaM1ku's: the switch, no form in which a handle stands in for the password, and hashes that do not depend on the kernel's own.

Code: `src/UniXNU-baldur/patches/unixnu/0004-software-securetoken.patch`, and the switch in `package/BaldurMacos27Services/AppleKeyStoreHooks.cpp`.
