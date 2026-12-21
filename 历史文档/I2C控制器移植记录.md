# I²C 控制器移植记录

日期：2026-11-22。设备：rothko / MT6989。目标：Android17 / Linux6.18.33。

当前状态：I²C 补丁及新代理审查修复已完整保存到 `/home/ubuntu/rothko-android17-6.18/common/drivers/i2c/busses/i2c-mt65xx.c`，`git diff --check` 通过，源码冻结并交主任务第三轮官方 Kleaf。尚未编译通过或实机验收。下文“待应用”是第二轮期间的准备记录，当前状态以文末接续核验为准。

## 来源

硬件依据为 Android15 `OS2.0.207.0.VNNTWXM` 实机运行树 `固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/取证结果/设备树/实机运行.dts`。软件参考为只读 OP MT6989 模块仓库 HEAD `d60d564c82de298fe4909657c31c29c73ba25aba` 下 `kernel/kernel_device_modules-6.1/drivers/i2c/busses/i2c-mt65xx.c`。

现有目标 `common/drivers/i2c/busses/i2c-mt65xx.c` SHA256：`97a7193f00827341b26f074ed26fb5b4ed7839e45b87b7a2a2c03681c46d7b69`。准备待用补丁前后该文件未改动。

待用文件：`过程资料/I2C移植待用/i2c-mt65xx.c`、`待应用-MT6989-I2C控制器.patch`。它们是等待构建冻结结束后应用的源码变更，不是交付内核或替代构建产物。

## 实机控制器

所有下列节点均为 `mediatek,mt6989-i2c`，两个 MEM resource 分别用于控制器与 APDMA；clock-names 是 `main`、`dma`，clock-div 为 1。

| 总线 | 控制器 base | DMA resource base / size | 特殊通道 |
|---|---|---|---|
| I²C0 | `0x11f00000` | `0x11300200 / 0x80` | 0 |
| I²C1 | `0x11d00000` | `0x11300280 / 0x80` | 0 |
| I²C2 | `0x11d20000` | `0x11300300 / 0x100` | 0 |
| I²C3 | `0x11d01000` | `0x11300400 / 0x80` | 0 |
| I²C4 | `0x11d21000` | `0x11300480 / 0x100` | 0 |
| I²C5 | `0x11d02000` | `0x11300580 / 0x80` | 0 |
| I²C6 | `0x11f01000` | `0x11300600 / 0x80` | 0 |
| I²C7 | `0x11d22000` | `0x11300680 / 0x100` | AP `0x100`，SCP shadow `0x200` |
| I²C8 | `0x11d23000` | `0x11300780 / 0x100` | 0 |
| I²C9 | `0x11d03000` | `0x11300880 / 0x100` | 0 |
| I²C10 | `0x11280000` | `0x11300980 / 0x80` | 0 |
| I²C11 | `0x11281000` | `0x11300a00 / 0x80` | 0 |
| I²C12 | `0x11282000` | `0x11300a80 / 0x100` | 0 |
| I²C13 | `0x11283000` | `0x11300b80 / 0x100` | 0 |
| SCP I²C1 | `0x1cbb1000` | `0x1cb53180 / 0x100` | 控制器 `0x200`，DMA `0x80` |

各普通控制器的 IRQ 来自实机 GIC 描述；I²C0–13 的 SPI 编号连续为 `0x12b`–`0x138`。SCP I²C 的 SPI 为 `0x321`。控制器 resource size 都为 `0x1000`，带通道 offset 的实际使用寄存器仍落在该窗口中；DCM 寄存器虽存在于表中，MT6989 的 dcm flag 为零，不访问其高偏移。

`main` clock 来自相应 IMP IIC wrap 或 SCP IIC provider；全部 `dma` 取 PERICFG 的 clock ID `0x14`。这些 clock provider 已由时钟分工移植。I²C 节点的 `scl-gpio-id` / `sda-gpio-id` 在参考驱动仅用于诊断，不等于 pinctrl 配置；实机节点没有为每个 I²C 控制器声明新的 pinctrl state，待用驱动保留原平台/固件选择的 pin 机制，不自造 GPIO 切换或 charger reset。

