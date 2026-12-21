# DVFSRC 与 UFS PHY 移植记录

## 本次范围

目标为当前 Android 15 / OS2.0.207.0.VNNTWXM 的 rothko / MT6989，基线源码 `/home/ubuntu/rothko-android17-6.18/common`。本代理只维护 DVFSRC SoC 驱动、其 regulator 单文件以及 UFS PHY；Kleaf、主配置由主代理维护，regulator Kconfig/Makefile 由 clocks 代理维护。

## 已确认缺口

- 当前真实节点 `/soc/dvfsrc@1c00f000` compatible=mediatek,mt6989-dvfsrc，资源为 DVFSRC 0x1c00f000/0x1000 和 SPM 0x1c001000/0x1000。UFS dvfsrc-vcore-supply 指向它的 dvfsrc-vcore 子节点，电压范围 575000..825000 uV。
- 6.18 原有 DVFSRC 不匹配 MT6989；MT6989 使用不同的请求/目标/当前 gear 寄存器。OP MT6989 获取有效 vcore gear 从 0x6ac[10:8]，request 从 0x18[6:4]，不能只追加 compatible 到旧 SoC 数据。
- 原厂 DVFSRC regulator child 没有 compatible，OP 主驱动创建 mtk-dvfsrc-regulator 平台子设备；6.18 原有 regulator 要求带 compatible 的 DT 子设备，需补真实原厂枚举方式。
- 当前 UFS PHY compatible 仍为 mediatek,mt8183-ufsphy，但 mphy-ver=1 且没有 unipro/mp clocks。6.18 原有 PHY 无条件取两个 clock，并按旧版本写 PLL/CDR/DIFZ 寄存器，不能原样用于 MT6989。OP 对 mphy-ver>0 保留固件管理的 PHY 电源路径，只有 ver=0 才执行这些旧版本寄存器/clock 操作。

## 已落盘实现

源码修改范围：

- `drivers/soc/mediatek/mtk-dvfsrc.c`：新增 MT6989 SoC 数据、动态 OPP 表和真实请求/等待路径。
- `drivers/soc/mediatek/mtk-dvfsrc-start.c`：新增原厂固件 late START；`drivers/soc/mediatek/Makefile` 将其纳入现有 MTK_DVFSRC 构建入口。
- `drivers/regulator/mtk-dvfsrc-regulator.c`：新增 MT6989 nominal 电压表和原厂无 compatible 子节点的枚举适配。
- `drivers/phy/mediatek/phy-mtk-ufs.c`：读取 mphy-ver，保留原厂 ver=1 host/firmware 电源管理路径，ver=0 继续原有 clock 与 PLL/CDR/DIFZ 实现。

没有修改主配置 fragment、BUILD.bazel、clock/pinctrl/SPMI/PMIC 或 UFS host/core。regulator Kconfig/Makefile 经 clocks 代理核验已有完整入口，不需新增。

### DVFSRC 实际调用路径

1. MT6989 parent probe 映射真实 DVFSRC MMIO，调用 SiP function 0x506、command 0（INIT），不成功则返回错误。
2. INIT 成功后读取 BASIC_CONTROL[26:20] 的最大 OPP 编号；与 OP MT6989 helper 一致，0 视为固件 OPP 表尚未初始化并返回 -EINVAL，不伪造默认表。
3. LEVEL_LABEL_L=0xfc 与 LEVEL_LABEL_H=0x6b0 每 32-bit 寄存器存两个 16-bit OPP gear 记录；按硬件最大编号反序建立完整动态 OPP 表，vcore gear 为记录[2:0]，dram gear 为[15:12]。这张表来自真实 MMIO；SMC commands 4/5 在 OP helper 中仅查询电压/DDR 频率元数据，未冒充 gear 来源。
4. 完成表初始化后才赋 parent drvdata 并注册 regulator/start 子设备，MT6989 curr_opps 始终指向有效动态描述符。
5. regulator 的 VCORE selector 调用现有 6.18 `mtk_dvfsrc_send_request(..., MTK_DVFSRC_CMD_VCORE_LEVEL, selector)`，写 SW_REQ=0x18[6:4]，在 CUR_TAR_GEAR=0x6ac[10:8] 轮询实际 vcore gear 达标。nominal selector 表为 575000、600000、650000、725000、825000 uV。
6. OPP 请求按动态表翻译成 vcore + dram gear，一次 RMW 写 SW_REQ[6:4]/[15:12]，等待 CUR_TAR_GEAR[10:8]/[3:0] 两者均达标。请求索引越界明确返回 -EINVAL。VCORE 与 OPP 对同一寄存器的真实并发 RMW 通过 req_lock 串行化，防止丢失字段。
7. START 子驱动在 late_initcall_sync 调用同一 SiP function、command 1，释放原厂固件初始化期间的高 OPP 锁；不加入 OP panic/debug/AEE 扩展。

