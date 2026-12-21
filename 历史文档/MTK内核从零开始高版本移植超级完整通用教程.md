# MediaTek（MTK）Android 内核从零开始移植高版本超级完整通用教程

> 版本：v1.0（2026-12-21）
> 适用范围：任何 MediaTek Android 设备，把原厂低版本 vendor 内核（例如 5.10 / 5.15 / 6.1）迁移到更高版本 GKI 内核（例如 6.6 / 6.12 / 6.18），目标从“能开机、能亮屏、能 ADB”一直做到“显示、触控、充电、USB、Wi‑Fi/BT、音频、相机、GPU、传感器、TEE、性能调度、待机功耗都尽量接近或超过原厂”。
>
> 说明：本教程中的 SoC 名称、路径、寄存器、分区大小、驱动名全部使用占位符或 rothko/MT6989 示例。**方法与流程是 MTK 通用的，但具体数值、节点、固件、驱动必须以你手上设备的真实固件、真实 DT、真实源码为准，禁止直接照搬别的机型的地址和补丁。**
>
> 安全与合规：只操作你拥有或获得明确授权的设备；遵守 GPL/开源许可；先备份、后刷机；不要在未备份的情况下写分区；不要自动刷机；不要绕过安全保护用于非法用途。本文不鼓励也无法替代对具体硬件的安全评估。

---

## 目录