SCP I²C 下实际挂 `mt6681-pmic@6b`。其属性为 `clk-src-in-hz=0x7bfa480`、`ch-offset-i2c=0x200`、`ch-offset-dma=0x80`、`scp-wake-en=1`；VLP base `0x1c00c000`，SCP power status `0x1cb21124` / mask `0xf0000`，sleep control `0x92c`、wakeup mask 1、pre-wakeup mask 2、sleep status `0x930` / mask 1。

## 为什么不能只添加 compatible

6.18 原驱动没有 `mt6989-i2c` match。其较新通用 v3 表已包含 slave address 偏移 `0x94`，但仍缺少本设备的以下执行机制：

- `speed_ver=1` 的 high/low sample-step 占空比算法、CLK_EXT_EN 调整及对应时序编码。
- 多通道寄存器访问 offset、AP shadow mode、AP/SCP MCU IRQ 路由和错误后的 shadow 仲裁恢复。
- 16 字节 FIFO PIO 与超过 FIFO 后的 DMA 选择。SCP 通道在参考中明确禁止 DMA；6.18 现有路径始终 DMA，不能正确服务该 MT6681 控制器。
- HS I3C master-code FIFO / HFIFO 处理。
- SCP 的显式唤醒请求/释放硬件协议及该通道的 suspend/resume 行为。

参考 MT6989 data 是 reg-v2、auto_restart、aux_len、timing_adjust、ltiming_adjust、APDMA handshake、DMA version 1、36 bit DMA address、slave address version 1、FIFO 16。仅增加 match 或直接复用 mt8192/mt8188 data 会漏掉实际上述操作。

## 待应用变更

保持 6.18 原有 SoC tables、通用 transfer、clk bulk、DMA buffer API、IRQ handler 和 adapter 注册流程；新增 MT6989 独立 init / speed / transfer callbacks，只有其 data 选择这些回调。其他 SoC 没有通道 offset，继续原来路径。

新增 MT6989 的 register table，保持参考中的寄存器常量与字段；增加 channel offset、SCP wake 状态和必要硬件参数。MT6989 callback 保留原 FIFO/DMA、WRRD/连续 write、shadow reset / resume、DMA 36 bit 高地址、HW handshake、HS master-code 与状态检查流程；排除 OP 产品特定的 camera 按地址改速、charger GPIO reset、QoS 和诊断计数分支。

MT6989 speed callback 使用原参考算法，真实计算失败返回 errno；SCP 通道使用 DT 给出的源频率。SCP noirq suspend/resume 保持参考中不重置该通道的动作。删除的 OF match helper 改为 `device_get_match_data`，使用 6.18 正常接口。

SCP wake 的实际调用者在参考 `sound/soc/codecs/mt6681.c`；其 private header 声明 request/release，codec 在访问序列前后显式调用。待用补丁保留这两个真实导出 API 和原 VLP register 操作，将状态按 adapter 保存，超时返回错误。没有新增“每次 I²C 传输自动唤醒”的默认机制。单独导入 PMIC MFD 不代表完整音频访问生命周期已经迁移。

配置仍使用现有 `CONFIG_I2C_MT65XX`，模块名 `i2c-mt65xx.ko`。未新增另一套 Kconfig/Makefile 或旁路 controller。

## 当前验证

已读取最终实机树与参考真实调用路径，确认 15 个控制器资源、channel、clocks、IRQ、源频率和 SCP wake 描述。已读取 6.18 原始驱动全部相关结构、register tables、probe/PM、DMA/IRQ/transfer 路径。待用 diff 尚未应用到 common，尚未通过官方编译或设备传输验收。

下一步是第二轮官方构建结束后应用此 diff，再由主任务的 `//common:rothko_aarch64` 启用 I²C 配置编译，处理实际错误。没有刷写、旁路 make 或自制镜像产物。运行变化仅为目标新内核的真实 I²C controller 协议；未增加额外持久化、启动任务或后台行为。

