# Redmi K70 至尊版（Redmi K70 Ultra）· Android17-6.18 ACK 单内核移植

**`rothko` · 天玑 9300+（MT6989）· Linux 6.18.70 · Android 17 ACK · KMI 6**

本项目将 Redmi K70 至尊版从原厂 Linux 6.1 迁移到 [Android17-6.18 ACK](https://android.googlesource.com/kernel/common/+/refs/heads/android17-6.18-lts)。平台驱动编入内核，沿用原厂 ROM 与固件，无需另刷 `vendor_boot` 或 `vendor_dlkm`。

[下载预发布版](https://github.com/woaphone/android_kernel_xiaomi_rothko/releases) · [选择版本](#选择版本) · [功能与适配](#功能与适配) · [技术文档](#技术文档) · [构建方法](#构建方法) · [移植历程](#移植历程) · [实机记录](#实机记录) · [历代构建](#历代构建) · [使用说明](#使用说明)

[7.3 独立分支](https://github.com/woaphone/android_kernel_xiaomi_rothko/tree/android18-7.3-kg0) · [7.3 构建和更新](https://github.com/woaphone/android_kernel_xiaomi_rothko/actions/workflows/build-7.3.yml) 使用 Android 18 ACK（KMI 0），单独维护 7.3.6 v12 的 KernelSU 适配。下文介绍 6.18 系列。

| 项目 | 说明 |
|---|---|
| 设备 | Redmi K70 至尊版 / `rothko`，不适用于 K70、K70 Pro 或其他机型 |
| 上游 | `android17-6.18-lts` · Android17-6.18 ACK |
| 发布分支 | `android17-6.18-kg6` 提供 NoKSU 和 KernelSU，`android17-6.18-kg6-sukisu` 提供 SukiSU-Nova |
| 每日构建发布串 | `6.18.<补丁号>-<系统标识>-g<板级提交前12位>-rain.buyaowole-woaphone-4k` |
| 交付方式 | 单个 AnyKernel3（AK3）刷机包，更新 `boot` 中的内核 |

> **刷机前请备份**：保留与当前系统版本匹配的原厂 `boot` 镜像，并确认可以恢复。下方的构建命令只生成内核产物，不会生成刷机包或写入手机。

## 选择版本

先按 ROM 选择系统标识，再选择一种 Root 方案。两个系列都基于 Android 17 的 6.18 ACK，系统标识用于适配 ROM。最低 API 只用于安装检查，各 ROM 仍需实机验证。

| 手机系统 | 系统标识 | 最低 API | 可选方案 |
|---|---|---|---|
| Android 14、15、16 | `android14-11` | 34 | NoKSU、KernelSU、SukiSU-Nova |
| Android 17（含 HyperOS 4.0） | `android17-6` | 37 | NoKSU、KernelSU、SukiSU-Nova |

无需内置 Root 时选 `noksu`，使用原版 KernelSU 选 `ksu`，使用 SukiSU-Nova 选 `sukisu`。从同一条预发布记录下载一个 AK3 ZIP 和 `SHA256SUMS.txt`，在下载目录执行 `sha256sum --check --ignore-missing SHA256SUMS.txt`，确认目标文件显示 OK。

### 自动构建和更新

- [每日构建](https://github.com/woaphone/android_kernel_xiaomi_rothko/actions/workflows/build-kg6.yml) 按北京时间 04:00 排程。手动运行时在默认分支选择 `all` 或单个目标。单项任务上限 345 分钟，其中编译步骤上限 270 分钟。GitHub 可能延迟调度。
- 6.18 与 7.3 共用 Kleaf 编译和 AK3 打包流程。按选择的目标锁定板级源码、ACK 和所需的 Root 提交，按提交号直接下载。校验通过的包进入同一条中文预发布记录，列出构建时间、ACK、Root 版本和 Build ID。缺包项可在构建记录里查看原因。构建标签用于固定源码，是否有可下载的包以 Releases 为准。
- [6.18 上游更新](https://github.com/woaphone/android_kernel_xiaomi_rothko/actions/workflows/rolling-kg6.yml) 每小时第 17 分钟检查 `android17-6.18-lts`。候选提交先推到 `rolling`，再用 Android 17 NoKSU 编译和打包。SukiSU 分支在每日构建时应用上游差异。
- [7.3 构建与上游更新](https://github.com/woaphone/android_kernel_xiaomi_rothko/actions/workflows/build-7.3.yml) 每小时第 37 分钟检查 `android18-7.3-lts`。候选提交先推到 `rolling-7.3`，再用板载 KernelSU 的 `android14-0` 配置编译和打包。手动运行且没有新 ACK 时，照常构建 7.3 基线并发布预发行版。
- 两个系列都只为当前分支上通过构建的候选提交开 PR，目标分别是 `android17-6.18-kg6` 和 `android18-7.3-kg0`，合并由人工审核。构建失败会保留候选和 Actions 日志，等待新 ACK 或手动重试。待审核期间保持 PR 对应提交不变。分支历史分叉时暂停同步，保留原提交供人工处理。
- 两个系列的 AK3 都使用固定版本的 ARM64 工具，包含 BusyBox 和 magiskboot。旧 ZIP 需要用新构建的包替换。

### 本轮设备修复

从 7.3.6 v9–v12 移植到 6.18.70，保留 6.18 的同步 remoteproc 挂接流程。以下改动仍需在 6.18 实机复验。

| 部件 | 改动与复验重点 |
|---|---|
| APU 与 ADSP | 保留预加载 APU 的真实挂接状态，启动超时返回错误。修正工作队列标志，ADSP 仅在消息尚未发送且邮箱忙时重试。检查开机和唤醒后的音频。 |
| MM-SMMU | 补齐 v69 的组合中断和限流恢复。根据 MMINFRA 状态限时等待，固件确认供电后才访问寄存器，空中断补处理不计入风暴。仍可能出现取电失败。 |
| NTC6 与工作队列 | 仅跳过未被温区引用且 ADC 选择器不匹配的指定节点。明确 GPU 复位、显示心跳、传感器和稳压器中断队列的 CPU 归属。 |
| Gamma | 按锁内 LUT 状态选择下一组 SRAM，避免上一帧尚未切换时误拒绝更新。重点检查亮灭屏、指纹和高刷切换。 |

## 功能与适配

| 子系统 | 移植内容 |
|---|---|
| 启动与系统 | MT6989 时钟、电源域、SMMU、UFS、协处理器通信；适配 Android 17 与原厂 vendor，保留 SELinux Enforcing |
| 显示与触控 | N12 面板、VIS、DRM、CMDQ、MML、Goodix 触控、屏下指纹和 AOD；内置 165 Hz 模式，185 Hz 为实验模式 |
| 图形与调度 | Mali R44P1、SLC、GPU 调频、FPSGO、[sugov_ext](kernel/sched/cpufreq_schedutil.c) 与 Scene 限频接口 |
| 充电与休眠 | [SC858x 双电荷泵](drivers/power/supply/sc858x_charger.c)、[4:1 PPS 充电控制](drivers/power/supply/rothko_pd_cp.c)、120 W 快充协议、OTG 互斥、s2idle 和 PCIe 唤醒 |
| 连接与多媒体 | MT6639 Wi-Fi、蓝牙、CCCI 蜂窝通信、USB、MT6681 音频、相机供电与视频编解码 |
| 内核工具 | 可选 Root 方案，保留 pstore / ramoops 和 pmsg，便于重启后查看上一次启动的记录 |

120 W 指协议标称功率，实际功率取决于充电器、线材、电量和温度。高刷新率模式也受面板和系统策略限制，不等同于应用的渲染帧率。

## 技术文档

- [MTK 平台跨版本内核移植教程](历史文档/MTK内核从零开始高版本移植超级完整通用教程.md)：从启动取证到平台驱动适配。
- [v49 移植总结](最终收官文档-rothko-6.18.66-v49.md)：早期架构取舍、构建流程和验收记录。
- [v45–v49 功耗与调度报告](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)：调频、空闲态和线程采样数据。
- [历史文档索引](历史文档/README.md)：按主题查阅历次移植、排障和测试文档。
- [ACK 补丁规范](README-ACK.md) · [Linux 内核许可说明](COPYING)

## 构建方法

### 1. 准备工作区

本仓库对应 Android ACK / Kleaf 工作区中的 `common/`，不能单独在此目录运行下方命令。工作区还需提供 `build/kernel`、`external`、`prebuilts` 和 `tools/bazel`。公开版使用 Android Clang 22.0.2（`r596125`）。板级配置见 [rothko_gki.fragment](arch/arm64/configs/rothko_gki.fragment)，构建目标见 [BUILD.bazel](BUILD.bazel)。

### 2. 核对固件

`CONFIG_EXTRA_FIRMWARE` 从 [common/firmware/rothko/](firmware/rothko/) 读取文件。默认 KG6 分支已包含全部 11 项。SukiSU 构建会按所选配置从锁定的 KG6 提交补齐缺少的固件。另有 `wifi.cfg`、`txpowerctrl.cfg`、`lib3a.ccu_dummy` 和 `remoteproc_scp`。

| 用途 | 文件名 |
|---|---|
| Mali GPU | `mali_csffw.bin` |
| MT6639 Wi-Fi | `WIFI_MT6639_PATCH_MCU_dx3_1_hdr.bin`、`WIFI_RAM_CODE_MT6639_dx3_1.bin` |
| MT6639 蓝牙 | `BT_RAM_CODE_MT6639_dx3_1_hdr.bin` |
| AW882xx 功放 | `aw882xx_acf.bin` |
| 线性马达 | `aw8697_haptic.bin`、`aw8697_rtp_1.bin` |

### 3. 编译并核对产物

以下以默认 KG6 分支的 KernelSU 兼容版为例，在**工作区根目录**执行。`rothko_pmsg_ksu_v33_defconfigs` 是配置组合名，其中的 `v33` 不代表要编译的版本。

```bash
tools/bazel run --config=fast --jobs=16 --lto=none \
  --defconfig_fragment=//common:rothko_pmsg_ksu_v33_defconfigs \
  //common:rothko_dist -- --destdir="$PWD/out/rothko-dist"
```

输出目录包含 `Image`、`Image.lz4`、`vmlinux`、`.config`、`System.map` 和 `Module.symvers`。用以下命令查看 ELF Build ID，并比较内嵌配置与输出配置：

```bash
readelf -n out/rothko-dist/vmlinux
common/scripts/extract-ikconfig out/rothko-dist/Image | cmp - out/rothko-dist/.config
```

`cmp` 无输出且退出码为 0 表示两份配置相同。不同构建可能使用同一个内核发布串，确认具体产物时请以 Build ID 为准。

## 移植历程

实测原厂 Linux 6.1.162 的 `vendor_boot` 和 `vendor_dlkm` 包含约 530 个内核模块。升级到 6.18 后，旧模块不能直接替代新内核中的平台驱动。移植工作从启动日志和设备树入手，逐步核对原厂驱动的寄存器操作、固件调用和电源时序。

| 时间（2026 年） | 阶段 | 主要进展 |
|---|---|---|
| 11 月 22–25 日 | 从黑屏到桌面 | 第一版没有串口输出。从 33,784 行 `expdb` 字符串中定位 TF-A 异常，修正 GenieZone 交接、时钟、PMIC 和 UFS，恢复 `ramoops`（`0x48090000`），首次取得 6.18.33 启动日志。随后接通 N12、Mali、MiTEE、CCCI 和 WLAN。 |
| 11 月 26 日–12 月 3 日 | 外设与快充 | 调通 SC858x 双泵、屏下指纹、AOD 和 165 Hz。完成 NoGZ EL2 VHE 启动，并试验将 253 个平台驱动拆分成模块。当前分支采用单内核方案。 |
| 12 月 4–13 日 | 迁移到 6.18.66 | 切换到 Android 17 ACK，适配原厂 vendor 策略与模块加载、双模式 GPU SMMU、MT6681 听筒、s2idle 和 PCIe 唤醒，形成 v32 基线。 |
| 12 月 15–21 日 | 功耗与调度 | 补齐 Mali SLC、SWPM 和 FPSGO；根据 pstore 记录修正空闲态选择条件，处理后台线程继承启动加速参数的问题。截至 v49，项目在 30 天内累计产出 278 个构建交付目录、150 个 AK3 实机包。 |
| 12 月 24–27 日 | 显示与启动 | 修正触控边角、亮息屏和 MML1 共享时钟，移除全局 `clk_ignore_unused`；随后改进 CPU7 迁移、音频初始化、硬件随机源和透明图层合成。 |

## 实机记录

### v45–v49 · 休眠与 CPU 调频

v45 首次启动时黑屏。`console-ramoops-0` 记录了 CPU0 硬锁死。对照原厂 `lpm-gov-MHSP` 的 `gov_select()`，发现移植时把 `std <= 500 || avg > 6 * std` 中的逻辑或写成了逻辑与。v46 修正条件后恢复启动，`mcusysoff` 与 `system-vcore` 深层休眠状态开始生效。

v47–v48 调整了 `sugov_ext` 的降频条件，减少低负载时的频率来回切换。同期的 8 分钟对照记录中，DRM、VCP 和 MMDVFS 等路径减少了 5,700 多行重复日志和 577 次不必要的 VCP 硬件测频。

启动加速结束后，一些后台子线程仍保留着从父线程继承的 `uclamp.min = 614`。v49 修改了 [`uclamp_fork()`](kernel/sched/core.c)：采用普通调度策略的子线程不再继承用户设置的、超过 256 的最低利用率要求。合成器原有的较低下限和运行时主动设置的加速不受影响。

下表在开机约两分钟后采样，频率和忙碌时间的统计窗口为 5 秒。短时驻留比例不能直接换算为续航提升。

| 指标 | v48 | v49 |
|---|---:|---:|
| 残留 `uclamp.min > 256` 的线程 | 250 | 0 |
| P4 最低频点（550 MHz）驻留 | 85% | 99.0% |
| P4 在 2200 MHz 的驻留 | 14.5% | 0.2% |
| P4 每秒切频次数 | 191 | 31 |
| P7 最低频点（600 MHz）驻留 | 59% | 98.2% |
| P7 每秒切频次数 | 311 | 25 |
| P7 在 2100 MHz 的驻留 | 32% | 0% |
| CPU7 忙碌时间占比（`/proc/stat`） | 37.78% | 21.04% |

### v65 · 移除全局时钟保留后恢复显示

v58、v59 和 v64 都在显示驱动归还启动引用约 103 ms 后触发 VCP 看门狗。对照原厂驱动、固件记录和设备树，发现 MDPSYS1 的 2 号与 47 号时钟控制同一个物理门（`CG0 bit 2`）。独立清理 47 号时钟可能关掉 VCP 仍在使用的时钟。

[v65 的时钟驱动](drivers/clk/mediatek/clk-mt6989-mdpsys.c)在匹配的 HWV 设备树上保留 47 号的名字和编号，以 1:1 子时钟复用 2 号的控制路径。实机仍执行了 267 次闲置时钟清理，系统进入桌面，SurfaceFlinger 报告 1220 × 2712、120 Hz。

| 实机指标 | v64 · 第二屏花屏 | v65 · 恢复显示 |
|---|---:|---:|
| VCP 固件断言 / 看门狗 | 1 / 1 | **0 / 0** |
| VCP 就绪超时 | 11 | **0** |
| 时钟重复关闭 / 重复取消准备 | 390 / 390 | **0 / 0** |
| DSI0 欠载 / DRM 上电失败 | 1 / 1 | **0 / 0** |
| CMDQ 超时 / Mali 栅栏超时 | 21 / 2 | **0 / 0** |
| SurfaceFlinger 状态查询 | 5 秒超时 | **正常响应** |

两份内核日志分别覆盖启动后 6.55–69.47 秒和 0–226.32 秒。v65 在 102.81–290.92 秒之间，DSI0 中断从 10,424 增至 29,068，主 CMDQ 中断从 8,478 增至 25,040。

### v68 · 悬浮窗合成与开机时间

**悬浮窗合成**： 在横屏应用中调出 Scene 半透明悬浮窗，原来的闪烁不再出现。[MT6989 MML 的 `tp_query_mode()`](drivers/gpu/drm/mediatek/mt6989/mml/mtk-mml-tp-mt6989.c) 在自动选路时将带 Alpha 的图层交回硬件合成器（HWC）选择路径，不改变非透明图层或显式指定的模式。对 v67、v68 的 ARM64 `Image` 做了 5,184 组模拟对照，相关 AFBC 透明图层的返回值由 `3` 变为 `-1`。系统仍启用硬件叠加。

**启动时间**： 同一台手机、同一版 ROM，每个内核各取一次记录。时间点从内核启动算起，耗时只统计对应阶段。动画结束取 BOOTPROF 的 `wm_boot_animation_done`，不含按下电源键到内核启动的时间。

| 指标 | 原厂 6.1 | v67 | v68 |
|---|---:|---:|---:|
| 内核随机数生成器就绪（时间点） | 未采到 | 4.327 s | **0.460 s** |
| `/metadata` 文件系统检查（耗时） | 未采到 | 1,816 ms | **35 ms** |
| KernelSU `post-fs-data` 同步等待（耗时） | 28 ms | 5,620 ms | **536 ms** |
| Zygote 启动（时间点） | 6.306 s | 15.004 s | **8.079 s** |
| 开机动画结束（时间点） | 14.319 s | 25.013 s | **17.990 s** |

v68 的动画结束时间比 v67 提前 **7.02 秒（约 28.1%）**，比原厂 6.1 晚约 3.67 秒。两项变化同时发生，不能把全部差值归给内核：

- [MT6989 固件硬件随机源](drivers/char/hw_random/mt6989-sec-rng.c)在实机上成功绑定，随机数生成器在检查 `/metadata` 前就已就绪。文件系统检查仍然执行，这次耗时缩短了 1.78 秒。
- 面板驱动已内置，不出现在 `/proc/modules`。停用仍在轮询该列表的旧高刷模块后，`post-fs-data` 同步等待缩短了 5.08 秒。内置高刷仍然可用。

v68 开机后约 273 秒的日志中未见内核 panic、Oops 或 VCP 看门狗触发。CPU7 完成 31 次暂停和恢复，MT6681 耳机接口注册成功。设备报告的 Build ID 和内嵌配置均与 v68 构建产物一致。v67 与 v68 的 `Module.symvers`（22,246 项）逐字节一致，内置模块清单只新增了 `mt6989-sec-rng`。

## 历代构建

按时间顺序收录 2026 年 11 月 22 日以来的关键构建。阶段表中的 Build ID 是内核 ELF 标识的前缀，与 Git 提交号不同。最早两组沿用当时的镜像记录。点击各阶段可展开查看。

<details>
<summary>阶段零 · 6.18.33 首次启动与显示（11 月 22–25 日）</summary>

| 日期 | 里程碑 | Build ID / 记录 | 主要变化 |
|---|---|---|---|
| 11/22 | 首次启动与 GenieZone 交接 | `第六轮 dist`（`Image.lz4` 21,567,557 B） | 从 `expdb` 定位 TF-A Type 9 异常，首次获得 `Linux 6.18.33-android17-6` 内核日志 |
| 11/22 | SMMU、GPUFREQ 和 VCP-AO | 早期 `boot.img` 序列 | 修正 SMMU 生命周期、背光柔性数组和 VCP-AO 启动依赖 |
| 11/23 | USB 与 N12-VIS | `035b8a1c` / `26bb0043` / `28dc178f` | 打通 USB/ADB 通信、动态 4 MiB 日志、VIS 探测与 DRM-PQ 初始化 |
| 11/23 | MiTEE、Mali 与 HWC | `5dbd759f` / `feb59752` / `886242cd` / `801b41d2` / `79b3acb5` / `9f823735` | 打通 FF-A/MiTEE RPC、KeyMint 会话与 Mali GPU L2 硬件握手 |
| 11/23 | 第二屏、CCCI 与 Trusty | `a03b9edb` / `fce01b6c` / `07a03ba3` / `7472fa15` / `30bfc977` / `4d99cab5` / `07cc9213` | 恢复 MML 拓扑与第二屏显示，修正 Trusty 和 CCCI 柔性数组 |
| 11/24 | 协处理器与多媒体 | `7ca09ab6` / `150e2d2c` / `292c03b6` / `71895747` / `43cb5d6d` / `24e50fb2` / `3875c210` | 200 MiB pstore 取证、SCP/CHRE 传感器通信、VENC/VIS/音频/相机与 MML 联调 |
| 11/24 | 面板、充电与 WLAN | `d7c3cebd` / `58bce442` / `10d43ab0` / `b0957fbe` / `adea8f2a` / `18ce5bca` / `d4ed6f7d` | Goodix 坐标读回、N12 复亮、Codec2-MDP、小米 USB 充电上报与 MT6639 校准 |
| 11/25 | KernelSU 与 CPU 低功耗 | `146f5b11` / `12f219de` / `121442d8` / `aab8aed9` / `02aa933a` / `9e79c0d7` / `827545cd` / `7b378bd0` | 首次内置 KernelSU、打通 CPU 三簇全频点、快切、蓝牙/Doze 与运行态深态初始化 |

</details>

<details>
<summary>阶段一 · 屏下指纹、快充与首次发布（11 月 26–28 日）</summary>

| 日期 | 里程碑 | Build ID / 记录 | 主要变化 |
|---|---|---|---|
| 11/26 | DDR、手电筒与首次发布 | `e36d91b6` / `543bfb70` / `680c3390` / `56826508` / `69742cc9` | DDR 升档监控、WLAN 息屏恢复、手电筒真实电池预算、发布 `ack-6.18.33-69742cc9` |
| 11/26 | 屏下指纹、NoGZ 与高刷 | `4e06dfcd` / `f94c6e77` / `3a8c629f` / `e08fd58e` / `252c886d` / `09b97865` | 实现 NoGZ EL2 VHE 启动，调整 MiTEE 初始化顺序，测试屏下指纹与 N12 高刷 |
| 11/27 | 亮息屏指纹与 AOD | `e28d17be` / `05c98adb` / `1d3df46a` / `af5f9f8a` / `287b8bd5` / `eb669372` / `1307336b` | 支持亮屏及息屏指纹、AOD，修复 Recovery DVFSRC，发布 `fb56a9de` |
| 11/27–11/28 | SC858x 双电荷泵 | `00d24c9f` → `803e061e` → `e8fe304d` → `4dc488a9` → `c5431e34` → `bd3b8e1c` → `18e3ca6b` → `260aefbc` → `f5e80dbf` → `e2d6ae6f` → `9b485e15` | 依次调通 4:1 模式、温度检测、稳压、启泵和带载反馈，发布 `ack-6.18.33-9b485e15` |
| 11/28 | 平台驱动模块化实验 | `ece4470e5` / `b21fedf2` / `80ccd1f8` | 试验 GKI 与 253 个 MT6989 驱动分离构建、四分区部署和自定义 AVB 签名 |

</details>

<details>
<summary>阶段二 · 高刷与系统兼容（11 月 29 日–12 月 3 日）</summary>

| 日期 | 里程碑 | Build ID / 记录 | 主要变化 |
|---|---|---|---|
| 11/29–11/30 | 165 Hz、ReKernel-X 与 PPS | `e5875592` / `48dcc71d` / `bce1e990` / `79e797ce` / `8102a76c` / `6ed072a0` / `066c1b65` / `1d0ff187` / `87a79983` | 接入 165 Hz 与 ReKernel-X，优化 PPS 恒压收尾，同步快充、KernelSU 和 MTP |
| 12/01–12/02 | SELinux、触控与 VIS | `961da5a8` / `91d075f5` / `870f7333` / `c2a5f4b6` / `bb6a5cff` / `19b96a0e` | 实现 SELinux Enforcing、修复 GKI 结构体偏移、相机对焦、SIH6887 原厂震动与 VIS |
| 12/02–12/03 | 6.18.33 阶段基线 | `42920a6f` / `57151326` / `bf212aa0` / `325e3ea4` / `3756fd24` / `241582d6` / `f09204d9` / `ab2902c5` | 修正 144 Hz、双击唤醒、充电、OTG、USB 耳机和绿帧问题 |

</details>

<details>
<summary>阶段三 · 迁移到 ACK 6.18.66（12 月 4–9 日）</summary>

| 日期 | 里程碑 | Build ID / 记录 | 主要变化 |
|---|---|---|---|
| 12/04–12/05 | 升级 ACK 6.18.66 | `007b3119` / `e4342704` / `2be535c4` / `25059458` / `c486d033`（另有 LKM 实验 `f051e97f`） | 正式迁移至 ACK `android17-6.18-lts` 6.18.66，补齐 USB 角色与前置 OV20B 供电 |
| 12/06 | 双模式 SMMU、休眠与听筒 | `6b144eb1` / `9922a44b` / `3d7750f5` / `c1a7d970` / `51b14a4a` / `de095921` / `2bfb6b66` / `a2f26cea` / `793f4709` / `c38c075a` / `e88bf0aa` | 适配 NoGZ / GZ 双模式 SMMU、PCIe MSI 和 UARTHUB 唤醒，修复 USB 断连与听筒出声 |
| 12/07 | Android 17 单内核启动 | `2b47b6bd` / `7355fc86` | 6.1 模块 `-EEXIST` 兼容、SELinux 策略桥接、标准 Android 17 GKI 发布串 |
| 12/08 | 调频、BPF 与相机 | `2b55cb1a` / `7120755b` / `d5d50280` | `sugov_ext` 低负载降频、`MiuiMmPerf` BPF 兼容、相机 Watchdog 永久等待修复 |
| 12/09 | 185 Hz、APUSYS 与唤醒 | `dd818be9` / `7e9d1ba3` / `e5255639` / `7080ecbf` / `219eeab0` / `0ef027b5` / `bcf9d299` / `92f05897` / `c1e3eb5f` / `a253f96f` | 185 Hz 实验、APUSYS 移植、s2idle 唤醒 SError/MMINFRA 与 WLAN 控制权崩溃修复 |

</details>

<details>
<summary>阶段四 · v3–v32，系统适配与稳定性（12 月 10–13 日）</summary>

| 版本 | Build ID 前缀 | 主要变化 |
|---|---|---|
| v3–v10 | `768b20ee` / `429b6731` / `a2865a2e` / `0c49d457` / `91b728aa` / `66f97e02` / `e77fe235` / `c73a3102` | WLAN 挂起同步、PCIe 低功耗域、视频解码/OTG、分档调频、开机亮度交接 |
| v11–v15 | `296606b0` / `904dd19a` / `0356520f` / `c2ae3787` / `1da2274e` | 全量缺陷审计、v12 掉帧对照回退、Scene 限频、夜间断网无线修复 |
| v16–v19 | `0d38afe8` / `5baacc6c` / `2b25d660` / `5c62ee29` | 供电稳定性、0b 屏指纹、VOW AFE 热重启、ZRAM 与通话 |
| v20–v25 | `8cb2d03a` / `19e182fc` / `da0b4feb` / `feb01a44` / `423c8f00` / `b5190c8e` | Wi-Fi、显示色彩、OTG 与相机电源时序 |
| v26–v29 | `82caaf51` / `44f59e0e` / `9aa126c2` / `ffecdaef` | 恢复 v26 显示基线，改进 120 W 双泵充电稳定性 |
| v30–v32 | `77f2983f` / `6b15088a` / `660b5ae4` | 固定 `sugov_ext` 调频策略，修复睡眠时 Wi-Fi AER，形成 v32 基线 |

</details>

<details>
<summary>阶段五 · v33–v49，功耗与调度（12 月 15–21 日）</summary>

| 版本 | Build ID 前缀 | 主要变化 |
|---|---|---|
| v33–v34 | `64f59aca` / `0452e9e0` / `e8a5e9c9` | 修正 Goodix 触控和 P2P / PMSG 布局，确定 KernelSU 配置组合 |
| v35–v37 | `89783ac3` / `c4ffc1a0` / `34a41c87` | 小米快充、调度触控联动、PD `usb_online` 修复 |
| v38–v40 | `02a8aedb` / `888b960c` / `72858b3e` | Mali SLC / Devfreq / EMI 性能补齐、GPU 调频 DCS 与 GED 状态修复 |
| v41–v44 | `96cc06d3` / `f03958d7` / `d0fb0ee3` / `332cc59c` | PSCI 诊断、GPU MGMM / SWPM / PMU / LTR、Metis、FPSGO 和 core_ctl |
| v45–v46 | `67e5e51c` → `a8ac65cd` | 移植 `lpm-gov-MHSP`，根据 pstore 修正 CPU0 硬锁死，减少高频日志 |
| v47–v48 | `e0deedfd` → `3478aec1` | 调整 `sugov_ext` 降频策略，减少 DRM、VCP 和 MMDVFS 日志 |
| v49 | `29c7103d` | 修正 `uclamp_fork` 继承，采样中残留高下限的线程从 250 减至 0 |

</details>

<details>
<summary>阶段六 · v53–v65，触控与时钟交接（12 月 24–27 日）</summary>

| 版本 | Build ID 前缀 | 主要变化 |
|---|---|---|
| v53 | `525e164b` | 息屏 Wi-Fi 保活、P2P 场景互联、ZRAM 与触控优化 |
| v54 | `5e8a4701` | Goodix GT9916K 竖屏底角点按修复，校正内核构建日期 |
| v56 | `dc0e20d3` | 整理面板休眠与手势唤醒、SCP/VCP 邮箱唤醒、VDEC 与 MMDVFS 投票；拆分 FPSGO 帧救援和峰值 DDR 投票 |
| v58–v59 | `1f19f608` → `ab8f44eb` | 保护 GPUEB 启动时钟；[启动时钟驱动](drivers/clk/mediatek/clk-mt6989-bringup.c)接管设备树指定的四路固件时钟 |
| v60–v62 | `7efa1503` → `49eeaeb5` → `447104d5` | 区分硬件状态与 AP 投票，修正 VCP 就绪等待与复位时序，防止 DSI 切换模式时在零引用上反复下电 |
| v63 | `67c59073` | 在新的 Linux 环境中完成 Kleaf 构建和 AK3 校验 |
| v64 | `8926e54c` | 平衡共享 MMINFRA 投票、DRM 顶层时钟和中断引用；抓到 VCP 固件断言，保留为故障对照 |
| v65 | `4a9aaad4` | 统一 MML1 SMI0 物理门的控制路径，移除全局 `clk_ignore_unused`，恢复 120 Hz 显示 |

</details>

<details>
<summary>阶段七 · v66–v68，调度、音频与启动（12 月 27 日）</summary>

| 版本 | Build ID 前缀 | 主要变化 |
|---|---|---|
| v66 | `e6c4b6d0` | 修正 [CPU7 迁移时的队列时钟与中断处理](kernel/sched/rothko_sched.c)、CPUFreq 缓存和触控加速队列；减少 FPSGO 分配与 WLAN、CMDQ 诊断开销，修正前摄温度读取 |
| v67 | `7f4c713f` | 修复 [MT6681 耳机检测](sound/soc/mediatek/rothko-mt6989/codecs/mt6681-accdet.c)初始化顺序和空指针问题，跳过空闲 CPU 的不必要迁移，完善 I²C 短传输检查 |
| v68 | `0ad70474` | 恢复 MT6989 硬件随机源，修复 MML 透明悬浮窗闪屏；修正[相机供电](drivers/media/platform/mediatek/rothko-camera/imgsensor/src-v4l2/adaptor-hw.c)电压取整和上电失败回滚，补齐 [CCU](drivers/media/platform/mediatek/rothko-camera/ccusys/mtk_ccu_isp71.c) 电源与资源释放 |

</details>

### 关键版本的完整 Build ID

| 版本 | ELF Build ID | 记录 |
|---|---|---|
| v49 | `29c7103da6ba7647ccb9f8c0b4cdb8475c8bc4a5` | 调度与功耗阶段基线 |
| v65 | `4a9aaad49814cd71a7e0487bacb355c4c1bfb938` | 共享时钟与显示实测 |
| v66 | `e6c4b6d0c00451a0baaacbdcd479d7a779a01fc6` | CPU 迁移和调频 |
| v67 | `7f4c713f6aab979f37606986bbb7e0fc546732c8` | 音频初始化与空闲 CPU 处理 |
| v68 | `0ad704741d366c928ef4ad60117aab2b24673dfa` | 启动与悬浮窗实测 |
| v69 | `b0e1a3cd086d09cea54f07167eeb4323475759af` | SMMU 组合中断与限流恢复，已通过离线验证 |
| v71 | `cc491128df270574abae7ac3f98df12541bbbdde` | 官方 OS4 历史版，动态内核版本名，Android17-6.18 ACK 与 Rust 1.91.1.p5 |

<details>
<summary>上游版本与早期构建环境</summary>

- ACK 基线：`841e14e620234600bd125d0a860a7a8039446620`（`android17-6.18-lts`）。
- v49 的构建记录：Bazel 8.7.0、Clang `r596125`、Kleaf `cdaf8a663270411b6864193b32c30f0166756677`。这些是历史环境标识，不是设备的 Build ID。

</details>

## 使用说明

- 早期版本曾在 HyperOS 3 / Android 16 上测试。本文列出的近期实机记录来自 HyperOS 4.0 / Android 17，不代表其他 ROM 或面板版本的结果。
- HyperOS 4.0 的 `iorapd` 依赖原厂 `lb.ko` 创建的 `/dev/iorap_dev`，本分支未包含该闭源模块。
- v68 曾出现一次 Gamma 12 位 LUT 设置失败，本轮已调整处理逻辑。部分 Android 内存分组写入仍待核查。相机 CCU 安全加载曾返回状态 `15`，此次启动测试未覆盖相应的拍摄场景。
