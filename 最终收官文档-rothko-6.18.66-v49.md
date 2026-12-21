# Redmi K70 Ultra（rothko / MT6989）Linux 6.18.66 移植项目最终收官文档（v49）

> 本文件是 `rothko`（Redmi K70 至尊版 / MT6989 / 天玑 9300+）从零移植 Android Common Kernel `android17-6.18-lts`（Linux 6.18.66）全周期工程的**最终收官总文档**。截至 **2026-12-21（v49，Build ID `29c7103d`）**，全机核心功能、显示高刷、120W 快充、无线/蜂窝、音频/相机、深睡休眠与功耗调度已全部完成实机验证，达到日用主力标准。

---

## 一、最终成品基线规格

| 项目 | 最终状态（v49） |
|---|---|
| 目标设备 / SoC | Redmi K70 Ultra（`rothko`）/ MediaTek MT6989（天玑 9300+） |
| 上游内核基线 | ACK `android17-6.18-lts`（Linux **6.18.66**，`841e14e620234600bd125d0a860a7a8039446620`） |
| 内核标准发布串 | `6.18.66-android17-6-g841e14e62023-ab17127459-woaphone-4k` |
| 最终 ELF Build ID | `29c7103da6ba7647ccb9f8c0b4cdb8475c8bc4a5`（短 ID：`29c7103d`） |
| 实机验证系统 | 官方 HyperOS 4.0 / Android 17（`OS4.0.2.0.XNNCNXM`），SELinux `Enforcing` |
| 交付形态 | 单包 AnyKernel3（`Image.lz4` 内置全套平台驱动，无需改动 `vendor_boot` / `vendor_dlkm`） |
| `Module.symvers` ABI | 22,245 项（v45 → v49 全程 0 新增 / 0 删除 / 0 CRC 变化，完美兼容外置模块） |
| 配套外置兼容模块 | `rothko_6_1_compat.ko` + `rothko_bl_hbvc.ko`（正常加载） |

---

## 二、全周期演进路线（从首次点亮到 v49 完美收官）

1. **第一阶段：从零拉起 6.18.33 → 6.18.66（2026-11-22 ~ 12-08）**
   - 完成 MT6989 时钟、PMIF/PMIC/Regulator、DVFSRC、UFS-PHY、I2C/SPI、Tinysys/SCMI/SSP/SCP/VCP、GenieZone/NoGZ EL2 VHE 与原厂 EL1 双模式兼容、MiTEE FF-A & TUI、MT6639 Wi-Fi/BT、CCCI 5G Modem 全套板级移植；
   - 解决 Android 17 第一阶段 `/init` 加载原厂 6.1 模块 `-EEXIST` 兼容与 `CONFIG_SECURITY_SELINUX_ROTHKO_COMPAT` 策略桥接，实现单内核直启 HyperOS 4.0（SELinux `Enforcing`）。
2. **第二阶段：全子系统日用修复与稳定性冻结（v10 → v32 → v39）**
   - 修复 120W SC858x 双电荷泵快充与 USB 角色切换、s2idle 深度休眠（PCIe MSI/ACTIVE_WAKEUP、USB 不断连、UARTHUB 波特率恢复）、前置 OV20B 相机供电轨、MT6681 听筒 `RCV Mux` 路由、显示 N12 165Hz 与外接 DPTX、触控 `palm_sensor` 空指针、ZRAM/Swap 稳定性与 `ramoops/pstore` 崩溃取证布局；
   - 集成 KernelSU、ReKernel-X、`oplus_hans`、`sugov_ext` 三条红线基线（v30 实机低负载稳守地板）。
3. **第三阶段：深度对齐原厂 6.1 性能与监测能力（v40 → v44）**
   - 补齐 GPU MGMM / GPU_BM_2 / SWPM / PMU / LTR / EMI 监控，补齐触控与调度生态接口（Metis、FPSGO_TOUCH、touch_boost、task_turbo、cpuqos_v3、mtk_core_ctl、XGF），核实真机触控为 Goodix Berlin。
4. **第四阶段：功耗与调频终极专项攻坚（v45 → v49，2026-12-21 收官）**
   - **v45 / v46**：静默吸收 Scene bind-mount 导致的 PowerHAL `perfserv_freq` 刷屏；清理 PSCI 与 Wi-Fi `halDumpMsduReportStats` 日志；1:1 移植原厂 `lpm-gov-MHSP.ko` 并在通过 `console-ramoops-0` 实锤 CPU0 硬锁死根因（`&&` 误抄，原厂为 `||`）后彻底修复，实机一次开机点亮、功耗大幅下降。
   - **v47 → v48**：对原厂 `cpufreq_sugov_ext.ko` 全量反汇编深审；通过 v47 实机数据反证“250us 绕过 `down_rate_limit_us` 引发 801 次/秒锯齿切频”与“单开非线性 FIE 撕裂主线线性 EM 把任务推大核”，在 v48 精准撤回反效果、保留 `am_ramp_up` 修复与空闲核 `iowait_boost` 衰减，并降噪 7 个 DRM/VCP/MMDVFS 驱动共 11 处高频刷屏日志（8 分钟砍掉 5,700+ 行与 577 次无谓 VCP fmeter 硬件测频）。
   - **v49（最终收官）**：通过 5 秒实机采样反算频率（`2200MHz` / `2100MHz`）锁定全机 250 个后台子线程（桌面 80、SystemUI 76、QQ 73 等）永久残留 `uclamp.min = 614`；在 `kernel/sched/core.c` `uclamp_fork()` 实施 `fair_policy && user_defined && value > 256` 精准拦截，**残余线程 250 → 0，中核 P4 最低档 99.0%（切频降 84%），超大核 P7 最低档 98.2%（切频降 92%，2100MHz 钉频归零），合成器 `surfaceflinger`/`composer` 地板与主动 `sched_setattr()` boost 100% 完好保留**。

