# Third-party work in this repository

Every driver folder under `src/UniXNU-baldur/package/` has an `UPSTREAM` file that says file by file what came from where and what was changed. If you are an author and something is missing or wrong here, please open an issue; it will be corrected or removed.

| Source | Used for | Licence of the files used |
| --- | --- | --- |
| [breezeczz/UniXNU-caihong](https://github.com/breezeczz/UniXNU-caihong), [UniXNU/QcaBluetooth](https://github.com/UniXNU/QcaBluetooth) | Bluetooth: answers to Apple's vendor commands, serial device | BSD-2-Clause-Patent |
| [K1ym/UniXNU-wuji](https://github.com/K1ym/UniXNU-wuji) (branch `ipados27`) | The board repository this one started from (Y700 TB324ZC): layout, SoC layer, kernel patches | SPDX tags in the source files: BSD-2-Clause-Patent |
| [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU), [UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng) | Framework; storage glue, boot log, Qualcomm helpers, audio, clock and backlight models | BSD-2-Clause-Patent |
| [UniXNU/ShengUfs](https://github.com/UniXNU/ShengUfs) | Storage driver (only our patch is here) | BSD-2-Clause |
| [minghangfeng-maker/y700g5-macos](https://github.com/minghangfeng-maker/y700g5-macos) | Display, software Metal and macOS services on the same tablet | BSD-2-Clause-Patent |
| [zhangxucheng018/UniXNU-iceland](https://github.com/zhangxucheng018/UniXNU-iceland) | Adreno 840, power, battery, buttons, Wi-Fi, USB and audio groundwork on the same SoC | BSD-2-Clause-Patent and MIT |
| [mzakamin-hub/UniXNU-iceland](https://github.com/mzakamin-hub/UniXNU-iceland), [iceland-gpu-userland](https://github.com/mzakamin-hub/iceland-gpu-userland) | USB host details; build of the Metal plug-in | BSD-2-Clause-Patent |
| [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM) | Plug-in entry of the software Metal renderer | BSD-2-Clause-Patent |
| [ixame/wuji](https://github.com/ixame/wuji) | Speaker path | BSD-2-Clause-Patent |
| [Nothing1024/y700-gen3-macos](https://github.com/Nothing1024/y700-gen3-macos) | Rotation helper and on-screen keyboard; how to show a window above the lock screen (e0b0047) | see `package/BaldurDesktop/LICENSE.y700-gen3-macos` |
| [5aaee9/tb322fc-unixnu-macos](https://github.com/5aaee9/tb322fc-unixnu-macos), [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos), [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) | USB, backlight, touch and Bluetooth parts | BSD-2-Clause-Patent; Apache-2.0 for the touch files that say so |
| [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos), [MiaM1ku/Y700-5th-Gen-macOS](https://github.com/MiaM1ku/Y700-5th-Gen-macOS), lenzhang/UniXNU-xiaomipad8pro | Video decoder (`package/BaldurVideo`) and several kernel patches | BSD-2-Clause-Patent; `VideoGeometry.h` and `VideoEncGeometry.h` say themselves what they are, the first is GPL-2.0-only (from Linux) |
| zhangxucheng018 and mzakamin-hub/UniXNU-iceland, yzddmr6 | Camera (`package/BaldurCamera`): order of the steps, the way into macOS. The sensors' register tables are not here; the build takes them from your copy of joonhoekim/tb323fu-linux (GPL-2.0) | BSD-2-Clause-Patent |
| [MiaM1ku/Y700-5th-Gen-macOS](https://github.com/MiaM1ku/Y700-5th-Gen-macOS), `KeyStoreStandIn.cpp` | SecureToken in software (`patches/unixnu/0004`): layout of the records, key derivation, message for AppleCredentialManager | BSD-2-Clause-Patent |
| [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | UEFI platform package and BootShim patch | BSD-2-Clause-Patent |
| [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) | The kernel patches quote a few lines of context around each change | APSL-2.0 |
| [UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) (Linux ath12k, mac80211) | Not here; fetched when building. The patches in `package/BaldurWifi/ath12k` apply to it | BSD-3-Clause-Clear and GPL-2.0 |
| [denialwm/linux-perpetua](https://github.com/denialwm/linux-perpetua) (Evgenii / smwbev and the maintainers), [yzddmr6/linux-sm8750-erhai](https://github.com/yzddmr6/linux-sm8750-erhai) | Two ath12k fixes for the WCN7860: `0012` (power limit per link) and `0013` (no asynchronous SBS) in `package/BaldurWifi/ath12k` | as ath12k: BSD-3-Clause-Clear |
| [MiaM1ku/Y700-5th-Gen-macOS](https://github.com/MiaM1ku/Y700-5th-Gen-macOS) (the same tablet), [UniXNU-Pagani-Drivers](https://github.com/UniXNU/UniXNU-Pagani-Drivers), UniXNU-piano | Sensors: the DSP's file service and sensor protocol; the idea of waking the GPU with a touch; register layout of the display processor's colour matrix | BSD-2-Clause |

Facts only, no code: [miaoyu114514-coder/Y700-macOS](https://github.com/miaoyu114514-coder/Y700-macOS) (display attributes for the panel's colours), [buhuisi/UniXNU-baldur](https://github.com/buhuisi/UniXNU-baldur) and minghangfeng-maker/y700g5-macos (how to tell macOS that the display has no notch), [joonhoekim/tb323fu-linux](https://github.com/joonhoekim/tb323fu-linux), [chenyuhao0628/legion-y700-gen4-macos](https://github.com/chenyuhao0628/legion-y700-gen4-macos), the Linux kernel (also for vibration, microSD and microphones).

## Optional Adreno 840 Metal experiment

[experiments/metal-a840](experiments/metal-a840/README.md) carries MIT patches
for the pinned NativeMetal and Iceland sources, and yzddmr6's MIT Mesa IR3 patch
from [TurnipMetal in onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos/commit/52275b231fe6321b0566c56cbfff55e5313ed143).
The patch retains its author, co-author and licence file. The experiment's
[licence](experiments/metal-a840/LICENSE) covers the patches. The probes are
local BSD-2-Clause-Patent code.
