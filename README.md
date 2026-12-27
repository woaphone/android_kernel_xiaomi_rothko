# Redmi K70 至尊版 · Linux 6.18.66 × Android 17

**Redmi K70 Ultra / `rothko` / 天玑 9300+（MT6989）** · 从原厂 Linux 6.1 到 Android Common Kernel 6.18.66 的单内核移植。

## v68 · 悬浮窗闪屏修复，开机动画结束时间从 25.01 秒降至 17.99 秒

**2026-12-27 · HyperOS 4.0 实机验证。** 在原来容易触发闪屏的横屏游戏场景中，再次调出 Scene 悬浮窗，用户确认画面不再闪烁。系统仍启用硬件叠加，内核保留 N12 165 Hz 高刷支持。

### 悬浮窗为什么会闪？

横屏游戏上方的半透明界面曾被送进 MML 的独立合成路径。v68 只改了 [MT6989 MML 的 `tp_query_mode()`](drivers/gpu/drm/mediatek/mt6989/mml/mtk-mml-tp-mt6989.c)：自动选路时，带 Alpha 的图层返回 `MML_MODE_NOT_SUPPORT`，让硬件合成器（HWC）另选路径。非透明图层和显式指定的 `mml_path_mode` 保持原样。

用 v67、v68 的 ARM64 `Image` 做了 5,184 组模拟执行对照。原来触发问题的 AFBC 透明图层，返回值从 `3`（MML 解耦合成）变为 `-1`（交回 HWC）。本次没有修改面板、DSI 或 Gamma。

### 开机快了 7.02 秒，时间省在哪？

同一台手机、同一版 ROM，各取一次启动记录。下表的**时间点**从内核启动算起，**耗时**只统计对应阶段。开机动画结束统一取 BOOTPROF 的 `wm_boot_animation_done`，不是从按下电源键开始计时。

| 指标 | 原厂 6.1 | v67 | v68 |
|---|---:|---:|---:|
| 内核随机数生成器就绪（时间点） | 未采到 | 4.327 s | **0.460 s** |
| `/metadata` 文件系统检查（耗时） | 未采到 | 1,816 ms | **35 ms** |
| KernelSU `post-fs-data` 同步等待（耗时） | 28 ms | 5,620 ms | **536 ms** |
| Zygote 启动（时间点） | 6.306 s | 15.004 s | **8.079 s** |
| 开机动画结束（时间点） | 14.319 s | 25.013 s | **17.990 s** |

**v68 比 v67 缩短约 28.1%，是内核更新和停用旧高刷模块的共同结果。** 原厂 6.1 的早期日志已滚出缓冲区，用户态模块执行路径也不同。v68 这次仍比原厂晚约 3.67 秒结束动画。

- **内核侧**：新增 [MT6989 固件硬件随机源](drivers/char/hw_random/mt6989-sec-rng.c)，实机确认 `mt6989-sec-rng` 已绑定，系统选用 `hwrng`，质量参数为 `900`。随机数生成器在检查 `/metadata` 前就已就绪，这次检查少用 **1.78 秒**。没有跳过文件系统检查，也不把随机数提前就绪的时间重复计入收益。
- **用户态**：面板驱动已经内置，不会出现在 `/proc/modules`。旧高刷模块仍轮询这份列表，等约 5 秒后才放弃。停用该模块后，`post-fs-data` 同步等待减少 **5.08 秒**，内置高刷功能仍然保留。

### 当前实机基线