---

## 三、开发红线与维护铁律（后续任何二次开发必读）

1. **三项 `sugov_ext` 调度红线（`kernel/sched/cpufreq_schedutil.c`）**：
   - `extended` 分支必须使用 `cpu_util_cfs()`，严禁改回 `cpu_util_cfs_boost()`；
   - 单核 `extended` 必须跳过 `sugov_hold_freq()`（避免 P7 钉死高频）；
   - `sugov_ext_idle_transition()` 严禁用 `policy_is_shared()` 排除单核 `policy7`，并遵守 `down_rate_limit_us`（`1000us`）；
   - 在未整套替换主线线性 EAS/EM 前，**禁止单方面注册非线性 `arch_set_freq_scale` FIE hook**。
2. **显示与充电基线红线**：
   - 严禁整包回灌早期 v22–v25/v27 显示大改动；若未来偶发顶部横线闪屏，优先排查 `CONFIG_MALI_MTK_SLC_ALL_CACHE_MODE`；
   - `sc858x_charger.c` 严禁把 Slave `F_OVPGATE_EN` 强写为 `1`，严禁删除 OTG 互斥保护与 5V 交接期 300ms 轮询；
   - 保留 `CONFIG_DRM_ROTHKO_N12_HIGH_REFRESH_TEST=y`、`CONFIG_KSU_DISABLE_SELINUX_HIDE=y`、`ramoops/pstore` 布局与标准 `woaphone` 发布串。
3. **Kleaf 构建铁律**：
   - 严禁 `cp -p` 制造旧 mtime 污染增量缓存；严禁整目录删除/移动 `out/cache`；
   - 每次构建后必须做二进制验收（Build ID、`.config` 哈希、`Module.symvers`、`nm -S vmlinux` 符号 diff、AK3 13 成员/CRC/Legacy LZ4 逐字节回解）。

---

## 四、官方唯一标准构建命令

在配套 Kleaf 工作区根目录（Bazel 8.7.0、Clang `r596125`、将本仓库检出为 `common/` 并准备好 `common/firmware/rothko/` 设备固件）执行：

```bash
tools/bazel run --config=fast --jobs=8 --lto=none \
  --override_module=gbl="$PWD/build/kernel/kleaf/bzlmod/dev_fake_modules/gbl" \
  --defconfig_fragment=//common:rothko_pmsg_ksu_v33_defconfigs \
  //common:rothko_dist -- --destdir="$PWD/out/rothko/dist-6.18.66-v49"
```

---

## 五、已知轻微事项与后续可选收尾

- **零严重缺陷**：v49 实机 `dmesg` 从 `0.000000` 完整保留，无任何 `BUG`/`WARNING`/`Oops`/`LOCKUP`/`RCU stall`。
- **已知轻微项**（详见 [v49 终极体检与功耗优化实锤报告](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)）：
  1. `rothko_nogz_vhe_defconfig` 命令行仍含 `clk_ignore_unused nokaslr mitigations=off`（如需极限待机或强化安全，可实机验证后评估移除 `clk_ignore_unused`）；
  2. 建议拔掉 USB 线息屏静置 15 分钟复查 `/sys/power/suspend_stats/success` 确认 `s2idle` 计数正常递增；
  3. 其余零星日志（`arm-smmu-v3 power_status:-5`、`camera1` 温控列表 `-22`、Wi-Fi 开机 `txPwrCtrlStringToStruct`、从属充电节点初始化 `-95`）均不影响主力使用。

---

## 六、文档体系导航

- 仓库首页总览：[README.md](README.md)
- 原始 ACK 补丁规范说明：[README-ACK.md](README-ACK.md)
- 全部 32 份历史移植、审计、交接、教程与专项实锤文档归档：[历史文档/](历史文档/README.md)
  - 含：[v49 终极体检与 v45–v49 功耗优化实锤报告](历史文档/20261221-rothko-6.18.66-v49终极体检与v45至v49功耗优化实锤报告.md)
  - 含：[MTK 内核从零开始高版本移植超级完整通用教程](历史文档/MTK内核从零开始高版本移植超级完整通用教程.md)