带宽请求使用 MT6989 的 SW_BW=0x1e8、SW_PEAK_BW=0x1f4、SW_HRT_BW=0x20c，normal/peak 100 MB/s 单位、HRT 30 MB/s 向上取整，最大 1023，均依据 OP MT6989 真实实现。

### 空表与返回语义审计

首次实现中 OPP callback 留空会沿 6.18 原有“缺回调返回 0”的行为静默忽略请求；主代理审计后已用上述真实动态 gear 表及 OPP callback 修正。MT6989 的有效 vcore/OPP 等待均直接读取 0x6ac，不调用依赖静态旧 SoC OPP 表的 wait helper。非法 current raw level 采用 U32_MAX 标记，未当成正常 level 0；当前 API 未额外引入它作为可索引表项的查询返回值。

仍沿用 6.18 `include/linux/soc/mediatek/dvfsrc.h` 的现有命令枚举与 int 返回接口；没有把 6.1 私有 header 的不同数字枚举混入同名符号。未知命令返回现有 -EOPNOTSUPP。其他已有 SoC 的静态 OPP 数据和调用行为保留。

### UFS PHY 实际路径

当前 A15 的 PHY 使用 mphy-ver=1，原厂源在此版本不执行 ver=0 的 clock/模拟寄存器电源动作，而由 UFS host/firmware 管理。新增属性分支实现这一实际版本协议，避免对不存在的 unipro/mp clock 进行 devm_clk_bulk_get，或写入 ver=0 的 PLL/CDR/DIFZ 控制。PHY provider 仍正常映射并注册到真实 /soc/ufsphy@112a0000；host 的固件供电命令由主代理的 UFS host 移植承担，未在 PHY 中伪造 SMC 或固定 regulator。

## 验证与状态

- 已运行 `git diff --check`，通过。
- 已运行内核官方 checkpatch.pl：最新已跟踪 diff 428 行，0 errors / 0 warnings；新增 start 文件 48 行，0 errors / 0 warnings。
- 源码已向主代理报 READY 并冻结，等待主代理第二轮官方 Kleaf 全链构建；尚未声称这两个新组件已编译成功或在设备上运行。
- 所需内建配置为 CONFIG_MTK_DVFSRC=y、CONFIG_REGULATOR_MTK_DVFSRC=y、CONFIG_PHY_MTK_UFS=y，由主代理纳入主 fragment。

新增行为仅限本任务所需的驱动 probe、MMIO DVFS 请求、SiP INIT/late START 与 PHY 版本分支；未增加额外持久化、启动任务或后台行为。原 OnePlus/Xiaomi 源码与手机保持只读，未刷写。

## 后续边界

MT6989 基本 DVFSRC 请求/供电及动态 gear 表已实现，仍需官方构建与设备验证。OP 的 devfreq/ICC 配套、SMC 电压和 DDR 频率元数据辅助查询、debug/forced OPP/DDR ceiling 等没有被此记录宣称已全部迁移；后续 Android 驱动调用应逐条沿真实接口接入，不能加载原厂 6.1 KO 或将缺失 helper 返回 0 当作兼容完成。
