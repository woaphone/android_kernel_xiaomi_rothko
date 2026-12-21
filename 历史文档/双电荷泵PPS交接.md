# rothko 6.18 双电荷泵 PPS 交接

## e2d6ae6f PPS 2.9 A 与 Recovery AK3

- 固定 20 V 不进入现有主充或双泵路径。PPS 由 2.7 A 调到 2.9 A 泵端反馈目标，保留 2 A 启泵、18 V/3 A 合约上限、12 A 电池限流以及温控和故障退档。按已有 17.3 V 样本估计目标约 50 W 输入，不是实测值。
- MT6989 Recovery 外部 initrd 中，在 LZ4 实际块边界识别下一 gzip 成员；确认 LZ4 正常结束并解析到 CPIO trailer 后再继续。原厂 Recovery 的 DVFSRC 处理及普通 Android 路径保留。Android 指纹窗口的触觉请求以 `IGNORED_FOR_SETTINGS` 在框架层结束，不改 AW86927 或用户设置。
- `交付/rothko-PPS2.9A与Recovery-AK3.zip`，仅 `rothko` / `rothko_global` 的活动槽 `boot`，保留模板 Android 14–18 检查；不修改 `vendor_boot`、`init_boot` 或 `vbmeta` 分区，不给重封镜像重签 AVB。Build ID `e2d6ae6f0e6944bddeace4d04df2a46cf8183427`。Kleaf、ZIP CRC 和对照 boot 重封/解包载荷核对通过，尚未安装。实机核对双泵合计 ADC 电流、OrangeFox 菜单和正常 Android 启动。

## 双泵快充状态栏

15:41 样本中小米 HAL 已读到 `55`，但双泵运行期间电池回调仍上报放电。运行 DT 的 `mtk-gauge/charger` 指向 MT6375；旧代码不汇总 rothko 双泵，主充隔离后不能反映实际充电。新版由 `mtk_battery_external_power_changed()` 读取 `cp_master` 和 `cp_slave` 的硬件 switching 状态，两泵都启转时将电池状态更新为 `Charging`。双泵启停用既有 `mtk-master-charger` 事件异步触发重算，不改慢充和 FULL/EOC 路径。PPS 仍为 2 A 启泵、最高 3 A 合约、2.7 A 反馈目标、18 V 请求上限。

- 交付 `交付/rothko-双泵状态栏修复-20261127/boot.img`。Build ID `f5e80dbf2df1c005342c232519968973b81b8fb2`，SHA-256 `694f30cc5a8cb6fc41f0c50643edd1e9c33a939ccd58879358d5bcc4d5996558`。官方 Kleaf 用时 212.902 秒，日志 `构建记录/双泵状态栏-Kleaf-20261127/编译.log`。同钥 AVB 验签、boot v4 和解包内核对照通过。尚未刷机。

实机验收：用同一 PPS 适配器保持插线，确认双泵 `online` 均为 1、`/sys/class/power_supply/battery/status` 为 `Charging`，且状态栏出现充电图标。然后验证拔线后图标消失、普通慢充图标正常。如果保持插线退回主充，应由主充实际状态接管。

## 260aefbc 双泵 2.7 A 带载

15:41 样本已确认 `18e3ca6b` 运行且小米 HAL 方法 14 返回 `55`。双泵末次带载采样为 16437 mV、890 + 932 mA，估算输入 29.948 W，合约一直受软件 2 A 限制。对照同机原厂泵端 17268 mV、合计 2729 mA（47.12 W），该次原厂 TUNE 目标为 2700 mA，适配器合约允许 3000 mA。

新改动限于 `rothko_pd_cp.c`。仍以最多 2 A 启泵，双泵稳定后按 APDO、适配器功率、热控和智能充电限流协商最高 3 A。电池侧目标上限 12 A；泵端合计反馈目标最高 2.7 A，输入或电池电流接近限值时降低请求电压。明显低于目标时每次最多上调 80 mV，接近目标用 20 mV，受既有 500 ms 节流、18 V 以及电池电压余量上限约束。退档和硬件保护沿用既有路径。新日志为 `SC858x: PPS running limit` 和原有的 `SC858x: last running sample`。

