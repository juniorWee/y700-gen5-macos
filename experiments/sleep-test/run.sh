#!/bin/bash
# Host test of the kernel's half of the system sleep (docs/baldur-sleep.md): the real code out of the patch, with eight threads as cores.
set -e
here=$(cd "$(dirname "$0")" && pwd); patch=$here/../../src/UniXNU-baldur/patches/xnu-12377/0130-baldur-s2idle.patch; out=$(mktemp -d)
sed -n -e '/^-/d' -e 's/^[+ ]//p' "$patch" | sed -n '/---- baldur sleep: begin ----/,/---- baldur sleep: end ----/p' > "$out/section.inc"
[ -s "$out/section.inc" ]
for san in address,undefined thread; do
    cc -std=gnu11 -O1 -g -Wall -Wextra -Wno-sign-compare -fsanitize=$san -I"$out" "$here/sleep_protocol.c" -o "$out/test"
    "$out/test"
done
rm -r "$out"
