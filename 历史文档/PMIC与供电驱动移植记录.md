# PMIC 与供电驱动移植记录

日期：2026-11-22。设备：rothko / Redmi K70 Ultra / MT6989。源码目标：`/home/ubuntu/rothko-android17-6.18/common`。

## 依据

当前最高优先硬件依据是 Android15 `OS2.0.207.0.VNNTWXM` 实机只读采集：`固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/取证结果/设备树/实机运行.dts`、`实机运行-供电供应链.json`。代码参考为独立只读 OP MT6989 模块仓库，父 HEAD `d60d564c82de298fe4909657c31c29c73ba25aba`，子目录 `kernel/kernel_device_modules-6.1`。目标基线 Android17 / Linux6.18.33 HEAD `76bdb627cab87dfa1d901810e22ee7fae6d3dc89`。

## 实际硬件与供电

| 实际总线与设备 | 供电节点或作用 | 本次源码 |
|---|---|---|
| SPMI slave 4 MT6363 | UFS VCC → VEMC；其余实际 LDO/buck | `mtk-spmi-pmic.c` + `mt6363-regulator.c` |
| SPMI slave 5 MT6373 | CPU proc3/proc4 → VBUCK9；其余实际 LDO/buck | `mtk-spmi-pmic.c` + `mt6373-regulator.c` |
| SPMI slave 6 MT6316 | CPU proc2 → 6-vbuck1 | `mtk-spmi-pmic.c` + `mt6316-regulator.c` |
| SPMI slave 8 MT6316 | CPU proc1 → 8-vbuck3；DVFSRC VCORE → 8-vbuck1 | 同上 |
| SPMI slave 7/15 MT6316 | 实际独立 PMIC 的 buck 节点 | 同上，保留每个 slave 的配置 |
| SPMI slave 9 MT6685 | 时钟 IC 的独立 MFD/子设备 | `mt6685-core.c` |
| I²C `1cbb1000` 地址 `0x6b` MT6681 | 实际 VAUD18 音频电源 | `mt6681-core.c` + `mt6681-regulator.c` |

UFS 的 `dvfsrc-vcore-supply` 引用真实 DVFSRC regulator，不是直接引用固定电源。DVFSRC 主体与 `mtk-dvfsrc-regulator.c` 由另一分工处理，本代理保留原 `REGULATOR_MTK_DVFSRC` / Makefile 入口，不覆盖其源码。

SPMI 控制器由其他分工移植。MT6681 的父 I²C/音频功能还须随完整设备移植验证；导入真实 PMIC 驱动不等于这些父总线或音频功能已经实机运行。

## 已落入源码

MFD：`drivers/mfd/mtk-spmi-pmic.c`、`mt6681-core.c`、`mt6685-core.c`。

Regulator：`drivers/regulator/mt6316-regulator.c`、`mt6363-regulator.c`、`mt6373-regulator.c`、`mt6681-regulator.c`。

必要头文件：`include/linux/mfd/mt6363`、`mt6368`、`mt6369`、`mt6373`、`mt6377` 的 `core.h` 与 `registers.h`，`mt6681.h` 与 `mt6681-private.h`，以及四个对应 regulator header。通用 SPMI PMIC 的 static match 表引用了上述五组 IRQ/寄存器头，保持其原映射；没有把未使用 PMIC 的 regulator 驱动全部导入。

配置入口与实际模块名：

| 配置 | 若编为模块的输出 |
|---|---|
| `CONFIG_MFD_MTK_SPMI_PMIC` | `mtk-spmi-pmic.ko` |
| `CONFIG_MFD_MT6681` | `mt6681-core.ko` |
| `CONFIG_MFD_MT6685` | `mt6685-core.ko` |
| `CONFIG_REGULATOR_MT6316` | `mt6316-regulator.ko` |
| `CONFIG_REGULATOR_MT6363` | `mt6363-regulator.ko` |
| `CONFIG_REGULATOR_MT6373` | `mt6373-regulator.ko` |
| `CONFIG_REGULATOR_MT6681` | `mt6681-regulator.ko` |

需要 `SPMI`、`I2C` 与 `REGULATOR`。通用 MFD 配置选择 `REGMAP_SPMI`、`MFD_CORE` 与 IRQ domain 依赖；MT6681 选择 `REGMAP_I2C`，其 regulator 依赖真正的 I²C MFD `MFD_MT6681`，修正原 OP Kconfig 中把该 regulator 写成 SPMI 的描述与依赖。

## 实际路径与适配

### SPMI PMIC IRQ

`mtk_spmi_pmic_probe` 通过 SPMI regmap 读 chip ID，取得父 IRQ，然后初始化各 IRQ bank 和线性 domain；IRQ handler 读 TOP 状态、分组读取 status、通过 nested IRQ 分发，写回状态并提交 `RCS_INT_DONE`。regulator MFD cells 保留各真实过流 IRQ 的名称和编号。