- 交付 `交付/rothko-双泵2.7A带载-260aefbc/boot.img`。Build ID `260aefbcd1e852d9511884834a7e867d971a1bda`，SHA-256 `a5ca7d1176870d6d77080da8a65d2f9168b5f603c116f1e286902b8489870958`。同钥 AVB 验签及官方解包载荷比对通过，内核配置、内建模块、符号 CRC 与 `18e3ca6b` 一致。
- 正式 Kleaf 日志为 `构建记录/双泵2.7A带载-Kleaf-154116/编译.log`，用时 195.782 秒。尚未刷写。上机时用同一适配器，保持插线至功率稳定，核对实际新合约和两个泵的电流。按泵端电压与双泵电流合计比对原厂样本，55 W 档位和合约上限单独记录。

## bd3b8e1c 原厂 55 W 显示与 UV32

交付 `交付/rothko-原厂55W显示与UV32-bd3b8e1c/boot.img`，Build ID `bd3b8e1cfc45a648439582b6949de45449333a0f`，SHA-256 `d878747990120148e45e7362d34d5f1d6aeb756c184ad8777e54ac858faca68a`。正式 `//common:rothko_dist` 构建用时 201.254 秒。配置、内建模块清单和 `Module.symvers` 与 `c5431e34` 逐字节一致。boot v4 为 64 MiB，最终镜像通过同钥 AVB 验签，解包载荷与正式 `Image.lz4` 逐字节一致。

**充电显示。** 小米服务在旧版缺少两个接口。`rothko_pd_cp_poll()` 读取当前显式 PD 合约及同端口 PDO，从增强型 PDO 计算适配器档位；5–21 V／3 A 的原厂样本归入 55 W。`mt6375_report_pd_tier()` 更新 USB 电源目录并在档位变化时向 charger 平台设备发送 uevent。用同一 PPS 适配器、保持插线并经无线 ADB 读取 `/sys/class/power_supply/usb/apdo_max` 和 `/sys/class/power_supply/usb/quick_charge_type`，预期分别为 `55` 和 `4`；物理断开后两者应为 `0`。同时检查锁屏充电动画。充电策略沿用 18 V／2 A 上限，实际功率使用双泵 ADC 验收。

**在线裕量。** `drivers/soc/mediatek/mtk-rothko-mcupm.c` 复用现有 Alive 的平台通道和同一把事务锁。启动时只查询 API 与 9 项拓扑，成功后才发布 `/sys/kernel/mtk_hwloop_uv/`。`status` 读取四域的实际 `k/32`。`set` 接收两个十进制整数 `域 k`，`domain_<id>` 接收单个 `k`（0–32），`reset` 接收 `1`，写操作需要管理员权限。内层 ACK、READY、返回码和单域写回读分别检查。活动槽 MCUPM 分区已只读核对为用户指定的默认 32/32 固件。首次上机只读 `status` 核对 9 项拓扑及四域值；等用户授权后再验收写回和复位。补丁 `MCUPM在线裕量接入.patch` 适用于上一版此驱动，已用 `git apply --reverse --check` 对照交付源码。界面显示、固件握手和动态调压仍待新内核实测。

2026-11-27。源码已写入 Ubuntu2404 的 `/home/ubuntu/rothko-android17-6.18/common` 当前工作树。上游基点为 `76bdb627c`，该工作树已有本设备其它移植改动。

## 源码入口

| 文件 | 运行路径 |
| --- | --- |
| `arch/arm64/configs/rothko_gki.fragment` | `CONFIG_ROTHKO_SC858X=y`，由现有 `//common:rothko_dist` 使用 |
| `drivers/power/supply/sc858x_charger.c` | 绑定 I²C 0x6e/0x6f 与各自 IRQ，识别 ID 0x81。停泵核对 CHG_EN 和实际 switching，IRQ 锁存故障并尝试停止本泵 |
| `drivers/power/supply/rothko_pd_cp.c` | 4:1 双泵 PPS 策略，在 `mtk_charger.c` 的原充电线程持 `charger_lock` 调用，使用同一 alarm |
| `drivers/power/supply/mt6375-charger.c` | `mt6375_pps_hold()` 拉低 CHG_EN/BUCK_EN 并回读。主充互锁期间，两字段的普通重新启用写入返回 `-EBUSY`。既有 USB 泵遥测转接到新驱动 |
| `drivers/usb/typec/mtk-tcpc/tcpm.c`、`pd_dpm_core.c` | 以连接代次约束 PPS 请求，由 PD PE 检查后构造真实 RDO。常规 PD 适配器在双泵持有期间拒绝切换合约 |

