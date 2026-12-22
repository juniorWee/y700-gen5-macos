# macOS 27.3 on the Lenovo Legion Y700 Gen 5 (TB323FU)

[中文](#中文) · [English](#english)

![macOS desktop on the tablet, drawn by the Adreno 840](docs/images/desktop.png)

*The tablet's own picture, taken by the display driver on 22 December 2026.*

## 中文

在联想拯救者 Y700 五代（TB323FU，代号 baldur，骁龙 SM8850P，16 GB）上直接运行 macOS 27.3（26C5035r），不是虚拟机。启动链：UEFI（Mu-Silicium）→ [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU。安卓保留在平板上，macOS 从内存启动，**不刷写任何启动分区**。

这是爱好者的实验项目，还在开发中，请看下面的风险说明。

### 进度

“已验证”表示在这台平板上实际跑过；“只检查过硬件”表示驱动只读取了硬件状态，还没有真正启用；“未测试”表示能编译，但没有在平板上运行过。

| 部分 | 状态 |
| --- | --- |
| 启动到桌面、横屏显示 | 已验证 |
| Adreno 840 图形加速（Metal） | 已验证，暂时限制在 902 MHz；显卡挂死后还不能自动恢复 |
| 触摸 | 已验证 |
| 电池电量与充电状态 | 已验证 |
| 日期时间、屏幕亮度 | 已验证 |
| 重启回安卓 | 已验证 |
| 电源键、音量键 | 驱动已启动，按键本身还没有逐个确认 |
| Wi-Fi（WCN7860） | 只检查过硬件 |
| USB 主机（键盘、鼠标、U 盘） | 只检查过硬件 |
| 扬声器 | 未测试 |
| 蓝牙 | 移植中，代码还没有放进来 |
| 摄像头、麦克风、传感器 | 没有开始 |
| 内存 | 目前交给 macOS 8 GB；更大的内存还没有试过 |
| 不接电脑启动 | 还不行，每次都要用 `fastboot boot` |

### 风险和限制

- 只适用于 **TB323FU**。其他型号（TB321FU、TB322FC、TB324ZC）请看下面“致谢”里的项目。
- 需要能执行 `fastboot boot` 的解锁状态，以及安卓 root。会清空数据，也可能变砖。风险自负。
- **不要**重新上锁引导程序，不要刷写 `efisp`、`abl`、`xbl`。
- `ShengUfs` 需要一张“磁盘位置表”（`PinnedExtentsTable.h`），说明 macOS 镜像文件在**你自己**闪存上的位置。用别人的表会写坏数据，所以仓库里没有它，必须用 `tools/pinfile.c` 和 `src/UniXNU-baldur/tools/pinned-extents-header.py` 自己生成。
- 开启自动登录的镜像里含有可还原的登录密码，不要分享这种镜像。

### 仓库里没有的东西

不提供、也不会提供：苹果的任何文件、联想和高通的固件、可直接启动的镜像、密钥。固件要从你自己的平板提取，macOS 要从苹果下载；请自行确认是否符合苹果的软件许可协议和当地法律。

### 目录

| 路径 | 内容 |
| --- | --- |
| `src/UniXNU-baldur/` | UniXNU 的设备仓库：板级配置、内核补丁、各个驱动 |
| `src/UniXNU-baldur/package/Baldur*`、`adreno840` | 驱动源码，每个目录的 `UPSTREAM` 写明来源和许可 |
| `patches/ShengUfs.patch` | 对存储驱动的修改 |
| `tools/` | 编译、启动、取日志、检查镜像的脚本 |
| `docs/` | 各驱动的说明、启动参数和日志含义 |

编译步骤见下面英文部分的 [Building](#building)。

## English

Bare-metal macOS 27.3 (26C5035r) on the Lenovo Legion Y700 Gen 5 (TB323FU, "baldur", Snapdragon SM8850P, 16 GB), without a virtual machine. Boot chain: UEFI (Mu-Silicium) → [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU. Android stays on the tablet; macOS starts from RAM and **no boot partition is flashed**.

A hobby experiment, still in development. Read the risks first.

### Status

"Verified" means it ran on this tablet. "Hardware looked at" means the driver has only read the hardware's state and was not switched on. "Untested" means it compiles and has never run on the tablet.

| Part | State |
| --- | --- |
| Boot to the desktop, landscape | Verified |
| Adreno 840 graphics (Metal) | Verified, capped at 902 MHz for now; no recovery yet when the GPU hangs |
| Touch | Verified |
| Battery level and charging state | Verified |
| Date and time, screen brightness | Verified |
| Restart into Android | Verified |
| Power and volume keys | Driver starts; the keys themselves are not confirmed one by one |
| Wi-Fi (WCN7860) | Hardware looked at |
| USB host (keyboard, mouse, storage) | Hardware looked at |
| Speakers | Untested |
| Bluetooth | Being ported, not in this repository yet |
| Cameras, microphones, sensors | Not started |
| Memory | macOS gets 8 GB; more has not been tried |
| Starting without a computer | Not yet: every start needs `fastboot boot` |

### Risks and limits

- For the **TB323FU** only. For other models see the projects under Credits.
- Needs a bootloader that accepts `fastboot boot`, and root in Android. You will lose data and may brick the tablet. At your own risk.
- **Never** relock the bootloader, and never flash `efisp`, `abl` or `xbl`.
- `ShengUfs` needs a table (`PinnedExtentsTable.h`) that says where the macOS image lies on **your** flash. Another tablet's table makes the driver write into foreign data, so it is not here. Make your own with `tools/pinfile.c` and `src/UniXNU-baldur/tools/pinned-extents-header.py`.
- An image with automatic login holds the password in reversible form. Never share one.

### What is not here

No Apple files, no Lenovo or Qualcomm firmware, no bootable images, no keys, now or later. Take the firmware from your own tablet and macOS from Apple, and check for yourself what Apple's licence and your local law allow.

### Building

This is a description of how the author builds, not a one-click recipe: several inputs have to be made by you, and nobody has repeated it on a second tablet yet. The scripts expect this repository at `~/Y700-macOS-lab` on an Apple silicon Mac with Xcode.

1. Check out next to the board repository:
   - `src/UniXNU`: [UniXNU](https://github.com/UniXNU/UniXNU) at `733ec93c`, with `src/UniXNU-baldur/patches/unixnu/` applied
   - `src/Mu-Silicium`: [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) at `08e225d`, with `src/UniXNU-baldur/firmware/mu-silicium/` copied in (`baldurPkg` to `Platforms/Lenovo/`, `baldur.toml` to `Resources/Configs/`, the BootShim patch applied)
   - `src/ShengUfs`: [ShengUfs](https://github.com/UniXNU/ShengUfs) at `31f953f`, with `patches/ShengUfs.patch` applied
   - `work/drivers/wifi/Ath12kWifi`: [Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) at `1846d2d`
2. Make `local/` (private, ignored by Git): `unique_chip_id`, `gpu-fw/` (`gen80200_*`), `touch-fw/`, `wifi-fw/` and `audio-fw/` from your tablet's vendor partitions. `docs/` says which files each driver takes.
3. Follow UniXNU's guide for the macOS kernelcache, the root image and the Data seed.
4. Build the Metal plug-in with `tools/build-nm-bundle.sh` (from [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) and [NativeMetal](https://github.com/UniXNU/NativeMetal)).
5. `bash tools/build-m3-image.sh logs/build.log`, then `bash tools/boot-image.sh IMAGE`.

Boot arguments of the drivers are in `docs/`. Every driver has a switch where 0 is off and 1 only looks at the hardware; start new ones at 1.

### Lessons that may save you time

- C code in an arm64e kernel needs `-mkernel`. Without it function pointers are signed differently and the first call from C++ panics. `tools/check-pac.py` finds such objects.
- The NativeMetal plug-in gives Metal no device unless a file named `NativeAdrenoMetal.publish` lies beside its bundle. WindowServer then aborts after 30 seconds without saying why.
- Compare boot UUIDs, not times: without a clock driver every boot starts at the same time.

## 致谢 · Credits

This port stands on other people's work. Full list with commits and licences: [THIRD_PARTY.md](THIRD_PARTY.md).

UniXNU and UniXNU-sheng, K1ym/UniXNU-wuji, minghangfeng-maker/y700g5-macos (the same tablet), zhangxucheng018/UniXNU-iceland, mzakamin-hub/UniXNU-iceland and iceland-gpu-userland, Nothing1024/y700-gen3-macos, chenyuhao0628/legion-y700-gen4-macos, 5aaee9/tb322fc-unixnu-macos, ixame/wuji, lenzhang/UniXNU-xiaomipad8pro, yzddmr6/onepluspad-2pro-macos, joonhoekim/tb323fu-linux, Project-Silicium/Mu-Silicium.

## License

Our own code is BSD-2-Clause-Patent, see [LICENSE](LICENSE). Files with another notice keep theirs, and patches follow the licence of the project they change. A kernel built with the Wi-Fi driver contains GPL-2.0 code together with parts that cannot be combined with it for distribution: build it for yourself, do not pass it on.

Not affiliated with Apple, Lenovo or Qualcomm. macOS is a trademark of Apple Inc.
