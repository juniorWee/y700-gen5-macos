# From a stock tablet to the macOS desktop

For the **Lenovo Legion Y700 Gen 5, model TB323FU**, and no other. Another Snapdragon tablet: [reuse.md](reuse.md).

**Nobody has done this on a second tablet.** Everything below comes from one tablet (Chinese firmware, 16 GB memory, 512 GB storage). Each step says
how well it is known:

| mark | meaning |
| --- | --- |
| **[lab]** | done on the author's tablet, never on another one. Small differences (folders, one command instead of two) are possible |
| **[Mac]** | tried on a Mac from an empty folder, without a tablet |
| **[not tried]** | put together from the code and from what was done by hand; never run in this form |
| **[others]** | other people's work and tests; we only link to it |

If you repeat it, please tell us how it went, also when it fails: [CONTRIBUTING.md](../CONTRIBUTING.md).

## What can go wrong

- You can lose everything on the tablet, and you can brick it. Root and the bootloader change are the dangerous part, not macOS itself.
- macOS writes into the storage that Android uses, at places listed in a table you make yourself (step 9). With a wrong table it destroys Android's
  data.
- `fastboot boot` starts an image from memory, so a bad image is gone after a restart. **Never flash** one of the images made here. Never write
  `efisp`, `abl` or `xbl` by hand, never relock the bootloader.
- Unplug a USB hub from the short edge before you restart into Android: with one connected Android can stop on its boot screen (README, Known problems).
- Read Apple's licence and your local law yourself. The finished image contains Apple's, Lenovo's and Qualcomm's files, your tablet's calibration and
  perhaps your password: never pass it on.

## What you need

- An Apple silicon Mac with a current Xcode, and about 100 GB of free space: the macOS restore file is 27 GB, the system images made from it 17 to 18
  GB each, and some of them exist twice for a while.
- A folder without a space in its path. A USB-C cable that carries data.
- The tablet with at least 55 GB free, charged, and a complete backup of it that you know how to put back.
- Homebrew with these packages:

      brew install llvm lld dtc mtools cmake ninja unifdef bison flex coreutils openssl@3 android-platform-tools rustup python@3.12
      brew install blacktop/tap/ipsw

- Time and some patience with a command line. There is no installer.

UniXNU's own list is at <https://unixnu.com/guide/requirements>.

## 1. Bootloader and root [others]

macOS needs two things from the tablet: root in Android for `adb shell su`, and a bootloader that accepts `fastboot boot`.