入口复用原充电线程的互斥和调度，快速充电选择沿用 PE5 允许位。模式为原机日志观察过的 4:1。第一版把 PPS 电压上限设在 18 V，电池电流目标上限 8 A，按 4:1 换算出的 PPS 请求电流上限为 2 A，还受 APDO、适配器功率和现有充电限流约束。准入要求 BMS 温度 10 至低于 42 °C，电池电压和 SOC 通过检查，且当前合约为物理同一连接的固定 5 V。

进入时先确认两泵停转和主充侧约 5 V，取得 TCPM 所有权，在 MT6375 关闭充电与 buck 后置高 GPIO215。主泵和 TCPC 电压均达到目标后开启双泵。运行时约每 500 ms 检查 BMS、泵故障和开关状态、GPIO、电压以及电流。模式配置保留泵硬件保护与 watchdog 的既有使能状态。

正常退出先确认两泵停转，再确认同一连接固定 5 V 合约，读取主泵和 TCPC VBUS。GPIO215 恢复后再用 MT6375 的新 ADC 转换核实 CHGVIN，随后释放互锁。物理拔线走 CC 分离与 TCPC 低电压确认分支。停泵、合约、ADC、GPIO 或恢复写入失败时，保留互锁并记录 `SC858x: exit unconfirmed, MT6375 interlock held`。同一连接只尝试一次启泵。

## 实机证据与待验收

原厂 6.1 同机样本在 `过程资料/原厂PPS无线取证.9n6l1t5r`。主日志第 45625、45631、45759 行保留约 5.01 V、GPIO 切换、CHGVIN 读到 0 且泵读到 16.23 V 的对时证据。第 46154、48436 行记录进入 TUNE 以及 16.95 V 带载，输入电流为主 1.17 A、从 1.179 A。拔线窗口第 502、526–535 行记录 CC detach、双泵关闭、ADC 关闭及 GPIO 恢复。

6.18 上待核验以下路径。

1. 核对两泵绑定和各自 IRQ，继而用当前原厂样本对应的 PPS 适配器验收 `SC858x: both pumps on`、两泵 switching 与持续电流。同步校对 TCPC VBUS 与主泵 VBUS。TCPC 在 GPIO215 拉高后是否和主泵一起读到 5 V 及调压是本版首先要确认的硬件条件。
2. 保持线材接入并通过现有充电策略结束直充，抓取实际 fixed 5 V 合约、双泵停转、CHGVIN ADC 和主充恢复的次序。另核对物理拔线和固定 PD 回归。
3. 核对温度保护、IRQ 异常和 watchdog 的真实关断行为。原厂样本只覆盖正常带载和拔线，暂无这些硬件故障样本。任一退出确认失败时，现场应看到主充继续互锁。

回退使用源码配置关闭 `CONFIG_ROTHKO_SC858X`。原有 `CONFIG_ROTHKO_SC858X_READBACK=y` 会重新选中旧的停泵与回读绑定，固定 PD 继续由既有路径处理。

## 构建回执

官方 Kleaf `//common:rothko_dist` 完成，退出 0，耗时 222.847 秒。沿用 `rothko_nogz_vhe_n12_power_defconfigs` 和普通 pstore。最终配置相比暂时测试版只增加 `CONFIG_ROTHKO_SC858X=y`，内建清单只增加 `kernel/drivers/power/supply/sc858x_charger.ko`。在最终 `System.map` 已核对泵 initcall、`rothko_pd_cp_poll`、`mt6375_pps_hold` 和 TCPM 同连接请求与固定 5 V 退档符号。

- Build ID 为 `00d24c9f3929212e2688c5a32b73bb89a1f2cf0e`。
- Dist 为 `/home/ubuntu/rothko-android17-6.18/out/rothko/双泵PPS-dist.Zz36dNe1`。
- `Image.lz4` 为 33,736,888 字节，SHA-256 为 `73ef52ad7fec387fc9fa2199f2a9c116184c824f6e9ec38ce72aa446478ccbc5`。
- 完整日志位于 `构建记录/双泵PPS-Kleaf.LCnJOEur.log`。

复编从 Kleaf 工作区执行，输出目录使用新建的路径。

```bash
tools/bazel run --jobs=8 --lto=none \
  --//build/kernel/kleaf:autoload_build_config_constants=if_unset \
  --defconfig_fragment=//common:rothko_nogz_vhe_n12_power_defconfigs \
  //common:rothko_dist -- --destdir="$new_dist"
```

