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
| [Nothing1024/y700-gen3-macos](https://github.com/Nothing1024/y700-gen3-macos) | Rotation helper and on-screen keyboard | see `package/BaldurDesktop/LICENSE.y700-gen3-macos` |
| [5aaee9/tb322fc-unixnu-macos](https://github.com/5aaee9/tb322fc-unixnu-macos), [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos), [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro) | USB, backlight, touch and Bluetooth parts | BSD-2-Clause-Patent; Apache-2.0 for the touch files that say so |
| [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) | UEFI platform package and BootShim patch | BSD-2-Clause-Patent |
| [apple-oss-distributions/xnu](https://github.com/apple-oss-distributions/xnu) | The kernel patches quote a few lines of context around each change | APSL-2.0 |
| [UniXNU/Ath12kWifi](https://github.com/UniXNU/Ath12kWifi) (Linux ath12k, mac80211) | Not here; fetched when building. The patches in `package/BaldurWifi/ath12k` apply to it | BSD-3-Clause-Clear and GPL-2.0 |
| [MiaM1ku/Y700-5th-Gen-macOS](https://github.com/MiaM1ku/Y700-5th-Gen-macOS) (the same tablet), [UniXNU-Pagani-Drivers](https://github.com/UniXNU/UniXNU-Pagani-Drivers), UniXNU-piano | Sensors: the DSP's file service and sensor protocol; the idea of waking the GPU with a touch; register layout of the display processor's colour matrix | BSD-2-Clause |

Facts only, no code: [miaoyu114514-coder/Y700-macOS](https://github.com/miaoyu114514-coder/Y700-macOS) (display attributes for the panel's colours), [joonhoekim/tb323fu-linux](https://github.com/joonhoekim/tb323fu-linux), [chenyuhao0628/legion-y700-gen4-macos](https://github.com/chenyuhao0628/legion-y700-gen4-macos), the Linux kernel.