We do not describe how to get them. The best description we know is [tb323fu-linux,
docs/rooting.md](https://github.com/joonhoekim/tb323fu-linux/blob/main/docs/rooting.md), with
[recovery.md](https://github.com/joonhoekim/tb323fu-linux/blob/main/docs/recovery.md) for the case that it goes wrong. It uses
[LTBox](https://github.com/miner7222/LTBox) and [KernelSU](https://kernelsu.org) and was done on one international (ROW) unit with ZUI 18.0.12.104.
Read both pages to the end before you start. In short, from there:

- Make the full backup over EDL first, and keep it away from the PC as well.
- Chinese (PRC) and international (ROW) firmware must not be mixed.
- Let LTBox choose and write the file for `efisp`. Never write it by hand.
- Switch off Android's updates afterwards. An update can take root away.

According to that guide, Lenovo's own fastboot has no `fastboot boot`, and the usual unlocking erases the tablet. Whether *your* tablet accepts it
after step 1 is something you have to find out. A harmless test **[not tried]**: read your own `boot` partition into a file and start it with
`fastboot boot FILE`; Android should come up. Without `fastboot boot` this guide ends here.

Before you go on: Android runs, USB debugging is on, and `adb shell su -c id` prints `uid=0` without a question on the screen.

## 2. The repository and all sources [Mac]

    git clone https://github.com/juniorWee/y700-gen5-macos
    cd y700-gen5-macos
    bash tools/setup-sources.sh

This fetches UniXNU, Mu-Silicium, ShengUfs, the Wi-Fi driver's sources and the rest at the exact versions this port was built with, puts our patches
on top, and makes the folders `toolchain/` and `venv/`. About 2.5 GB. Run it again whenever you like: it finishes what is missing and says so when
something differs. `--check` only looks. At the end it lists by name what only you can supply; the following steps make those files.

All paths below start in this folder.

## 3. Firmware from your tablet [not tried]

    bash tools/pull-firmware.sh --dry-run      # prints the list, does not touch the tablet
    bash tools/pull-firmware.sh

It only reads. Everything lands in `local/` and `hwinfo/`, which Git ignores. The list is the one the build uses in the lab, where the files were
copied by hand; the script's copying has not been run on a tablet yet. Compare what it says is missing with the list from `--dry-run`: files marked
"optional" may be absent.

`hwinfo/facts.txt` at the end holds the numbers for step 4.

The firmware must be the one your tablet runs. After an Android update run the script again with `--force`, and expect surprises: the lab used ZUXOS
2.0.12.043.

## 4. Your tablet's own numbers [lab]

1. A platform number of your own. macOS derives its device keys from it. Make it once and keep it: with another number the macOS installation loses
   them.

       python3 -c 'import secrets; print(hex(secrets.randbits(63) | 1))' > local/unique_chip_id

2. In `src/UniXNU-baldur/board.toml`, section `[userdata]`, put the two lines `first_lba` and `last_lba` from `hwinfo/facts.txt`. The numbers in the
   repository belong to a 512 GB tablet.

Serial numbers are made up for you at the first build and kept in `local/identity`.

## 5. Apple's kernel [lab]

    cd src/UniXNU
    ../../venv/bin/python ./unixnu ipsw fetch -D ../UniXNU-baldur --os macos-27.3-26C5035r

It reads the parts it needs out of Apple's restore file on Apple's server and checks them. Result: `out/ipsw/26C5035r/kernelcache.decompressed`. It
has to be this build, **26C5035r**: many addresses in the kernel drivers fit no other one, and the build refuses another file.

For step 6 you need the whole restore file too. Its address stands in `src/UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml` (`url`). It was a
beta; if Apple has taken it away, you cannot go on from here.

## 6. The system image [lab]

Still in `src/UniXNU`, with the restore file as `IPSW`:

    ../../venv/bin/python ./unixnu build userdata -D ../UniXNU-baldur --os macos-27.3-26C5035r --ipsw IPSW

This writes `out/baldur/macos-27.3-26C5035r/baldur_macos/userdata/userdata-root.img` (below `O=out/baldur/macos-27.3-26C5035r/baldur_macos`). The
program then prints a `fastboot flash userdata` command. **Do not run it: it would erase Android.** Our image goes into a file instead (step 9).

The image needs signatures from a key of your own, so it is made twice. Cut out the three system volumes:

    O=out/baldur/macos-27.3-26C5035r/baldur_macos
    mkdir -p ../../work/seed ../../work/policies
    dd if=$O/userdata/userdata-root.img of=../../work/seed/OS.img       bs=1048576 skip=1     count=13822
    dd if=$O/userdata/userdata-root.img of=../../work/seed/SystemOS.img bs=1048576 skip=13823 count=2782
    dd if=$O/userdata/userdata-root.img of=../../work/seed/App.img      bs=1048576 skip=16605 count=52
    shasum -a 256 ../../work/seed/OS.img ../../work/seed/SystemOS.img ../../work/seed/App.img

The three sums must be `os_image_sha256`, `systemos_image_sha256` and `app_image_sha256` in the `profile.toml` named above. If not, stop.

Sign them, then make the image again with the signatures:

    ../../venv/bin/python ./unixnu tree -D ../UniXNU-baldur --os macos-27.3-26C5035r
    ../../venv/bin/python scripts/make-root-policies.py --tree $O/tree --output ../../work/policies/macos-27.3-26C5035r \
        --window OS=../../work/seed/OS.img:84581E99-85BE-4957-AC53-2947E887B3E4 \
        --window SystemOS=../../work/seed/SystemOS.img:6678E466-2F88-4C56-9408-DC7361BAA0BA \
        --window App=../../work/seed/App.img:F2AEA010-C8EB-4AF8-92A9-4B90781CD668
    ../../venv/bin/python ./unixnu build userdata -D ../UniXNU-baldur --os macos-27.3-26C5035r --ipsw IPSW \
        --object OS.vroot=$O/tree/build/verified-root-OS/hashes.bin \
        --object SystemOS.vroot=$O/tree/build/verified-root-SystemOS/hashes.bin \
        --object App.vroot=$O/tree/build/verified-root-App/hashes.bin

The result has 17,603,493,888 bytes. Your key lies in `$O/tree/build/verified-root-host/keys`. Copy that folder to a safe, private place: `unixnu
clean` deletes it, and a kernel made with another key refuses this image.

If the kernel build in step 12 stops with "Root policy preflight failed", these signatures are missing.

## 7. The user's volume [lab]

macOS keeps settings, programs and your files on a second volume. A small seed of it travels in the start image. `sudo` is needed because the files
belong to macOS's own users:

    sudo ../../venv/bin/python scripts/make-macos-data-seed.py ../../work/seed/OS.img ../../work/seed/data-seed.img --gib 32 \
        --skip-setup --interactive-user --volume-uuid 79157BD4-6A8C-45D6-A0EB-11FEA89BDE46

It asks for the name and password of your macOS account. Keep the seed as long as you use this installation, and take 32: other sizes move the places
where the log scripts look.

Then, from the top folder:

    venv/bin/python tools/set-autologin.py

It asks for that password again, keeps it in `local/autologin.json`, and every image built from now on logs in by itself. Such an image holds the
password in a form that can be turned back. The lab has always used it. Without it there is no on-screen keyboard to type the password on, so you need
a USB keyboard on the connector at the short edge, and the script that prepares the desktop for this tablet (`package/BaldurDesktop/tune.sh`) does
nothing. **[not tried]**

## 8. The Metal plug-in [lab]

From the top folder:

    bash tools/build-nm-bundle.sh

It fetches NativeMetal and parts of Mesa at fixed versions and needs the network. Result: `work/nm/out/NMAdrenoMetal.bundle`. Without it there is no
graphics driver.

### Building the day116 plug-in

The default command above builds the original series. For the plug-in used by the day116 image, choose a separate build directory.
The build script replaces the sources and outputs in that directory. Run these commands from the top folder in the same shell as the image build.

    NM_WORK="$PWD/work/nmread" NM_PATCHES="$PWD/patches/nmread" \
        bash tools/build-nm-bundle.sh 9a11129dc5baef7d607f2d6d1e11ef2c34dcd530
    export BALDUR_NM_BUNDLE="$PWD/work/nmread/out/NMAdrenoMetal.bundle"

Use the complete `nmread` directory once. It includes the first fourteen `nmdayg` patches, the Mesa compiler option in
`mesa/0023`, the [surface readback change](readback.md) in 0015, and the [sample count fix](https://github.com/MiaM1ku/Y700-5th-Gen-macOS/pull/77)
for small linear textures in 0016. The matching NativeMetal base is `e6fc48081f8c`.
The expected shader cache tag is `c390c9c40f02` in `work/nmread/build-tag.txt`. The tag identifies the compiler inputs and
does not certify the whole plug-in. The day116 image also selects `nm-fbf-gmem=4` and `nm-read=1`.

For a repeat build with no network, set `NM_OFFLINE=1` and specify a disposable `NM_WORK` containing copies of
the existing `mesa/` and `ux/` checkouts. This also requires the pinned sources under `ref/`, including `ref/NativeMetal`,
and the previously installed host tools, Rust toolchain and crates. Never point `NM_WORK` at a source checkout.

## 9. A place for macOS inside Android [lab]

macOS lives in one large file whose blocks Android has promised never to move ("pinned"). Android does not see its content, because we write below the
encryption.

Build the small helper with Homebrew's clang (Apple's cannot make Linux programs) and send it over:

    $(brew --prefix llvm)/bin/clang --target=aarch64-linux-gnu -fuse-ld=lld -nostdlib -static -ffreestanding -fno-stack-protector -O2 tools/pinfile.c -o tools/pinfile
    adb push tools/pinfile /data/local/tmp/pinfile
    adb shell chmod 755 /data/local/tmp/pinfile

Make the file, 50 GiB, and write down where it lies:

    adb shell "su -c '/data/local/tmp/pinfile create /data/local/tmp/macos-root.img 53687091200'"
    adb shell "su -c '/data/local/tmp/pinfile extents /data/local/tmp/macos-root.img'" | tr -d '\r' > hwinfo/extents.txt
    python3 src/UniXNU-baldur/tools/pinned-extents-header.py hwinfo/extents.txt src/ShengUfs/PinnedExtentsTable.h

The last command must say `13107200 blocks`. Then write the image and read it back:

    IMG=src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos/userdata/userdata-root.img
    adb shell "su -c '/data/local/tmp/pinfile write /data/local/tmp/macos-root.img /dev/block/by-name/userdata'" < $IMG
    adb shell "su -c 'sync; echo 3 > /proc/sys/vm/drop_caches'"
    adb shell "su -c '/data/local/tmp/pinfile read /data/local/tmp/macos-root.img /dev/block/by-name/userdata 17603493888 | sha256sum'"
    shasum -a 256 $IMG

Both sums must be equal. In the lab the file was made smaller and enlarged later (`pinfile grow`); making it 50 GiB at once is the simpler way **[not
tried]**.

**Rules for this file.** Never delete, copy over or enlarge it without making the table and the kernel again. A factory reset of Android removes it:
an old macOS image must not be started after that, because it would write into places that now belong to other files. Another tablet's table does the
same damage from the first start on.

What lies where in the file: the system image at the start, the changes to your volume from byte 18,252,558,336, pictures and reports of automatic
tests at 53,385,101,312, the kernel's log at 53,653,536,768. `tools/pull-*.sh` and `tools/pull-lab.py` have these numbers built in; they hold only for
a file of 50 GiB and a volume of 32 GiB.

## 10. Before every build: the clock [lab]

    bash tools/pull-firmware.sh --only clock

This measures how far the tablet's clock chip is from the real time. The chip starts again at zero after every forced restart, and with an old value
macOS starts with a time that is too early.

## 11. Careful settings for the first start [not tried]

The line `baldur-boot-args` in `src/UniXNU-baldur/board.toml` switches the drivers. In the repository it stands the way the author uses the tablet.
Every driver has a level: 0 is off, 1 only looks at the hardware, 2 works. On a tablet nobody has tried, start with less:

    baldur-boot-args = "baldur-gpu=2 iceland-gpu-perf=14 iceland-gpu-dcvs-min=5 iceland-gpu-dcvs-max=18 baldur-clock=2 baldur-backlight=2 baldur-battery=1 baldur-buttons=2 baldur-poweroff=2 baldur-syscfg=2 baldur-thermal=2 baldur-usb=1 baldur-wifi=1 baldur-audio=1 baldur-drivers=8 baldur-drivers-gap=2 baldur-shots=0"

With this line there is no sound, no network and no rotation, and the desktop should still come up. Read the log (step 14), then raise one at a time.
The page of each driver in `docs/` lists its levels and what the log should say. What drives rails and amplifiers deserves most care: audio, USB,
camera.

**The 12 GB model [not tried].** One number is different: `owned_memory_size` in the section `[os_overrides."macos-27.3-26C5035r".payload.adt]`. The
memory macOS gets starts at 0x8c0000000 and ends 18 MB below the end of the memory. On the 16 GB model that is `"0x33ee00000"`; with 4 GB less it should be
`"0x23ee00000"`. UEFI finds the memory's real end by itself, but nothing checks this number for you: with the 16 GB value a 12 GB tablet hangs early.
MiaM1ku, whose port for the same tablet offers both, uses rounder numbers (12.75 and 8.75 GiB): if ours fails, try `"0x230000000"`.

For the very first start add `"data-reset=1",` to `kernel_args` in the section `[os_overrides."macos-27.3-26C5035r".payload]`. It makes the store for
your volume. **Take it out again afterwards** (step 13): with it, every start throws away what macOS has saved.

## 12. Build [lab]

    bash tools/build-m3-image.sh logs/build.log
    tail -3 logs/build.log

The first time takes long. Result: `src/UniXNU/out/baldur/macos-27.3-26C5035r/baldur_macos/boot/boot.img`. Copy it to a folder `images/`, which Git
ignores, under a name you recognise.

After a change of `board.toml` alone, `bash tools/build-m3-payload.sh logs/build.log` is enough and much quicker.

## 13. First start [lab]

    bash tools/boot-image.sh images/NAME.img

The script restarts the tablet into fastboot (`tools/to-fastboot.sh`) and sends the image; nothing is flashed. By hand: `adb reboot bootloader`, then
`fastboot boot images/NAME.img`. If `adb reboot bootloader` ends in Android again, that is a known fault of the ordinary restart (`docs/baldur-platform.md`);
the script goes round it. After Lenovo's logo comes UniXNU's menu for three seconds (the buttons do nothing there), then the kernel's text, then the desktop.
The first start of each app is slow, because its graphics programs are compiled then.

Start the image with `data-reset=1` once, restart from macOS's own window (hold the power key for a second and a quarter), take `data-reset=1` out,
run `tools/build-m3-payload.sh`, and use that image from now on.

Every start needs the Mac and `fastboot boot`. A normal restart brings Android.

After the first login: the time zone is set to Shanghai once; change it in System Settings and it stays. Signing in with an Apple Account works in
the lab.

## 14. Reading the log [lab]

macOS writes the kernel's log into the last 32 MiB of the file. Back in Android:

    mkdir -p logs
    bash tools/pull-log.sh 1          # logs/m3-log1/…/msgbuf.txt
    bash tools/summary.sh 1           # the lines that matter

Each driver starts its lines with `BALDUR` and its name. `docs/baldur-*.md` say what the lines mean. The log names Wi-Fi networks, programs and
perhaps files of yours: read it before you show it to anybody.

`tools/pull-data.sh` fetches the whole macOS volume, with your account in it. Keep that private and delete it after use.

## 15. When it hangs

1. Wait two minutes: the drivers limit how long they wait for hardware, and the reason then stands in the log.
2. Hold the power key until the tablet restarts. The next start is Android. What macOS had not written yet is lost.
3. Android stays on its boot screen: unplug a USB hub from the short edge, hold the power key once more. The log can be read before Android has finished
   starting, as soon as `adb shell su -c id` answers.
4. Read the log. The last `BALDUR` line usually names the driver.
5. Set that driver to 0 in `baldur-boot-args`, run `tools/build-m3-payload.sh`, try again.
6. The clock chip has started at zero again: step 10 before the next build.

| You see | Look at |
| --- | --- |
| fastboot refuses the image | `fastboot boot` is not supported (step 1), or the image is damaged |
| Lenovo's logo and nothing else | UEFI. Is `src/Mu-Silicium/Binaries/baldur` from the slot that runs? Is `hwinfo/vb_dtb_12.dtb` your tablet's tree? |
| UniXNU's menu, then nothing | <https://unixnu.com/reference/troubleshooting> |
| text, then "still waiting for root device" | the pinned file: table, checksum, step 9 |
| text about root policies | the image was made with another key: step 6 |
| the desktop never comes, the log speaks of WindowServer | the Metal plug-in or `gen80200_*`: steps 3 and 8 |
| settings are gone after each start | `data-reset=1` is still in the image, or it was never there once |
| the time is wrong | step 10 |

More: <https://unixnu.com/guide/debugging>.

## Back to a tablet without macOS

Delete `/data/local/tmp/macos-root.img` in Android (`adb shell su -c 'rm /data/local/tmp/macos-root.img'`), and throw away every image made with its
table. Two small files stay beside it, `pinfile` and `log.bin`. The steps from 2 on change nothing else on the tablet. Undoing the root:
[recovery.md](https://github.com/joonhoekim/tb323fu-linux/blob/main/docs/recovery.md#undoing-the-root).
