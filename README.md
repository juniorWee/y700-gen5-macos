# 联想拯救者 Y700 五代（TB323FU）运行 macOS 27.3

简体中文 | [English](README.en.md)

![平板上的 macOS 桌面，由 Adreno 840 绘制](docs/images/desktop.png)

*平板自己的画面，由显示驱动于 2026 年 12 月 24 日截取。账户名和序列号已涂掉。*

在联想拯救者 Y700 五代（TB323FU，代号 baldur，骁龙 SM8850P，16 GB）上直接运行 macOS 27.3（26C5035r），不是虚拟机。启动过程：UEFI（Mu-Silicium）→ [UniXNU](https://github.com/UniXNU/UniXNU) → DarwinBoot → XNU。安卓保留在平板上，macOS 从内存启动，**不刷写任何启动分区**。

这是业余爱好项目，仍在开发。请先看[风险和限制](#风险和限制)。

- 有同款平板：[从原厂系统到 macOS 桌面](docs/from-zero.md)（英文），逐步说明，并标明哪些步骤还没有验证过。
- 移植到别的设备：[单独使用某个驱动](docs/reuse.md)（英文），写明每个驱动控制什么硬件、需要改哪些地方。
- 想帮忙或反馈问题：[CONTRIBUTING.md](CONTRIBUTING.md)（英文），用中文提问也可以。
- 想知道现在在做什么、为什么：[性能计划](docs/plan-performance.md)、逐轮记录的[性能实测](docs/performance.md)、[社区同步](docs/community.md)（均为英文）。

## 进度

截至 2026 年 12 月 27 日：macOS 能启动、自动登录，以屏幕原生分辨率和 165 Hz 显示桌面，画面由显卡绘制。触摸、自己做的屏幕键盘（中文和英文）、Wi-Fi、蓝牙、隔空投送、扬声器、麦克风、摄像头、视频硬解、电源键和音量键、电池、时钟、亮度、自动旋转、外接 4K 显示器都可以用。

![文本窗口上的屏幕键盘](docs/images/keyboard.png)

*为这个移植专门做的屏幕键盘，另有拼音九宫格。*

<img src="docs/images/portrait.png" width="420" alt="竖屏桌面和键盘">

*竖着拿时，桌面会跟着转成竖屏。*

### 功能状态

“可用”表示在这台平板上跑通过；“部分可用”表示只有一部分跑通，见说明；“还没试过”表示代码在镜像里，还没有人用过。每个驱动都有一页说明（`docs/baldur-*.md`，英文）：启动参数、日志含义、验证到什么程度。

| 部分 | 状态 | 说明 |
| --- | --- | --- |
| UEFI、UniXNU、XNU | 可用 | Mu-Silicium 平台包 `baldurPkg` |
| 存储（UFS） | 可用 | macOS 镜像是安卓数据分区里一个位置固定的文件。单线程读 2.0 GB/s，四个同时读 4.5 GB/s，写 1.5 GB/s；写入后读回比对 962,432 块，没有错误。Data 卷 380 GiB，不重装、不动分区表（[docs/baldur-storage.md](docs/baldur-storage.md)） |
| 显示 | 可用 | 1904 x 3040 屏幕，由驱动转成横屏，像素一一对应，菜单栏是完整的一条。转图由显卡紧跟 WindowServer 完成（`baldur-gpu-turn=2`）：画面动起来时内核占的处理器从 37 % 降到 8 % |
| 颜色 | 可用 | 白点按平板里的出厂校准调到 D65，可在 Y700 菜单里关掉；菜单程序会安装按屏幕真实色域（接近 P3）生成的颜色档案 |
| 刷新率 | 可用 | 165 Hz，实测 166.9 Hz；三缓冲，不撕裂；画面静止时自动降低。窗口进入全屏时仍会掉帧（[docs/baldur-gpu-display.md](docs/baldur-gpu-display.md)） |
| 自动旋转 | 可用 | 反过来拿时画面带动画翻转，Y700 菜单里可以锁定；打开“允许竖屏”后四个方向都会转（自动测试通过，还没有人亲手用过） |
| Adreno 840 显卡（Metal） | 可用 | 最高 1200 MHz，发热时降低。卡死后自动重启显卡，桌面和应用都还在：日常镜像里 1.4 秒发现；新规则在显卡空闲时 0.5 秒发现、工作中最多等 30 秒（`baldur-gpuhang-long`），长的计算任务不再被误杀，已通过测试（第 112 轮），最后一轮过了就进日常镜像 |
| OpenGL | 部分可用 | macOS 自带的 OpenGL 4.1 通过 Metal 在 Adreno 上绘制，窗口也正常；自动测试 12 项对 11 项，深度值换算了两次，已改正，还没再试（[docs/baldur-opengl.md](docs/baldur-opengl.md)） |
| 触摸 | 可用 | 以原生十点触摸屏的形式提供给系统；“触控芯片有新数据时才去读”的改动还没上真机（[docs/baldur-touch.md](docs/baldur-touch.md)） |
| 屏幕键盘 | 可用 | 自己做的：26 键和 9 键，拼音带候选词，也支持英文；点输入框弹出，固定在底部，被挡住的窗口自动上移；可改高度、变成浮动小键盘、改大小；按键轻微震动；接了 USB 键盘就不弹。锁屏密码框只信 macOS 自己认得的键盘，所以锁屏时拉起 macOS 自带的辅助功能键盘，解锁后换回我们的（真机确认）。新做的“抬起画面”（键盘弹出时整幅画面上移，窗口不动）已编好，待测（[docs/baldur-keyboard.md](docs/baldur-keyboard.md)） |
| 扬声器 | 可用 | 左右两个功放都工作；为了安全，音量比安卓低 16 到 20 dB；编译时放入自己平板里的文件，就能用上厂家对喇叭的测量校正 |
| 音效 | 部分可用 | 自己写的，代替安卓上的杜比处理：虚拟低音、声场加宽、人声增强、三段压缩、限幅；Y700 菜单里选关闭、音乐或电影。还没有人评价过听感 |
| 电源键和音量键 | 可用 | 电源键开关屏幕，按住约 1.25 秒打开 macOS 的重启、关机窗口；音量键调音量 |
| 睡眠 | 部分可用 | 目前只是熄屏，闲置时也会熄屏。真正的睡眠（类似 Linux 的 s2idle）已写好（[docs/baldur-sleep.md](docs/baldur-sleep.md)），第一次测试时内核在睡下之前就停了，已改正，还没再试；默认关闭 |
| 电池 | 可用 | 电量、充电状态、电压、温度；Y700 菜单里可把充电限制到 80 %（还没观察过一次完整充电） |
| 日期和时间 | 可用 | 读取电源芯片的计数和安卓保存的偏移，不写入任何内容 |
| 亮度和环境光 | 可用 | macOS 自带的亮度调节，最高到屏幕的 600 尼特；环境光传感器被认成自带的光线传感器，可以自动调节 |
| 处理器频率和温度 | 可用 | 需要时满频运行，超过 93 °C 或电池变热时降低；频率随负载变化，自动测试里芯片平均约 50 °C |
| 内存频率 | 可用 | 按内存控制器的真实流量调频（内核 118 起）：流量计数器已验证可用（第 122 轮），随负载的模式多核读 64 到 65 GB/s，和固定在最高频率相同（不请求时 44 到 50，安卓 77）；日常镜像用 `baldur-mem=2`。系统缓存（LLCC）的两个档位待测（[docs/baldur-memory-clock.md](docs/baldur-memory-clock.md)） |
| 内存 | 可用 | 16 GB 中 macOS 可用 13 GB。另有 133 MiB 验证了可以安全使用（第 121 轮），还没交给 macOS |
| Wi-Fi（WCN7860） | 可用 | 在 macOS 自带菜单里连接，开机后自动重连；见过 573 Mbit/s 的连接速率；会公布功率上限的接入点也能正常使用 |
| 网络共享（SMB） | 还没试过 | macOS 自带的 SMB 客户端已放进内核集合 |
| USB 外设 | 部分可用 | 短边接口：能识别扩展坞、键盘和有线网卡，没有逐个试用 |
| 蓝牙（WCN7860） | 可用 | 使用系统自带的 bluetoothd，已用真实设备手动试过 |
| 隔空投送（AirDrop） | 可用 | 已用真实设备手动试过 |
| 重启回安卓 | 可用 | 会先写完文件系统；安卓启动的问题见下 |
| 外接显示器（USB-C DisplayPort） | 部分可用 | 长边接口。4K 显示器能以 3840 x 2160、60 Hz 显示完整桌面（手动试过）。还没解决：系统设置里不能选别的分辨率；接着显示器时，平板自己的屏幕角落偶尔有一小块闪烁（[docs/corner-block.md](docs/corner-block.md)）；去显示器的每张图要拷一次，不拷贝的直扫路径是下一步 |
| 外接显示器的声音 | 还没试过 | 系统里会多出一个以显示器命名的输出，48 kHz 立体声（[docs/baldur-dp-audio.md](docs/baldur-dp-audio.md)） |
| 处理器空闲省电 | 部分可用 | WFI 之下唯一的一档保持状态；运行稳定，省多少电还没测出来 |
| Apple 账户 | 可用 | 可以登录，密码和验证码都正常。前提是账户相关的程序看不到“虚拟机”标志（`vmm-hide`），并且序列号是这台平板自己的随机号码 |
| “仍要打开”未经苹果检查的应用 | 还没试过 | 目前不管输入什么密码都会失败。macOS 认可的密码核对方式已写好（[docs/baldur-securetoken.md](docs/baldur-securetoken.md)），默认关闭；打开之前请先看里面写的代价 |
| 震动 | 可用 | 两个 AW86937 马达；屏幕键盘在用，可在 Y700 菜单里关掉 |
| 手电筒 | 还没试过 | 后置摄像头旁的 LED，三档亮度，在 Y700 菜单里开关（[docs/baldur-torch.md](docs/baldur-torch.md)） |
| 视频硬解和硬编 | 可用 | 通过 VideoToolbox 解码 H.264、HEVC（8 位和 10 位，最高 4K）、VP9 和 AV1，六段测试视频和软件解码逐位相同，4K 每秒 296 帧。沙盒程序里也是硬解：Safari 播 56 秒 1,628 帧零丢帧，HDR 影片的 10 位格式正确（第 115 轮，下一版日常镜像启用）。硬件编码跑通：1080p 每秒 240 帧，默认关闭（`baldur-video-enc`）；4K 转 1080p 导出慢，缩放还是软件做的（[docs/baldur-video.md](docs/baldur-video.md)）。有版权保护的影片不能播放 |
| 麦克风 | 部分可用 | 两个麦克风都能录音；安静房间里的电平合理，还没有人听过录音效果 |
| 摄像头 | 部分可用 | 前置和后置各一个传感器，约每秒 30 帧，Photo Booth 能显示画面（手动试过）。颜色和曝光目前只做了简单处理 |
| microSD 卡 | 部分可用 | 驱动能运行，还没插过卡 |
| 不接电脑启动 | 还不行 | 每次启动都需要 `fastboot boot`。开机时在平板上选 macOS 或安卓的选单在做（[docs/boot-menu.md](docs/boot-menu.md)） |

### 已知问题

- 短边接口接着 USB 扩展坞时启动安卓，安卓可能卡在开机画面：管电池和 USB-C 的处理器只回应大约三秒就不再回应。**重启回安卓之前请先拔掉扩展坞。** 卡住时带 root 的 `adb` 通常已能用，`tools/to-fastboot.sh` 可以直接进入下一次 `fastboot boot`。
- `adb reboot bootloader` 经常进不了 fastboot：安卓重启前通知那个处理器“系统要关了”，电源芯片随后短暂断电，重启的目的就丢了。`tools/to-fastboot.sh` 不发这个通知，第一次就在 15 秒后进入了 fastboot。
- 登录后可能有几个应用自己打开。
- “系统设置 > 显示器”要一两秒才能打开：macOS 27 的默认壁纸是 HEVC 4:4:4，芯片的硬解不支持，缩略图由处理器解码。
- 应用第一次打开比较慢，因为这时要编译显卡着色器；之后用缓存，沙盒应用和系统设置的各个页面也能用上。每个着色器每个程序只编译一次（第 120 轮核实）。

### 接下来

1. 毛玻璃窗口的那个全屏 pass：已查明受内存带宽限制（第 116 到 119 轮）；只把大通道放进显卡分块内存的规则已编好，待测。
2. 外接显示器：不拷贝的直扫路径；可选分辨率。
3. 把 133 MiB 内存交给 macOS（三轮干净测试中的第一轮已过）；系统缓存的两个档位。
4. 画面之间让显卡核心断电：三次测试正常，长时间测试通过之前保持关闭。
5. 处理器空闲省电，然后是真正的睡眠；摄像头的颜色和曝光。
6. 不接电脑启动 macOS。

## 性能实测

在平板上测的，方法、全部数字和不足逐轮记在 [docs/performance.md](docs/performance.md)（英文），计划在 [docs/plan-performance.md](docs/plan-performance.md)。计数的是显示驱动真正收到并送上屏的每一张画面，不是估计。

- 小窗口（580 × 250 点）手指拖动：**每秒 164.9 张**，晚于 1/120 秒的只有 0.1 %；程序自己移动：159.3。文字跟手、窗口打开、通知收起：每秒 160 到 165 张。
- 不透明的 Safari 大小窗口（1400 × 900 点）手指拖动：满额 165 张/秒、零迟到。同样大小的毛玻璃窗口：132 到 134 张/秒，卡在显卡上，每张 7 ms。
- 毛玻璃一帧拆成 45 到 50 个 pass，一个全屏的 framebuffer-fetch pass 占 45 %。逐次绘制计时后（第 116 到 119 轮）查明它受内存带宽限制：每个大绘制都在总线速度上（0.1 ns/像素），绘制间的间隙和重叠模式都不是原因。放进显卡分块内存可把它从 2.97 砍到 1.34 ms，但小通道会变慢，所以下一步是只给大通道用。
- 做得不好的：全屏进出 80 到 96 张/秒，每次一个约 100 ms 的卡顿；调度中心 55 ms；通知弹出 85 ms。处理器和内存固定最高频率也一毫秒不变（第 67 到 72 轮）：是 WindowServer 合成那一帧本身的开销。
- 试过没用的：显存释放放独立线程、加大 WindowServer 纹理池、强制处理器升频、换 mzakamin-hub 的新版插件系列（第 83 到 98 轮）。比较的前提是平板凉着：连跑几轮电池到 41 °C 时显卡被压到 826 到 902 MHz，毛玻璃掉到 117 到 120 张/秒。
- 接 4K 显示器时小窗口手指拖从 165 掉到 139 张/秒；窗口放在显示器上按显示器的 60 Hz 走，偶尔丢一帧：一张 4K 图拷 3 到 5 ms，受内存带宽限制。
- 和 Gen 4 的 [miaoyu114514-coder/Y700-macOS](https://github.com/miaoyu114514-coder/Y700-macOS) 比：他们报告 120 Hz 下程序移窗 43 → 109 FPS（均值）。我们把屏幕切到 120 Hz 同样测（第 69 轮）：程序移窗 118.5 张/秒，手指拖动 120.0，没有一张晚于 1/60 秒；165 Hz 下 159 和 165。他们是全程均值，我们是显示驱动逐张计数，口径接近但不完全相同。

## 风险和限制

- 只适用于 **TB323FU**。其他型号请看[致谢](#致谢)里列出的项目。
- 需要能接受 `fastboot boot` 的 bootloader，以及安卓的 root 权限。会丢失数据，也可能变砖，后果自负。
- **千万不要**重新锁定 bootloader，也不要手动写入 `efisp`、`abl`、`xbl`。（这台平板常用的 root 方法会由 LTBox 工具写入 `efisp`，见 [docs/from-zero.md](docs/from-zero.md) 第 1 步。）
- `ShengUfs` 需要一张表（`PinnedExtentsTable.h`），写明 macOS 镜像在**你的**闪存里的位置。用别人平板的表会写坏其他数据，所以仓库里没有。请按 [docs/from-zero.md](docs/from-zero.md) 第 9 步自己生成。
- 带自动登录的镜像里，密码可以被还原，不要分享给别人。

## 仓库里没有什么

没有苹果的文件，没有联想或高通的固件，没有可启动的镜像，也没有密钥，以后也不会有。固件请从自己的平板提取，macOS 请从苹果获取，并自行确认苹果的许可协议和当地法律是否允许。

## 编译

完整步骤和全部命令见 [docs/from-zero.md](docs/from-zero.md)（英文）。需要一台装有 Xcode 的 Apple 芯片 Mac 和大约 100 GB 空间。目前没有一键安装，也还没有人在第二台平板上重复过。大致过程：

1. `bash tools/setup-sources.sh`：按固定版本下载全部源码，并打上我们的补丁。
2. `bash tools/pull-firmware.sh`：从你自己已 root 的平板复制固件和校准文件，只读取，不写入；加 `--dry-run` 可以先看清单。
3. 自己准备仓库里不能放的东西：从苹果的恢复文件取得 macOS 内核和系统镜像，建立带有你账户的数据卷，在平板上为它们留出位置，并生成记录这个位置的表。
4. `bash tools/build-nm-bundle.sh`：编译 Metal 插件。
5. `bash tools/build-m3-image.sh logs/build.log`，然后 `bash tools/boot-image.sh 镜像文件`。

每个驱动都有自己的启动参数，0 是关闭，1 是只读取硬件、不改动。新驱动请从 1 开始试。

## 目录

| 路径 | 内容 |
| --- | --- |
| `src/UniXNU-baldur/` | UniXNU 的板级仓库：配置、内核补丁、驱动 |
| `src/UniXNU-baldur/package/Baldur*`、`adreno840` | 驱动源码，各目录里的 `UPSTREAM` 写明来源和许可证 |
| `patches/` | 存储驱动的改动（`ShengUfs.patch`）和 Metal 插件的补丁系列：`nm` 在用的，`nmshader` 少编译着色器，`nmp3v` 逐次绘制剖析，`nmgmem` 分块内存只给大通道 |
| `tools/` | 下载源码、提取自己平板上的文件、编译、启动、取日志和检查镜像的脚本 |
| `docs/` | [from-zero.md](docs/from-zero.md) 是完整流程，[reuse.md](docs/reuse.md) 写给移植者，每个驱动一页；[performance.md](docs/performance.md) 逐轮记录测量，[community.md](docs/community.md) 记录从其他移植项目学来的东西 |
| `experiments/` | 没有放进任何镜像的内核补丁，以及可以在 Mac 上运行的测试 |

## 可能帮你省时间的经验

- arm64e 内核里的 C 代码要加 `-mkernel` 编译。不加的话，函数指针的签名方式不同，C++ 第一次调用它就会内核崩溃。`tools/check-pac.py` 能找出这样的目标文件。
- NativeMetal 插件的包旁边要有一个名为 `NativeAdrenoMetal.publish` 的文件，否则 Metal 拿不到显卡，WindowServer 会在 30 秒后退出，而且不说明原因。
- DSP 的路由（QRTR）发出十个包后就会停下，直到收到 RESUME_TX，其中要写**接收方**的端口，不是发送方的。好几个移植项目共用的那份路由代码写错了。
- ath12k 会把路由器公布的功率上限写给整个射频，之后 WCN7860 什么也收不到：能加入网络，但拿不到地址，然后以原因 4 断开。应当把上限只写给这条连接（`package/BaldurWifi/ath12k/0012`，由 linux-perpetua 项目发现）。
- 同一条显示通路上还有别的刷新没完成时，刚交给显示控制器的地址看起来像“没有生效”。不要只看一次就断定它不再响应。
- 比较两次启动要看启动 UUID，不要看时间：没有时钟驱动时，每次启动的起始时间都相同。
- 开发 Mac 的磁盘不分大小写：两个只有大小写不同的镜像名是同一个文件。

## 致谢

这个移植建立在许多人的工作之上，完整名单和许可证见 [THIRD_PARTY.md](THIRD_PARTY.md)。

UniXNU 和 UniXNU-sheng、K1ym/UniXNU-wuji、minghangfeng-maker/y700g5-macos（同款平板）、zhangxucheng018/UniXNU-iceland、mzakamin-hub/UniXNU-iceland 和 iceland-gpu-userland、Nothing1024/y700-gen3-macos、chenyuhao0628/legion-y700-gen4-macos、5aaee9/tb322fc-unixnu-macos、ixame/wuji、lenzhang/UniXNU-xiaomipad8pro、yzddmr6/onepluspad-2pro-macos、joonhoekim/tb323fu-linux、Project-Silicium/Mu-Silicium。

## 许可证

我们自己的代码使用 BSD-2-Clause-Patent，见 [LICENSE](LICENSE)。带有其他声明的文件保留各自的许可证，补丁跟随它所修改的项目。带 Wi-Fi 驱动（或视频解码器）编译出的内核，同时含有 GPL-2.0 代码和不能与它一起分发的部分：请只自己编译自己用，不要转发。

本项目与苹果、联想、高通无关。macOS 是苹果公司的商标。
