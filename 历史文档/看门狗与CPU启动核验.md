# 看门狗与 CPU 启动核验

## 范围与当前状态

2026-11-22，针对当前 Android 15 / OS2.0.207.0.VNNTWXM 实机输入，先只读核验 watchdog、PSCI、CPU/SCMI 最早期依赖；随后主代理明确授权在没有构建运行时完成 MT6989 CPUFreq variant。源码为 `/home/ubuntu/rothko-android17-6.18/common`，实际运行设备树为 `固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/运行设备树.dtb`。watchdog 源码没有改动，手机没有写入。

## 看门狗：已有 6.18 驱动匹配

实际 `/watchdog@1c00b000` compatible 顺序为 mediatek,mt6989-wdt、mediatek,mt6589-wdt、syscon、simple-mfd，MMIO=0x1c00b000、size=0x100，没有 interrupts 或 #reset-cells。6.18 `drivers/watchdog/mtk_wdt.c` 已有 mt6589-wdt compatible，能够通过真实 fallback 匹配；此 stock 节点不需要凭 MT6989 名称虚构 reset-controller 数据。

6.18 与 OnePlus MT6989 模块驱动的基本硬件协议一致：

| 操作 | 寄存器偏移 / key |
|---|---|
| MODE enable/disable | 0x00 / 0x22000000 |
| timeout LENGTH | 0x04 / 0x8 |
| ping RELOAD | 0x08 / 0x1971 |
| software reset | 0x14 / 0x1209 |
| SWSYSRST | 0x18 / 0x88000000 |

匹配的读/写/喂狗路径没有 SMC。6.18 mtk_wdt_probe → mtk_wdt_init 读取 MODE_EN；若硬件已运行，就标 WDOG_HW_RUNNING，重设 watchdog timeout 并 ping，再由标准 watchdog core 接管。当前 DT 无 bark IRQ，因此走没有 pretimeout 的 watchdog_info。

需要检查主构建最终配置至少包含 CONFIG_MEDIATEK_WATCHDOG=y、CONFIG_WATCHDOG=y、CONFIG_WATCHDOG_HANDLE_BOOT_ENABLED=y；WATCHDOG_OPEN_TIMEOUT=0 与当前 stock core 配置相同，可用于等待用户空间接管期间的持续喂狗。只把驱动编成模块并沿原 6.1 modules.load 加载，不能构成 6.18 早期接管。

实际 stock modules.load 第 15 项是 mtk_wdt.ko，说明 6.1 原实现经 first-stage 模块加载；目前没有读取新内核交接时 watchdog MODE 状态，未假定 LK 一定开启或一定关闭 watchdog，也未声称已经验证新内核不会被它复位。

watchdog 的 reboot-mode 子节点使用 syscon-reboot-mode、offset0x24、mask0xf，涵盖 recovery/bootloader 等模式；它是独立的重启模式职责，不等于基本 watchdog 喂狗。

## CPU 初始启动已确认事实

实际 DT 有 8 个 CPU，reg/MPIDR 值依次 0x0、0x100、0x200、0x300、0x400、0x500、0x600、0x700，均 enable-method=psci，未见 disabled status。cpu-map 分为 4+3+1 个核心的三个 cluster。/psci 为 arm,psci-1.0、method=smc；标准 armv8 timer 的 clock-frequency 为 13000000 Hz。

PSCI CPU_ON 是固件执行的 CPU 电源/入口交接，初始 SMP bringup 不等待 Linux MTK cpufreq 或 tinysys 模块。随后频率调节、策略、深度低功耗和 MTK 资源请求不能仅凭 CPU 已 online 就视为完成。具体依赖继续按真实 performance-controller 与 SCMI 节点/源码核对。

## CPU 与频率控制实际依赖

6.18 `init/main.c` 的 kernel_init_freeable 先执行 smp_init，再进入 do_basic_setup/do_initcalls。`arch/arm64/kernel/psci.c` 的 cpu_psci_cpu_boot 调用 psci_ops.cpu_on(cpu_logical_map(cpu), __pa_symbol(secondary_entry))；`drivers/firmware/psci/psci.c` 根据 arm,psci-1.0 与 method=smc 选择标准 native CPU_ON。此链没有等待 Linux cpufreq/MTK mailbox 驱动。

stock idle state 已提供标准 arm,psci-suspend-param（CPU off 0x10000、cluster off 0x1010001、MCUSYS off 0x2010007 等），可以由 PSCI cpuidle 框架解析；这只确定接口来源，不替代对深度 idle/挂起及 MTK 资源状态的实际测试。

