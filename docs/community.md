# What the other ports did: a running list

Read on the dates given, from the public repositories only. "Here" means this port (Y700 Gen 5, TB323FU, SM8850). The judgement says whether it is worth
taking over, not that it was.

## 2026-12-24

| Repository | What is new | Here |
|---|---|---|
| MiaM1ku/Y700-5th-Gen-macOS v0.2.5 (same tablet) | USB-C DisplayPort unplug and replug recovery in the order of the stock `msm_drm.ko` (AHB software reset, RCG parked on TCXO before the clock gate, lane parking, DPCD 0x600 wake, TPS4 → TPS3 → TPS2 fallback, swap queue drained and the vertical blank restarted on reconnect); "Open Anyway" by setting the ACM credential's SUID to any; OpenGL 3D over Metal with a GL surface broker in the kernel | The replug order is worth comparing with `BaldurDp/UPSTREAM` (part of it is already in; the rest once the owner reports a replug that fails). The ACM fix is an alternative to `baldur-securetoken=1`, still to be tried. OpenGL: ours renders 2D already; 3D (`BaldurGlSurface`) later |
| mzakamin-hub iceland-gpu-userland `test/a840-driver3` | NativeMetal patches 0195 to 0212: long AIR names, sandboxed shader store, LRZ hazard rule, single-level compressed copy, **per-draw CPU reduction**, parallel shader compilation (`nm-par`, off by default), shader packs | The next batch to rebase `patches/nm212` on. The per-draw cost matters for the window drag (a Safari-sized window composes at 87 pictures a second here, see performance.md) |
| yzddmr6/onepluspad-2pro-macos v0.15.0 "TurnipMetal" (SM8750) | Metal on Mesa's Turnip and ir3 instead of NativeMetal's own layer: scrolling 84 → 115 fps, idle power 3.9 → 3.1 W, no WindowServer crash after login; slot A marked successful (no more "stops in fastboot every 7th boot"); touch firmware reload after screen-on 2.2 → 0.6 s; speakers follow rotation | The idle power figure is the one to beat here (5.9 W on round 70's idle desktop). A Turnip route for the A840 would need Mesa's a840 bits (mzakamin's `ci/mesa-a840`); not before the heat test says where the power goes |
| yzddmr6 PR 583 (open) | Lit-panel 144/120/90 Hz switching with the DSI double-buffered timing latch and `get_block(0x41)` so WindowServer keeps the mode after wake; 144 Hz costs +4.5 % on a static desktop | Our 60/120/165 switching works without it; the +4.5 % is a hint that 165 Hz at idle is a small part of our 5.9 W |
| yzddmr6 PR 533 (open) | A second DPU pipeline (CTL1, LM4, DMA0, INTF0) for an external display, processors copy the picture, A/B flip at the frame boundary | The same design as `BaldurDpDisplay.cpp`; nothing to take |
| yzddmr6 (power commits) | Fast-charge session follows the cell temperature, not the shell thermistor beside the PMIC | Pattern for `BaldurBattery.cpp` if fast charge ever flaps |
| chenyuhao0628/legion-y700-gen4-macos toolkit 1 and 2 (Gen 4) | Hardware cursor as one DMA4 pipe staged on both mixers of the pair ("fixes right-half underruns and post-rotation flicker"); WCD9395 dual microphones; FSA4480 DP orientation probe; both cameras; an on-device ESP updater with rollback | The cursor finding is the first lead for the flickering block in the panel's corner while a monitor is attached: a DMA pipe the monitor path takes may still be staged on the panel's mixers (to be checked with the real monitor's log). Dual microphones and FSA4480 later |
| Nothing1024/y700-gen3-macos | Lock-screen typing with an entitled, trust-cached IOHIDUserDevice keyboard; CGEvent modifier latch fix | Ours uses macOS's own Accessibility Keyboard instead (confirmed); nothing needed |
| minghangfeng-maker/y700g5-macos (same tablet) | Live kernel message buffer over USB CDC | Would give the storage start lines the ring buffer loses; later |
| UniXNU/UniXNU PR 427, 429 | Charge-limit bridge for macOS 27's own setting; local accounts seeded with SecureToken tags | 427 pairs with `debug.baldur_charge_limit`; 429 only if passwords cannot be changed |
| UniXNU/UniXNU-sheng PR 291, 294 | Drain MMIO readers before gating display clocks in standby; charge-thermal to charge-only before sleep | Both for the sleep work, not before |
| mzakamin-hub UniXNU-iceland (SM8850) | Kernel c6-721: DPU, CPU, ath12k, battery, USB and DP driver refreshes, `iceram_more=1` (+425 MiB usable), 17.85 s to a picture | Diff the driver deltas against ours when the heat and drag work is done |

Nothing new since the last look: UniXNU/ShengUfs, K1ym/UniXNU-wuji, lenzhang/UniXNU-xiaomipad8pro, zhangxucheng018/UniXNU-iceland, joonhoekim/tb323fu-linux, miaoyu114514-coder/Y700-macOS.
