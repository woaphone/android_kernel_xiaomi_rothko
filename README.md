# Redmi K70 Ultra（rothko / MT6989 / 天玑 9300+）Linux 6.18.66 完整单内核移植

> **跨五个大版本、零官方 6.18 源码、历经 278 轮构建交付 / 150 个 AK3 实机包 / 49 轮 v1→v49 系统级打磨**
> 把一台原厂死锁在 **Linux 6.1 + 530 个闭源 vendor 模块** 的联发科旗舰芯片（天玑 9300+ / MT6989），完整拉起至 **Android 17（HyperOS 4.0）+ Linux 6.18.66 单内核主力日用**。

- **最终收官版本**：**v49**（2026-12-21）
- **标准内核发布串**：`6.18.66-android17-6-g841e14e62023-ab17127459-woaphone-4k`
- **最终 ELF Build ID**：`29c7103da6ba7647ccb9f8c0b4cdb8475c8bc4a5`（短号 `29c7103d`）
- **上游基线**：[Android Common Kernel `android17-6.18-lts`（6.18.66）](https://android.googlesource.com/kernel/common/+/841e14e620234600bd125d0a860a7a8039446620)（`841e14e620234600bd125d0a860a7a8039446620`）
- **实机验证系统**：官方 HyperOS 4.0 / Android 17（`OS4.0.2.0.XNNCNXM`）与 HyperOS 3 / Android 16，**SELinux `Enforcing` 完整生效**
- **交付形态**：**单包 AnyKernel3**（内置全套平台驱动，无需刷写 `vendor_boot` / `vendor_dlkm`），`Module.symvers`（22,245 项）ABI 稳定兼容外置模块

> **必读文档导航**：
> - **[最终收官文档-rothko-6.18.66-v49.md](最终收官文档-rothko-6.18.66-v49.md)** —— 全周期移植总结、红线铁律、编译验收规范
> - **[历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)** —— v45→v49 功耗与调度实锤数据 + v49 实机终极缺陷审计
> - **[历史文档/](历史文档/README.md)** —— 全部 32 份历史移植、反汇编审计、交接与跨版本通用教程归档

---

## 为什么这件事极具含金量？

在联发科旗舰平台上做跨 5 个大版本内核升级（**6.1 → 6.18**），不是“换个源码编个 `Image`”那么简单：
- 原厂只有 **Linux 6.1.162** 与 **530 个高度耦合的 `vendor_dlkm` / `vendor_boot` 闭源 `.ko`**，不存在任何官方 6.18 BSP；
- 天玑 9300+（MT6989）涉及 **TF-A / BL31、GenieZone EL2、VCP / SCP / SSPM / MCUPM 多协处理器邮箱、双 PMIF、双电荷泵 120W 私有协议、Mali R44P1 + GPUEB + SLBC、N12 面板 + VIS 独显、MT6639 Wi-Fi 7 + PCIe Gen3 + UARTHUB、CCCI 5G Modem、MiTEE FF-A & TUI** 等数十个高度私有的硬件子系统；
- 并且还要**不改官方 ROM、不改 `vendor_boot`、不关 SELinux**，单靠一个 `boot` 分区内核直接扛起 HyperOS 4.0（Android 17）完整日用、高刷、120W 快充与超低功耗。

---

## 经历了哪些地狱级攻坚，才换来今天的成果？

这 30 天里，本仓库背后的每一项“看起来理所当然能用的功能”，都是靠 **expdb 内存尸体取证、ramoops/pstore 锁死现场抓取、原厂 6.1 `.ko` 逐行 ARM64 反汇编、ftrace 微秒级追踪** 硬生生啃下来的：

### 1. 从黑屏无日志 TF-A 崩死到单内核直启 Android 17（6.18.33 → 6.18.66）
- **首次点亮之战**：早期连串口和 `console` 都没有，直接从手机拉回 `expdb` 解析出 TF-A Type 9 异常，逐个补齐 MT6989 时钟树、双 PMIF、PMIC/Regulator、DVFSRC、UFS-PHY、I2C/SPI、Tinysys/SCMI 与 `ramoops` 传统物理内存布局（`0x48090000`），才第一次跑出完整内核启动日志。
- **双模式虚拟化兼容**：攻克 **NoGZ EL2 VHE** 与 **原厂 GenieZone EL1** 双模式 GPU SMMU 一致性队列挂死问题（`arm-smmu-v3.c` 按 `is_kernel_in_hyp_mode()` 动态分流），同一份内核兼容双启动环境。
- **Android 17 一阶段 `/init` + SELinux `Enforcing` 破局**：针对 Android 17 强制校验 `vendor_boot` 内 6.1 模块导致 panic，在 `kernel/module/main.c` 精确拦截 `6.1.*-android14-*` 返回 `-EEXIST`；自研 `CONFIG_SECURITY_SELINUX_ROTHKO_COMPAT` 桥接 Android 14 vendor 策略与 Android 17 平台策略，实现 **SELinux `Enforcing` 零关键 AVC 满血启动**。

### 2. 显示、GPU、相机、听筒与 120W 澎湃秒充全链条打通
- **120W 双电荷泵快充**：逐寄存器核对 SC858x 主从芯片状态机、OTG 互斥保护与 5V 交接期 300ms 轮询（解决 10 秒慢轮询卡死 ~1.1A 顽疾），实现原厂级 4:1 双 CP PPS 澎湃秒充。
- **N12 高刷显示 + GPU 全套原厂能效**：啃透 CMDQ 邮箱、MML 共享映射、DPTX PHY、N12 165Hz 替换 144Hz 档位与顶部横线闪屏回归排查；补齐 Mali MGMM / GPU_BM_2 / SLBC / SWPM / PMU / LTR，实现实机 GPU 空载下探 **OPP42（26MHz）且 `PowerCount/MTCMOS/BUCK = 0` 完整断电**。
- **相机与听筒出声**：修通前置 OV20B 按 DT 电压使能供电轨、相机 Watchdog 分配失败永久等待死锁；对照原厂 `audio_device.xml` 找回 MT6681 听筒 `RCV Mux`（`Voice Playback -> DACL`）彻底恢复通话听筒。
- **s2idle 深睡与 Wi-Fi 7 不断网**：修完唤醒后 Wi-Fi/BT 整芯复位（PCIe Gen3 `ACTIVE_WAKEUP` + MSI 保存恢复 + AER 恢复）、USB 休眠不断连、UARTHUB 波特率恢复与触控 `palm_sensor` 空指针。

### 3. 巅峰收官：v45 → v49 功耗与调度极限压榨（实机数据实锤）
这是整个项目最惊艳的收尾五连击——**靠反汇编原厂模块 + pstore 硬锁死破案 + ftrace 逐微秒追凶，把功耗和无效升频彻底打穿**：

1. **1:1 移植原厂 `lpm-gov-MHSP` 休眠调度器（v45 → v46）**
   - 完整反汇编原厂 `lpm-gov-MHSP.ko` 全部 12 个函数并移植到 6.18；
   - v45 首次上机黑屏后，从 `console-ramoops-0`（262KB）铁证锁定 `CPU0 hard LOCKUP`，逐条核对原厂 `gov_select` 汇编（`cmp x0, #0x1f5; ccmp x19, x8, #0x2, hs; b.hi`）查明是移植时把 `std <= 500 || avg > 6 * std` 误写成 `&&`；v46 修复后一次点亮，`lpm_gov_mhsp` 全面接管，`mcusysoff` / `system-vcore` 深层休眠全线激活，功耗断崖式下跌。
2. **保留 Scene 调度的同时彻底消除 6000+ 行/分钟日志风暴（v45 → v48）**
   - 针对 Scene `powercfg.sh` bind-mount 导致 PowerHAL 疯狂报错刷屏，在 `powerhal_cpu_ctrl.c` 静默吸收多频点串且零破坏 Scene 调度；
   - 顺手清理 PSCI、Wi-Fi `halDumpMsduReportStats` 与 DRM/VCP/MMDVFS 11 处高频刷屏（8 分钟直接砍掉 **5,700+ 行无用 dmesg** 与 **577 次无谓硬件 fmeter 测频**），让 `dmesg` 从 `0.000000` 保持纯净。
3. **`sugov_ext` 原厂反汇编深审与实机反证（v47 → v48）**
   - 反汇编原厂 `cpufreq_sugov_ext.ko` / `scheduler.ko` / `metis.ko`，通过 v47 实机反证了“250us 绕过 `down_rate_limit_us` 引发 801 次/秒锯齿切频”与“单开非线性 FIE 撕裂 6.18 主线线性 EM 导致任务误推超大核”，在 v48 精准收口保留 `am_ramp_up` 修复与空闲兄弟核 `iowait_boost` 衰减。
4. **终极一击：抓出 250 个后台子线程永久卡死 `uclamp.min = 614`（v49）**
   - 通过 5 秒实机采样反算精准频点（`2850×614/803 = 2200MHz`、`3400×614/1024 = 2100MHz`）并全机扫描 7000+ 线程，揪出 HyperOS 启动加速未设 `SCHED_FLAG_RESET_ON_FORK` 导致桌面（80）、SystemUI（76）、QQ（73）等 **250 个后台子线程终身残留 `uclamp.min = 614`**，被 EAS 强塞进中核/超大核一秒轰炸 311 次；
   - 在 `kernel/sched/core.c` `uclamp_fork()` 实施 `fair_policy && user_defined && value > 256` 精准拦截，**100% 保留 `surfaceflinger`/`composer` 地板与所有运行期主动 `sched_setattr()` boost**。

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

## 历史里程碑 Build ID 演进墙（全部真实可核验）

> 项目累计产出 **278 个构建交付目录、150 个 AK3 实机包**，以下按时间线记录最具代表性的关键里程碑 Build ID：

### 阶段一：6.18.33 从零首启与基础外设点亮（2026-11-22 ~ 12-03）
| 里程碑版本 | Build ID | 核心突破 |
|---|---|---|
| 120W 私有协议首通 | `9b485e15` | 接入双电荷泵 120W 私有快充协议 |
| 144Hz/双击/充电/OTG/耳机全修 | `42920a6f` / `57151326` | 面板高刷、双击唤醒、充电、OTG 与 USB 耳机全通 |
| 显示绿帧修复 | `f09204d9` / `be76141d` | 修复 DRM 显示绿帧异常 |
| 相机对焦与 FT3683/Goodix 触控 | `19b96a0e` / `870f7333` | 补齐 GKI 偏移、相机对焦与触控屏驱动 |
| SIH6887 原厂震动与 VIS 独显 | `bb6a5cff` / `c2a5f4b6` | 恢复原厂触感震动与 VIS 独显链路 |
| Android 14–17 通用与 SELinux 兼容 | `91d075f5` / `ee36449e` / `ab2902c5` | 跨版本 SELinux 与 Recovery 兼容 |
| 6.18.33 最终发布基线 | `bf212aa0` / `241582d6` / `325e3ea4` | 6.18.33 阶段收官基线 |

### 阶段二：升级 6.18.66、直启 Android 17 与全子系统攻坚（2026-12-04 ~ 12-11）
| 里程碑版本 | Build ID | 核心突破 |
|---|---|---|
| 6.18.66 初始合入与日用修复 | `007b3119` / `e4342704` | 升级至 ACK `android17-6.18-lts` 6.18.66 |
| 双模式 GPU SMMU + 听筒路由 | `793f4709` / `e88bf0aa` / `c38c075a` | NoGZ EL2 / GZ EL1 双兼容 SMMU、MT6681 听筒出声、VIS 修复 |
| Android 17 单内核直启 + SELinux | `2b47b6bd` / `7355fc86` | 6.1 模块 `-EEXIST` 兼容、SELinux 策略桥接、标准 GKI 版本串 |
| PCIe / MSI / UARTHUB / s2idle 深睡 | `a2f26cea` / `51b14a4a` / `7e9d1ba3` / `e5255639` | 攻克 s2idle 唤醒 SError、Wi-Fi 复位与 USB 断连 |
| 调速器基线 + 小米 BPF + 相机 Watchdog | `2b55cb1a` / `7120755b` / `d5d50280` | `sugov_ext` 低负载降频、`MiuiMmPerf` BPF 兼容、相机 Watchdog 死锁修复 |
| 185Hz 高刷 + APUSYS + WLAN 控制权修复 | `dd818be9` / `7080ecbf` / `92f05897` / `429b6731` | 185Hz 实验、APUSYS 移植与 WLAN 挂起同步 |

### 阶段三：v5 → v32 全面审计、回归排查与基线冻结（2026-12-10 ~ 12-13）
| 版本 | Build ID | 核心改动 |
|---|---|---|
| v5 – v10 | `a2865a2e` / `0c49d457` / `91b728aa` / `66f97e02` / `e77fe235` / `c73a3102` | PCIe 低功耗域、视频解码/OTG、分档调频、开机亮度交接 |
| v11 – v15 | `296606b0` / `904dd19a` / `0356520f` / `c2ae3787` / `1da2274e` | 全量缺陷审计、掉帧回退验证、Scene 限频、夜间断网修复 |
| v16 – v19 | `0d38afe8` / `5baacc6c` / `2b25d660` / `5c62ee29` | 稳压防重启、0b 屏指纹与小米节点、VOW AFE 热重启、ZRAM/通话全修 |
| v20 – v25 | `8cb2d03a` / `19e182fc` / `da0b4feb` / `feb01a44` / `423c8f00` / `b5190c8e` | Wi-Fi 卡死与变色、OTG/相机电源、全量对照原厂修复 |
| v26 – v29 | `82caaf51` / `44f59e0e` / `9aa126c2` / `ffecdaef` | 恢复 v26 干净无闪屏显示基线 + 稳定 120W 双泵快充 |
| v30 – v32 | `77f2983f` / `6b15088a` / `660b5ae4` | `sugov_ext` 三条红线固化、睡眠 Wi-Fi AER 修复、v32 冻结基线 |

### 阶段四：v33 → v49 原厂深度对齐与终极功耗巅峰收官（2026-12-15 ~ 12-21）
| 版本 | Build ID | 核心改动 |
|---|---|---|
| v33 – v34 | `64f59aca` / `0452e9e0` / `e8a5e9c9` | Goodix 触控修复、P2P/PMSG 布局修复 + KSU 正式配置家族 |
| v35 – v37 | `89783ac3` / `c4ffc1a0` / `34a41c87` | 小米快充、调度触控联动、PD `usb_online` 修复 |
| v38 – v40 | `02a8aedb` / `888b960c` / `72858b3e` | Mali SLC / Devfreq / EMI 性能补齐、GPU 调频 DCS 与 GED 状态修复 |
| v41 – v44 | `96cc06d3` / `f03958d7` / `d0fb0ee3` / `332cc59c` | PSCI 诊断、GPU MGMM/SWPM/PMU/LTR 与 Metis/FPSGO/core_ctl 原厂全对齐 |
| v45 – v46 | `67e5e51c` → `a8ac65cd` | 1:1 移植原厂 `lpm-gov-MHSP`、pstore 实锤修复 CPU0 硬锁死、PowerHAL/PSCI/WLAN 静音 |
| v47 – v48 | `e0deedfd` → `3478aec1` | `sugov_ext` 实机反证与精准收口、DRM/VCP/MMDVFS 11 处高频刷屏日志降噪 |
| **v49（最终版）** | **`29c7103d`** | **`uclamp_fork` 后台残留 614 精准清零（250→0）、P4/P7 地板 99%/98.2%、全机终极体检 0 严重缺陷** |

---

## 构建方法

在配套的 Android ACK / Kleaf 工作区将本分支检出为 `common/`（需配套 `build/kernel`、`external`、`prebuilts`、`tools/bazel`；构建验证环境为 Bazel 8.7.0、Clang `r596125`、Kleaf `cdaf8a663270411b6864193b32c30f0166756677`），按 `CONFIG_EXTRA_FIRMWARE` 在 `common/firmware/rothko/` 放置本地设备固件输入，随后在工作区根目录执行：

```bash
tools/bazel run --config=fast --jobs=8 --lto=none \
  --override_module=gbl="$PWD/build/kernel/kleaf/bzlmod/dev_fake_modules/gbl" \
  --defconfig_fragment=//common:rothko_pmsg_ksu_v33_defconfigs \
  //common:rothko_dist -- --destdir="$PWD/out/rothko/dist-6.18.66-v49"
```

> 公开源码树已移除本地专有固件（`common/firmware/rothko/`），原始 ACK 补丁规范保留在 [README-ACK.md](README-ACK.md)。

---

## 已知说明与免责声明

- HyperOS 4.0 的 `iorapd` 依赖原厂 6.1 闭源 `lb.ko` 创建的 `/dev/iorap_dev`，未移植该闭源模块不影响日用。
- 详细轻微瑕疵（如 `clk_ignore_unused` 命令行项、拔线 `s2idle` 复验建议、与原厂 6.1 的架构取舍）见 [v49 终极体检报告](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)。
- 刷机存在风险，请务必提前备份原厂 `boot` 分区；本仓库源码与全部技术文档仅供学习、研究与开源交流使用。