- **版本**：v68 · `rothko-android17-6.18.66`，基于 [ACK `android17-6.18-lts`](https://android.googlesource.com/kernel/common/+/841e14e620234600bd125d0a860a7a8039446620)。
- **内核发布串**：`6.18.66-android17-6-g841e14e62023-ab17127459-woaphone-4k`
- **实机 ELF Build ID**：`0ad704741d366c928ef4ad60117aab2b24673dfa`。手机 `/sys/kernel/notes` 与构建产物一致，`/proc/config.gz` 解压后与构建配置逐字节一致。
- **运行记录**：开机后约 273 秒内未见内核 panic、Oops 或 `WARNING: CPU`，VCP 看门狗未触发。CPU7 完成 31 次暂停和恢复，MT6681 耳机接口注册成功。
- **交付形态**：单包 AnyKernel3，无需刷写 `vendor_boot` 或 `vendor_dlkm`。保留 KernelSU、Scene 限频、Mali SLC、120W 双电荷泵和 pstore。相比 v67，`Module.symvers` 逐字节一致，内置模块清单只新增 `mt6989-sec-rng`。

## v65 · 拿掉全局 `clk_ignore_unused`，第二屏正常点亮

**2026-12-27 实机通过。** 在 HyperOS 4.0 上，内核正常清理闲置时钟，手机顺利进入桌面，SurfaceFlinger 报告 **1220 × 2712、120 Hz**。此前一到第二屏就花屏的同一台设备，v65 启动后近 5 分钟内四次采样，显示中断持续增长，**VCP 看门狗一次都没触发**。

| 实机指标 | v64 · 第二屏花屏 | v65 · 恢复显示 |
|---|---:|---:|
| VCP 固件断言 / 看门狗 | 1 / 1 | **0 / 0** |
| VCP 就绪超时 | 11 | **0** |
| 时钟重复关闭 / 重复取消准备 | 390 / 390 | **0 / 0** |
| DSI0 欠载 / DRM 上电失败 | 1 / 1 | **0 / 0** |
| CMDQ 超时 / Mali 栅栏超时 | 21 / 2 | **0 / 0** |
| SurfaceFlinger 状态查询 | 5 秒超时 | **正常响应** |

内核日志分别覆盖开机后 6.55–69.47 秒和 0–226.32 秒。v65 在第 102.81 到 290.92 秒之间，DSI0 中断从 **10,424 增至 29,068**，主 CMDQ 中断从 **8,478 增至 25,040**。画面恢复后，显示控制器还在持续提交新帧。

### 追了三个版本，最后锁定同一个寄存器位

v58、v59、v64 都在显示驱动归还 7 个启动引用后约 **103 ms** 触发 VCP 看门狗。三次故障的前 32 对固件分支记录完全一致，v64 更抓到了原厂 VCP 固件 `hwccf_handler.c:231` 的断言。

对照原厂 ARM64 驱动、RISC-V 固件和合并 DTBO 后的设备树，关键差异落在 **MML1 的 SMI0 时钟**：MDPSYS1 的 2 号和 47 号时钟实际控制同一个 `CG0 bit 2`。原厂闲置清理只遍历 0–46，Linux 6.18 却能从 47 号这条独立路径提前关掉 VCP 还要用的时钟。

[v65 的核心改动](drivers/clk/mediatek/clk-mt6989-mdpsys.c)只动这一个驱动：在匹配的 HWV 设备树上，保留 47 号的名字和编号，让它以 1:1 从时钟复用 2 号的控制路径。**不改原厂固件，不常开七个电源域，不靠延时绕过交接。** 实机启动仍记录了 267 次闲置清理，原来那条重复关门路径消失了。

v65 实机 ELF Build ID：`4a9aaad49814cd71a7e0487bacb355c4c1bfb938`。v64 → v65 的 `Module.symvers` 22,246 项和内置模块清单均保持一致。

> **文档导航**：
> - **[最终收官文档-rothko-6.18.66-v49.md](最终收官文档-rothko-6.18.66-v49.md)** —— 全周期移植总结、红线铁律、编译验收规范
> - **[历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)** —— v45→v49 功耗与调度实锤数据 + v49 实机终极缺陷审计
> - **[历史文档/MTK内核从零开始高版本移植超级完整通用教程.md](历史文档/MTK内核从零开始高版本移植超级完整通用教程.md)** —— MTK 平台跨大版本移植完整方法论
> - **[历史文档/](历史文档/README.md)** —— 全部 33 份历史移植、反汇编审计、交接与排障文档归档

---

## 为什么这件事极具含金量？

在联发科旗舰平台上做跨 5 个大版本内核升级（**Linux 6.1 → 6.18**），不是“套个 defconfig 编出 Image”那么简单：
- 原厂只有 **Linux 6.1.162** 与 **530 个高度耦合的闭源 `vendor_dlkm` / `vendor_boot` `.ko`**，全球没有任何官方 6.18 BSP；
- 天玑 9300+（MT6989）内部牵扯 **TF-A / BL31、GenieZone EL2、VCP / SCP / SSPM / MCUPM 多协处理器邮箱、双 PMIF、SC858x 双电荷泵 120W 私有协议、Mali R44P1 + GPUEB + SLBC、N12 面板 + VIS 独显、MT6639 Wi-Fi 7 + PCIe Gen3 + UARTHUB、CCCI 5G Modem、MiTEE FF-A & TUI** 等数十个高度私有硬件子系统；
- 并且最终目标是在**不改官方 ROM、不改 `vendor_boot`、不关 SELinux** 的苛刻条件下，单靠一个 `boot` 分区单内核完整跑通 HyperOS 4.0（Android 17）高刷、120W 澎湃秒充、全外设、深度休眠与超低功耗。

---

## 经历了哪些地狱级攻坚，才换来今天的成果？

这 30 天里，本仓库背后的每一项“看起来理所当然能用的功能”，都是靠 **`expdb` 内存尸体取证、`ramoops/pstore` 硬锁死现场抓取、原厂 6.1 `.ko` 逐行 ARM64 反汇编、`ftrace` 微秒级追凶** 一步一步啃下来的：

### 1. 破冰启蒙：从黑屏无日志 TF-A 崩死，一路打通整机第一/第二屏（2026-11-22 ~ 11-25）
- **盲启破局**：第一版 `Android15-6.18.33首次启动测试`（2026-11-22）连串口和 console 都没有，直接刷机失败拉回 `expdb`，从 33,784 行 `expdb-strings` 里揪出 TF-A Type 9 异常；连续攻克 GenieZone 启动交接、MT6989 时钟树、双 PMIF/PMIC/Regulator、DVFSRC、UFS-PHY、I2C/SPI、Tinysys/SCMI 与 `ramoops` 传统物理地址（`0x48090000`），**首次在真机跑出 `Linux 6.18.33-android17-6` 内核日志**。
- **48 小时连闯 30 关点亮全机**：11 月 23–25 日连续 40+ 轮实机验证，逐个打穿 SMMU 生命周期、USB0 解耦 VCP、CMDQ、N12/VIS 面板、DRM-PQ、MML 拓扑、Mali GPU L2 握手（`79b3acb5`）、MiTEE RPC 与 KeyMint 会话（`886242cd` / `9f823735`）、Trusty/CCCI 柔性数组（`4d99cab5` / `07cc9213`）、SCP/CHRE 通信（`292c03b6`）、VENC/MDP/音频（`3875c210`）、Goodix 坐标读回与 MT6639 WLAN 校准（`d4ed6f7d` / `146f5b11`），**最终实现“第二屏联合点亮 → 完整进桌面 → 全外设在线”**。

### 2. 硬核拉满：10 轮死磕 120W 双电荷泵、NoGZ VHE、屏下指纹与 253 模块拆分（2026-11-26 ~ 12-03）
- **10 连迭代攻克 120W 澎湃秒充**：从 `00d24c9f` 首次开启双泵直充起，历经 TSBAT 修复（`803e061e`）、双泵稳压（`e8fe304d`）、启动调压（`4dc488a9`）、启泵初始化（`c5431e34`）、55W 显示与 UV32（`bd3b8e1c`）、带载反馈（`18e3ca6b`）、双泵 2.7A/2.9A 带载（`260aefbc` / `e2d6ae6f`）、状态栏修复（`f5e80dbf`），直到 `9b485e15` 正式打通 **SC858x 4:1 双电荷泵 120W 私有快充协议**。
- **NoGZ EL2 VHE + 屏下指纹 + 手电筒 PPB + 165Hz + SELinux Enforcing**：攻克 NoGZ EL2 VHE 启动（`e08fd58e`）、N12 165Hz 高刷（`09b97865` / `e5875592`）、手电筒 PPB 真实电池功率预算（`56826508`）、亮屏/息屏屏下指纹与 AOD（`4e06dfcd` / `af5f9f8a` / `eb669372`）、内置 KernelSU + ReKernel-X、`SELinux Enforcing` 兼容（`91d075f5`），并同步完成了 **GKI 纯净基础核 + 253 个主板驱动全量模块化四分区拆分实验（`ece4470e5`）**。

### 3. 跃迁 6.18.66：单内核直启 Android 17、双模式 SMMU、s2idle 与听筒全通（2026-12-04 ~ 12-13）
- **Android 17（HyperOS 4.0）单内核直启**：升级至 ACK `android17-6.18-lts` **6.18.66**（`007b3119`），在 `kernel/module/main.c` 精确拦截 `vendor_boot` 内 6.1 模块返回 `-EEXIST`（`2b47b6bd`），自研 `CONFIG_SECURITY_SELINUX_ROTHKO_COMPAT` 桥接 Android 14 vendor 与 Android 17 平台策略（`7355fc86`），无需改动官方系统即可 SELinux `Enforcing` 满血启动。
- **硬骨头逐个清零**：攻克 **NoGZ EL2 / 原厂 GZ EL1 双模式 GPU SMMU**（`793f4709`）、MT6681 听筒 `RCV Mux` 恢复通话出声（`e88bf0aa`）、s2idle 深睡与 PCIe MSI/`ACTIVE_WAKEUP`/AER/USB 唤醒不断连（`a2f26cea` / `7e9d1ba3` / `6b15088a`）、前置 OV20B 供电轨、相机 Watchdog 永久等待死锁（`d5d50280`）、ZRAM/Swap 稳定性与顶部横线闪屏回溯锁定无闪屏基线（`82caaf51` / `ffecdaef`），至 **v32（`660b5ae4`）** 冻结稳定基线。

### 4. 巅峰收官：原厂全对齐 + v45→v49 功耗与调频终极压榨（2026-12-15 ~ 12-21）
- **原厂 GPU / 调度生态补齐（v38 → v44）**：补齐 Mali SLC / MGMM / GPU_BM_2 / SWPM / PMU / LTR 与 Metis / FPSGO / `mtk_core_ctl` / XGF，实现实机 GPU 空载下探 **OPP42（26MHz）且 `PowerCount/MTCMOS/BUCK = 0` 完整断电**。
- **1:1 移植原厂 `lpm-gov-MHSP`（v45 → v46）**：完整反汇编原厂 `lpm-gov-MHSP.ko` 全部 12 个函数；v45 首刷黑屏后从 `console-ramoops-0`（262KB）实锤 `CPU0 hard LOCKUP`，对照原厂 `gov_select` 汇编（`cmp x0, #0x1f5; ccmp x19, x8, #0x2, hs; b.hi`）锁定 `std <= 500 || avg > 6 * std` 误抄为 `&&` 的根因；v46 修复后一次点亮，`mcusysoff` / `system-vcore` 深层休眠全线生效，功耗暴跌。
- **全链路高频刷屏静音 + `sugov_ext` 实机反证收口（v45 → v48）**：保留 Scene 调度的同时在 `powerhal_cpu_ctrl.c` 静默吸收 Scene bind-mount 写入（消灭 6000+ PowerHAL 刷屏），清掉 PSCI、Wi-Fi 与 DRM/VCP/MMDVFS 11 处高频日志（8 分钟砍掉 **5,700+ 行刷屏与 577 次无谓 VCP fmeter 硬件测频**）；经 v47 实机反证“250us 绕过 `down_rate_limit_us` 引发 801 次/秒锯齿切频”与“单开非线性 FIE 撕裂主线线性 EM”，在 v48 精准收口。
- **终极一击：清除 250 个后台子线程永久卡死 `uclamp.min = 614`（v49）**：通过 5 秒实机采样反算频点（`2200MHz` / `2100MHz`）并全机扫描 7000+ 线程，实锤 HyperOS 启动加速未设 `SCHED_FLAG_RESET_ON_FORK` 导致桌面（80）、SystemUI（76）、QQ（73）等 **250 个后台子线程终身残留 `614`**、一秒轰炸超大核 311 次；在 `kernel/sched/core.c` `uclamp_fork()` 实施 `fair_policy && user_defined && value > 256` 精准过滤，**100% 保留 `surfaceflinger`/`composer` 地板与全部运行期主动 `sched_setattr()` boost**。

#### v48 → v49 实机硬核数据对比（同口径开机 ~2 分钟实测）

| 实机验收指标 | v48（修复前） | **v49（最终版 `29c7103d`）** | 实测提升 |
|---|---|---|---|
| 全机永久残留 `uclamp.min > 256` 线程 | **250 个** | **`0 个`** | **彻底清零** |
| 合成器 `surfaceflinger`/`composer` 地板（55~69） | 保留 | **全部保留** | 零误杀、不掉帧 |
| 5s 实时：中核 P4 最低档（550MHz）驻留 | 85%（2200MHz 占 14.5%） | **`99.0%`**（2200MHz 仅 0.2%） | **几乎全地板** |
| 5s 实时：中核 P4 切频速率 | 191 次/秒 | **`31 次/秒`** | **暴降 84%** |
| 5s 实时：超大核 P7 最低档（600MHz）驻留 | 59%（2100MHz 占 **32%**） | **`98.2%`**（2100MHz **0%**） | **2100MHz 钉频归零** |
| 5s 实时：超大核 P7 切频速率 | 311 次/秒 | **`25 次/秒`** | **暴降 92%** |
| 8 核累计忙率分工（`/proc/stat`） | 超大核 cpu7 **37.78%**（全机最高） | 小核 **31.8~34.8%** / 中核 17.1~18.6% / 大核 **21.04%** | **大小核分工回归理想状态** |
| `dmesg` 严重错误 / LOCKUP / RCU stall | 0 | **0**（开机 `0.000000` 完整保留） | **零严重缺陷** |

---

## 从首次盲启到 v68 · Build ID 里程碑（2026-11-22 → 2026-12-27）

> 截至 v49，项目已累计产出 **278 个构建交付目录、150 个 AK3 实机包**。下表按阶段保留关键构建，短号取自各版 ELF Build ID。

### 阶段零：6.18.33 从零盲启、点亮第二屏与全外设打通（2026-11-22 ~ 11-25）
| 日期 | 里程碑版本 | Build ID | 核心突破 |
|---|---|---|---|
| 11-22 | 首次启动测试 & GenieZone 修复 | `第六轮 dist`（`Image.lz4` 21,567,557 B） | `expdb` 破局 TF-A Type 9 崩死，**首次跑出 `Linux 6.18.33-android17-6` 内核日志** |
| 11-22 | SMMU / APU-SMMU / GPUFREQ / VCP-AO | 早期 `boot.img` 序列 | 连续修复 SMMU 生命周期、背光柔性数组与 VCP-AO 启动依赖 |
| 11-23 | USB0 解耦 VCP & N12-VIS 首次接入 | `035b8a1c` / `26bb0043` / `28dc178f` | 打通 USB/ADB 通信、动态 4MiB 日志、VIS 探测与 DRM-PQ 初始化 |
| 11-23 | MiTEE + Mali GPU L2 握手 + HWC | `5dbd759f` / `feb59752` / `886242cd` / `801b41d2` / `79b3acb5` / `9f823735` | 打通 FF-A/MiTEE RPC、KeyMint 会话与 Mali GPU L2 硬件握手 |
| 11-23 | **第二屏点亮 & 启动闭环 & CCCI/Trusty** | `a03b9edb` / `fce01b6c` / `07a03ba3` / `7472fa15` / `30bfc977` / `4d99cab5` / `07cc9213` | 恢复 MML 拓扑、**第二屏联合点亮与完整启动闭环**、修复 Trusty/CCCI 柔性数组 |
| 11-24 | MiTEE 端点 + SCP/CHRE + 音频/硬解/相机 | `7ca09ab6` / `150e2d2c` / `292c03b6` / `71895747` / `43cb5d6d` / `24e50fb2` / `3875c210` | 200MiB pstore 取证、SCP/CHRE 传感器通信、VENC/VIS/音频/相机与 MML 联调 |
| 11-24 | N12 面板/护眼 + 充电 + WLAN 校准 | `d7c3cebd` / `58bce442` / `10d43ab0` / `b0957fbe` / `adea8f2a` / `18ce5bca` / `d4ed6f7d` | Goodix 坐标读回、N12 复亮、Codec2-MDP、小米 USB 充电上报与 MT6639 校准 |
| 11-25 | WLAN 统一边界 + **内置 KernelSU** + CPU 深态 | `146f5b11` / `12f219de` / `121442d8` / `aab8aed9` / `02aa933a` / `9e79c0d7` / `827545cd` / `7b378bd0` | 首次内置 KernelSU、打通 CPU 三簇全频点、快切、蓝牙/Doze 与运行态深态初始化 |

### 阶段一：NoGZ VHE、屏下指纹、十连迭代 120W 双泵与首次公开（2026-11-26 ~ 11-28）
| 日期 | 里程碑版本 | Build ID | 核心突破 |
|---|---|---|---|
| 11-26 | DDR 联动 + 手电筒 PPB + **首个 GitHub Release** | `e36d91b6` / `543bfb70` / `680c3390` / `56826508` / `69742cc9` | DDR 升档监控、WLAN 息屏恢复、手电筒真实电池预算、发布 `ack-6.18.33-69742cc9` |
| 11-26 | **屏下指纹硬件接入 + NoGZ EL2 VHE + N12 高刷** | `4e06dfcd` / `f94c6e77` / `3a8c629f` / `e08fd58e` / `252c886d` / `09b97865` | 攻克 NoGZ EL2 VHE 启动、MiTEE 顺序、屏下指纹硬件与 N12 高刷测试 |
| 11-27 | 亮屏/息屏指纹 + AOD + 兼容命名 | `e28d17be` / `05c98adb` / `1d3df46a` / `af5f9f8a` / `287b8bd5` / `eb669372` / `1307336b` | 亮屏/息屏指纹与 AOD 全通、Recovery DVFSRC 修复、公开 `fb56a9de` |
| 11-27 ~ 28 | **十连迭代攻克 SC858x 120W 双电荷泵** | `00d24c9f` → `803e061e` → `e8fe304d` → `4dc488a9` → `c5431e34` → `bd3b8e1c` → `18e3ca6b` → `260aefbc` → `f5e80dbf` → `e2d6ae6f` → **`9b485e15`** | 从 4:1 首通、TSBAT/稳压/启泵、55W/2.9A 带载一路干通 **120W 私有协议**（发布 `ack-6.18.33-9b485e15`） |
| 11-28 | GKI 四分区全量 253 模块拆分实验 | `ece4470e5` / `b21fedf2` / `80ccd1f8` | 完成 GKI 纯净核 + 253 个 MT6989 主板驱动全量模块化与自定义 AVB 签名实验 |

### 阶段二：165Hz、ReKernel-X、SELinux Enforcing 与 6.18.33 收官（2026-11-29 ~ 12-03）
| 日期 | 里程碑版本 | Build ID | 核心突破 |
|---|---|---|---|
| 11-29 ~ 30 | 165Hz + ReKernel-X + PPS 恒压收尾 + LPM | `e5875592` / `48dcc71d` / `bce1e990` / `79e797ce` / `8102a76c` / `6ed072a0` / `066c1b65` / `1d0ff187` / `87a79983` | 接入 165Hz 与 ReKernel-X、优化 PPS 恒压收尾、同步 120W/KSU/MTP（同期并线探索 7.3） |
| 12-01 ~ 02 | **SELinux Enforcing** + 0b 屏/FT3683 + 震动/VIS | `961da5a8` / `91d075f5` / `870f7333` / `c2a5f4b6` / `bb6a5cff` / `19b96a0e` | 实现 SELinux Enforcing、修复 GKI 结构体偏移、相机对焦、SIH6887 原厂震动与 VIS |
| 12-02 ~ 03 | 6.18.33 阶段收官发布 | `42920a6f` / `57151326` / `bf212aa0` / `325e3ea4` / `3756fd24` / `241582d6` / `f09204d9` / `ab2902c5` | 144Hz/双击/充电/OTG/USB 耳机/绿帧全修，冻结 6.18.33 阶段最终基线 |

### 阶段三：跃迁 ACK 6.18.66、直启 Android 17 与全子系统攻坚（2026-12-04 ~ 12-09）
| 日期 | 里程碑版本 | Build ID | 核心突破 |
|---|---|---|---|
| 12-04 ~ 05 | **升级 ACK 6.18.66** + 相机/日用合入 | `007b3119` / `e4342704` / `2be535c4` / `25059458` / `c486d033`（+ LKM 实验 `f051e97f`） | 正式迁移至 ACK `android17-6.18-lts` 6.18.66，补齐 USB 角色与前置 OV20B 供电 |
| 12-06 | 双模式 SMMU + s2idle/PCIe/UARTHUB + **听筒恢复** | `6b144eb1` / `9922a44b` / `3d7750f5` / `c1a7d970` / `51b14a4a` / `de095921` / `2bfb6b66` / `a2f26cea` / `793f4709` / `c38c075a` / `e88bf0aa` | 攻克 NoGZ/GZ 双模式 SMMU、PCIe MSI/UARTHUB 休眠唤醒、USB 断连与 MT6681 听筒出声 |
| 12-07 | **Android 17 单内核直启 + SELinux 桥接** | `2b47b6bd` / `7355fc86` | 6.1 模块 `-EEXIST` 兼容、SELinux 策略桥接、标准 Android 17 GKI 发布串 |
| 12-08 | 调速器基线 + 小米 BPF + 相机 Watchdog | `2b55cb1a` / `7120755b` / `d5d50280` | `sugov_ext` 低负载降频、`MiuiMmPerf` BPF 兼容、相机 Watchdog 永久等待修复 |
| 12-09 | 185Hz + APUSYS + s2idle SError + WLAN 控制权 | `dd818be9` / `7e9d1ba3` / `e5255639` / `7080ecbf` / `219eeab0` / `0ef027b5` / `bcf9d299` / `92f05897` / `c1e3eb5f` / `a253f96f` | 185Hz 实验、APUSYS 移植、s2idle 唤醒 SError/MMINFRA 与 WLAN 控制权崩溃修复 |

### 阶段四：v3 → v32 系统级深审、回归排查与基线冻结（2026-12-10 ~ 12-13）
| 版本 | Build ID | 核心改动 |
|---|---|---|
| v3 – v10 | `768b20ee` / `429b6731` / `a2865a2e` / `0c49d457` / `91b728aa` / `66f97e02` / `e77fe235` / `c73a3102` | WLAN 挂起同步、PCIe 低功耗域、视频解码/OTG、分档调频、开机亮度交接 |
| v11 – v15 | `296606b0` / `904dd19a` / `0356520f` / `c2ae3787` / `1da2274e` | 全量缺陷审计、v12 掉帧对照回退、Scene 限频、夜间断网无线修复 |
| v16 – v19 | `0d38afe8` / `5baacc6c` / `2b25d660` / `5c62ee29` | 稳压防重启、0b 屏指纹与小米节点、VOW AFE 热重启、ZRAM/通话全修 |
| v20 – v25 | `8cb2d03a` / `19e182fc` / `da0b4feb` / `feb01a44` / `423c8f00` / `b5190c8e` | Wi-Fi 卡死与变色、OTG/相机电源、全量对照原厂修复 |
| v26 – v29 | `82caaf51` / `44f59e0e` / `9aa126c2` / `ffecdaef` | 恢复 v26 干净无闪屏显示基线 + 稳定 120W 双泵快充 |
| v30 – v32 | `77f2983f` / `6b15088a` / `660b5ae4` | `sugov_ext` 三条红线固化、睡眠 Wi-Fi AER 修复、v32 冻结基线 |

### 阶段五：v33 → v49 原厂深度对齐与终极功耗巅峰收官（2026-12-15 ~ 12-21）
| 版本 | Build ID | 核心改动 |
|---|---|---|
| v33 – v34 | `64f59aca` / `0452e9e0` / `e8a5e9c9` | Goodix 触控修复、P2P/PMSG 布局修复 + KSU 正式配置家族 |
| v35 – v37 | `89783ac3` / `c4ffc1a0` / `34a41c87` | 小米快充、调度触控联动、PD `usb_online` 修复 |
| v38 – v40 | `02a8aedb` / `888b960c` / `72858b3e` | Mali SLC / Devfreq / EMI 性能补齐、GPU 调频 DCS 与 GED 状态修复 |
| v41 – v44 | `96cc06d3` / `f03958d7` / `d0fb0ee3` / `332cc59c` | PSCI 诊断、GPU MGMM/SWPM/PMU/LTR 与 Metis/FPSGO/core_ctl 原厂全对齐 |
| v45 – v46 | `67e5e51c` → `a8ac65cd` | 1:1 移植原厂 `lpm-gov-MHSP`、pstore 实锤修复 CPU0 硬锁死、PowerHAL/PSCI/WLAN 静音 |
| v47 – v48 | `e0deedfd` → `3478aec1` | `sugov_ext` 实机反证与精准收口、DRM/VCP/MMDVFS 11 处高频刷屏日志降噪 |
| **v49** | **`29c7103d`** | **`uclamp_fork` 后台残留 614 清零（250→0）、P4/P7 最低档驻留 99%/98.2%** |

### 阶段六：v53 → v65 · 触控底角、亮息屏与时钟交接（2026-12-24 ~ 12-27）

| 版本 | Build ID 前缀 | 关键进展 |
|---|---|---|
| v53 | `525e164b` | 息屏 Wi-Fi 保活、P2P 场景互联、ZRAM 与触控优化 |
| v54 | `5e8a4701` | Goodix GT9916K 竖屏底角点按修复，校正内核构建日期 |
| v56 | `dc0e20d3` | 整理面板休眠与手势唤醒、SCP/VCP 邮箱唤醒、VDEC 与 MMDVFS 投票；拆分 FPSGO 帧救援和峰值 DDR 投票 |
| v58 → v59 | `1f19f608` → `ab8f44eb` | 保护 GPUEB 启动时钟；[启动时钟驱动](drivers/clk/mediatek/clk-mt6989-bringup.c)接管设备树指定的四路固件时钟 |
| v60 → v62 | `7efa1503` → `49eeaeb5` → `447104d5` | 区分硬件状态与 AP 投票，修正 VCP 就绪等待与复位时序，防止 DSI 切换模式时在零引用上反复下电 |
| v63 | `67c59073` | 搬迁后的 Linux 环境打通 Kleaf 构建与 AK3 验包 |
| v64 | `8926e54c` | 平衡共享 MMINFRA 投票、DRM 顶层时钟和中断引用；抓到 VCP 固件断言，保留为故障对照 |
| **v65** | **`4a9aaad4`** | **统一 MML1 SMI0 物理门的控制路径，正常清钟、实机进入桌面，恢复 120 Hz 显示** |

### 阶段七：v66 → v68 · 调度、音频、启动与悬浮窗（2026-12-27）

| 版本 | Build ID 前缀 | 关键进展 |
|---|---|---|
| v66 | `e6c4b6d0` | 修正 [CPU7 迁移时的队列时钟与中断处理](kernel/sched/rothko_sched.c)、CPUFreq 缓存和触控加速队列；减少 FPSGO 分配与 WLAN、CMDQ 诊断开销，修正前摄温度读取 |
| v67 | `7f4c713f` | 修复 [MT6681 耳机检测](sound/soc/mediatek/rothko-mt6989/codecs/mt6681-accdet.c)初始化顺序和空指针问题，跳过已空闲 CPU 的不必要迁移，完善微距探测重试与 I²C 短传输检查 |
| **v68** | **`0ad70474`** | 恢复 MT6989 硬件随机源，修复 MML 透明悬浮窗闪屏；修正[相机供电](drivers/media/platform/mediatek/rothko-camera/imgsensor/src-v4l2/adaptor-hw.c)电压取整和上电失败回滚，补齐 [CCU](drivers/media/platform/mediatek/rothko-camera/ccusys/mtk_ccu_isp71.c) 电源与资源释放 |

---

## 构建 v68

将本分支检出为配套 Android ACK / Kleaf 工作区中的 `common/`。工作区需提供 `build/kernel`、`external`、`prebuilts` 和 `tools/bazel`。v68 使用 Clang `r596125`，GBL 由 Kleaf 自带的开发模块提供。按下方清单准备 `CONFIG_EXTRA_FIRMWARE` 需要的本机文件，然后在**工作区根目录**执行：

```bash
tools/bazel run --config=fast --jobs=16 --lto=none \
  --defconfig_fragment=//common:rothko_pmsg_ksu_v33_defconfigs \
  //common:rothko_dist -- --destdir="$PWD/out/v68-dist"
```

`v33_defconfigs` 是沿用的配置组合名，不是发布版本号。构建完成后用 `readelf -n out/v68-dist/vmlinux` 查看本次 Build ID，用 `common/scripts/extract-ikconfig out/v68-dist/Image` 核对内嵌配置。

> 公开源码树按开源规范不包含 7 个闭源专有二进制固件（`*.bin` 已被 `.gitignore` 忽略，仓库仅保留 `wifi.cfg` / `txpowerctrl.cfg` / `lib3a.ccu_dummy` / `remoteproc_scp` 4 个配置）。如需从零编译，请从本机 `/vendor/firmware/`（或官方线刷包 `vendor.img`）提取以下 7 个文件放入 `common/firmware/rothko/`（合计约 3.1 MB）：
> - `mali_csffw.bin`（Mali GPU CSF 固件）
> - `WIFI_MT6639_PATCH_MCU_dx3_1_hdr.bin`、`WIFI_RAM_CODE_MT6639_dx3_1.bin`（MT6639 Wi-Fi 固件）
> - `BT_RAM_CODE_MT6639_dx3_1_hdr.bin`（MT6639 蓝牙固件）
> - `aw882xx_acf.bin`（AW882xx 功放音频配置）
> - `aw8697_haptic.bin`、`aw8697_rtp_1.bin`（线性马达震动固件）
>
> 原始 ACK 补丁规范保留在 [README-ACK.md](README-ACK.md)。

---

## 已知说明与免责声明

- HyperOS 4.0 的 `iorapd` 依赖原厂 6.1 闭源 `lb.ko` 创建的 `/dev/iorap_dev`，未移植该闭源模块不影响日用。
- v65 已从两份启动配置中移除全局 `clk_ignore_unused`。SCP、GPUEB 和 DSI0 的局部时钟保护仍保留。早期架构与功耗测试见 [v49 体检报告](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)。
- **相机**：v68 实机已探测到主摄 IMX906、超广角 IMX355 和前摄 OV20B。微距 GC02M1 在这台设备的原厂 6.1 和 v68 上均未响应 I²C 请求，原因未定。CCU 安全加载曾返回状态 `15`，本轮未触发该路径，仍需拍摄复测。
- **显示与系统**：本次确认修复的是悬浮窗闪屏。启动日志仍有一次 Gamma 12 位 LUT 设置失败，部分 Android 内存分组写入也需继续跟踪。
- 刷机存在风险，请务必提前备份原厂 `boot` 分区；本仓库源码与全部技术文档仅供学习、研究与开源交流使用。