| 阶段 | 实际接口与依赖 |
|---|---|
| 主核和最早期 secondary CPU 启动 | 标准 PSCI 1.0 SMC + GICv3 + ARM arch timer，固件负责 CPU 电源 |
| CPU hotplug/基础 idle | 标准 PSCI CPU_OFF/CPU_SUSPEND，须验证 stock power-state 参数与固件实际支持 |
| Linux cpufreq policy与快切 | stock mediatek,cpufreq-hw 共享 SRAM、MTK FDVFS，需匹配真实请求格式 |
| CPU physical rails | cpuhvfs + 固件，proc1/proc2 到 MT6316，proc3/proc4 到 MT6373；不是 CPU 节点虚构 cpu-supply |
| MTK tinysys QoS/ISE/MCUPM/SLBC 等请求 | 私有 SCMI protocol0x80 + Tinysys mailbox + shmem + secure interrupt clear，不属于 PSCI CPU_ON 必需路径 |

### CPUFreq 6.18 原样启用存在具体差异

当前 CPU 的 performance-domains 分别指向 `/soc/performance-controller@c0dd350` 的 domains0/1/2。3 个 domain MMIO base 是 0xc0dd360、0xc0dd480、0xc0dd5a0，各 0x120 bytes。6.18 与 OP 的基本 LUT/ENABLE/PERF_STATE/HW_STATE/EM_POWER 偏移均为 0x0/0x84/0x88/0x8c/0x90；latency 则 6.18 base variant 为 0x110，OP 为 0x114。

OP driver 读取 `/cpuhvfs@c0de750` 的 CSRAM+0x4cc 判断 PERF_STATE 应写 OPP index 还是 kHz 频率值；同时读 `csram-sys-base` 引用（实际 `/soc/csram-sysram@11bc00`）的 magic0x55aa55aa 与固件 enable 状态。若 FDVFS 支持 flag 是 0xABCD0001，则通过 FDVFS 寄存器发送每 CPU 的 ceil(kHz/26000) 请求。

当前 FDVFS 节点为 `/soc/fdvfs`，compatible=mediatek,fdvfs，资源：0xc068200/0x20（8 CPU 请求）、0xc068220/0x4（CCI）、0xc0de474/0x4（支持 magic）。通用 6.18 base variant 无 CSRAM mode 读取，仍写 index；MT8196 variant 虽有 FDVFS 代码，但它要求同一 performance-controller 的第一个 resource 为 FDVFS，其 resource 排列不同，不能直接当成 MT6989。

6.18 原驱动还对每个 CPU 获取 cpu regulator；实际 CPU 节点没有 cpu-supply。即使 regulator core 提供 dummy fallback，也不能把它表述为真实 CPU rail 接管。当前任务将按真实 firmware-managed rail 实现 MT6989 variant，保留其他 SoC 路径。

### SCMI 最小真实协议

当前 `/firmware/scmi` 只有 protocol@80，feature IDs 包括 QoS1、APMCUPM4、MMINFRA5、GPUPM6、SLBC10、ISE12。它不是标准 performance protocol0x13；6.18 scmi-cpufreq.c 匹配 SCMI_PROTOCOL_PERF，因此 ARM_SCMI_CPUFREQ=y 不自动覆盖此节点。

Tinysys mailbox compatible=mediatek,tinysys_mbox，MMIO0x1c351000/0x1c361000、各 0x1000，GIC SPI424/425；共享 SRAM 分别为 `/ssram1@1c350000/tiny-mbox@0` 与 `/ssram2@1c360000/tiny-mbox@1`，各 0x80 bytes。stock secure-sspm-mbox-clr=1，对应 OP `mtk-mbox-mailbox.c` 以 SiP0x53c、command0、channel0/1 清 mailbox interrupt，不能仅换 compatible 到其它 mailbox 控制器。

OP `tinysys.c` 私有 protocol0x80 的 COMMON_SET message3 包含 reserved+p0..p5，COMMON_GET message4 包含 reserved+p0/p1、返回r1..r3，notification message5。6.18 现存 arm_scmi/private API 没有该 Tinysys protocol；后续应移植真实 payload/notify/secure mailbox 执行链，当前不扩大为 SCMI/idle 全系统移植。

## Watchdog core 接管确认

watchdog_dev.c 在注册发现 WDOG_HW_RUNNING 且 handle_boot_enabled 时立即安排既有 hrtimer/worker 喂狗；watchdog_need_worker 在用户空间未打开但 HW_RUNNING 时继续维持 heartbeat。open_timeout=0 将接管期限设为 KTIME_MAX。该机制只在 mtk_wdt_probe 与 watchdog core 完成注册后生效；若新内核此前卡住，不能凭配置证明已经喂狗。