## 新代理纯文字接续审查

用户要求停止旧 clocks 代理后，新代理独立读取真实落盘文件，未恢复旧会话。确认 live I²C 文件仍是上述 `97a7193f...` 基线且无 diff；待用源码和 patch 一致。确认 MT6363 regulator 已在第 9 行包含 `linux/of.h`；MFGCFG 没有实际运行 DT 节点且 binding 不定义其旧 ID，由主任务禁用配置，不新增虚构 ID。

第二轮构建结束后已应用 I²C 待用 patch，继续审查和修正本组件。已修正连续写聚合总长度写入 16 位字段发生截断、早退分支泄漏聚合 buffer、SCP wake 超时留下 wake 请求位、debug 在 SCP offset 上读取 DCM 高偏移越过映射窗口等实际错误。IRQ flags 保持 6.18 基线的 `IRQF_NO_SUSPEND | IRQF_TRIGGER_NONE`，MT6989 的现有 `IRQF_NO_SUSPEND` 行为亦保持（`IRQF_TRIGGER_NONE` 为零）；probe 不再把真实 parse errno 都改成 `-EINVAL`。

正在核验 timeout/ACK/仲裁丢失后的硬件 reset、shadow 仲裁恢复和 DMA unmap 顺序；尚未正式编译。实机运行树位于 `/home/ubuntu/rothko-6.18-适配/固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/取证结果/设备树/实机运行.dts`，Windows 文档目录下没有另一份同名固件树。

接续收尾已完成：timeout 返回 `-ETIMEDOUT`、ACK 返回 `-ENXIO`、仲裁丢失返回 `-EAGAIN`、配置错误返回 `-EIO`，各失败路径先执行真实 reset 和必要 shadow 仲裁恢复再解除 DMA 映射，失败读 buffer 不复制回调用方。仅 MT6989 的 IRQ 完成条件新增仲裁/配置错误；FIFO polling 等待事务完成或明确仲裁/配置错误，不因单独 ACK 状态过早返回。SCP FIFO 写入在十次原状态检查后仍不就绪时返回 `-EIO`，不继续发 START。MT6989 声明 `I2C_AQ_NO_ZERO_LEN`，与本控制器已有非空 buffer 传输机制对应；SCP 超过 16 字节仍拒绝 DMA。

重启后重新读取 live 文件及失败收尾，第三轮编译前按实际基线恢复上述 IRQ flags，完整保存的 SHA256 为 `71730c76babef3d65dfaa89ccdaa6f2aa46e370cc246ba2e3ccfd043cd212235`。`git diff --check -- drivers/i2c/busses/i2c-mt65xx.c` 再次通过；没有重复 apply。Kconfig/Makefile 沿用 `CONFIG_I2C_MT65XX` → `i2c-mt65xx.ko`，主任务需要在 fragment 启用 `CONFIG_I2C_MT65XX=y` 才会参与本轮 builtin 验证，后续可改为 `m` 并按 6.18 ABI 编译。本组件源码已冻结，等待第三轮官方编译错误或通过结果；MT6681 codec 尚未导入，显式 SCP wake 的音频消费者迁移与设备传输验收仍未完成。

第四轮官方 Kleaf（日志 `构建记录/MT6681声明修正-Kleaf编译.log`）实际报告五处 `I2C_RESUME_ARBIT` 未定义。已核对只读 OP MT6989 的真实 I²C 实现第 42 行为 `#define I2C_RESUME_ARBIT (1 << 1)`，其 timeout/ACK 恢复也读写 shadow `OFFSET_START` 的此 bit。仅迁入该原定义，既有五处读写和失败收尾不变。修正后源码 SHA256 为 `f12cd32905be20f9dbb871991c892a855b28dc29bdbf1083e4390ad877169db0`，该文件 `git diff --check` 实测退出码 0；重新冻结，交主任务第五轮官方编译。当前主任务实际将 `CONFIG_I2C_MT65XX=m` 和 `i2c-mt65xx.ko` 纳入官方 Kleaf，取代上段第三轮准备时的 builtin 配置建议。