## 启动镜像交付

已用官方 mkbootimg 与 avbtool 1.4.0 封装并签名。交付位于 `交付/rothko-双泵PPS-普通pstore-00d24c9f/boot.img`，64 MiB、boot v4、legacy LZ4。AVB SHA256_RSA2048 公钥指纹与上一版相同，flags 和 rollback 值均为 0。签名与 boot 哈希校验通过，解包内核与正式 dist 的 Image.lz4 逐字节一致。

- boot.img SHA-256 为 `2a48971a3bb45152612f5016ce6f0513f260e55a63375710ccfb8d199abb93ef`。
- 首次实机日志在「过程资料/双泵PPS首次实机.ytk868t9」。双泵已绑定，PPS 达到 15.750 V，随后保持插线退回固定 5 V 并释放 MT6375 互锁。主、从泵均在启泵前锁存 TSBAT，电池温度日志约 33 °C。运行 DT 给两泵的 tsbat-flt-disable 为 1，当前驱动保留硬件原状态。稳定双泵、带载退出、真实温控和 watchdog 仍待验收。

## TSBAT 启泵修复

同机 DT 两个 SC858x 节点的 tsbat-flt-disable 为 1。新包在 rothko 主从泵的 PPS 准备入口应用并回读这个字段。初始化成功后仅清除旧的 TSBAT 软件锁存，新出现的泵故障仍导致停泵。升压前复查两泵锁存，启泵前再读 BMS。

- Build ID 为 `803e061eefde20ad9fccfbb47061699cc2bde6ef`，官方 Kleaf 整核退出 0。日志位于 `构建记录/双泵TSBAT修复-Kleaf.ZCb6etLI.log`。
- Dist 为 `/home/ubuntu/rothko-android17-6.18/out/rothko/双泵TSBAT修复-dist.uCFNaz2I`，Image.lz4 SHA-256 为 `a3f52eb353078a1d90c2e93bf3dc6fb8e2c7b52ede9e6d16cdedd73e4190a1cd`。
- `交付/rothko-双泵TSBAT修复-普通pstore-803e061e/boot.img` 是 64 MiB boot v4，同一 AVB 公钥验签与解包载荷对照通过。SHA-256 为 `3d4825aa55fc8bc58143aa8802291cea103f0cdd7dd193720e9732340bdf09c6`。
- 还需在 6.18 上用同一适配器确认实际双泵 switching、电流和退档。

## 双泵启泵前稳压

在 `803e061e` 的实机日志中，PPS 实测升到 15.750 V，两颗泵随后报 `pin diag fail` 并退出到固定 5 V。原厂同机这段 4:1 样本从 PPS 合约成立到第一次启泵约 1 秒。原厂低端余量参数随电池电压变化，3935 mV 时为 472 mV，3848 mV 时为 461 mV。

`rothko_pd_cp_poll()` 在请求 PPS 且首次 VBUS 入窗后，通过原充电轮询维持泵关闭至少 1 秒。启泵前重新核对连接代次、PPS 合约、GPIO215、BMS、限流和两泵状态。TCPC 与主泵 ADC 电压须达到四倍电池电压加 12% 电池电压的启动下限，同时满足目标电压及两测点一致性要求。条件不满足或 IRQ 报故障时沿用停泵和固定 5 V 退档。保留 pin diag 故障停泵。

- 正式 Kleaf Build ID `e8fe304d8343d1e4aca58d37ab81a383abf59464`，退出 0。构建日志位于 `构建记录/双泵稳压-Kleaf.xSYFfeXP/编译.log`。
- `交付/rothko-双泵稳压修复-普通pstore-e8fe304d/boot.img` 为 64 MiB boot v4。沿用上一版公钥、AVB 算法、盐和属性。本次 avbtool 版本为 1.3.0。交付文件验签和解包内核对照通过。SHA-256 为 `74cd76fb97d25e5d386d1ead6db0c3907e8de85bcad2a4d25ffa376221f02f46`。
- 使用同一 PPS 适配器复测时，记录 `PPS settled, enabling pumps` 之后是否出现双路 switching 与持续输入电流。如果再次报 pin diag，按该标记对齐故障时间。如果出现 `PPS VBUS outside enable window`，需确认当时的主泵和 TCPC 电压。

## 启泵前 PPS 步进调压