1. [先搞清楚：MTK 高版本内核移植到底在做什么](#1-先搞清楚mtk-高版本内核移植到底在做什么)
2. [必须提前准备的物料清单（全量）](#2-必须提前准备的物料清单全量)
3. [阶段 0：设备、固件、源码、基线四份档案](#3-阶段-0设备固件源码基线四份档案)
4. [阶段 1：固件解包、启动分区、设备树、AVB](#4-阶段-1固件解包启动分区设备树avb)
5. [阶段 2：源码树、工具链与第一次官方构建](#5-阶段-2源码树工具链与第一次官方构建)
6. [阶段 3：Kleaf / Bazel / 配置系统与缓存纪律](#6-阶段-3kleaf--bazel--配置系统与缓存纪律)
7. [阶段 4：MTK 驱动分层与移植策略](#7-阶段-4mtk-驱动分层与移植策略)
8. [阶段 5：最小启动闭环（bring-up 顺序）](#8-阶段-5最小启动闭环bring-up-顺序)
9. [阶段 6：显示、触控、USB、充电、存储、外设逐项 bring-up](#9-阶段-6显示触控usb充电存储外设逐项-bring-up)
10. [阶段 7：无线、音频、相机、GPU、传感器、TEE、Modem](#10-阶段-7无线音频相机gpu传感器teemodem)
11. [阶段 8：调度、性能、温控、电池、低功耗与高版本新特性](#11-阶段-8调度性能温控电池低功耗与高版本新特性)
12. [阶段 9：旧版本预编译 .ko 的二进制适配（有条件使用）](#12-阶段-9旧版本预编译-ko-的二进制适配有条件使用)
13. [阶段 10：内核镜像打包、AVB、刷机与回退](#13-阶段-10内核镜像打包avb刷机与回退)
14. [阶段 11：验证、基准测试、调优与故障定位](#14-阶段-11验证基准测试调优与故障定位)
15. [常见故障决策树与真实踩坑案例](#15-常见故障决策树与真实踩坑案例)
16. [交付模板与最终验收清单](#16-交付模板与最终验收清单)
17. [附录 A：命令速查表](#17-附录-a命令速查表)
18. [附录 B：术语表](#18-附录-b术语表)
19. [附录 C：本项目历史资料索引（只读参考）](#19-附录-c本项目历史资料索引只读参考)
20. [附录 D：WSL2 / Ubuntu 从零环境搭建（示例）](#20-附录-dwsl2--ubuntu-从零环境搭建示例)
21. [附录 E：推荐项目目录与文件模板](#21-附录-e推荐项目目录与文件模板)
22. [附录 F：MTK 子系统速查矩阵](#22-附录-fmtk-子系统速查矩阵)
23. [附录 G：典型 API / 行为迁移对照（旧内核 → 6.6/6.12/6.18 方向）](#23-附录-g典型-api--行为迁移对照旧内核--666126618-方向)
24. [附录 H：每一轮迭代的标准作业流程（SOP）与分工](#24-附录-h每一轮迭代的标准作业流程sop与分工)
25. [附录 I：开工前 30 项总检查表](#25-附录-i开工前-30-项总检查表)

---

## 1. 先搞清楚：MTK 高版本内核移植到底在做什么

### 1.1 MTK 设备的启动链路

典型 MTK Android 设备（ARM64）从按下电源键到 Android 桌面大致经过：

```
电源键 / 充电插入
   ↓
BootROM（BROM，SoC 固化）
   ↓
Preloader（分区 preloader，初始化 DRAM、基本时钟、PMIC、串口）
   ↓
LK（Little Kernel，MTK 的 bootloader，显示第一屏、读取 boot/vendor_boot/dtbo、校验/加载内核）
   ↓
BL31 / TF-A（ARM Trusted Firmware，PSCI CPU_ON/OFF/SUSPEND 服务、安全世界切换）
   ├─ TEE（Trustonic / OP-TEE / MiTEE / GenieZone 等安全 OS）
   └─ 可能还有 SCP/SSPM/MCUPM/CorePilot/GPUEB 等 Tinysys 固件（通常由厂商加载）
   ↓
Linux 内核 + vendor 模块 + DT（启动驱动、挂载 system/vendor，启动 init）
   ↓
Android init → zygote → SurfaceFlinger → system_server → 桌面/动画
```

与通用 Linux 不同，MTK 平台的“驱动”被拆成至少两到三层：

1. **GKI 核心内核（common/）**：Google/AOSP 提供的 ARM64 GKI 内核，包含通用调度、内存管理、文件系统、USB 核心、DRM 核心、块层、网络核心、大多数通用驱动。
2. **MTK / 厂商设备模块（device modules）**：通常位于 `kernel_device_modules-*`、`vendor/mediatek/kernel_modules` 等目录，包含 MTK 自己的 SoC 驱动：
   - 时钟、pinctrl、电源域（SCPSYS）、SPMI、PMIC、regulator、UFS、I2C、SPI、UART、ADC、thermal、GPU（Mali/MTK GED/gpufreq）、显示（DRM/DSI/panel）、触控、充电/PD、Wi‑Fi/BT（conninfra/WMT）、音频（ASoC/AFE/DSP）、相机（ISP/CAMSYS/imgsys）、Modem（CCCI）、TEE 接口、传感器（SCP）、性能调度（FPSGO/FBT/task_turbo/core_ctl/cpuqos）等。
3. **用户态 HAL / 固件**：Android 开源/厂商 HAL、system/vendor_dlkm 里的 `.ko`、固件文件 `/vendor/firmware`、NVRAM、SSPM/SCP 固件、Modem 镜像、TEE TA 等。

**高版本移植的本质不是“把新内核 Image 塞进旧 boot 分区”就完了**，而是：

- 让新内核（GKI/ACK）在目标 SoC 上正确初始化 CPU、内存、时钟、电源、中断、串口、存储；
- 把原厂旧内核版本的 MTK/板级驱动源码（很多不在 GKI 主树里，需要从厂商开源源码/设备模块找）迁移到新内核 API；
- 用**真实运行设备树 DTB/DTBO**驱动正确硬件（不是把旧静态 DTS 当唯一真相）；
- 保证启动分区（boot/vendor_boot/init_boot/dtbo/vbmeta/vendor_dlkm 等）布局、模块加载顺序、AVB、SELinux、根方案、用户态 HAL 与新内核 ABI 匹配；
- 最后才是性能、功耗、调度等“超过原厂”的优化。

### 1.2 几个一定要理解的概念

| 概念 | 含义 | 为什么重要 |
|---|---|---|
| GKI（Generic Kernel Image） | Google 规定的通用内核镜像，KMI 稳定 | 高版本内核通常以 GKI/ACK 为 baseline，MTK 设备驱动大量以 vendor 模块或 SoC 分支形式合入 |
| KMI（Kernel Module Interface） | GKI 对 vendor 模块提供的稳定符号/ABI 接口 | vendor 预编译 `.ko` 是否可加载取决于 KMI、CRC、vermagic、CFI 等 |
| `vermagic` | 模块的版本魔数，如 `6.1.162-android14-11-... SMP preempt mod_unload modversions aarch64` | 版本、SMP/preempt、MODVERSIONS 等必须匹配；**只改 vermagic 通常不够** |
| `MODVERSIONS` / CRC | 模块与内核符号版本校验（`Module.symvers`） | 符号 CRC 变化会拒绝加载，需要重新编译或精确处理 |
| CFI / KCFI | ARM64 Clang 控制流完整性，间接调用前有类型哈希 | 旧模块二进制进新内核很容易触发 KCFI panic；需重新编译或谨慎打补丁 |
| DT / DTB / DTBO | 设备树、基础设备树、叠加设备树 | Linux 驱动的硬件描述来源；Android 上通常是 boot/vendor_boot 里的 dtb + dtbo 分区合并 |
| boot / init_boot / vendor_boot | Android 10+ 启动分区拆分 | 新 Android/GKI 中 ramdisk 位置不一定是 boot；要看实际 header 和分区布局 |
| AVB | Android Verified Boot，vbmeta 签名/hashtree | 改 boot 后可能触发校验失败或需要关闭 verity/刷 vbmeta 或自己签名 |
| A/B 槽 | `boot_a`/`boot_b`、`vendor_boot_a`/`_b` 等 | 刷错槽/未设置活动槽可能启动旧镜像；回退要保留两个槽的正确镜像 |
| ramoops / pstore | 崩溃/重启前内核日志持久化到保留内存 | 内核移植排错最重要的“黑匣子”之一 |
| `vendor_dlkm` / `system_dlkm` | 独立模块分区 | 模块与内核符号/CRC/vermagic 必须匹配；原厂模块不是随便复制就可用 |
| `android_vh_*` / `android_rvh_*` | Android vendor hooks | 厂商/第三方内核模块通过 hook 接入调度、binder、锁、USB 等；高版本需要把旧 hook 调用点补齐/对齐 |
| `android_oem_data1` / `android_vendor_data1` | task_struct 内的厂商扩展槽 | 小米 Metis/task_turbo/核心调度等常用；结构布局/清零/大小与 GKI 版本相关 |

### 1.3 移植路线选择

在动手前明确你的目标级别：

- **L0：能编译**，知道工具链、源码、配置能产出 Image。
- **L1：能进内核早期日志**（serial / ramoops / pstore），通过早期 CPU/时钟/定时器/中断初始化。
- **L2：能挂 rootfs、进 Android init**。
- **L3：能亮屏、触控、USB ADB、正常进桌面**（日用的最低要求）。
- **L4：全部主要硬件可用**（充电、Wi‑Fi/BT、音频、相机、传感器、GPU、TEE、Modem）。
- **L5：性能/功耗/稳定性验收**（跑分、帧率、待机、长稳、回归测试），并对照原厂。

不要一开始就追求 L4/L5。**先做最小可启动基线，然后按硬件依赖树逐项增加。**

---

## 2. 必须提前准备的物料清单（全量）

下面是“真要做成”的清单，建议逐项打勾。不同设备可能少部分不适用，但不要缺关键项。

### 2.1 硬件与主机

| 类别 | 要求/建议 |
|---|---|
| 开发机 | 至少 16 GB RAM（推荐 32 GB 或更高），多核 CPU，SSD 预留 200 GB+（Kleaf/Bazel + 源码/工具链/产物很吃空间） |
| 操作系统 | Windows + WSL2 Ubuntu 24.04，或原生 Linux；WSL 的虚拟磁盘要确保宿主机盘有足够真实空间（不要只看 `df` 虚拟盘） |
| 设备 | 目标 MTK 手机/平板；确保电量充足；尽量有一台备用机或能救砖的渠道 |
| 数据线 | 高质量 USB 数据线（能 ADB 和 fastboot 的线；部分线只能充电） |
| 串口（强烈建议） | 若设备暴露 UART/调试口，准备 USB-TTL（电平匹配 1.8V/3.3V，需查硬件）；没有串口时依赖 pstore/ramoops 与 `console-ramoops` |
| 存储备份 | 额外的移动硬盘或网络盘保存固件、源码压缩包、构建产物、日志、交付包 |
| 救砖准备 | 了解该机型 BROM/Preloader/EDL 进入方式、MTK Client/SP Flash Tool 支持情况、授权验证/DA 文件；至少保留一份可恢复的完整线刷包 |

### 2.2 主机软件与工具（Linux/WSL）

基础工具：

- `git`, `repo`, `curl`, `wget`, `python3`, `pip`, `make`, `gcc`, `clang`, `lld`, `zip/unzip`, `tar`, `cpio`, `lz4`, `zstd`, `xz`, `bzip2`, `gzip`
- `ripgrep (rg)`, `fd/find`, `tree`, `jq`, `file`, `bc`, `diffutils`
- `binutils`（`readelf`, `objdump`, `nm`, `strings`, `objcopy`）与 `llvm` 工具链（`llvm-nm`, `llvm-objdump`, `llvm-readelf`, `llvm-readobj`）
- `dtc`（device tree compiler）、`fdtoverlay`、`fdtget/fdtput`（libfdt 工具）
- `pahole` / `bpftool`（看 BTF/结构体偏移，强烈推荐）
- `avbtool.py`、`unpack_bootimg.py`、`mkbootimg.py`、`mkdtboimg.py`（AOSP 官方 `system/tools/mkbootimg`、`libufdt`、`external/avb`）
- `magiskboot`（或 AK3 自带 `tools/magiskboot`）、`bootimg` 解包工具
- `adb`、`fastboot`（Android platform-tools，版本尽量新）
- `mtkclient` / SP Flash Tool（仅在你明确知道风险并需要救砖时准备；不要在正常流程随意写 preloader）
- `ccache`（可选）
- `gdb`/`lldb`（可选，调试 vmlinux）

构建/移植工具：

- AOSP **repo** 工具、`git` 大仓库配置
- 目标内核版本对应的 **Kleaf/Bazel** 环境（AOSP `kernel/build`）与预置工具链（clang/LLVM、build-tools、rust、dtc、kmod、libufdt、avb、bazel 等；**版本必须匹配源码分支**）
- `pahole`/`dwarves`、`kmod`、`libtinfo`、Python 依赖如 `lz4` 等
- 若要做旧 `.ko` 二进制适配：`llvm-objdump`、`llvm-nm`、`llvm-readelf`、`pahole`、自己写的 ELF 解析/补丁脚本（Python `pyelftools` 可选）

### 2.3 固件输入（从设备/官方 ROM 获取）

务必保存原始文件并计算 SHA-256：

| 文件/信息 | 获取方式 | 用途 |
|---|---|---|
| 完整官方固件/OTA 包 | 官网/小米/OP/其他厂商固件下载 | 最可靠的分区/DT/模块/AVB 来源 |
| `boot.img` | 固件包/设备分区只读 dd/OTA payload | 原厂内核、header、cmdline、ramdisk（如包含） |
| `init_boot.img` | 同上 | Android 13+ 通用 ramdisk |
| `vendor_boot.img` | 同上 | vendor ramdisk、DTB、vendor modules、first-stage 模块 |
| `dtbo.img` | 同上 | 叠加设备树（面板/板型/内存配置） |
| `vbmeta.img` / `vbmeta_system.img` / `vbmeta_vendor.img` | 同上 | AVB、验证启动、chain 公钥 |
| `super.img`（或逻辑分区列表） | 固件包/设备 | system/vendor/product/vendor_dlkm 等 |
| `preloader`/`lk`/`tee` 等分区备份（只读） | 设备分区表+dd（需权限/授权） | 分析启动链、调试、不要轻易改 |
| `/proc/config.gz` 或 boot 内嵌 IKCONFIG | 设备 root 或 `extract-ikconfig` | 原厂内核配置，配置对齐的黄金参考 |
| 实机运行 DT | `adb shell` 下 `/proc/device-tree` / `/sys/firmware/devicetree` 或通过工具抓取 | **最真实的硬件拓扑**（见阶段 1） |
| 静态 DTB/DTBO 解包+DTS 合并 | 固件包 + dtc/fdtoverlay | 与实际运行 DT 对比，定位 overlay/节点差异 |
| 设备 `getprop`/build.prop | 只读采集 | ROM 版本、fingerprint、slot、VINTF、SELinux、Android 版本 |
| 原厂 vendor 模块 | `vendor_boot` ramdisk / `vendor_dlkm` / `system_dlkm` / 设备 `/vendor/lib/modules` | 模块清单、依赖、vermagic、符号/行为对照 |
| 原厂固件文件 | `/vendor/firmware`、`/vendor/firmware_mnt`、`/odm/firmware` 等 | GPU/Modem/TEE/Wi‑Fi/BT/ISP 等固件 |
| 分区表 | `ls -l /dev/block/by-name/`、GPT 分析 | A/B、槽、分区大小、备份/回退 |

### 2.4 源码与参考源码

- **目标内核**：Android Common Kernel（ACK）对应标签/分支（例如 `android17-6.18` 或 `android14-6.6`），以及 Google GKI 预置工具链和 Kleaf 构建定义。
- **原厂/参考 SoC 驱动源码**：
  - 厂商开源发布（如小米 `Xiaomi_Kernel_OpenSource`、OPPO/OnePlus `kernel_device_modules-*`、vivo、Motorola 等）；
  - 其他同 SoC 机型的 `kernel_device_modules-6.1` 参考树（注意：只读参考，不要整文件覆盖，DT 和 board 配置不能照搬别的机型）；
  - MTK 平台通用模块：`drivers/misc/mediatek`、`drivers/gpu/arm/mtXXXX/mali-*`、`drivers/misc/mediatek/performance`、`drivers/misc/mediatek/connectivity`、`drivers/misc/mediatek/imgsys`、`drivers/misc/mediatek/ccci`、`drivers/misc/mediatek/sspm`、`drivers/misc/mediatek/tinysys_scmi`、`drivers/misc/mediatek/swpm` 等（具体目录随平台/厂商版本不同）。
- **board/机型补丁**：目标机型的 DTS、defconfig/fragment、板级驱动、HAL 相关配置、SELinux 策略、根方案（KernelSU/Magisk）等。
- **可配套的用户态/固件**：与目标内核/设备树匹配的 vendor 分区、vendor_boot ramdisk、vendor_dlkm、HAL、固件；如果是跨 Android 大版本，还要注意 VINTF/offline compat。
- **工具与开源资料**：AOSP 文档、GKI/KMI 规则、Kleaf 文档、`mkbootimg`/`avbtool`、内核文档 `Documentation/`。

### 2.5 参考与取证材料

- 原厂完整启动日志（logcat、dmesg、pstore、last_kmsg、串口）；
- 原厂内核 `.config`、原厂 `Module.symvers`（若可从构建得到）、原厂模块导出/导入符号表；
- 原厂外设状态对照（`dumpsys`、sysfs/proc、thermal、cpufreq、power_supply、device-tree、interrupts、gpio/clk/regulator 摘要）；
- 原厂到目标版本的 API 变更记录（`git log`、LWN/KernelNewbies、ACK 合并提交）；
- 记录的设备基线：Build ID、fingerprint、slot、A/B 状态、解锁状态、SELinux 状态、当前 root 方案、屏幕/触控/面板变体（有些机型同一型号有多个面板/触控 IC，DT/驱动要匹配）。

### 2.6 纪律与备份用品

- 源码修改前 **备份原文件** 到固定目录（如 `/home/ubuntu/backups/<项目>-<时间戳>/` 或项目 `_quarantine/`）；
- 每次构建产物、配置、日志、ZIP/镜像哈希全部归档；
- 准备回退镜像（原厂 boot/vendor_boot/dtbo/vbmeta/完整线刷包）；
- **禁止删除任何文件/目录**的团队（例如本项目）只允许移动到隔离目录；任何刷写操作必须经设备所有者明确同意。

---

## 3. 阶段 0：设备、固件、源码、基线四份档案

### 3.1 只读采集设备信息

连接 ADB（root 视需要）后只读执行：

```bash
adb devices -l
adb shell getprop ro.product.device
adb shell getprop ro.product.model
adb shell getprop ro.build.fingerprint
adb shell getprop ro.build.version.release
adb shell getprop ro.build.version.incremental
adb shell getprop ro.boot.slot_suffix
adb shell getprop ro.boot.verifiedbootstate
adb shell getprop ro.boot.veritymode
adb shell getprop ro.boot.bootreason
adb shell uname -a
adb shell cat /proc/version
adb shell cat /sys/kernel/notes > notes.bin   # 可能需 su；Build ID 在 ELF notes 中
adb shell cat /proc/sys/kernel/random/boot_id
adb shell getprop sys.boot_completed
adb shell getenforce
adb shell dumpsys power | head -40
adb shell 'cat /proc/cmdline'
```

获取 `/proc/config.gz`（若有）：

```bash
adb shell 'zcat /proc/config.gz' > stock.config
```

导出运行态 DT（root）：

```bash
# 方式一：从 /proc/device-tree 打包（需要 root）
adb shell 'su -c "cd /proc && tar -cf /data/local/tmp/devicetree.tar device-tree"'
adb pull /data/local/tmp/devicetree.tar .
# 之后用 dtc 反向/直接解析脚本转换为文本；也可以逐节点 cat
# 方式二：很多设备 /sys/firmware/devicetree/base 亦可
adb shell 'su -c "tar -cf /data/local/tmp/fdt.tar -C /sys/firmware/devicetree base"'
```

注：`/proc/device-tree` 是运行态 DT，**优先于**静态 DTS/DTB 作为硬件真相；静态 DTB/DTBO 是启动时合并来源，二者可能不同（如 bootloader 动态修改节点、overlay 叠加、reserved-memory 预留）。

其他只读快照：

```bash
adb shell 'su -c "cat /proc/modules"' > stock.modules
adb shell 'su -c "ls -l /vendor/lib/modules /vendor_dlkm/lib/modules /system/lib/modules 2>/dev/null"' > stock.module_files
adb shell 'su -c "cat /proc/interrupts"' > stock.interrupts
adb shell 'su -c "dmesg"' > stock.dmesg
adb shell 'su -c "logcat -d -b all -v threadtime"' > stock.logcat
adb shell 'su -c "cat /sys/devices/system/cpu/cpu*/cpufreq/scaling_available_frequencies"' > stock.cpufreq
adb shell 'su -c "cat /sys/class/thermal/thermal_zone*/type"' > stock.thermal
adb shell 'su -c "dumpsys SurfaceFlinger --display-id"' > stock.display
```

**注意**：部分 sysfs/debugfs 读取在 MTK 机型上有副作用或会触发 SError/panic（见第 15 节）；只读也要避开可疑节点，具体经验：不要读 `clk/clk_summary`、`pm_genpd_summary` 等会访问未上电硬件寄存器的 debugfs；优先读 `/sys/class/...` 和运行态 DT。

### 3.2 建立“四份档案”

1. **设备档案**：型号、SoC、面板/触控变体、存储、内存、Android/ROM、解锁状态、slot、当前 Boot ID / Build ID、root 方式。
2. **固件档案**：每个原始镜像/分区/模块的路径、大小、SHA-256、来源版本、解包目录、DT 合并结果、AVB 状态、模块清单。
3. **源码档案**：内核基线 commit/tag、设备模块源码版本、工具链版本（`clang --version`）、Kleaf/Bazel 版本、修改过的文件清单与备份位置、每次构建命令与日志路径。
4. **基线档案**：原厂启动时间线、原厂功能/功耗/性能基线（至少一次同环境采样）、已知原厂行为（例如开机动画等待音频、面板亮度交接、充电曲线）。

---

## 4. 阶段 1：固件解包、启动分区、设备树、AVB

### 4.1 解包 boot / init_boot / vendor_boot

推荐使用 AOSP 官方 `unpack_bootimg.py`（记录版本和 SHA-256）：

```bash
python3 unpack_bootimg.py --boot_img boot.img --out boot_unpack
python3 unpack_bootimg.py --boot_img init_boot.img --out init_boot_unpack
python3 unpack_bootimg.py --boot_img vendor_boot.img --out vendor_boot_unpack
```

重点看：

- boot header version（v3/v4）、kernel size、ramdisk size、header_version、kernel load addr、ramdisk load addr、tags addr、cmdline、`os_version`、`header_size`；
- 新 Android 中：`boot` 可能只有 kernel、`init_boot` 才有 generic ramdisk；`vendor_boot` 有 vendor ramdisk + DTB + vendor bootconfig；
- 内核是否 `lz4`/`gzip`/未压缩；legacy 或 lz4 格式（`lz4 -dc` 解压对比）；
- 提取内嵌 config：`scripts/extract-ikconfig` 或 `extract-ikconfig`（很多官方 boot 有 `IKCFG_ST...IKCFG_ED`）。

### 4.2 提取 DTB/DTBO 并合并

处理 dtbo table：

```bash
python3 mkdtboimg.py info dtbo.img
python3 mkdtboimg.py dump dtbo.img -b dtbo_dump
# 或用一位十六进制偏移提取 dtb；工具不同命令略有差异，按 --help
```

- 从 `vendor_boot` 提取 DTB（可能在 vendor ramdisk 或 dtb 段）；
- `dtc -I dtb -O dts -o base.dts base.dtb` 反编译；
- `fdtoverlay -i base.dtb -o merged.dtb overlay1.dtb [overlay2.dtb ...]` 合并 DTBO；
- 用 `dtc -I dtb -O dts merged.dtb` 得到静态合并 DTS；
- **和运行态 DT 对比**：动态节点（reserved-memory、bootargs、panel 选择、phandle 重编号、mblock、display 参数）可能只在运行态出现；静态 DTS 只作为启动打包的输入证据。

注意点：

- DTS 的 `&phandle`、`clocks`、`power-domains`、`supply` 关系可能出现多 cells 或私有属性（如 MTK SMI/EMI/OEM 属性），不要一律当单 phandle。
- `reserved-memory` / `mblock-*` 与内核 `memblock`、`remoteproc`、`pstore/ramoops`、`preloader/lk` 共享内存布局有关，必须与固件/DT 匹配。
- 同一机型可能有多个 panel/触控/相机模组，由 DTBO/misc 分区/硬件 ID 选择；确保你用的是本机真实 variant 的配置。

### 4.3 处理原厂 `.ko` 与模块清单

- 从 vendor_boot ramdisk（first-stage modules）、vendor_dlkm/system_dlkm（second-stage modules）提取所有 `.ko`；
- 记录模块清单：`modules.load`、`modules.dep`、`modules.softdep`、`modules.alias`、`modules.blocklist`；
- 用 `modinfo`/`readelf -n`/`strings` 读每个模块的：
  - `vermagic`（内核版本、SMP/preempt、`modversions`、架构）
  - `depends`
  - 导出符号（`__ksymtab`）与导入符号（`__versions`/`Module.symvers` 对应关系）
  - 是否签名字段（`~Module signature appended~` 等）
- 结论：**旧 vendor 模块不能只改 vermagic 字符串就直接塞进高版本内核**；还涉及 MODVERSIONS CRC、KMI 符号、kCFI、结构体 ABI。正确做法是随高版本内核重新编译，或在明确限制下有条件进行二进制适配（见第 12 节）。

### 4.4 AVB / 验证启动

用 `avbtool.py info_image --image <img>`、`verify_image`、`inspect` 看：

- vbmeta 公钥、算法、flags（是否 `DISABLE_VERITY`/`DISABLE_VERIFICATION`）、rollback index；
- chain partition 指向；
- boot / init_boot / vendor_boot 是否有 embedded vbmeta / hash descriptor；
- 原厂 AVB 描述符与实际镜像长度/hash 是否匹配。

移植时常见策略：

1. **保持原厂 boot header/ramdisk/AVB 兼容**：如果只替换内核且用户已关闭验证或使用第三方引导（如 AK3/Magisk/KernelSU 处理），按设备社区成熟方式操作。
2. **自定义 AVB 密钥**：需要重新签名 vbmeta chain，且刷入对应 vbmeta；注意 A/B、rollback、bootloader 公钥烧录状态（不同厂商实现不同）。
3. **关闭 verity/verification**：设置 `vbmeta` flags，但会降低安全保证，且有些机型仍检查其他分区；必须经过用户明确同意并理解风险。
4. **完整 GKI 拆分**（boot/vendor_boot/init_boot/vbmeta/vendor_dlkm/system_dlkm）：模块多、签名链复杂，必须逐分区验证长度、hash、A/B slot、模块清单。

---

## 5. 阶段 2：源码树、工具链与第一次官方构建

### 5.1 获取正确版本

- 决定目标内核版本/分支：**必须和你的设备/ACL 代码分支一致**（例如 Android 17 / 6.18、Android 16 / 6.12、Android 15 / 6.6、Android 14 / 6.1）。
- 优先用 Google GKI 的 ACK 分支（如 `android17-6.18` / `android14-6.1` / `android15-6.6`），或设备厂商实际发布的内核源码分支。
- 若厂商只公开 Notype/裁剪树，还要找 device modules 源码（可能在独立 repo，如 `kernel_device_modules-6.1`），不要只看根目录名字就以为完整。

### 5.2 Kleaf/Bazel 工具链环境

GKI 内核（5.10+）常见构建是 Kleaf（Bazel）。准备：

- 获取 `kernel/build`（Kleaf）与对应 prebuilts（clang/LLVM、dtc、kmod、avb、rules 等）；
- 固定 `repo manifest`/lockfile；保证所有外部仓库版本与源码匹配；
- 需要的目录结构通常包含：内核源码根（含 `common/`、`kernel/build`、`prebuilts/`、`external/`、`tools/bazel` 等），实际以项目模板为准；
- 网络/代理：大仓库建议提前 `repo sync`/镜像，确保离线构建时 `--repository_disable_download` 可用；
- 磁盘空间：高版本 Kleaf + Clang + 多版本缓存很容易 100–300 GB；WSL 动态 VHDX 要留足宿主机空间。

### 5.3 第一次构建（基线验证）

在改任何代码前，先用官方目标/默认配置完成一次构建，确认：

```bash
# 示例：Kleaf 构建通用 kernel_dist 或 vendor dist 目标
tools/bazel run --config=fast --config=stamp --jobs=8 --lto=none \
  //common:kernel_dist -- --destdir=out/baseline-dist
```

或针对设备厂商封装的目标（以你的项目 `BUILD.bazel` 为准）。记录：

- 构建日志、退出码、耗时；
- `out/<dist>/.config` 的 SHA-256；
- `out/<dist>/Image`、`Image.lz4`、`vmlinux`、`System.map`、`Module.symvers` 的 SHA-256；
- `readelf -n vmlinux` 的 Build ID；
- 工具链版本（clang/LLVM/ld）、Bazel 版本、commit。

如果基线都构建不过，先解决环境/工具链问题，不要急着移植驱动。

---

## 6. 阶段 3：Kleaf / Bazel / 配置系统与缓存纪律

### 6.1 配置体系

Android GKI 内核配置常见由以下组合：

1. 默认 Kconfig；
2. 芯片/平台片段（如 `arch/arm64/configs/<chip>_defconfig`、`Kconfig.ext`、`build.config.*`）；
3. 设备/项目 fragment（例如 `arch/arm64/configs/<device>_gki.fragment`）；
4. Kleaf `defconfig_fragment` 目标（如 `//common:rothko_xxx_defconfigs`），把多个 fragment 组合成一个配置集合；
5. 环境变量/命令行 `--defconfig_fragment=`（易错点：漏传会编出默认 GKI 配置，不包含你的设备/根/驱动选项！）。

通用做法：

- 先在源码里确认你要改的配置**到底是 Kconfig 真实符号，还是 Makefile 里的变量/宏**：
  - 真 Kconfig：`drivers/.../Kconfig` 中的 `config FOO`，`.config` 显示 `CONFIG_FOO=y`；
  - 有些厂商宏只在 `Makefile`/`Kbuild-mtk-custom-env` 里 `CONFIG_XXX := y` 或 `ccflags-y += -DCONFIG_XXX`，不会出现在 `.config`；修改 `Makefile` 后要检查 `.o.cmd` 编译参数是否真正包含 `-D...`；
- 配置变更后，对比 `.config` 与上一版：**确认只有预期的差异**，没有意外丢选项（例如 root 方案隐藏、面板高刷、pstore 布局、安全配置）；
- 不要在没验证的情况下把原厂 `defconfig` 整文件覆盖到 GKI；通常按 Kconfig 兼容性拆成 fragment 才稳定。

### 6.2 缓存与增量构建纪律（高价值经验）

Kleaf/Bazel 缓存是速度生命线，但也会掩盖旧对象/错误配置：

1. **保护热缓存目录**（如 `out/cache/<hash>/common`、Bazel 输出基础）：不要为了“干净”整目录删除/移动 `out/cache`，不要随便 `tools/bazel clean`；一次全量构建可能需要 10–20 分钟。
2. **不要用 `cp -p` 恢复旧文件**：`cp -p` 保留旧 mtime，构建系统可能认为 `.o` 比源文件新，跳过重编，把旧代码静默链接进新内核。
3. **普通编辑直接改文件内容**（更新 mtime）即可；改 `Makefile`/`ccflags` 后确认对应 `.o.cmd` 命令行变化并重编。
4. **配置漂移前置检查**：构建后先看 `.config` SHA 是否符合预期；若 fragment 用错导致配置变化，立即停止而不是把错包交付。
5. **缓存损坏才做最小隔离**：只移动单个问题 hash 子目录到隔离目录（并说明原因），不要动其他有效 hash。
6. **每次构建后二进制验收**：
   - Build ID（`readelf -n vmlinux`）与设备 `/sys/kernel/notes` 一致；
   - `.config` diff 只含预期项；
   - `nm -S` / 符号表对比：新增/变化函数符合本次修改；
   - 关键宏生效检查：`.o.cmd` 中 `-DCONFIG_...` 或源码反汇编；
   - 打包后 AK3/镜像 CRC/哈希/LZ4 回解逐字节一致。

### 6.3 常见配置选型

- **模块 vs 内建（=y vs =m）**：
  - 启动早期必须的（UFS、PMIC、SPMI、clk、pinctrl、console、ramoops、部分显示）通常 =y；
  - 后期外设、可选驱动可 =m（随 ramdisk/vendor_dlkm 加载）；
  - 如果 Android first-stage/Recovery 需要某驱动，务必放对位置/正确模块清单，否则会 `deferred probe` 或启动失败。
- `CONFIG_MODVERSIONS=y` 时模块必须带正确 CRC；`CONFIG_MODULE_SIG_FORCE` 是否开启决定未签名模块是否可加载；高版本 GKI 的 KMI 符号/ABI 列表在 `android/abi_gki_*` 等文件。
- 安全/调试选项：`CONFIG_CFI_CLANG`、`CONFIG_LTO_NONE`、`CONFIG_KASAN`、`CONFIG_UBSAN`、`CONFIG_DEBUG_INFO_BTF`、`CONFIG_PSTORE_RAM` 等会影响性能和调试能力，按阶段启用/关闭。
- 不要堆砌“看起来很强”的选项而不验证：每加一个关键选项，确认它确实被编进去（`.config`、`.cmd`、System.map、dmesg 日志）。

---

## 7. 阶段 4：MTK 驱动分层与移植策略

### 7.1 先把驱动分类，不要一锅端

示意分类（不同 SoC/厂商目录略有差异）：

| 层 | 典型目录/驱动 | 启动优先级 |
|---|---|---|
| CPU/中断/计时 | arch timer、GIC、PSCI（BL31）、SMP、sched clock | P0（最早） |
| 电源与时钟 | SCP/SCPSYS power domains、topckgen/infrasys/pericfg/camsys 等 clk、pinctrl、SPMI、PMIC、regulators | P0 |
| 启动存储与控制台 | UFS（host/phy）、SPMI PMIC、UART/8250_mtk、watchdog、ramoops | P0/P1 |
| 显示 | DRM/KMS、DSI、panel、backlight、AAL/display feature、FOD | P1 |
| 输入 | 触控（Goodix/FocalTech 等）、按键、马达、指纹 | P1 |
| USB/充电 | USB（mtu3/xhci/extcon）、Type-C TCPC、PD manager、charger、battery algo、fuel gauge | P1 |
| 无线连接 | conninfra、WLAN（connac）、BT/WMT、GPS/GNSS | P2 |
| 音频 | ASoC/AFE、DSP/SmartPA、codec、声音路由 | P2 |
| 相机 | CAMSYS/IMGSYS/ISP、sensor I2C/SPI、EEPROM、PDA/AF | P2 |
| GPU | Mali DDK、GED、gpufreq、DVFS、power domains、GPU power model | P2 |
| 安全/虚拟化 | TEE（OP-TEE/MiTEE/Trustonic）、GenieZone、SCMI/SSPM、TZ mailbox、SELinux | P1~P2 |
| 性能调度 | cpufreq/sugov、FPSGO/FBT、task_turbo、core_ctl、cpuqos、metis、thermal、battery throttle | P3 |
| Modem | CCCI、MD 共享内存、RPC、modem boot | P2（功能可后补） |

### 7.2 通用移植方法

对每个模块/驱动组：

1. **确认真实硬件与依赖**：用运行态 DT、`ls /sys/bus/.../devices`、dmesg 里的 probe deferred 栈、interrupts、supply 关系、clocks/pinctrl 节点确认，而不是只看源码注释。
2. **确定源码来源**：
   - 优先 MTK 6.1 设备模块源码/同平台参考源码；
   - 高版本内核已有上游驱动（例如某些 clk/regulator/ufs/i2c/spi/phy），可优先用上游版本再补 MTK 私有节点；
   - 不要整文件覆盖：比对接口/结构体差异，局部移植。
3. **API 变更点**：用 `git log`/上游文档/编译错误逐个改，常见的如：
   - `clk`：`clk_prepare_enable`、`devm_clk_get`、`clk_hw_register`、`of_clk_add_hw_provider`；
   - `pinctrl`：`pinctrl_dev`、`pinmux_ops`、`pinctrl_ops` 签名；
   - `regulator`：`regulator_register`、`regulator_ops`、`of_get_regulator_init_data`；
   - `irq`：`request_threaded_irq`、`irq_set_chip`、`generic_handle_irq`、`irq_chip` 字段变化；
   - `platform_driver`：`remove` 返回值变化（`int`→`void`）、`remove_new`；
   - `timer`：`timer_setup`/`timer_delete_sync`（旧 `init_timer`/`del_timer_sync`）；
   - `shrinker`：6.7+ 变为 `shrinker_alloc()/shrinker_register()/shrinker_free()`、`private_data`；
   - `procfs`：`file_operations` → `proc_ops`；
   - `file_operations`：`read_iter`/`write_iter`、`compat_ioctl`、`llseek`；
   - `drm`：`drm_encoder`/`drm_connector` 初始化、`drm_mode_config_funcs`、`drm_gem_*`、`fbdev` 移除；
   - `usb`：`usb_class_driver`、`usb_driver`、`gadget` API、`xhci` 平台数据；
   - `mm`：`vm_flags`、`vmf_insert_pfn_prot`、`remap_pfn_range`、`memremap`（注意保留内存 ReadX 映射 flag 语义）；
   - `sched`/cpufreq：`freq_qos`、`cpufreq_driver`、`sched_setaffinity`/`set_cpus_allowed_ptr`、`android_vh_*` hooks；
   - `workqueue`：`alloc_workqueue` 宏变化、`WQ_UNBOUND`/`WQ_HIGHPRI`；
   - `devfreq`/`opp`：`dev_pm_opp_*`、`devfreq_dev_profile`、`devfreq_add_device`；
   - `kthread`：`kthread_create_worker`/`kthread_run`、`kthread_stop`、`schedule_work`。
4. **数据类型/打印/格式**：`%p`/`%px`/`%pK`、`%*phN`、`%tu` 等，高版本可能触发哈希/警告或编译错误。
5. **厂商私有依赖**：大量 MTK 模块通过 `EXPORT_SYMBOL`、`*_fp` 函数指针、`mtk_*` 公共 API 互相引用；必须确保符号定义/导出/初始化顺序都在新树中，必要时补一个最小真实实现，不要只返回成功/假数据。
6. **静态检查与第一轮编译**：每次改少量文件就编译，避免 100 个文件一起炸；用 `make`/Kleaf 编译单个目标或整核，结合 `.cmd` 看真实编译命令行。

### 7.3 高版本 GKI + 厂商源码的常见坑

- **目录存在 ≠ 配置生效**：Makefile 里的 `ifeq ($(CONFIG_XXX),y)` 可能因变量不是 Kconfig 符号而永远不命中；用编译后的 `.o/.cmd/System.map` 验证。
- **in-tree vs out-of-tree两者的 Makefile 不一致**：厂商 OOT 构建构建了某个功能（如某些 `CONFIG_... := y` 或 `-D` 宏），in-tree 的 `Makefile` 分支漏掉；**逐项对比厂商 OOT 块与 in-tree 块**，并用编译器参数/符号/反汇编验证。
- **模块构建/加载顺序**：`vendor_boot` first-stage modules 与 `vendor_dlkm` second-stage 要按 `modules.load`/依赖图加载；漏一个会导致连锁 `-517 deferred`。
- **静态密钥/固件签名/安全启动**：不要想当然绕过；先保持原厂安全配置（SELinux、TEE、AVB、SMMU、IOMMU、memory protection），除非明确知道风险且用户同意。
- **硬件寄存器/共享内存不能猜**：必须从原厂源码/DT/反汇编/实机日志确认地址、bit、时序；尤其是 PMIC/充电/GPU/显示/存储，写错可能变砖/烧硬件。

---

## 8. 阶段 5：最小启动闭环（bring-up 顺序）

### 8.1 第 0 步：验证打包链路（不动手机）

- 用原厂 `boot.img` + 你新编的 `Image`/`Image.lz4` 按原格式重打包（`magiskboot`/`mkbootimg`/AK3），不刷机；
- 解包检查：kernel 替换是否逐字节等于你的 `Image.lz4`；其他组件（ramdisk、dtb、second、recovery_dtbo、avb footer）是否保留原样；
- 确认 boot header、cmdline、slot 不变；
- 生成离线校验报告（sha256、CRC）。

### 8.2 第 1 步：早期日志可见

目标是能看到内核从 `start_kernel` 到 `init` 的日志。手段：

- **pstore/ramoops**（不必刷串口，崩溃后能读）：确认设备 DT / cmdline 的 `ramoops` 保留内存与 `pstore/ram.c` 匹配（`ramoops.mem_address`/`mem_size`/`pmsg_size`/`console_size`），高版本与新内核需正确配置 `CONFIG_PSTORE_RAM`、`CONFIG_PSTORE_CONSOLE`、`CONFIG_PSTORE_PMSG`、`CONFIG_PSTORE_FTRACE` 等（不同版本选项名可能变）。
- **串口**（若有）：`console=ttyS0`/`ttynull`/`bootopt` 关系要看 cmdline；MTK 有 `mtk_printk_ctrl.disable_uart=1` 等参数，DT 有 uart 节点不代表一定输出。
- **ramoops 读取**：重启后 `/sys/fs/pstore/console-ramoops-0`、`pmsg-ramoops-0`；也可在 WSL 用解包工具分析保留内存 dump（需要地址/格式正确）。
- **注意**：ramoops 可能保留的是**上一次**启动/崩溃前的旧日志；必须结合 boot ID/时间/Build ID 判断，不要误把旧日志当本次启动。

典型早期失败：CTA/earlycon 地址错、PSCI 不通、GIC/timer 中断不通、时钟未开、console 没输出、SMP 起不来、power domain/PMIC I2C/SPMI 失败。逐项对照原厂 DT/驱动/日志。

### 8.3 第 2 步：CPU、中断、timer、PSCI

- ARM64 通用启动（entry/SMP/PSCI/GIC/arch timer）通常来自 GKI；MTK 平台有自己的 CPU 启动/电源/时钟初始化。
- 检查：`CPU_ON` 是否被 BL31 接受、secondary CPU 是否 online、`/proc/cpuinfo`、GIC distributor/redistributor 初始化、timer 中断。
- 高版本新特性/配置可能引入新行为（如 `CONFIG_ARM64_` 相关、`CPU_PM`、`PSCI` 版本、`MTE`、`KASAN` 等），以实际报错/DT 为准。
- 模块/电源：`SCPSYS`（MTK 电源域控制器）、VCP（video co-processor? 视平台）/SPM/SCMI 顺序；`deferred probe` 是正常现象，但要追最终为什么没 probe 成功（依赖 provider 缺失/时钟/regulator/IRQ/固件）。

### 8.4 第 3 步：时钟、pinctrl、SPMI/PMIC、regulator、UFS

必须按依赖树：

1. `pinctrl`（GPIO/IOCFG/EINT）→ 2. `SPMI`（PMIF）→ 3. PMIC MFD（MT6363/MT6373/MT6316/MT6685/MT6368/MT6681 等，视平台）→ 4. regulators（CPU/GPU/UFS/面板/DDR 等）→ 5. `SCPSYS` 电源域 → 6. `UFS`（PHY+host+clock+reset+regulator）→ 7. 根文件系统挂载。

关键排错：

- 看 `dmesg | grep -i deferred`、`/sys/kernel/debug/devices_deferred`（如果存在）；解析每个 `-517/-ENODEV/-EPROBE_DEFER` 的 provider 缺失项；
- 检查实际运行 DT 的 `clocks`、`clock-names`、`power-domains`、`supply`、`pinctrl-*`、`interrupts` 是否与驱动期望一致；
- 高版本 `clk`/`regulator`/`pinctrl` 框架 API 变化时，不要修改硬件约束来“凑”成功；必须让 provider/consumer 真正绑定；
- UFS 启动失败常见：PHY 时钟/复位/供电缺失、`ufshcd` 初始化被 cmdline `initcall_blacklist=ufshcd_core_init` 跳过（检查实际 cmdline！）、UFS 驱动被构建为模块但没进 first-stage ramdisk、UFS 电源/regulator 依赖未就绪。

### 8.5 第 4 步：init / rootfs / SELinux / 根方案

- 挂载 `system`/`vendor`/`product`/`vendor_dlkm` 等需要在 first-stage init 完成，依赖内核 `dm-verity`、`f2fs`/`ext4`、`erofs`、`dm`、`blk` 等配置与 cmdline/DT；
- 检查 `ro.boot.verifiedbootstate`、`androidboot.vbmeta.*`；SELinux 策略通常在 vendor ramdisk/root；
- 根方案（KernelSU/Magisk）是独立层：其内核补丁/模块/驱动挂接要与新内核 ABI 对齐；若需要隐藏 root/自定义 SELinux，配合自己的安全/合规要求；
- 不要用 `initcall_blacklist`/`selinux=0`/`enforcing=0` 作为长期修复；它们只适合排错，且很多高版本 `CONFIG_SECURITY_SELINUX_BOOTPARAM` 甚至未开，改 cmdline 不生效。

---

## 9. 阶段 6：显示、触控、USB、充电、存储、外设逐项 bring-up

### 9.1 显示（最影响体验，也最容易踩坑）

关键名词：DRM/KMS、CRTC、DDP、DSI、DSC、panel driver、AAL（环境光自适应）、CSC/背光、LK handoff、FOD（屏下指纹）、高刷/LTPO、刷新率切换。

移植原则：

- **运行态 DT 是 panel 参数/选择的真相**（可能有多个 panel 配置、`panel-n12-*` 之类的 panel 驱动名）；
- boot loader（LK）会先显示第一屏（logo）并把 framebuffer/背光交接给内核（`LK handoff`），内核第一帧/背光交接必须与 LK 语义一致：
  - 背光初始值/亮度保留：Android Framework 首次提交画面不一定带亮度，若内核把背光写成 0，可能造成“第一屏后黑屏数秒”；
  - 但“是否黑屏/何时亮第二屏”还取决于用户态 BootAnimation（例如等待 `media.audio_policy`/`activity` 服务、boot audio 开关），不要把所有黑屏都归因内核；
- **不要凭经验读 debugfs 显示/时钟寄存器**：某些节点（如 `clk_summary`、`pm_genpd_summary`）会读未上电寄存器触发 SError/panic；只读 sysfs/proc/DT 与正常日志；
- 高版本 DRM 变化大（`drm_connector`/`drm_panel`/`drm_bridge`/`fbdev` 配置、原子更新、fence 等），逐驱动适配；
- 使用 `dmesg` 中 `mtk_set_first_config`、DSI poweron/poweroff、scanout present、背光 `Set lcd-backlight` 等时间线判断“显示链路是否正常”；
- 高刷/模式表、DSC 压缩、面板电压/时序：严格保持原厂红线，除非有完整硬件证据和单因素回归。

### 9.2 触控（Touch）

- 先确认实际触控 IC：同机型可能用不同供应商（例如 FocalTech FT3683 / Goodix Berlin 等），由 DT/panel/固件决定；**不要假设所有设备都用同一驱动**。
- 触控驱动需要：SPI/I2C 总线配置、reset/AVDD/iovdd GPIO/regulator、pinctrl、中断 GPIO/IRQ、输入子系统、报告协议（坐标/压力/触点）、休眠/唤醒、FOD/AOD、游戏/充电模式、固件/配置更新（如果原厂支持）。
- 排错：
  - `dmesg` 看 probe、chip ID 读取、firmware load 是否成功；
  - `/proc/interrupts` 看 IRQ 计数是否增长；
  - 检查触控 IRQ 线程/调度优先级（实时线程可降低延迟，但不要影响系统）；
  - 触控失效时用 `getevent`/内核 input 日志判断是硬件未初始化、坐标错误还是输入 HAL 问题；
  - 不要伪造触摸数据；若某个 variant 未实装，不要硬绑驱动。

### 9.3 USB / Type-C / 充电 / 电池

- USB：DWC3/MTU3（控制器）、XHCI（host）、extcon/Type-C（角色切换）、TCPC、PD manager、VBUS/ID 检测、角色切换（device/host/OTG）。
- 充电：charger IC（如 MT6375/MT6379/SC858x 等）、PD/PP 协议（PPS/APDO）、battery algorithm、fuel gauge（BMS/电量计）、JEITA/温度/电流限值、过压/过流保护、双泵（双电荷泵）时序。
- 原则：
  - **保护/限流/过压/温控逻辑不要随意关闭或绕过**；不要写未知寄存器“试试看”；
  - 充电协议必须按实测供电/适配器/电池温度/电量来验证；不同 ROM/头可能走不同路径；
  - 检查 `power_supply` class 节点（`status`、`charge_type`、`voltage_now`、`current_now`、`online`、`capacity`）、充电日志与 PD 状态；
  - 插拔、关机充电、重启充电、双泵切换、边充边用、热保护都要分别测。

### 9.4 存储/UFS、文件系统、加密

- UFS host/PHY 驱动、`ufshcd` 核心、时钟/电源/复位、inline encryption、FBE/F2FS、dm-verity、dm-default-key 等；
- 高版本块层/文件系统 API 改动大；保证内核配置满足 Android `fstab`/`init` 需求；
- `fstab`/vendor ramdisk 决定挂载；启动失败时检查 `first_stage_mount`、`dm-verity`、`erofs`/`f2fs` 是否内建或模块已加载。

---

## 10. 阶段 7：无线、音频、相机、GPU、传感器、TEE、Modem

### 10.1 Wi‑Fi / BT / GPS（MTK conninfra）

- MTK 无线连接通常由 `conninfra`（总线/电源/时钟/固件加载）+ `WLAN`（connac3x 等）+ `BT`（WMT）+ `GPS/GNSS` 组成；固件、NVRAM、MAC 地址、校准数据在 vendor 分区。
- 关键依赖：PCIe/时钟/电源/PMIC/GPIO/固件文件、`nvram` 分区、`btmtk` tty/串口、WMT 下载协议、SELinux 标签；
- 验证：
  - `dmesg` 中 conninfra/WMT/WLAN probe 与 firmware 下载日志；
  - `ip link`、`iw dev`、`dumpsys wifi`、扫描/连接/吞吐；
  - 休眠/唤醒后重连（Wi‑Fi 断流是常见高版本回归）；
  - 蓝牙开关/扫描/配对/音频、GPS 定位。
- 切勿只加几个 DT 节点就认为连通；驱动/固件/校准/SELinux/电源域缺一不可。

### 10.2 音频

- MTK ASoC: AFE/PCM、DSP/SCP/ADSP、codec（MT6681 等）、Smart PA（aw882xx/aw869xx 等）、音频路由、耳机/Type-C/蓝牙音频、通话（Modem voice）。
- 验证不同通路：外放、听筒、有线耳机/USB-C 耳机、蓝牙 A2DP、录音、通话、低延迟/游戏音效；
- 关注 DMA/内存/时钟/regulator/GPIO 引脚切换、suspend/resume、音频路由状态。

### 10.3 相机

- MTK 相机栈非常庞大：imgsensor（sensor 驱动，I2C/SPI、regulator、clk、reset）、EEPROM、SENINF/CSI、CAMSYS/ISP/IMGSYS/CCU/DPE/PDA/AF、flash/torch；
- 高版本 V4L2/media controller 变化多；
- 遵循实际运行 DT 的供电链、GPIO、时钟、IRQ、probe 顺序；先验证单个 sensor 识别/预览，再逐个摄像头/功能（AF/闪光灯/HDR/录像/前摄）验证；
- 不要用“固定返回成功”掩盖缺驱动；
- 注意 ISP/电源/热/功耗与内存（CMA/IOMMU/SMMU）依赖。

### 10.4 GPU（Mali / MTK GED / gpufreq / DVFS）

MTK GPU 通常由以下组件构成：

- ARM Mali DDK（`mali_kbase`，平台目录如 `drivers/gpu/arm/mtXXXX/mali-rXXpX/...`）
- MTK 平台适配层：`mtk_platform_common`、DVFS governor、thermal、power model、PMU/mfg counter、memory group manager（mGMM）、SLC/GPU_BM2、GED（GPU event dispatcher）、gpufreq/GPUEB
- 电源/时钟/regulator/thermal/devfreq/freq_qos

常见移植陷阱：

- **OOT 构建与 in-tree Makefile 分支不一致**：厂商 OOT 的 `Makefile` 中会 `CONFIG_MALI_MTK_* := y` 或设置 `-DCONFIG_...`，in-tree 分支可能漏掉。逐项对比：
  - `MALI_MTK_*` 平台特性（DVFS/DEVFREQ/thermal/KTHREAD_ENHANCE/GPU_BM_2/MGMM/SWPM/PMU/LP4/CPB128 等）
  - 用 `.cmd` 检查 `-DCONFIG_...`，用 `System.map`/反汇编检查函数是否在
  - 不要只看 `.config`：有些 `CONFIG_MALI_*` 不是 Kconfig 符号，而是 Makefile 变量/宏
- GPU 频率/电源状态不走或只显示某频率：检查 DVFS/DEVFREQ 的注册关系、GED DVFS 回调、power domain 状态、DCS/core mask、OPP table、thermal limit、magic 默认档位；
- GPU 功耗模型/SWPM/LTR/PMU：确认 vendor `mtk-swpm.ko` 等外部模块是否真的加载（高版本内核往往无法加载 6.1 vermagic 模块），要么把源码移植成内建驱动，要么实现等价的内核侧链路；不要只看 config 宏以为生效；
- GPU 内存/带宽：IOMMU/SMMU、CMA、mGMM、SLC、dma-buf 等联动；
- 性能用真实帧率/频率/温度/功耗验证，不靠“开关数量”判断。

### 10.5 传感器（SCP/SensorHub）、TEE、Modem

- **SensorHub/SCP**：MTK 传感器通常由 SCP 固件 + 主机侧 mailbox/SCMI/IPI + kernel driver；需要匹配的 SCP 固件与 DT、Tinysys mbox、SCMI 0x80 协议、`compatible`、shared memory。
- **TEE**：OP-TEE/MiTEE/Trustonic/GenieZone 等；需要 BL31/ATF、FF-A/SCMI/SMC 通道、共享内存、TEE supplicant、TA、RPMB、SELinux；不同平台/代际差别极大。安全相关功能（KeyMint、Gatekeeper、FOD、DRM、支付）都可能依赖它，排错优先看 TEE 启动日志/RPC/共享内存/固件。
- **Modem/CCCI**：MD 镜像、CCCI 共享内存/邮箱、RPC、电源、SIM、基带校准；通常不修 modem 也能开机，但通话/数据需要；先保证 boot/通信不 panic，再逐项修复。

---

## 11. 阶段 8：调度、性能、温控、电池、低功耗与高版本新特性

### 11.1 CPU 调频与调度

- cpufreq 驱动（MTK `mediatek-cpufreq-hw`/`cpufreq-hw` 等）、OPP/capacity、schedutil/sugov_ext；
- 三簇/多簇 topology、capacity、频率表必须有真实 OPP/DT 支持；
- 不要盲目把频率锁最高：影响功耗/温度/稳定性。

### 11.2 MTK 调度扩展（可选但原厂通常有）

例如 FPSGO/FBT、task_turbo、core_ctl、cpuqos、metis（小米）等，背后通常依赖：

- vendor hooks（`android_vh_*`/`android_rvh_*`）与 tracepoints；
- `task_struct` 的 OEM 数据槽（`android_oem_data1`/`android_vendor_data1`）及 GKI 布局；
- freq_qos/uclamp/futex/rwsem/rtmutex/binder hooks；
- sysfs/proc 接口与用户态 HAL 的 ABI。

移植原则：

- 先确认 hook 是否存在并在内核中被调用（`include/trace/hooks/*.h`、`kernel/sched/*`、`kernel/locking/*`、`binder.c`）；
- 按原厂行为实现真实功能，不要留空 `return 0` 冒充成功；
- 锁定/RCU/中断上下文安全：hook 可能在自旋锁/关中断/RCU 内被调用，不能睡眠/分配大内存；使用 spinlock、`cmpxchg`、`get/put_task_struct`（注意 RCU）、限长表、延迟工作；
- 对内核热路径的钩子要有快速路径（默认关闭/无任务匹配时快速 return），否则性能/功耗反而倒退；
- 不要随意修改核心调度器语义去“兼容”某个模块；优先在驱动侧通过已有 hook/API 实现。

### 11.3 温控、热管理、电池保护

- 检查 DT thermal zones、trips、cooling devices、thermal governor、MTK thermal 驱动、CPU/GPU/charger/battery 温控；
- 高版本 `thermal` 框架变化、`thermal_zone_device_ops`、binding 参数等；
- 电池：JEITA、温度/电流/电压限制、充电 IC 保护、fuel gauge（电量计校准）。**保护逻辑优先，不要为了“充电快”关闭过压/过流/过温保护。**
- 限频保护（低电量/过流/温控）应该有真实消费者（CPU/GPU/MD 等）；只注册 producer 或只写节点而无消费者不算修好。

### 11.4 待机/低功耗

- 先分清：屏幕灭（Doze/AOD）≠ 系统 suspend（s2idle/deep sleep）；有的 ROM 默认常亮 AOD、音频、充电/USB、wake lock 会阻止 suspend；
- 排查工具：
  - `/sys/power/mem_sleep`、`/sys/power/suspend_stats/*`、`/sys/kernel/debug/wakeup_sources`（若开启且安全）；
  - Android `dumpsys power`（mWakefulness、mWakeLockSummary、mHoldingDisplaySuspendBlocker、Wake Locks）；
  - MTK `/proc/mtk_lpm/...`、`spm_sleep_count`、`system_stat`；
  - `dmesg` 中 `PM: suspend entry/exit`、PSCI idle 统计等。
- 常见误判：`stateN/usage=0` 不代表没有进入 suspend（要查具体 s2idle 子节点/计数）；AOD/音乐/fingerprint wakelock 会阻止 suspend；USB 线供电也会改变行为；
- 深睡相关调试**禁止**对 PSCI/idle 底层做危险的 kprobe/ftrace 注入（栈保护/递归/panic 风险），优先加安全的内核源码级限频日志；不要随意读未上电 clk/PM debugfs。

---

## 12. 阶段 9：旧版本预编译 .ko 的二进制适配（有条件使用）

> 适用场景：厂商只给二进制 `.ko`（没有源码），或第三方模块需要在你的新内核上跑。先强调：**正确路线永远是拿到源码用目标内核重新编译**；二进制适配只适合无法重编、且你有足够时间验证/承担风险的场景。

### 12.1 为什么不能“只改 vermagic”

高版本内核与旧 `ko` 的兼容障碍至少有：

1. **vermagic**：内核版本/ABI/`MODVERSIONS`/`SMP`/`preempt` 等；
2. **符号导出与 CRC**：`CONFIG_MODVERSIONS=y` 时，每个导入符号都带 CRC（`__versions`），新内核的 `Module.symvers` CRC 变了就拒绝加载；
3. **KMI 白名单**：GKI 只保留有限稳定导出符号；旧模块可能导入非 KMI 符号或私有符号；
4. **CFI / KCFI**：间接调用函数有类型哈希，模块入口/回调类型不匹配会 panic（例如 `init_module expected type`）；
5. **结构体布局/偏移**：`task_struct`、`cred`、`mm_struct`、文件/锁/网络结构等随内核变化；模块里硬编码偏移会踩错内存导致 Data Abort/panic；
6. **API 行为变化**：即使函数名/CRC 一样，语义/锁要求/返回值可能变了；
7. **写死地址/寄存器/DT 差异**：设备硬件/DT 变了模块也可能不工作；
8. **签名**：厂商/MODULE_SIG_FORCE、module signature 校验。

### 12.2 通用分析与适配流程

1. **取证**：拿到原 `.ko`，记录文件哈希、ELF 架构、`vermagic`、`depends`、导出符号（`__ksymtab`）、导入符号+CRC（`__versions`）、section 布局、是否有 DWARF/debug info、是否 kCFI 插桩（`.kcfi_traps`/函数前缀 type id）。
2. **建立目标内核基线**：目标 `vmlinux`、`System.map`、`Module.symvers`、BTF（`vmlinux` 的 `.BTF` 或 `vmlinux_btf`）、目标内核配置；确认哪些符号导出、CRC 是否匹配。
3. **符号级适配**：
   - 缺失/改名符号：用内核导出表/源码找替代；如果只是兼容层符号，可以写一个小的 `compat.ko`（用目标 clang 编译，导出 `rtk_*` 等兼容符号）转接；但必须保持语义；
   - CRC 变化：重新编译模块最稳；无法重编时，只有当你**完全确认**对应 kernel 函数/结构 ABI 未变的前提下，才考虑改模块 `__versions` CRC（高风险的，不推荐新手）；
   - 结构体偏移：用目标 BTF/pahole 对比旧模块的偏移（如 `task_struct` 的 `cred/real_cred/pid/tgid/flags/thread_pid/usage/stack_canary` 等），逐一修正指令里的立即数/偏移；`current` 获取方式变化（例如 ARM64 由 `sp_el0` 改为 `tpidrro_el0`，`mrs` 指令需替换）；栈 canary 偏移/`current->stack_canary` 等要同步；不要靠猜，逐条列出并写测试；
   - CFI/KCFI：给目标 clang 编译 probe 获取目标间接函数 type hash，或重新编译模块；二进制补函数入口前缀需非常谨慎，保持 hash 与调用方匹配；错误会直接 CFI panic；
   - 内联 hook/重复加载：如果模块使用 inline hook/隐藏模块，重复 insmod 可能叠加 hook 崩溃；需要防重复加载或模块可见性检测；
   - 模块初始化/卸载：workqueue/kthread/定时器/内存释放要匹配新内核 API 语义。
4. **静态验证**：`readelf`/`llvm-objdump`/`llvm-nm` 检查；在 WSL 用目标工具链编译小测试或 compat 模块；核对所有未定义符号在 `vmlinux`/`Module.symvers`/兼容模块中存在且 CRC 匹配（如果启用 MODVERSIONS）。
5. **真机验证**：经用户明确同意后，先备份、准备回退；单步加载（`insmod`/`finit_module`），每次只测一个功能；准备 pstore 抓崩溃；若 panic，分析 console/pstore 并回退；不要自动批量加载。
6. **合规提示**：第三方/闭源驱动的二进制修改可能涉及许可/授权/安全；只在你有权限的设备/软件上操作，不要绕过 DRM/签名用于非法用途。

---

## 13. 阶段 10：内核镜像打包、AVB、刷机与回退

### 13.1 AnyKernel3（AK3）方式

常见用于“只换内核、保留原 ramdisk/vendor_boot/DT”的机型：

- AK3 包本质是一个 zip，包含：
  - `Image.lz4`（或 `Image.gz` 等，取决于设备内核压缩格式）；
  - `anykernel.sh`（设备检查、块设备、安装脚本）；
  - `META-INF/com/google/android/update-binary`、`updater-script`；
  - `tools/ak3-core.sh`、`busybox`、`magiskboot` 等；
- 典型流程：
  1. 用官方 `mkbootimg`/`magiskboot` 解包原 boot，只替换 kernel；
  2. 或直接打包 AK3，让安装器在设备上替换 boot 内核并保留 ramdisk/dtb（具体看 `anykernel.sh`）；
  3. 校验：ZIP 条目数、CRC、`Image.lz4` 与 `Image` 一致性、`anykernel.sh` 语法（`sh -n`）、哈希；
  4. 交付前记录 Build ID 与校验值。
- 注意事项：
  - boot header v4 / ramdisk 位置（boot vs init_boot）因 Android 版本/设备而异；
  - A/B slot 必须选活动槽或明确指定；不要刷到错误槽；
  - 若 AK3 解包/重打包后 `vendor_boot`/dtbo 涉及 DT，确保未被破坏。

### 13.2 GKI 拆分多分区

当设备/内核采用 boot + vendor_boot + init_boot + vendor_dlkm + system_dlkm 拆分：

- `boot`：只含 kernel（+ 旧 ramdisk 如有）；
- `init_boot`：generic ramdisk（Android 13+）；
- `vendor_boot`：vendor ramdisk（first-stage modules）+ DTB + vendor bootconfig；
- `vendor_dlkm`/`system_dlkm`：模块 erofs 镜像；
- `dtbo`：设备树 overlay；
- `vbmeta` 系列：AVB chain。

打包必须保持 header/AVB 描述符/长度/对齐/签名一致；改任何分区后要重新生成对应 vbmeta hash/signature（或按设备方案关闭验证）。**这是高版本移植最容易卡住的工程问题之一。**

### 13.3 刷机前/中/后纪律

- 只读备份当前活动槽所有将被改动的分区（boot/vendor_boot/dtbo/vbmeta/vendor_dlkm 等）；
- 先确认 `fastboot`/设备解锁/驱动/线缆正常；
- 刷写前记录原 slot、Build ID、fingerprint；
- 用户明确同意后再刷；刷后先验证能进 bootloader/fastboot、能进系统、能 ADB；
- 保留回退方案：原镜像/线刷包/MTK BROM 工具；
- 不要同时改多个不相关变量（内核+DT+AVB+root），出问题分不清因果。

---

## 14. 阶段 11：验证、基准测试、调优与故障定位

### 14.1 分层验收

| 层级 | 验收项 | 记录方式 |
|---|---|---|
| 构建 | 编译成功、无新增 error/warning（Werror）、Build ID、config diff、符号/反汇编、ZIP CRC | 日志、SHA256 表 |
| 启动 | 能进 bootloader、内核早期日志、pstore 无 panic、能到 Android、ADB、桌面 | dmesg/pstore/logcat/截图/状态 |
| 基础外设 | 显示/亮度/刷新率、触控、按键、USB、充电、电量、存储、振动 | 逐项操作 + 日志 |
| 高级外设 | Wi‑Fi/BT/GPS、音频各通路、相机各镜头、传感器、TEE、Modem、NFC | 逐项实测 |
| 性能/功耗 | 开机时间、应用启动、游戏帧率、GPU 频率/负载、CPU 驻留、温度、充电速度、待机掉电 | 同场景 A/B，原厂 vs 移植 |
| 稳定性 | 反复重启、充电/游戏/相机/待机/连接切换、长时间跑、pstore 复查 | 次数、复现率、日志 |

### 14.2 原厂 vs 移植对照方法

- 固定同一 ROM/固件/用户数据/设置/环境（同一充电器、同温度、同应用版本、同屏亮度）；
- 同一指标多轮采样，不是“看一次日志”；
- 对每个差异用“是否本次修改引起”单因素验证（临时回退/开关单驱动/对比同配置另一版本）；
- 记录基线，不要凭印象优化；
- 性能优化可能是无底洞：先解决功能/稳定性，再调性能；关注实际收益（帧率、响应、功耗），不要只打开特性开关。

### 14.3 pstore / 黑盒分析

- Android pstore 通常 `/sys/fs/pstore/console-ramoops-0`、`pmsg-ramoops-0`、`dmesg-ramoops-0`；
- 取回方法：

```bash
adb shell 'su -c "ls -l /sys/fs/pstore/"'
adb shell 'su -c "cat /sys/fs/pstore/console-ramoops-0"' > console-ramoops.txt
adb shell 'su -c "cat /sys/fs/pstore/pmsg-ramoops-0"' > pmsg-ramoops.txt
```

- 如果 pstore 里有多个文件/滚动索引 `dmesg-ramoops-N`，要按 `Rec`/时间戳合并；
- `pmsg` 包含用户态 last kmsg 标签（`c`/`p`/`u` 等）；不同 Android 版本格式可能不同（legacy pmsg layout 需匹配 `CONFIG_ROTHKO_PSTORE_LEGACY_PMSG_LAYOUT` 之类选型）；
- 分析 panic：找 `Kernel panic`、`Unable to handle kernel ...`、`SError`、`CFI`、`Oops`、`BUG:`、`watchdog`、`PC is at ...`、调用栈、模块列表、寄存器、`Modules linked in`；
- 注意 pstore 可能是**旧一轮**的（结合 boot ID/时间/uptime/上次关机日志判断）；环形缓冲可能只剩尾部，不能看到完整启动。

### 14.4 高版本移植常见定位工具

- `dmesg -w`/`logcat -b all -v threadtime`（注意大日志会冲刷环形缓冲，先采集后分析）；
- `readelf -n vmlinux`/`/sys/kernel/notes` Build ID；
- `nm -S --size-sort vmlinux`/`System.map`、`Module.symvers`；
- `pahole -C task_struct vmlinux`/`bpftool btf dump file /sys/kernel/btf/vmlinux format c`；
- `llvm-objdump -d --disassemble-symbols=函数 vmlinux`/`.o`；
- `.cmd` 文件查看真实编译命令（是否带 `-DCONFIG_...`、`-I`、`-Werror`）；
- `git diff`/`git status` 保证只改预期文件；
- `adb shell dumpsys ...`、`/sys/class/...`、`/proc/...`（避开危险 debugfs）。

---

## 15. 常见故障决策树与真实踩坑案例

### 15.1 启动无日志/不开机

1. **确认 Baking**：刷的是不是新 Build ID？是否进对了 slot？是否被 bootloader 拒绝/回退？
2. **看 pstore/串口**：有没有进入内核？kernel panic / SError / CFI / watchdog / LK 阶段失败？
3. **按阶段判断**：
   - preloader/LK 之前：固件/刷写/分区问题；不要乱改 preloader；
   - 进内核但无 console：cmdline/console/earlycon/串口 disable 参数；
   - CPU/中断/timer：PSCI/GIC/arch timer/时钟；
   - 存储/rootfs：UFS/PHY/regulator/时钟/文件系统/dm-verity/fstab；
   - init：SELinux/根方案/模块加载/ramdisk 配置。

### 15.2 开机第一屏后黑屏、第二屏才亮

这个现象可能有多种根因（真实案例）：

- **用户态 BootAnimation 等音频策略**：首个画面后 SurfaceFlinger 初始化、BootAnimation 等待 `media.audio_policy`（audioserver 又等 `activity` 服务），第一帧被推迟 4 秒； 
  - 若 `persist.sys.boot_audio.enabled=0`（用户关闭开机声音），BootAnimation 通常不等音频，第一帧很快；
  - 若为 `1`，会多等音频策略数秒；有的系统设置/属性可能显示与实际不一致，需要用 `settings get system boot_audio`/`getprop persist.sys.boot_audio.enabled` 核实；
- **内核/显示亮度交接**：LK 首屏亮度交接、Android 首次提交画面未指定亮度、AAL 把亮度拉 0、DSI poweroff/on 时序；如果提前的 DSI poweroff/on 清掉首屏亮度，就会在等应用/音频的几秒里黑屏；
- **面板/DSI 初始化失败或 ESD**：dmesg 看 DSI poweron、scanout、背光写入、ESD 恢复；
- **SurfaceFlinger/HWC 崩溃**：logcat 查 SIGSEGV/ABRT、tombstone、`/sys/fs/pstore`、看是否是驱动 ABI/内存问题；
- **固件/DT variant 不匹配**：面板/触控 IC 不同、DC 调光、DSC 参数错误。

排查顺序：先区分“内核黑屏/背光 0”还是“用户态没出首帧”；对照好的构建/原厂同指标；不要一看到黑屏就调 display 驱动。

### 15.3 第二屏（Android 启动阶段）才 Oops/重启

- 常见于触控/显示/传感器/网络驱动在初始化较晚（late_initcall/worker）或用户态打开节点时触发空指针/越界；
- 对比第二屏阶段新增功能的驱动，读 pstore `console-ramoops` 或串口，找 `Oops`/`BUG`/`UBSAN`/`KFENCE`/`CFI`/`Unable to handle`；
- 检查 `palm_sensor`/input 回调空指针、firmware load 失败、用户态接口 ioctl 未实现/越界、复位/中断未就绪；
- 修复必须精确，不要用“屏蔽节点/返回成功”掩盖。

### 15.4 GPU 异常（频率/功耗/状态）

- 只看 `current_freqency` 一个节点不够，需要同时看：
  - GPU OPP/table、DVFS/DEVFREQ 状态、GED HAL 节点；
  - `gpu_power_state`/utilization；
  - 内核 `.cmd` 编译宏与 Makefile 分支、`System.map` 是否有对应函数；
  - 是否只进最低档/只有某档：检查 DVFS 回调是否注册、OPP 表是否完整、thermal/freq_qos 限制、core mask/DCS；
  - GPU 功耗模型/SWPM：检查 vendor 模块是否真的加载（`/proc/modules`、`/sys/module`、dmesg），必要时把源码移植为内建或重编。
- 不要用假数据/写死频率掩盖；性能用帧率/功耗验证。

### 15.5 `/proc` 节点缺失

真实案例：`log_store` 用 `memremap(保留内存, MEMREMAP_WC)` 在 6.18 上被拒绝（`-ENOMEM`/`-EINVAL`），导致 `/proc/pl_lk` 没创建；改用 `MEMREMAP_WB` 后恢复。通用教训：

- 先看 dmesg 中对应 probe/init 函数的错误信息与返回值；
- `memremap`/`ioremap` 的 flag、`request_mem_region`、`iomem_is_exclusive`、保留内存属性在不同内核版本/配置下行为会变；
- 节点/设备节点缺失要查初始化路径是否提前 return，不要只补一个空 proc 文件。

### 15.6 待机不睡、掉电快

- 分清屏幕灭 vs suspend vs deep idle；检查 wakelock（Wake Locks、AudioMix、AOD、fingerprint、batterysecret 等）、`mHolding...SuspendBlocker`；
- 检查是否有 Audio/Media 播放、AOD、Pocket/相机/传感器/充电/USB 连接；
- 看 `suspend_stats`、LPM counters、PSCI idle 统计（注意统计口径，如“成功返回但因未走 resume 被记为 rejected”可能只是日志计数，不一定是硬件失败）；
- 深睡时钟/电源域/SPM/SCMI/SSPM/vendor 模块 是否完整；测试必须拔线、息屏、停媒体/蓝牙/定位、静置足够时间；
- 不要通过关掉深睡/降低功能来制造“待机好”，要查真实耗电原因（wakeup source、频率、GPIO、外设漏电）。

### 15.7 充电慢/PD 掉线

- 检查同 ROM/同充电器/同线材/同电量条件下对比原厂；
- 核对 PD/APDO 协议、双泵时序、温控/电量限制、适配器能力（PPS/PD 版本）、供电方向；
- 充电安全保护不能关；不要照搬别的机型寄存器序列；“能显示快充图标”不等于实际功率/协议正确。

### 15.8 安全调试红线（真实事故教训）

- **不要在 PSCI/CPU idle 等低层 idle 路径上挂 kprobe/ftrace 注入**：曾导致 `stack-protector: Kernel stack is corrupted in: psci_cpu_suspend_enter` panic；应改用内核源码级限频日志；
- **不要读危险的 debugfs 寄存器汇总节点**（如 `clk_summary`、`pm_genpd_summary`）：曾因访问未上电寄存器触发 SError → `arm64_sError_panic` / warmboot error panic；只在确认安全/上电的节点上读；
- 不要用 `BUG_ON`/panic 代替错误返回；新驱动失败应返回 errno，尽量可恢复；
- 不要伪造成功的 probe/假数据/假温度/假电压；会掩盖真实硬件问题；
- 修改前备份，修改后单变量验证，保留可回滚包与原始日志。

---

## 16. 交付模板与最终验收清单

### 16.1 每个内核交付包应包含

1. **ZIP/镜像文件**：明确文件名含版本、Build ID、描述；记录 SHA-256、大小、条目数/CRC；
2. **`kernel.config`**：与本次构建完全一致的 `.config`；对比上一版只有预期差异；
3. **`SHA256.txt`**：ZIP、kernel.config、Image/Image.lz4 等哈希；
4. **`交付说明.md`**：版本、Build ID、发布串、配置 SHA、修改内容、静态验收证据、未验证/已知限制、刷机与回退说明；
5. **构建日志**（可选但推荐）：`构建记录/<版本>-Kleaf.log`；
6. **回退包/原厂镜像**：放在可找到的交付目录，明确适用 ROM/机型/slot。

### 16.2 构建与静态验收清单

- [ ] 官方构建命令、退出码 0、耗时记录；
- [ ] `.config` SHA-256、与上一版 diff 核对（无意外配置漂移）；
- [ ] Build ID（`readelf -n vmlinux`）记录；
- [ ] 关键符号在 `System.map`/`vmlinux` 中存在；
- [ ] 关键宏在缓存 `.o.cmd` 或反汇编中生效；
- [ ] `System.map`/`Module.symvers` 与上一版 diff 只包含预期新增/变化，没有删掉关键导出/破坏旧模块 CRC；
- [ ] `modules.builtin`/模块打包位置正确（first-stage vs vendor_dlkm）；
- [ ] AK3/镜像：条目完整、CRC、Legacy LZ4 回解与 Image 一致、anykernel.sh 语法通过；
- [ ] `git diff --check`/checkpatch/警告检查（按项目标准）。

### 16.3 真机验收清单（按需逐项打勾）

- [ ] 能进 bootloader/fastboot；回退包可用；
- [ ] 能正常开机到桌面，Build ID 与交付一致；
- [ ] pstore 无 panic/Oops/WARN/SError/CFI；
- [ ] 显示：首屏→开机动画→桌面正常，亮度/高刷/息屏/亮屏/AOD/FOD正常；
- [ ] 触控、按键、振动；
- [ ] USB：ADB、MTP、OTG、重启后 ADB/角色切换；
- [ ] 充电：插拔/PD/PPS/双泵/温度/电量计/关机充电；
- [ ] UFS/存储/文件系统/加密；
- [ ] Wi‑Fi、热点、BT、GPS、NFC；
- [ ] 音频：外放/听筒/耳机/USB‑C/蓝牙/录音/通话；
- [ ] 相机：前后摄/各镜头/录像/闪光灯/对焦；
- [ ] GPU：DVFS、频率表、游戏帧率、热稳定、功耗；
- [ ] 传感器、指纹、面部（如有）；
- [ ] TEE/KeyMint/盾/支付类（如有）；
- [ ] 待机/熄屏/长时间休眠/唤醒；
- [ ] 性能/功耗/温度/开机时间对比原厂；
- [ ] 长稳/反复重启/高负载回归；
- [ ] 最终回退/重新刷回基线，确认可恢复。

---

## 17. 附录 A：命令速查表

### 17.1 固件/镜像

```bash
# 官方工具解包
python3 unpack_bootimg.py --boot_img boot.img --out out_boot
python3 unpack_bootimg.py --boot_img vendor_boot.img --out out_vb
python3 unpack_bootimg.py --boot_img init_boot.img --out out_ib

# 提取 config
./scripts/extract-ikconfig boot.img > stock.config 2>/dev/null || true
# 解压内核
lz4 -dc Image.lz4 > Image
cmp Image out_kernel && echo "kernel identical"

# DTB/DTBO
dtc -I dtb -O dts -o base.dts base.dtb 2>/dev/null
fdtoverlay -i base.dtb -o merged.dtb overlays/*.dtb
python3 mkdtboimg.py dump dtbo.img -b dtbo_out

# AVB
python3 avbtool.py info_image --image vbmeta.img
python3 avbtool.py verify_image --image boot.img --key /path/key.pem
```

### 17.2 设备只读

```bash
adb shell getprop ro.build.fingerprint
adb shell cat /proc/version
adb shell cat /sys/kernel/notes > notes.bin
readelf -n notes.bin | head -20    # 或解析 ELF note
adb shell 'su -c "cat /proc/config.gz | gunzip" > stock.config
adb shell 'su -c "cat /proc/modules"' > modules.txt
adb shell 'su -c "dmesg"' > dmesg.txt
adb shell 'su -c "logcat -d -b all -v threadtime"' > logcat.txt
adb shell 'su -c "cat /sys/fs/pstore/console-ramoops-0"' > console-ramoops.txt
```

### 17.3 构建/验收

```bash
# 示例：Kleaf 官方增量构建（路径/目标按项目替换）
tools/bazel run --config=fast --jobs=8 --lto=none \
  --defconfig_fragment=//common:<your_fragment_target> \
  //common:<your_dist_target> -- --destdir="$PWD/out/<ver>-dist"

# 配置/产物校验
sha256sum out/<ver>-dist/.config out/<ver>-dist/Image out/<ver>-dist/Image.lz4
diff <(sort out/<prev>-dist/.config) <(sort out/<ver>-dist/.config)
readelf -n out/<ver>-dist/vmlinux | grep -A1 'Build ID'
lz4 -dc out/<ver>-dist/Image.lz4 | cmp - out/<ver>-dist/Image && echo OK
```

### 17.4 调试与符号

```bash
llvm-nm -S --size-sort vmlinux | tail -50
llvm-objdump -d --disassemble-symbols=func_name vmlinux | head -80
pahole -C task_struct vmlinux | head -60
bpftool btf dump file /sys/kernel/btf/vmlinux format c > vmlinux_btf.h
# 查缓存真实编译参数
find out/cache -name '.<obj>.o.cmd' | head
rg -o -- '-DCONFIG_[A-Za-z0-9_]+' <file>.o.cmd | sort -u
```

### 17.5 打包校验（AK3 风格）

```bash
unzip -l xxx-AK3.zip                    # 确认 13 个成员
unzip -t xxx-AK3.zip                    # CRC
python3 - <<'PY'
import zipfile,hashlib
z=zipfile.ZipFile('xxx-AK3.zip'); print(z.testzip())
PY
sh -n anykernel.sh                      # 语法
lz4 -dc Image.lz4 | cmp - Image         # 包里 Image.lz4 回解对比
```

---

## 18. 附录 B：术语表

| 缩写 | 全称/含义 |
|---|---|
| ACK | Android Common Kernel（AOSP 通用内核） |
| GKI | Generic Kernel Image，通用内核镜像 |
| KMI | Kernel Module Interface，内核模块接口（稳定 ABI/符号列表） |
| BTF | BPF Type Format，内核类型信息（可用于看结构体/偏移） |
| CFI / KCFI | Control Flow Integrity / Kernel CFI，控制流完整性 |
| DT / DTB / DTBO | Device Tree / Blob / Overlay |
| DTS | Device Tree Source，设备树源码 |
| SPMI | System Power Management Interface，PMIC 控制总线 |
| SPM / SCPSYS | MTK 系统电源管理 / 电源域控制 |
| SCMI | ARM System Control and Management Interface |
| SSPM/SCP/SSPM | MTK 子系统电源管理/协处理器固件 |
| MCUPM | MTK CPU 电源管理固件/模块 |
| GPUEB | MTK GPU 嵌入式控制器（GPU 调频/电源固件接口） |
| GED | MTK GPU Event Dispatcher（GPU 调度/调频/调压协调） |
| DVFS / DEVFREQ | Dynamic Voltage and Frequency Scaling / Linux devfreq 框架 |
| OPP | Operating Performance Point，频点/电压对 |
| LTR | Latency Tolerance Reporting，延迟容忍/性能功耗联动 |
| PMU | Performance Monitoring Unit，性能计数器 |
| SWPM | Software Power Model，软件功耗模型 |
| MGMM | Mali Memory Group Manager（显存组/缓存） |
| SLC | System Level Cache |
| FOD | Fingerprint on Display，屏下指纹 |
| AAL | Ambient Adaptive Luminance，环境光自适应背光 |
| TEE | Trusted Execution Environment，可信执行环境（OP-TEE/MiTEE/Trustonic 等） |
| FF-A | Arm Firmware Framework for A（安全世界通信） |
| AVB | Android Verified Boot |
| PSCI | Power State Coordination Interface（BL31 提供 CPU 电源管理） |
| s2idle | suspend-to-idle，浅层挂起 |
| pstore/ramoops | 崩溃日志持久化存储（保留内存） |
| CCCI | MTK Modem 与 AP 通信驱动框架 |
| FPSGO/FBT | MTK 帧率调度/帧率提升调度框架 |
| uclamp | CPU 利用率钳制（schedutil/EAS 使用） |
| freq_qos | 频率 QoS 约束框架（MIN/MAX） |
| KCFI | 内核控制流完整性（Clang CFI 插桩） |
| AVB chain | vbmeta 链式验证（boot/system/vendor 等） |

---

## 19. 附录 C：本项目历史资料索引（只读参考）

以下资料来自 rothko / Redmi K70 Ultra / MT6989 的 6.18 移植实战，阅读时可结合本教程通用方法：

| 主题 | 文件/目录 |
|---|---|
| 项目红线、构建/缓存铁律、故障流程 | `D:\刷机相关项目\rothko_红米K70至尊版\6.18\AGENTS.md` |
| 原厂 6.18 全量差异、修复蓝图 | `文档\20261212-Rothko-6.18.66全量适配对照原厂实锤总报告与一次性修复蓝图.md` |
| v39 原厂差异重审（GPU/Metis/触控等） | `文档\20261219-rothko-v39原厂差异重审.md`、`文档\20261219-rothko-v39原厂差异附表\` |
| 启动镜像、DTB/DTBO、AVB、模块布局 | `文档\启动镜像与设备树核验.md`、`文档\GKI四分区拆分与自定义AVB交接.md`、`文档\模块化与启动源码覆盖核验.md`、`文档\启动模块顺序与冻结核验.md` |
| MT6989 启动驱动/SCMI/TEE/PMIC 移植记录 | `文档\MT6989启动驱动移植清单.md`、`文档\Tinysys邮箱与SCMI移植记录.md`、`文档\TEE与安全邮箱移植记录-20261122.md`、`文档\PMIC与供电驱动移植记录.md` |
| 6.18.66 交接手册与踩坑 | `文档\Rothko-6.18.66-Agent交接手册.md`（第 6 节踩坑）、`文档\Dot交接-rothko-6.18.66-内核日用异常一轮修复-20261204.md` |
| 触控/音频/充电/调度等专项 | `文档\FT3683触摸与Xiaomi-v3接口适配.md`、`文档\6.18.66-v10全量缺陷与功耗性能OTG无线实锤总清单-20261211.md`、`文档\双电荷泵PPS交接.md`、`文档\Rothko-6.18.66-v14全量审计交接-20261211.md` |
| 各版本规划/进度/失败记录 | `.planning\` 下各日期目录（如 `2026-12-09-rothko`、`20261205-live-kernel-audit`、`20261220-rothko-v42-原厂差距收敛`、`20261221-rothko-v44-深度原厂对齐`） |
| 真实 pstore/过程日志 | `过程资料\`、`日志基线\`、`交付\` 各版本目录 |
| 构建日志 | `构建记录\` |

> 最后提醒：**移植是一种工程验证活动，不是“复制补丁”。** 每个结论都要有真实设备/真实日志/真实二进制证据；每次改动都要保留备份与可回退包；功能、稳定性、性能、功耗分阶段验收。只要按本教程的流程与清单执行，MTK 的高版本内核移植可以从 0 做到日用稳定。

---

## 20. 附录 D：WSL2 / Ubuntu 从零环境搭建（示例）

> 仅示例，具体包名/版本按你的发行版与源码要求调整。不要照抄到生产机；不要在未知设备上执行刷写。

### 20.1 Windows 侧准备

1. 开启虚拟化（BIOS/UEFI 的 VT-x/AMD-V/SVM）；安装 WSL2：`wsl --install -d Ubuntu-24.04`；
2. 把 WSL 虚拟磁盘放到空间充足的 SSD 分区（默认在 C 盘可能爆）；`df -h` 看 WSL 内空间，同时在 PowerShell 看宿主机磁盘真实剩余；
3. 安装 `adb`/`fastboot`（Android SDK platform-tools 或系统包），配置到 PATH；
4. 安装 Git for Windows（可选，提供 bash/rg 等；本项目还用了 PowerShell 7）；
5. 把固件/日志/交付物放 `D:\...` 等项目目录（不要全塞 C 盘/WSL 根）；
6. 准备代理/镜像（如需访问 GitHub/AOSP）；注意区分 **Git 操作/浏览器/Android 仓库** 的代理与 WSL 内 `http_proxy`。

### 20.2 WSL Ubuntu 基础包

```bash
sudo apt update
sudo apt install -y \
  git repo curl wget ca-certificates unzip zip tar xz-utils bzip2 gzip zstd lz4 cpio \
  build-essential bc bison flex libssl-dev libelf-dev libncurses-dev dwarves pahole \
  python3 python3-pip python3-venv python3-dev \
  device-tree-compiler libfdt-dev \
  binutils llvm clang lld \
  adb fastboot android-sdk-libsparse-utils \
  zip unzip file jq ripgrep tree fd-find rsync
# 说明：不同发行版包名/版本不同；Kleaf 一般需 AOSP 预置 clang/工具，而不是仅系统 clang。
```

可选：`pip install pyelftools lz4`（写 ELF/镜像脚本用），`pip install --user --break-system-packages ...` 视系统。

### 20.3 repo / 源码获取

```bash
mkdir -p ~/android/kernel && cd ~/android/kernel
repo init -u <AOSP/manifest-url> -b <branch>   # 例：android17-6.18 或设备厂商 manifest
repo sync -c --no-tags --no-clone-bundle -j8
# 如工具链/Kleaf 依赖不全，按源码树 README / build.config 拉取 prebuilts
```

如果网络受限：
- 给 `git`/`repo` 设 `http.proxy`/`https.proxy`（仅当你的网络需要）；
- 或离线导入厂商源码压缩包、使用已有源码树（**不要删已有缓存**）。

### 20.4 第一轮检查脚本（只读）

```bash
set -e
echo "== host =="; uname -a; nproc; free -h; df -h .
echo "== tools =="; for t in git repo python3 clang ld.lld dtc fdtoverlay lz4 cpio readelf llvm-objdump pahole adb fastboot; do printf '%-12s ' "$t"; command -v "$t" || echo MISSING; done
echo "== tree =="; ls -d common kernel/build prebuilts external 2>/dev/null || true
echo "== git =="; git -C common rev-parse HEAD 2>/dev/null || true
```

---

## 21. 附录 E：推荐项目目录与文件模板

建议按以下方式组织（中文目录名可按项目约定）：

```
<项目根>\
├─ 固件取证\
│  ├─ 原始镜像\            # boot.img/vendor_boot.img/dtbo.img/vbmeta*.img 原件 + SHA256
│  ├─ 解包\                # 各版本 unpack 输出
│  ├─ 设备树\              # base/overlay/merged/running DTS
│  ├─ 原厂模块\            # vendor_boot ramdisk / vendor_dlkm 模块
│  └─ 运行态只读取证\      # dmesg/logcat/proc/sysfs/config 等
├─ 源码\
│  ├─ ack\                 # GKI/ACK 源码（只读参考也可）
│  ├─ device-modules-6.1\  # 原厂/参考设备模块源码
│  └─ board\               # 板级/机型补丁
├─ 工作构建\
│  ├─ <当前树>\            # 修改工作树
│  └─ out\                 # 构建产物/缓存；缓存按项目规则保护
├─ 备份\
│  └─ <日期-版本>\         # 每次改动前的文件备份（非删除）
├─ 交付\
│  └─ <版本-日期-说明>\    # ZIP、kernel.config、SHA256.txt、交付说明、回退包
├─ 日志基线\
│  └─ <日期-版本-场景>\    # 原厂/正常启动 dmesg/logcat/pstore/状态
├─ 过程资料\
│  └─ <日期-故障/实验>\    # 异常 pstore、现场日志、分析
└─ 文档\
   ├─ 交接手册.md
   ├─ 差异清单.md
   └─ 本教程
```

### 21.1 每次交付的 `交付说明.md` 模板

```markdown
# <版本> <一句话说明>

- 日期：YYYY-MM-DD
- Build ID：<readelf -n vmlinux>
- 发布串：<CONFIG_LOCALVERSION / uname -r>
- 构建：<命令/目标/fragment/耗时/RC>
- .config SHA-256：<...>（相对上一版仅新增/变化：...）
- Image SHA-256：<...>
- Image.lz4 SHA-256：<...>
- ZIP：<文件名>；ZIP SHA-256：<...>

## 改动/修复
- 根因：
- 文件/函数：
- 原厂证据/源码行号/反汇编地址：
- 验证级别：静态/已构建/已实机/未验证

## 静态验收
- 配置 diff、符号表、编译宏 .cmd、模块符号 CRC、AK3/镜像校验

## 未验证与已知边界
- ...

## 刷机与回退
- 适配 ROM/机型/slot：
- 回退包路径：
- 刷机方式（用户自行操作）：
```

---

## 22. 附录 F：MTK 子系统速查矩阵

| 子系统 | 典型源码位置（随平台变化） | DT/硬件证据 | 主要验证点 | 常见坑 |
|---|---|---|---|---|
| Pinctrl/EINT | `drivers/pinctrl/mediatek/`、`drivers/irqchip/` | `pinctrl`, `interrupt-controller`, `interrupts-extended` | GPIO 申请、中断能触发、wakeup | 引脚复用/上下拉/驱动强度错、EINT 域/版本差异 |
| Clock | `drivers/clk/mediatek/`、厂商 clk 模块 | `clocks`, `clock-names`, `assigned-clock-*` | 外设 probe、频率切换、时钟门控 | `clk_summary` 危险；漏 provider/命名不一致；HWV 寄存器映射错 |
| SPMI/PMIC | `drivers/spmi/`、`drivers/mfd/`、`drivers/regulator/` | `spmi` 节点、slave ID、IRQ、regulator supply | 电压读/调、过流中断、开机时序 | 多实例 static match_data 被互踩、IRQ 域/状态清除错 |
| SCPSYS/电源域 | `drivers/pmdomain/mediatek/`、`drivers/soc/mediatek/` | `power-domains`, `#power-domain-cells` | 设备 probe、runtime PM、suspend | `-EPROBE_DEFER` 死等、上电顺序/寄存器轮询未就绪 |
| UFS/存储 | `drivers/ufs/`、`drivers/phy/`、厂商 host/phy | `ufshci`, `phys`, `clocks`, `vcc-supply` | 根挂载、读写、重启、加解密 | cmdline `initcall_blacklist`、first-stage 模块缺失、PHY 时钟/复位 |
| Display/DSI/panel | `drivers/gpu/drm/mediatek/`、panel 驱动 | `dsi`, `panel`, `backlight`, `display-coords` | 首屏、亮屏、高刷、亮度、休眠 | 亮度/背光交接、面板 variant 错、DSC/模式表、危险 debugfs |
| AAL/显示特性 | 厂商 display feature | `/sys/.../display`、HWC HAL | 亮度平滑、护眼、HDR | 与 framework/HWC ABI 不匹配；用户态等待时序误判内核 |
| Touch | `drivers/input/touchscreen/`、厂商驱动 | SPI/I2C、GPIO/INT、`input` | 多点、手势/FOD、休眠唤醒、游戏模式 | variant（Goodix/FocalTech）错配、IRQ/SPI DMA、固件升级 |
| USB/Type-C/PD | `drivers/usb/`、`drivers/extcon/`、TCPC/PD 平台驱动 | `usb`, `typec`, `extcon`, `usb-role-switch` | ADB、MTP、OTG、插拔、PD | 角色切换/电源域/唤醒、PD 能力解析、PPS/PP 时序 |
| Charger/Battery | `drivers/power/supply/`、PMIC charger | `power_supply`、charger IC、电池曲线 | 充电电流/电压、温控、过流、电量计 | 关闭保护/写错寄存器、双泵时序、适配器能力/线材变量 |
| Wi‑Fi/BT | `drivers/net/wireless/mediatek/`、`drivers/misc/mediatek/connectivity`、厂商 conninfra | conninfra/WMT/PCIe/串口/PMIC/固件 | 扫描、连接、吞吐、BT 音频、休眠 | NVRAM/固件/校准、电源域/时钟、SELinux、模块依赖 |
| Audio | `sound/soc/mediatek/`、`sound/soc/codecs/`、DSP | `afe`, `codec`, `sound-dai`, `gpio` | 外放/听筒/耳机/录音/通话 | DMA/时钟/route/regulator、固件/SmartPA |
| Camera | `drivers/misc/mediatek/imgsys`、`drivers/media`、sensor 驱动 | imgsensor/CSI/CCU/ISP/i2c/spi/gpio/regulator | 预览、拍照、录像、对焦、闪光灯 | 供电/电压/时序、sensor variant、V4L2 API、IOMMU/SMMU |
| GPU/Mali | `drivers/gpu/arm/<soc>/mali-*`、`mediatek/gpufreq`、`ged`、`mediatek/gpu_bm` | `mali`, `ged`, `gpufreq`, OPP, power domain | 频率/档位、DCS/核数、负载、功耗、游戏 | OOT/in-tree Makefile 宏不一致、DVFS 回调未注册、模块加载/外部 SWPM 缺失 |
| SWPM/LTR/PMU | 厂商 `swpm`、Mali platform PMU/power model | `mtk-swpm`、`scmi` feature、SSPM 保留内存 | `/proc/swpm`、power model、PMU 计数 | vendor ko 版本不匹配无法加载；需移植源码/或等价内建 |
| Scheduler/性能 | `kernel/sched`、`drivers/misc/mediatek/performance` | vendor hooks、`android_oem_data1`、sysfs/proc | 帧率、频率驻留、响应、温控 | 空实现、热路径 hook 过重、锁上下文睡眠、hook 调用点缺失 |
| Thermal | `drivers/thermal/`、厂商 thermal | thermal zone/trip/cooling | 温度读数、温控限频、过温保护 | 传感器未注册、物理单位/阈值错、假温度/保护失效 |
| Suspend/LPM | `kernel/power`、`drivers/cpuidle`、MTK LPM/SPM | PSCI/CPU idle/SPM、wakeup source | 锁屏待机、唤醒、耗电 | 把 Doze/AOD 当 suspend、wakelock、PSCI raw/rejected 统计误读、危险 kprobe |
| TEE | `drivers/tee/`、OP-TEE/MiTEE/Trustonic/GenieZone | `tee`, `ffa`, `optee`, SMC/shared memory | KeyMint、指纹支付、DRM | BL31/ATF/FF-A 版本、共享内存、TA/supplicant、SELinux |
| Modem/CCCI | `drivers/misc/mediatek/ccci*` 等 | CCCI/mailbox/shared mem/MD 镜像 | 信号、通话、数据、重启 | MD 固件/内存布局、mailbox/中断、休眠唤醒 |
| SensorHub/SCP | `drivers/misc/mediatek/sensorhub` 等 | SCP/SSPM/IPI/mailbox/固件 | 传感器注册、数据、唤醒 | 固件/协议/共享内存/模块依赖 |

---

## 23. 附录 G：典型 API / 行为迁移对照（旧内核 → 6.6/6.12/6.18 方向）

> 仅列常见方向，实际以目标源码与编译错误为准。

| 领域 | 旧写法（5.x/6.1 常见） | 新写法/变化方向（6.6+ → 6.18） |
|---|---|---|
| 定时器 | `init_timer`、`setup_timer`、`del_timer_sync` | `timer_setup`、`timer_delete_sync` |
| 文件操作 | `struct file_operations` 直接 `.read/.write/.ioctl` | 很多框架更偏向 `read_iter/write_iter`、`proc_ops`；适配层/兼容仍支持部分旧字段，但要查签名 |
| procfs | `proc_create` + `file_operations` | `proc_create` 多接受 `proc_ops`（仍有 API 兼容差异） |
| 时钟 | `clk_register`/`clkdev` | 推荐 `clk_hw_register` + `of_clk_add_hw_provider`；`clk_prepare_enable` 语义不变 |
| Pinctrl | `pinctrl_register`、旧 `pinmux_ops` 部分字段 | 字段/锁/API 随版本调整；`devm_pinctrl_get`、状态选择常用 |
| 中断 | `request_irq`/`request_threaded_irq` | API 仍在，但 `IRQF_*`、线程化、`irq_set_chip`、层级中断/IRQ domain 细节严格 |
| Platform driver | `.remove` 返回 `int` | 6.11+ 倾向 `remove_new`/返回 void（`platform_driver_remove_t` 等）；看 `include/linux/platform_device.h` 当前原型 |
| Shrinker | `.count_objects/.scan_objects` + 静态 `struct shrinker` | 6.7+ `shrinker_alloc()/shrinker_register()/shrinker_free()`，回调 `struct shrinker *` + `private_data` |
| 内存映射 | `remap_pfn_range`、`vm_flags` 直接修改 | 用 `vm_flags_set/clear`、`vmf_insert_pfn_prot` 等辅助；`memremap` 对保留内存/System RAM 拒绝需看 `iomem_is_exclusive`/属性/flag |
| `memremap` | `MEMREMAP_WC` 保留内存 | 可能被内核拒绝（`-ENOMEM`/`-EINVAL`）；`MEMREMAP_WB`/`ioremap`/`ioremap_wc` 取决于内存类型与内核限制 |
| `copy_from_user` | `copy_from_user` 失败直接 `return count` 等 | 返回未拷贝字节，失败返回 `-EFAULT` 需正确处理；用户指针校验/`access_ok` 更严格 |
| 日志打印 | `%p`、`%px`、`%pK` 打印指针 | 默认哈希指针；需要 `no_hash_pointers` 或 `%px`（有权限/安全限制） |
| `of` 平台数据 | `of_device_get_match_data` | 用 `device_get_match_data`/`device_get_match_data_const`；`of_node_put` 引用计数要平衡 |
| 延迟工作/工作队列 | `create_workqueue`/`alloc_workqueue` 旧签名 | `alloc_workqueue` 宏对参数/格式化检查更严格；`WQ_UNBOUND`/`WQ_HIGHPRI` 按需 |
| 线程 | `kthread_create` + `wake_up_process` | `kthread_run`/`kthread_create_worker`/`kthread_destroy_worker` 等；`kthread_should_stop` 不可漏 |
| Scheduler hooks | 旧 `register_trace_android_vh_*`/裸函数调用 | GKI vendor hooks（`android_vh_*`、`android_rvh_*`）签名/存在性随版本变；先查 `include/trace/hooks`，再查调用点 |
| CPU affinity | `set_cpus_allowed_ptr` 直接改用户线程 | 可改任务调度但注意 `PF_NO_SETAFFINITY`、cpuset、`per-cpu kthread`；调度器级隔离应检查 sched 路径 |
| 中断上下文 | 直接 `set_user_nice`/睡眠 | 锁内部/关中断环境不可睡眠；用 spinlock/RCU/延迟 work，`put_task_struct` 在 RCU 下注意 context |
| 高频计时 | `do_gettimeofday`/`ktime_get` | 用 `ktime_get`/`ktime_get_ns`/`local_clock` 等，注意跨 CPU 时钟偏差与单调性 |
| `devm`/卸载 | probe 失败路径不释放 | `devm_*` 资源、错误路径逆序释放、`of_node_put`、`put_device`、`del_timer_sync`、cancel work 必须补齐 |
| 模块加载 | `insmod`/`modprobe` | 注意 vermagic、`CONFIG_MODVERSIONS` CRC、KMI、`MODULE_SIG_FORCE`、kCFI；高版本内核不接受任意旧模块 |

---

## 24. 附录 H：每一轮迭代的标准作业流程（SOP）与分工

### 24.1 单轮迭代 SOP（建议固定）

1. **明确目标与范围**：这一轮只修哪 1–3 个问题（例如“只修 GPU 调频的 130MHz 缺失和 DCS 核数”，不要同时改显示/触控/调度）。
2. **收集基线证据**：
   - 当前实机 Build ID/版本/配置；
   - 原厂或上一稳定版本行为；
   - dmesg/logcat/pstore/DT/模块/sysfs；
   - 历史记录（同问题是否已踩过坑；先搜项目文档/日志）。
3. **证明根因并记录**：不要用“大概是”；写明文件/行/函数/地址/寄存器/时序证据，区分“已证实/推测/待验证”。
4. **备份**：本次要改的所有文件备份到隔离备份目录（保持相对路径）；记录 diff。
5. **最小改动实现**：优先改最小的函数/配置；不要整包回灌旧版本补丁；保留红线/既有已验证修复。
6. **静态编译**：单模块/整核官方构建；遇到编译错误修到 0 error；关注 Werror。
7. **静态验收**：`.config` diff、Build ID、`System.map`/符号、反汇编/`.cmd` 宏、`modules.builtin`、`Module.symvers` CRC 影响、包 CRC。
8. **交付包装**：新版本 ZIP/说明/哈希/回退包；不改手机。
9. **真机验证**：用户明确同意/自行刷入后，按验收清单逐项实测；记录结果与未测项；若 panic 先抓 pstore 再回退。
10. **复盘归档**：把根因、修复、验证、坑写入交接文档与下一轮计划。

### 24.2 多人/多子代理并行分工原则（来自本项目实战）

- 按**文件/目录所有权**切分，保证同一时刻无两个代理改同一文件（例如：显示/GPU、调度/锁、充电/电池、网络、存储/文件系统、TEE/安全、触控/输入、文档/构建）；
- 共享文件（`Makefile`、`Kconfig`、`defconfig`、DTS、`kernel/sched/*`、`include/...`）由一个主代理统一合并，子代理只提交补丁/报告；
- 每个子代理必须：先读相关历史与红线、备份、做静态编译/语法预检、报告精确 diff/证据/风险/未验证点；
- 主代理审查所有 diff、处理交叉冲突、统一构建/打包/真机验收；
- 涉及设备写入/刷机的操作只由用户确认后执行，子代理不自动操作手机。

### 24.3 风险分级与回退

| 风险 | 例子 | 要求 |
|---|---|---|
| 低 | 注释、纯节点、只读日志 | 备份 + 静态验收 |
| 中 | 单驱动 probe/电源/时钟/显示配置 | 备份 + 多版本回退 + 单变量真机验证 |
| 高 | PMIC/充电/时钟/GPU/调度器/锁/TEE/AVB/刷机 | 必须有原厂证据、回退包、用户明确同意；不要批量/盲改 |

---

## 25. 附录 I：开工前 30 项总检查表

- [ ] 1. 设备型号/SoC/ROM fingerprint/Android 版本确认
- [ ] 2. bootloader 解锁/能否 fastboot/是否 A/B 确认
- [ ] 3. 完整官方固件/线刷包已下载并哈希存档
- [ ] 4. boot/init_boot/vendor_boot/dtbo/vbmeta 已备份/解包
- [ ] 5. 当前活动槽与所有分区大小/备份确认
- [ ] 6. 运行态 DT 已采集并转 DTS；与静态 DTB/DTBO 对比
- [ ] 7. 原厂 `/proc/config.gz`/内嵌 config 已提取
- [ ] 8. 原厂 modules 清单/vermagic/依赖/导出符号已记录
- [ ] 9. 原厂启动日志/logcat/pstore 基线已保存
- [ ] 10. 目标内核版本/ACK 标签/设备模块源码/工具链确认
- [ ] 11. 磁盘空间（宿主机+WSL）和内存确认，缓存/产物目录规划
- [ ] 12. ADB/fastboot/dtc/fdtoverlay/lz4/cpio/readelf/llvm-objdump/pahole 工具就绪
- [ ] 13. 官方构建命令与 fragment 目标确认（避免编出默认 GKI）
- [ ] 14. 首次基线构建成功并保存 Build ID/配置/哈希
- [ ] 15. 硬件变体（panel/touch/camera/内存版本）确认
- [ ] 16. 启动必需配置（console/pstore/ramoops/storage/PMIC/clk/pinctrl）核对
- [ ] 17. root/安全方案（KernelSU/Magisk/SELinux/AVB）策略确认
- [ ] 18. 备份目录/回退包/隔离规则就绪
- [ ] 19. 每个驱动的真实依赖链（DT phandle/clock/regulator/GPIO/IRQ/固件）梳理
- [ ] 20. 原厂基线性能/功耗/充电/待机测试计划
- [ ] 21. API 迁移清单/已知版本差异准备
- [ ] 22. 显示/触控/USB/充电/无线/音频/相机/GPU/TEE 各功能验收表准备
- [ ] 23. pstore/串口/日志采集与 panic 分析流程准备好
- [ ] 24. 安全调试约束（禁危险 debugfs/kprobe）已告知所有参与者
- [ ] 25. 构建缓存保护/增量规则已写入团队文档
- [ ] 26. 版本控制/文件备份/变更记录规则确认
- [ ] 27. 真机测试必须用户同意，不自动刷机/写分区
- [ ] 28. 每次交付需 ZIP+config+SHA256+交付说明+回退包
- [ ] 29. 验收区分“已验证/静态通过/推测/未验证”，不夸大
- [ ] 30. 复盘交接、未完成项和下一步计划归档

> 最后提醒：**移植是一种工程验证活动，不是“复制补丁”。** 每个结论都要有真实设备/真实日志/真实二进制证据；每次改动都要保留备份与可回退包；功能、稳定性、性能、功耗分阶段验收。只要按本教程的流程与清单执行，MTK 的高版本内核移植可以从 0 做到日用稳定。
