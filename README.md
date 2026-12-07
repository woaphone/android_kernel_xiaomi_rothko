# Redmi K70 Ultra（rothko / MT6989）ACK 6.18.66 单内核适配

本分支提供 **Redmi K70 Ultra（`rothko` / MT6989 / 天玑 9300+）** 的 **Android Common Kernel（ACK）`android17-6.18-lts`（6.18.66）** 单内核适配源码，基于上游 [Android Common Kernel](https://android.googlesource.com/kernel/common/+/841e14e620234600bd125d0a860a7a8039446620) 提交 `841e14e620234600bd125d0a860a7a8039446620` 整理而来。

- **当前实机发布版本**：`6.18.66-android17-6-g841e14e62023-ab17127459-woaphone-4k`
- **ELF Build ID**：`7355fc868db1498e4a52ddfe15b0b113ea8d23ba`（短号 `7355fc86`）
- **实机验证环境**：官方 HyperOS 4.0 / Android 17（`OS4.0.2.0.XNNCNXM`，SDK 37）与 HyperOS 3 / Android 16，SELinux `Enforcing` 正常开机运行。

## 当前成果与已修复功能

单包 AnyKernel3 内置全套平台驱动，无需修改 `vendor_boot` / `vendor_dlkm`，主要子系统及修复项如下：

- **Android 17（HyperOS 4.0）单内核直启与 SELinux 兼容**
  - `kernel/module/main.c`：针对原厂 `vendor_boot` 携带的 6.1 模块（`vermagic` 为 `6.1.*-android14-*`）返回 `-EEXIST`，适配 Android 17 第一阶段 `/init` 强校验而不触发 `Failed to load kernel modules` panic。
  - `security/selinux/ss/services.c`（`CONFIG_SECURITY_SELINUX_ROTHKO_COMPAT`）：在加载策略时适配 Android 14（v34.0）vendor 策略与 Android 17 平台策略差异——关闭 `POLICYDB_CAP_NETLINK_XPERM` 以对齐原厂 6.1 行为、放行 `/proc/bootprof` / `sysfs_memory` / `vendor_sysfs_displayfeature` / `sysfs_cpu_map` / `sysfs_batteryinfo` / `/proc/ged` 内核节点访问，并对 `netutils_wrapper` 继承 modem fd 与 `cameraserver` `fowner` 添加 `dontaudit`，实机 AVC 总量减半、关键项全部清零。
  - 版本号对齐标准 Android 17 GKI 格式：`6.18.66-android17-6-g841e14e62023-ab17127459-woaphone-4k`。
- **显示、GPU 与多媒体**
  - **NoGZ EL2 VHE 与原厂 GZ EL1 双兼容 GPU SMMU**（`arm-smmu-v3.c`）：仅在 EL2 直驱（`is_kernel_in_hyp_mode()`）时禁用 GPU SMMU DMA 一致性队列，EL1 模式遵循固件 DT 一致性配置，避免双模式启动挂死。
  - **显示与外接 DP**：修复 `mtk_debug.c` DDIC CMDQ 异步 flush 邮箱 token 误判导致的问题；支持原厂 DPTX PHY 调参属性（`mtk_dp.c`）；修复 MML SYS 寄存器共享映射（`mtk-mml-sys.c`）；N12 165Hz 替换 144Hz 档位生效。
  - **相机与音频**：修复前置 OV20B 供电轨按 DT 电压使能（`adaptor-hw.c` / `rothkoov20bfrontmipiraw_Sensor.c`）；修复 MT6681 听筒通路 `RCV Mux` 名称与路由（`Voice Playback` -> `DACL`），匹配原厂 `audio_device.xml` 恢复听筒出声；AW882xx 功放与主声卡正常。
- **电源管理、休眠与充电**
  - **s2idle 深度休眠稳定**：修复唤醒后 Wi-Fi/BT 整芯复位（`pcie-mediatek-gen3.c` / `phy-mtk-pcie.c` / `mtk-scpsys-mt6989.c` 增加 `ACTIVE_WAKEUP` 与 MSI 保存恢复）、USB 休眠不断连（`mtu3` + `peri-usb0`）、UARTHUB 休眠波特率恢复（`8250_mtk.c`）、SPM 未就绪 WFI 兜底及 `/proc/mtk_lpm/spm/rc_diag`。
  - **120W 澎湃秒充与 USB**：SC858x 电荷泵 + MiPD 120W 快充、MT6375 充电与 USB 角色切换保持正常。
- **连接性、触控、安全与生态特性**
  - **Wi-Fi / 蓝牙 / 5G 蜂窝**：MT6639 Wi-Fi（`wlan0`）、蓝牙及 CCCI Modem（`ccmni`）正常工作。
  - **触控与指纹**：FT3683 / Goodix 触控修复 `palm_sensor` 写路径空指针；小米指纹（`/dev/xiaomi-fp`）正常。
  - **TEE / TUI / 调度与工具链**：MiTEE FF-A（`/dev/tee0`）与 TUI 后端正常；内置 KernelSU、ReKernel-X（v1.6-c-builtin）、`oplus_hans` Generic Netlink、`sugov_ext` 调频器及 `interconnect` debugfs 修复。

## 已知说明

- HyperOS 4.0（Android 17）的 `/system_ext/bin/iorapd` 依赖原厂 6.1 闭源模块 `lb.ko`（`depends=metis`）创建的 `/dev/iorap_dev`。当前 6.18 内核未移植 `lb`/`metis`，开启 `persist.sys.stability.PrereadEnable=true` 时 `iorapd` 会在后台重试打开该节点，不影响系统功能。

## 构建

在配套的 Android ACK / Kleaf 工作区，把本分支检出为 `common/`。工作区还需要匹配的 `build/kernel`、`external`、`prebuilts` 和 `tools/bazel`（构建验证环境为 Bazel 8.7.0、Clang `r596125`、Kleaf `cdaf8a663270411b6864193b32c30f0166756677`）。

按配置准备 `common/firmware/rothko/` 下的本地设备固件输入（由 `arch/arm64/configs/rothko_165_rekernel_defconfig` 中的 `CONFIG_EXTRA_FIRMWARE` 指定），在工作区根目录执行：

```bash
tools/bazel run --config=fast --jobs=8 --lto=none   --repository_disable_download   --incompatible_autoload_build_config_constants=if_unset   --override_module=gbl="$PWD/build/kernel/kleaf/bzlmod/dev_fake_modules/gbl"   --defconfig_fragment=//common:rothko_nogz_vhe_n12_165_rekernel_defconfigs   //common:rothko_dist -- --destdir="$PWD/out/rothko/dist-6.18.66"
```

公开树移除了本地设备固件输入、8 个 `Android.mk` 与未引用的 Mali 头文件，保留原始 ACK 贡献说明于 [README-ACK.md](README-ACK.md)。单内核交付、LKM 模块化实验与 7.3 分属不同构建，使用各自匹配的源码与产物。
