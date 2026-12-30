#!/bin/bash
# stage0.S + menu.c -> stage0.bin (262144 bytes). Needs Homebrew llvm and lld, and Python with Pillow.
set -euo pipefail
cd "$(dirname "$0")"
B=${LLVM_BIN:-/opt/homebrew/opt/llvm/bin}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
if [ -z "${PYTHON:-}" ]; then
    PYTHON=python3
fi
"$PYTHON" art.py
A=(--target=aarch64-none-elf)
# No FP registers (they may be switched off), no unaligned access (no MMU), `adr` for every address (it runs where the loader puts it), no x18
# (macOS takes it away at any moment, and the tests run these very bytes on the Mac).
C=(-std=gnu2x -ffreestanding -nostdlib -mgeneral-regs-only -mstrict-align -mcmodel=tiny -fno-pic -fno-jump-tables -fno-builtin -fno-stack-protector
   -fno-asynchronous-unwind-tables -ffixed-x18 -Os -Wall -Wextra -Werror)
"$B/clang" "${A[@]}" -c stage0.S -o "$T/stage0.o"
"$B/clang" "${A[@]}" "${C[@]}" -c menu.c -o "$T/menu.o"
# Only relocations that measure from the instruction itself: no ABS, no page addresses (ADR_PREL_PG_HI21), no tables.
R=$("$B/llvm-objdump" -r "$T/stage0.o" "$T/menu.o" | grep -o 'R_AARCH64_[A-Z0-9_]*' | sort -u |
    awk '!/^R_AARCH64_(ADR_PREL_LO21|LD_PREL_LO19|CALL26|JUMP26|CONDBR19|TSTBR14)$/')
[ -z "$R" ] || { echo "stage0 is not position independent:" $R; exit 1; }
"${LD_LLD:-/opt/homebrew/bin/ld.lld}" -T stage0.ld "$T/stage0.o" "$T/menu.o" -o "$T/stage0.elf"
"$B/llvm-objcopy" -O binary "$T/stage0.elf" "$T/stage0.bin"
[ "$(stat -f %z "$T/stage0.bin")" = 262144 ] || { echo "stage0.bin has a wrong size"; exit 1; }
used=$("$B/llvm-nm" "$T/stage0.elf" | awk '$3 == "used" {print $1}')
[[ $used =~ ^[0-9A-Fa-f]+$ ]] || { echo "stage0 has no size marker"; exit 1; }
cp "$T/stage0.bin" stage0.bin
echo "used: $((0x$used)) of 262144 bytes"
[ -z "${KEEP:-}" ] || cp "$T/stage0.elf" "$KEEP"
shasum -a 256 stage0.bin
