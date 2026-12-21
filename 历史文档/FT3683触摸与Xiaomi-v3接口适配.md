# FT3683 触摸与 Xiaomi v3 接口适配

设备：rothko / Redmi K70 Ultra / MT6989。源码：`/home/ubuntu/rothko-android17-6.18/common/drivers/input/touchscreen/rothko/ft3683/`。

## 已实现

- `CONFIG_TOUCHSCREEN_FT3683_ROTHKO` → `focaltech_touch_rothko.ko`。通过 A3 / 9F 寄存器读取运行芯片 ID，仅接受 `36 83`；不使用 FT3681 的 `56 62` ID。
- 读 SPI：`address A0 length_hi length_lo` + 3 字节 dummy，payload 从字节 7 开始，末尾 CRC 小端，初值 FFFF、多项式 8408。读错误、状态位 A0、CRC 不一致均返回真实错误。
- IRQ 读取寄存器 01 的触摸包；`data[1] >> 4` 分型：type0 为 base2 / 6B；type2 为 base4 / 8B，16 倍细分坐标再乘 DT factor / 16；type8 为 base4 / 6B。触点 ID 与 down/contact/up 从真实包解码，原 MT 协议 B，上限 10 点。
- 使用实际 DT `focaltech,reset-gpio`、`iovdd_focal` / `avdd_focal`、`pmx_ts_active` / `pmx_ts_suspend` / `pmx_gt_spi_mode` 和 `focaltech,display-coords`。系统挂起写 A5=03，恢复硬件复位再读取芯片 ID。
- `CONFIG_XIAOMI_TOUCH_COMMON_ROTHKO` → `xiaomi_touch_common.ko`。在 FT3683 实际识别成功后建立 `/sys/class/touch/touch_dev/resolution_factor` 与 `palm_sensor`；前者来自实际 DT factor，后者实际读取 FT 9B 寄存器。
- `/dev/xiaomi-touch` 保留 OS2 v3 模式请求的 type `T`、nr0、size520 与字节布局：`u8 touch_id, u8 command, u16 mode, u16 length, u16 reserved, s32 values[128]`，32/64 位一致。接口只转发已注册的真实控制器回调。

## 原始证据

只读原 KO：`/home/ubuntu/rothko-6.18-适配/固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/取证结果/platform-ramdisk/lib/modules/focaltech_touch_rothko.ko`，同目录 `xiaomi_touch_common.ko`。

- `fts_get_chip_types` E598：E5FC 比较高 ID 36，E608 比较低 ID 83；`fts_get_ic_information` D9B8 / D9C0 读取 A3 / 9F。
- `fts_read` 3373C：33844 控制 A0，3382C payload 偏移 7，33908 初值 FFFF，33860 多项式 8408；3399C–339AC 拼接 CRC 小端。
- `fts_irq_handler` 77D4–77F0 设置 reg01；8624 取 type；8954–8AF0 普通 6B；8B78–8C64 超分辨率 8B；8C68–8D18 扩展头 6B。
- 实际运行 DT `spi6@11016000/xiaomi_touch@0`：共享 compatible `xiaomi,touch-spi`；FT 独立属性及 factor100，坐标范围 `<0 0 0x1dc8f 0x4235f>`。
- common 的 `xiaomi_touch_dev_ioctl` 6DCC 校验 type54，6DF0 提取 ioctl size；`xiaomi_touch_mode` A9DC 校验 size208（十六进制，520 字节）；`xiaomi_touch_set_mode_value` B188 / B18C / B190 对应头部与 values 偏移。
- `xiaomi_touch_sys_init` 原类名 `touch`、设备名 `touch_dev`；原 `palm_sensor` 对应 Focal IRQ 中 7810 读取 9B。

## 当前边界与验收

这是 FT3683 基础输入驱动及真实 Xiaomi 查询/请求传输；私有游戏、工厂测试、固件更新、raw-data mmap、显示灭屏手势和全部 Xiaomi HAL 模式尚未重建。FT 没有注册模式请求回调，这些 ioctl 返回 `EOPNOTSUPP`，不返回伪成功，也不声称完整 HAL 可用。

主代理集中接入父 Kconfig / Makefile 与配置片段后编译。本文记录时尚未运行这两个组件的构建，也未连接手机验证。实机验收应确认芯片绑定、`fts_ts` 多点 down/up、坐标范围与 palm 查询；Goodix 设备应由原生 Goodix 驱动识别。两者同节点候选绑定必须在真实芯片识别失败时退出。

未增加额外持久化、启动或后台行为；sysfs 与 misc 设备随实际驱动绑定建立和注销。
