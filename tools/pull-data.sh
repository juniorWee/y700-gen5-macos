#!/bin/bash
# Rebuild the tablet's macOS Data volume on the Mac, read-only (Android must be running). usage: pull-data.sh OUTDIR  -> OUTDIR/data.raw
# The volume is work/seed/data-seed.img plus the pages macOS wrote: a store at STORE in the pinned file (header, bitmap, pages in place).
# It holds account data (kcpassword): keep OUTDIR private and delete it after use.
set -eu
L=$(cd "$(dirname "$0")/.." && pwd); O=$1; STORE=18252558336; P=/data/local/tmp; umask 077; mkdir -p "$O"
rd() { adb shell -n "su -c '$P/pinfile readat $P/macos-root.img /dev/block/by-name/userdata $1 $2 >> $P/$3'"; }
adb shell -n "su -c 'rm -f $P/store.bin $P/pages.bin'"
rd $STORE 1052672 store.bin >/dev/null
adb shell -n "su -c 'chmod 644 $P/store.bin'"; adb pull $P/store.bin "$O/store.bin" >/dev/null      # adb pull: 37 MB/s here, exec-out only 19
python3 -I - "$O" <<'PY'
import struct,sys
o=sys.argv[1]; b=open(o+'/store.bin','rb').read(); bm=b[4096:]; pages=struct.unpack_from('<Q',b,16)[0]
runs=[]; start=None
for i in range(pages+1):
    on=i<pages and (bm[i>>3]>>(i&7))&1
    if on and start is None: start=i
    if not on and start is not None: runs.append((start,i-start)); start=None
open(o+'/runs.txt','w').write(''.join(f'{s} {n}\n' for s,n in runs))
print(b[:8],'runs',len(runs),'MiB',sum(n for _,n in runs)*4096>>20)
PY
{ echo "cd $P"; while read -r s n; do echo "./pinfile readat macos-root.img /dev/block/by-name/userdata $((STORE+(257+s)*4096)) $((n*4096)) >> pages.bin 2>/dev/null || exit 1"; done < "$O/runs.txt"; } > "$O/pull.sh"
adb push "$O/pull.sh" $P/pull.sh >/dev/null
adb shell -n "su -c 'sh $P/pull.sh'" >/dev/null
adb shell -n "su -c 'chmod 644 $P/pages.bin'"; adb pull $P/pages.bin "$O/pages.bin"
adb shell -n "su -c 'rm -f $P/store.bin $P/pages.bin $P/pull.sh'"
python3 -I - "$O" "$L" <<'PY'
import sys; o,l=sys.argv[1:]; sys.path.insert(0,l+'/src/UniXNU/drivers/DarwinBoot/Test'); import packed_ramdisk
logical,ext=packed_ramdisk.regions(open(l+'/work/seed/data-seed.img','rb').read())
with open(o+'/data.raw','wb') as h, open(o+'/pages.bin','rb') as p:
    h.truncate(logical)
    for off,d in ext: h.seek(off); h.write(d)
    for line in open(o+'/runs.txt'):
        s,n=map(int,line.split()); d=p.read(n*4096); assert len(d)==n*4096,(s,len(d)); h.seek(s*4096); h.write(d)
    assert not p.read(1)
print('data.raw ready')
PY