`e8fe304d` 实测协商 15520 mV / 2000 mA，稳压后的 TCPC 样本为 15425 mV，低于启泵下限 15429 mV，触发固定 5 V 退档。TCPC ADC 分辨率为 25 mV，本次在写入 CHG_EN 前结束。

同机原厂 `pd_cp_manager.ko` 的 `pdm_main_sm` 内联 INIT_VBUS 在 0x1ed8–0x1f18 按主泵 ADC 与目标窗口选择方向，0x2258–0x2294 将请求电压按比例乘 20 mV 调整后交给适配器。4:1 实机日志中的请求为 16294、16374、16454 mV，入窗后才进入 ENABLE_CP。上下限对应四倍电池电压加该值的 3% 和 10%。

本版在原充电轮询中复用该方向和 80 mV 步长。双泵保持关闭，最多调整 6 步，每次重查同一连接的合约、GPIO、限流和双 ADC。启泵须两路 ADC 都进入窗口。PPS 上限仍为 18 V／2 A。严重电压偏差、双测点不一致、协商失败、硬件故障或耗尽步进时走原退档路径。

- Build ID 为 `4dc488a9324cee7fecd87048ec2e82befde2afb8`。正式构建日志位于 `构建记录/双泵启动调压-Kleaf.X6s1bOsU/编译.log`。
- 成品位于 `交付/rothko-双泵启动调压-普通pstore-4dc488a9/boot.img`。64 MiB boot v4，同钥 AVB 验签、启动头和解包载荷对照均通过。镜像 SHA-256 为 `9f80bb9905ea5ec62720aecc2e941bbabc4177271486b503836911f611ac07fd`。
- 复测关注 `PPS startup tune` 的两个 ADC 读数，`PPS settled, enabling pumps` 后的双泵 switching 与持续电流，以及同一连接退档。pin diag 是否重现仍需实机核对。

## c5431e34 双泵初始化与开关状态确认

桌面 14:03 样本运行 `4dc488a9`。启动后 342.186713 秒进入启泵分支，TCPC 实测 15475 mV，PPS 请求 15560 mV。主从泵在 342.307090 和 342.308006 秒报告 `pin diag fail`，343.877954 秒确认退回固定 5 V。该样本没有双泵带载。故障位由同机二进制的 IRQ 表和字符串重定位核对。

原厂 Android 14、同机 Android 15 和 Android 16 的 `sc858x_init_device` 均在 `0xfb8–0xfc4` 向 `0x7c` 写 `1`。6.18 旧驱动缺此写入，同一启动退档后主从回读均为 `0`。新版在两路各自 `sc858x_cp_prepare_pps()` 中写入，执行时两泵已停、主充互锁、当前合约为固定 5 V。I²C 返回错误会阻止 PPS 升压。外部参考驱动将另一处差异 `0x40[7]` 定义为禁用输入反向电流保护，本版维持其原状态。`0x7c` 的逐位定义和其对 pin diag 的独立影响待验证。

原厂成功样本从主泵 CHG_EN 到可见双路各有 285/295 mA 约 362 ms。新版最多等 500 ms 确认两泵 switching，轮询期间检查两路的软件故障锁存。若故障仍发生，IRQ 日志带寄存器地址及同次读取的原始值。无故障而未开关时有明确的 switching 超时日志。输出为 `交付/rothko-双泵启泵初始化-普通pstore-c5431e34/boot.img`。

- Build ID `c5431e34ab7f50446b0ded40798ad50fab828d83`。官方 `//common:rothko_dist` 用时 214.199 秒，退出 0，记录 `构建记录/双泵启泵初始化-Kleaf-140310/编译.log`。与 `4dc488a9` 的 `.config`、`modules.builtin`、`Module.symvers` 逐字节一致。
- 64 MiB boot v4，AVB 1.3.0 同钥签名及最终交付副本验签通过；解包载荷与本次正式 `Image.lz4` 逐字节相同。SHA-256 `4655dc3d85f9eeaa06e1aa4f3ec93c3dde1981e05ef1b82c59cebcab682b0a6d`。
- 实机验收待完成。用同一 PPS 适配器，保持插线，通过无线 ADB 核对新 Build ID、`both pumps on`，以及 `/sys/class/power_supply/{cp_master,cp_slave}/{online,current_now}`。两路应均为 online 且输入电流持续为正（µA），再核对退档。首次故障的时间与寄存器原值可以区分硬件报警和软件等待超时。