6.18 中 `of_device_get_match_data` 已删除，改为 `device_get_match_data` 并显式包含必要头。IRQ group static match 数据标为 const。chip ID 为零、IRQ 获取/初始化失败不再继续创建空 provider；初始化寄存器写入错误返回调用者。IRQ mask 更新失败不把软件 cache 标成已经写入硬件。

### MT6316 多实例

原参考 probe 直接修改 `of_match` static data 的 `size`。本次用 `devm_kmemdup` 创建每实例配置，并验证外部 DT 的 `buck-size` 范围落在实际四项表内；slave 6/7 的 buck phase 改为相应 chip 实例状态。保留 SET/CLR enable、两字节电压 selector 编码、硬件 mode、phase 判断和原 slave 6 四相时跳过 VBUCK3 的机制。硬件 phase 读取与 regulator 注册失败返回实际错误。删除原先直接赋写设备 fwnode 的旧代码，由 6.18 平台设备本身提供该节点关系。

### MT6363 / MT6373 / MT6681 regulator

IRQ、过流延迟工作和 MT6363 operating-setting 快照存于每设备复制的 info 表。保留原 regulator voltage 表、LP/PWM/enable 操作及过流通知机制。过流 IRQ 仍执行临时禁 IRQ、真实 regulator enable 状态检查、`REGULATOR_EVENT_OVER_CURRENT` 通知与原延迟重新使能。增加的 devm 取消动作只处理本来就存在的 OC 工作在 probe 失败/unbind 时的生命周期，避免 info 内存释放后访问。

真实 regmap、PMIC variant 读取、operating-setting 快照、rail 注册与 OC IRQ 请求失败向 probe 返回；不采用虚构固定电压或“成功但没有 regulator”的分支。OP 可选充电宏保持原条件，未启用其额外充电接口。

### MT6681 I²C MFD

6.18 I²C `.probe` 改为单参数签名。regmap config 从 static 模板复制到本次 probe，再关联自己的锁。原失败/移除路径对当前 client 调用 `i2c_unregister_device` 会递归解绑，本次交还 I²C core 管理该 client。

保留原 codec GPIO 上电、chip ID retry、必要 GPIO reset、key unlock、LP、InitSetting、SuspendSetting 寄存器写入序列；缺失 pinctrl/芯片或硬件 I/O 错误由 probe 返回。chip ID retry 成功后保留本次真正读回的 ID，持续失败返回 errno。没有用 `BUG_ON` 崩溃代替错误报告，也没有用默认值当作芯片存在。

## 验证与边界

已实际逐文件比较四个 regulator 驱动和三个 MFD 驱动的十六进制寄存器/初始化常量序列，与只读参考一致；十个 PMIC IRQ/register header 与四个 regulator header 原字节一致。已核对实机供电 JSON 中的 PMIC/consumer 关系，`git diff --check` 已通过。

正式构建走主任务的官方 `//common:rothko_aarch64` Kleaf 入口。配置尚待本轮主任务的供电阶段启用与编译结果回填；未运行旁路 make、自制镜像构建或手机刷写。源码提交由主任务统一记录。

新增运行行为是新内核内的真实 PMIC/regulator 驱动及原有硬件初始化、IRQ/电压/过流操作。未增加额外持久化、启动任务或后台行为；保留的过流 delayed work 与原驱动一致。

第二轮官方编译实际发现 `mt6363-regulator.c` 的 `of_match_ptr` 缺少声明。旧代理已补 `linux/of.h`；新代理纯文字接续与重启后均确认第 9 行 include 实际存在，没有重复改写。主任务已在 fragment 启用上述 MFD/regulator，本组件冻结等待第三轮官方 Kleaf。I²C 控制器 MT6989 协议已由本代理落盘，尚未编译或实机验收，MT6681 音频 codec 的显式 SCP wake 消费者仍待其功能移植。

第三轮官方 Kleaf 日志 `构建记录/I2C与CPU调频-Kleaf编译.log` 实际报告 MT6681 core 六处 `-Wmissing-prototypes`。已核对目标 MT6681 源码/头及只读参考的 MFD、codec、MFD 头：六个函数没有导出或外部调用。`mt6681_codec_gpio_init`、`mt6681_Keyunlock`、`mt6681_LP_Setting`、`mt6681_Suspend_Setting`、`mt6681_InitSetting` 改为 `static`；无调用但保留的 `mt6681_Keylock` 标为 `static __maybe_unused`。只改六处函数定义的链接属性，函数体与寄存器序列不变，不修改头文件或降低 Werror。源码 SHA256 为 `b66384d698921e2bf2de90215e45cde5513d45a0eb8f4a94383ec83b33087afa`；该文件 `git diff --check` 实测退出码 0。重新冻结，第四轮官方编译结果待回填；没有自行运行旁路编译。
