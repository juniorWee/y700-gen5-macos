#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read "UTC minus RTC counter" from the tablet while Android runs, into <lab>/local/clock/rtc-offset.json.

Reads only: /sys/class/rtc/rtc0/since_epoch, the clock, and time_daemon's /mnt/vendor/persist/time/ats_2. The value belongs to this
tablet AND to the time since its last forced restart (the counter starts at 0 again then), so run this right before an image is
built or booted. Nothing in the output belongs into a repository.
"""
from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

EDGES = 4
SCRIPT = f"""
r=/sys/class/rtc/rtc0/since_epoch
i=0; p=$(cat $r)
while [ $i -lt {EDGES} ]; do
  v=$(cat $r); t=$(date +%s.%N)
  if [ "$v" != "$p" ]; then echo "edge $v $t"; i=$((i+1)); fi
  p=$v
done
f=/mnt/vendor/persist/time/ats_2
echo "ats_2 $(stat -c %Y $f) $(od -An -tx1 -N8 $f | tr -d ' ')"
echo "zone $(getprop persist.sys.timezone)"
"""


def main() -> None:
    target = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(os.environ.get("BALDUR_CLOCK_DIR") or Path(__file__).resolve().parents[4] / "local/clock")
    before = time.time()
    run = subprocess.run(["adb", "shell", "su -c sh"], input=SCRIPT, text=True, capture_output=True, timeout=60)
    rows = [line.split() for line in run.stdout.splitlines()]
    edges = [(int(r[1]), float(r[2])) for r in rows if len(r) == 3 and r[0] == "edge"]
    if len(edges) != EDGES:
        raise SystemExit(f"no counter edges from the tablet (is Android running, with adb and root?)\n{run.stdout}{run.stderr}")
    offsets = [clock - counter for counter, clock in edges]
    spread = max(offsets) - min(offsets)
    if spread > 0.25:
        raise SystemExit(f"the offset is not steady: spread {spread * 1000:.0f} ms, {offsets}")
    drift = edges[-1][1] - time.time()
    if not -5 < drift < 5:
        raise SystemExit(f"the tablet's clock differs from this Mac's by {drift:.1f} s (the reading took {time.time() - before:.1f} s): set one of them right first")
    # A reading of the counter stands for the whole second that follows its edge: half a second makes the error zero on average.
    offset_ms = round(sum(offsets) / len(offsets) * 1000) + 500
    out = {"offset_ms": offset_ms, "learned_ms": round(edges[-1][1] * 1000), "counter": edges[-1][0], "spread_ms": round(spread * 1000, 1)}
    for r in rows:
        if r and r[0] == "ats_2" and len(r) == 3 and len(r[2]) == 16:
            out["android_offset_ms"] = struct.unpack("<q", bytes.fromhex(r[2]))[0]
            out["android_stored_s"] = int(r[1])
        if r and r[0] == "zone" and len(r) == 2:
            out["time_zone"] = r[1]
    old_umask = os.umask(0o077)
    target.mkdir(parents=True, exist_ok=True)
    (target / "rtc-offset.json").write_text(json.dumps(out, indent=2) + "\n")
    os.umask(old_umask)
    print(json.dumps(out, indent=2))
    android = out.get("android_offset_ms")
    if android is None:
        print("time_daemon's offset file could not be read")
    else:
        away = android - offset_ms
        print(f"time_daemon's own offset is {away:+d} ms from it" + ("" if abs(away) <= 2000 else ": Android has not stored the present offset"))
    print(f"boot argument: baldur-clock-offset={round(offset_ms / 1000)}")


if __name__ == "__main__":
    main()