主代理已采用内建 watchdog 配置；仍需在成功构建后核对最终 auto.conf 与实际启动日志。本代理没有修改 watchdog source，未增加额外后台框架。

## CPUFreq variant 已落盘

主代理确认第二轮生成配置 ARM_MEDIATEK_CPUFREQ_HW=m。CPUFreq 修改只在现有 `drivers/cpufreq/mediatek-cpufreq-hw.c`，保留原 module `mediatek-cpufreq-hw.ko` 和 cpufreq driver 接口。当前有 139 行 diff（124 insertions、15 deletions）；没有改变 Kconfig/Makefile、其他 SoC source、主 fragment 或 BUILD.bazel。

新增 MT6989 variant 使用 stock 的 generic mediatek,cpufreq-hw compatible，并依据已验证的 machine root compatible mediatek,MT6989 选择；其他 machine 继续原 base/MT8196 variant。

实际初始化与控制路径：

1. 解析真实 mediatek,cpufreq-hybrid 节点和 csram-sys-base phandle，读取固件 magic0x55aa55aa 与 offset0x9c 的 enable 状态。缺少接口或固件未 ready 返回 -ENODEV，映射失败返回错误。
2. 按真实 reg-names=CSRAM 找到共享 SRAM，临时读取 offset0x4cc 的 mode，随后解除临时映射，不长期占用与 performance-domain 重叠的 resource。
3. 读取独立 mediatek,fdvfs 的 support resource（index2）。固件宣告 magic0xabcd0001 时映射 index0 的每 CPU 请求资源；否则按固件实际 CSRAM mode 使用 PERF_STATE index/kHz 请求，未创建替代设备或固定 regulator。
4. target_index/fast_switch 走三条实际路径：FDVFS 按每 CPU ceil(kHz/26000) 写请求；frequency-scaling mode 写 kHz 到 PERF_STATE；index mode 写 OPP index。保留 native cpufreq 的 frequency table、governor、policy 与 fast-switch 接口。
5. MT6989 latency offset=0x114，domain resource 排列继续真实三个 domain，不套用 MT8196 的 resource+1。
6. MT6989 的 CPU rail 由固件接管，以固件 ready 状态替代不适用的 per-CPU cpu regulator 获取；没有 dummy cpu regulator。其他 SoC 原有 CPU regulator 屏障保留。
7. get() 按实际固件格式接受合法 LUT index 或表范围内的 kHz 值；非法 hardware state 给出错误日志并返回 cpufreq get() 的失败值0。已核验 6.18 cpufreq.c1500..1505 在初始化读取失败时转成 -EIO 并清理 policy，因此不是伪正常频率0。频率表在调用 get() 前由 native cpufreq table validate 检查。

CPUFreq 内没有添加 SCMI/idle/CCI boost 私有大系统、日志服务、定时任务或新的 API。完整 MTK Tinysys 与 CCI 私有策略仍须后续按实际需求和协议接入。

## 重启后的恢复核验与冻结

电脑重启后已直接读取最后保存的 551 行 CPUFreq 文件，139 行 diff 与已落盘实现一致，未重做 A14/A15/A16 取证、DVFSRC 或 PHY。所有使用的 OF 接口仍存在于该 6.18 基线：of_find_compatible_node、of_property_match_string、of_parse_phandle、of_machine_is_compatible、of_device_get_match_data 在 of.h，of_iomap 在 of_address.h；devm_of_iomap 的声明位于新的 linux/device/devres.h，现有 include 链已覆盖，未使用被删除的 OF GPIO 接口。

本版本已报 READY 并冻结，等待主代理第三轮官方 Kleaf。配置可保留当前 CONFIG_ARM_MEDIATEK_CPUFREQ_HW=m；此前 DVFSRC/REGULATOR_MTK_DVFSRC/PHY_MTK_UFS 内建项由主代理维护。没有因重启而重写已完成源码。

## 命令结果

- 读取实际运行 FDT、stock config/modules.load 与 6.18/OnePlus watchdog 源码。
- 首次内容查询使用未转义 `psci {`，rg 正则解析失败；后续改用 libfdt 节点读取/限定内容查询，没有扩大查找范围。
- CPUFreq git diff --check 通过；官方 checkpatch.pl 检查193行，0 errors / 0 warnings。
- 重启后最新 CPUFreq diff --check 通过，接口与最后保存代码直接核验完整；未对未改变代码重复生成离线测试。
- 尚未取得包含新 CPUFreq 的官方 Kleaf 成功结果，未执行设备 MMIO 操作或 6.18 启动测试。

新增行为仅限本任务授权的 CPUFreq 驱动 probe、固件 ready/mode 读取及实际频率请求；未增加额外持久化、启动任务或后台行为。
