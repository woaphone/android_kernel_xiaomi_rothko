# Rothko 6.18.66 内核移植与调试全量交接（AGY 上下文汇总）

> [!IMPORTANT]
> 这不是“仅 v14”的交接：本文汇总 AGY 本会话从内核移植稳定性排查、v10~v14 构建、Scene 限频 ABI、OTG/Wi-Fi/功耗排查、v11 卡顿实锤与回退、v13 三次随机内存损坏 panic、首轮全量适配审计、v14 打包校验，到第二轮审计因额度不足中断的全部关键上下文。
> **当前电脑未关机**（用户已明确撤销关机要求）。

---

## 0. 一句话现状

当前源码树为 **v14**：`/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/common`，Build ID `c2ae37872786d0bf2ff73943e8978dcb09feb0bf`，已合入 v13 的 Scene 限频 ABI 与首轮 5 路审计中 21+ 处 P0/P1 修复并完成正式构建、CRC 与镜像逐字节校验；**v14 尚未真机刷入验证**。手机此前仍跑 v13 `0356520f`，连续出现 3 次随机内存损坏重启，当前 `mcupm_a` 为降压版 `2377dcee...`，共轨/降压/Scene 限频叠加仍待 A/B 验证。

---

## 1. 项目目标与设备环境

### 1.1 目标

- 设备：Redmi K70 至尊版 / `rothko` / MT6989（天玑 9300+）。
- 内核：Linux `6.18.66-android17`，HyperOS / Android 17 GKI Kleaf 构建。
- 交付形态：AnyKernel3 ZIP。
- 核心任务：
  1. 移植并稳定 6.18 内核；
  2. 修复 OTG 开关与供电/角色切换；
  3. 修复息屏后 Wi-Fi 随机死亡；
  4. 排查无日志空转、功耗高、性能低；
  5. 补齐 Scene / MI PowerHAL / `sugov_ext` 限频接口；
  6. 修复 v11 引入的严重卡顿；
  7. 全量审计适配代码中的 P0 内存安全与 P1 功耗/功能缺陷；
  8. 形成可交接的 v14 包与完整报告。

### 1.2 关键路径

| 用途 | 路径 |
|---|---|
| Windows 工作区 | `D:\刷机相关项目\rothko_红米K70至尊版\6.18` |
| WSL 源码树 | `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/common` |
| Kleaf 根 | `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw` |
| 原厂 6.1 参照 A | `/home/ubuntu/android_kernel_oneplus_mt6989` |
| 原厂 6.1 参照 B | `/home/ubuntu/android_kernel_modules_and_devicetree_oneplus_mt6989/kernel/kernel_device_modules-6.1` |
| v10 基线备份 | `/home/ubuntu/backups/rothko-v10-c73a3102-backup-20261211/` |
| v11 回退备份 | `/home/ubuntu/backups/v11_reverted_20261211/` |
| ADB | `I:\刷机\root\scrcpy-v5.0.1-win99\adb.exe` |
| 设备序列 | `VKMZZDEI4H759TRS` |
| 抓 pstore 脚本 | [grab_live.sh](file:///C:/Users/Administrator/.gemini/antigravity-cli/brain/8dde03ae-0af8-42b3-b519-d880eca1e6b7/scratch/v13_verify/grab_live.sh) |

### 1.3 操作约束

- PowerShell 5.1 不用 `&&` / `||`；用 `;` 或 `.ps1` / `.sh`。
- 优先 `pwsh.exe`；必要时 Git Bash。
- 搜文件一律 `rg`，禁止 `grep -r` 与全盘扫描。
- 手机默认只读；写节点、刷机、刷分区必须先获用户明确授权。
- KernelSU `su -c` 不适用，使用 LF-only 脚本重定向：

```powershell
cmd.exe /c """I:\刷机\root\scrcpy-v5.0.1-win99\adb.exe"" shell su < script.sh > out.txt 2>&1"
```

- 新文件中文命名并归档到项目 `文档/`、`交付/`、`构建记录/`。
- 不删除旧文件、不 `git push`、不自动整理旧资料、不关机电脑。

---

## 2. 版本时间线

### 2.1 v10：亮度首屏交接基线

- v10 补上小米 `MI_DISP_IOCTL_GET_BRIGHTNESS` 亮度读取接口。
- Android 首次提交画面未指定亮度时，驱动保留 Redmi 首屏亮度。
- 正式构建通过，ZIP 内 13 个条目 CRC 全过，内核解压后与正式 Image 逐字节一致。
- v10 ZIP SHA-256：`b47bdb99f353f781fe8e4da88bf710eedca1154bf75631bf469a030194e03566`
- 后续所有稳定性回退均以 v10 为可信基线。

### 2.2 v11：严重卡顿与阻塞回归

用户反馈：打开/关软件时 CPU 频率、cycles、温度都能上去，但非常掉帧，像被阻塞，不是刷新率问题。

实锤分析：

- 编译参数不是原因：`BUILD.bazel` 与所有 `rothko_*defconfig` 在 v10/v11 间逐字节一致，均 `CONFIG_LTO_NONE=y`。
- 关闭 idle 不是根因，临时测试后恢复。
- 对比 v10、v11 和原厂 6.1，锁定 6 个回归点：
  1. `drivers/soc/mediatek/mt6989/mtk-scpsys.c`
     - `scpsys_mminfra_bus_vote` 从原子轮询改为 `mutex` + `usleep_range`，且锁拆分不互斥；
     - 导致 HWC missed 暴涨、SystemUI jank 严重。
  2. `kernel/sched/core.c`
     - `uclamp_fork` 剥离 fork 子进程的 `UCLAMP_MIN`，RenderThread/hwuiTask 失去 boost。
  3. `drivers/cpufreq/mediatek-cpufreq-hw.c`
     - `MT6989_CCI_SINGLE_RATIO_PCT` 从 57% 改成 50%。
  4. `drivers/cpuidle/cpuidle-psci.c`
     - cpuoff/clusteroff residency 被压到 300~600us / 850~1500us，远低于原厂 DT 的 6710/2580/2120us。
  5. `drivers/soc/mediatek/.../rothko-disable-unused.c`
     - 新增 35s 延迟 `of_genpd_sync_state()`，原厂无此逻辑。
  6. `kernel/sched/cpufreq_schedutil.c`
     - 跨 CPU `idle_exit_ns` delta 引入 `sugov_ext_wake_floor` 异常。

现场数据：

- v11 SystemUI legacy jank `62.89%`。
- SurfaceFlinger missed frames `2531`，GPU missed `1365`。
- 用户描述与 profiling 一致：频率拉满但 UI 阻塞。

### 2.3 v12：干净回退与流畅度恢复

- 将 v11 的 6 个改动回退到 v10 原样，备份至 `/home/ubuntu/backups/v11_reverted_20261211/`。
- Build ID：`904dd19a4895c1f24b3bc5cfb0eb654f0c7dbcbd`
- ZIP SHA-256：`23336bee077873a5cb29dede697214013c57c21c3f12acdfb2696cbdae901cfc`
- 交付包：
  [20261211-rothko-6.18.66-修复阻塞掉帧与OTG无线全量修复-v12-904dd19a-AK3.zip](file:///D:/刷机相关项目/rothko_红米K70至尊版/6.18/交付/rothko-6.18.66-修复阻塞掉帧与OTG无线全量修复-20261211/20261211-rothko-6.18.66-修复阻塞掉帧与OTG无线全量修复-v12-904dd19a-AK3.zip)
- 用户刷入后确认流畅度恢复。
- 真机验证：
  - SystemUI jank `62.89% -> 12.28%`，新指标 `1.92%`，P90 `40ms -> 11ms`。
  - SurfaceFlinger missed `2531 -> 50`，GPU missed `1365 -> 0`。
  - 0 kernel BUG/Oops/Warning。
  - `mtk-extcon-usb` 初始化干净。

### 2.4 v13：Scene 限频与 `sugov_ext` ABI 补齐

背景：

- 用户反馈 Scene 调频/限频入口不好使，怀疑 `sugovext` 异常升频。
- 分析手机上的 `/data/user/0/com.omarea.vtools/files/profile.json`、`powercfg.sh`、`daemon.log`。
- 6.18 缺少原厂 6.1 的多个节点，导致 Scene 写入无效。

已补接口：

1. `kernel/sched/cpufreq_schedutil.c`
   - `/sys/devices/system/cpu/sched_ctl/sched_turn_point_freq`
   - `/sys/devices/system/cpu/sched_ctl/sched_target_margin`
   - `/sys/devices/system/cpu/sched_ctl/sched_target_margin_low`
   - 公式：`1024 * 100 / (100 - margin)`，接入 `sugov_ext_effective_margin()`。
2. `drivers/cpufreq/mediatek-cpufreq-hw.c`
   - `/proc/powerhal_cpu_ctrl/perfserv_freq`
   - 输入 `min0 max0 min1 max1 min2 max2`，按 cluster 写 `freq_qos`。
3. `drivers/thermal/mediatek/mi_thermal_interface.c`
   - `/sys/class/thermal/thermal_message/cpu_limits`
   - 输入 `cpuN max_khz`，按 cluster 写 `FREQ_QOS_MAX`。

构建：

- Build ID：`0356520f321b7cf0f4e424b9d2e514837b6b2766`
- Image SHA-256：`ec59e757e1f027055380f594333c4b37f04a08c8a7ebe11dc2f77d289fc40569`
- ZIP SHA-256：`0f12ff6fbed036ddaa62db08aaeb32198d7b1bd42607355701dc00f28a03049c`
- 包：
  [20261211-rothko-6.18.66-Scene限频与sugov调速补齐-v13-0356520f-AK3.zip](file:///D:/刷机相关项目/rothko_红米K70至尊版/6.18/交付/rothko-6.18.66-Scene限频与sugov调速补齐-20261211/20261211-rothko-6.18.66-Scene限频与sugov调速补齐-v13-0356520f-AK3.zip)

真机验证：

- `sched_turn_point_freq` → `C0=500000 C1=700000 C2=700000`
- `sched_target_margin` → `C0=10 low:C0=20 C1=8 low:C1=12 C2=8 low:C2=12`
- `thermal_message/cpu_limits` → `cpu0 2000000 / cpu4 2850000 / cpu7 3400000`
- `policy0/4/7 scaling_max_freq` 实际限制为 `1600000 / 1900000 / 1900000`
- SystemUI jank `1.37%`，SurfaceFlinger missed `66`，GPU missed `0`
- 唯一问题：`/proc/powerhal_cpu_ctrl/perfserv_freq` 未出现。

原因：

- 6.18 已有 `drivers/misc/mediatek/performance/powerhal_cpu_ctrl/powerhal_cpu_ctrl.c` 先注册 `/proc/powerhal_cpu_ctrl`。
- `mediatek-cpufreq-hw.c` 又注册一次，dmesg 报：
  `proc_dir_entry '/proc/powerhal_cpu_ctrl' already registered`
- 导致 `perfserv_freq` 创建失败。

### 2.5 v14：首轮全量审计修复 + `perfserv_freq` 迁移

构建与打包：

- Build ID：`c2ae37872786d0bf2ff73943e8978dcb09feb0bf`
- Image SHA-256：`e9789e96c9c76446a44c5fff7a1167a0977e817463663a860cdd2d63da3d5a8a`
- Image.lz4 SHA-256：`016c4e8bec3a355ac98e5039f288a26a0bdc0edd223be78103178e8b3646d9da`
- ZIP SHA-256：`5677f586f56f8d9ed3a5002a48e1f50fee7aef472ce2db92fe5b7b297fdea394`
- 构建日志：
  [rothko-6.18.66-v14-全量离线审计P0P1修复-Kleaf.log](file:///D:/刷机相关项目/rothko_红米K70至尊版/6.18/构建记录/rothko-6.18.66-v14-全量离线审计P0P1修复-Kleaf.log)
- 交付包：
  [20261211-rothko-6.18.66-全量适配审计P0P1修复-v14-c2ae3787-AK3.zip](file:///D:/刷机相关项目/rothko_红米K70至尊版/6.18/交付/rothko-6.18.66-全量适配审计P0P1修复-20261211/20261211-rothko-6.18.66-全量适配审计P0P1修复-v14-c2ae3787-AK3.zip)
- SHA256：
  [SHA256.txt](file:///D:/刷机相关项目/rothko_红米K70至尊版/6.18/交付/rothko-6.18.66-全量适配审计P0P1修复-20261211/SHA256.txt)
- ZIP 内 13 条目 CRC 全过；`Image.lz4` 解压后与正式 `Image` 逐字节一致。

构建命令：

```bash
tools/bazel run --config=fast --jobs=8 --lto=thin \
  --override_module=gbl=/home/ubuntu/gbl-fake \
  --defconfig_fragment=//common:rothko_nogz_vhe_n12_165_rekernel_defconfigs \
  //common:rothko_dist -- --destdir="$outdir"
```

> [!NOTE]
> `--lto=thin` 沿用旧脚本，但 Kleaf 6.18 因 `CONFIG_LTO_NONE=y` 实际忽略该 CLI 参数。真正 ThinLTO 尚未开启。

---

## 3. v13 三次随机内存损坏 panic

### 3.1 日志实证

| 时间 | CPU / Comm | 故障 | 日志 |
|---|---|---|---|
| 06:17，开机 79.478s | CPU 2 / `binder:9856_11` | `__kmalloc_cache_noprof <- binder_transaction` 申请 `kmalloc-192` 时读到非法 freelist `fffff822000c6c00`，Level 0 translation fault | [live_log.txt](file:///C:/Users/Administrator/.gemini/antigravity-cli/brain/8dde03ae-0af8-42b3-b519-d880eca1e6b7/scratch/v13_verify/live_log.txt) |
| 06:18，开机 38.846s | CPU 7 / `am` | `stack-protector: Kernel stack is corrupted in: mas_store_prealloc` | [live_log_2.txt](file:///C:/Users/Administrator/.gemini/antigravity-cli/brain/8dde03ae-0af8-42b3-b519-d880eca1e6b7/scratch/v13_verify/live_log_2.txt) |
| 06:20，开机 131.780s | CPU 7 / `lsof` | `CFI failure at seq_read_iter`，`m_start` 期望 `0x2f90bc7a`，实际读到 `0x8cdcca44` | [live_log_3.txt](file:///C:/Users/Administrator/.gemini/antigravity-cli/brain/8dde03ae-0af8-42b3-b519-d880eca1e6b7/scratch/v13_verify/live_log_3.txt) |

三者形态分别为：SLUB freelist 损坏、内核栈 canary 损坏、只读 `.text` CFI 哈希读错。共同特征：**随机内存损坏**，不是单点业务空指针。

### 3.2 mcupm 现状

- 手机上查到：
  - `/dev/block/by-name/mcupm_a` SHA-256 前缀 `2377dceed7...`，为降压版。
  - `/dev/block/by-name/mcupm_b` SHA-256 前缀 `35700413...`。
- 此前原厂 `mcupm_a` SHA-256 前缀为 `bd484da2...`。
- 用户明确指出：**一开始的降压内核与官方内核都没有这些问题**。
- 因此不能简单归因于降压文件本身。

### 3.3 电压/CCI 调查

源码核查：

- 6.18 CPU 频率请求 `DIV_ROUND_UP(target_freq, 26000)` 写 `fdvfs + cpu * 4`，与原厂 6.1 `mediatek-cpufreq-hw_fdvfs.c:122` 一致。
- `drivers/soc/mediatek/mtk-rothko-mcupm.c` 开机只做 `UV32_QUERY` / `UV32_CORE_DOMAIN` 查询，不下发降压命令。
- 关键差异在 CCI/DSU：
  - 原厂 6.1 由 `nonlinear_opp_cap.c` 的 DSU 带宽/负载模型动态给 `sb_ch`。
  - 6.18 `mediatek-cpufreq-hw.c` 固定写 `max_freq * 57%`（当前源码 `MT6989_CCI_SINGLE_RATIO_PCT` 与 `MULTI` 均为 57）。
  - Scene 限到 `1.6G / 1.9G / 1.9G` 时，CCI 约 `1.08GHz`。
  - P7/CCI 共轨 `vbuck9` 的地板电压可能降低，暴露降压表余量不足。

当前定性：

> 高度怀疑是「Scene 限频生效 + 6.18 CCI 固定托底策略 + 降压固件」三者叠加，导致随机位错；**不是 Linux 侧写错 CPU 电压**。仍需原厂 mcupm / 放宽降压 A/B 真机验证。

---

## 4. 首轮全量离线审计结果与 v14 已修清单

用户要求：“只看适配代码不看内核原本；查无日志空转、缺东西、功耗高性能低、OTG 开关开了用不了；全量看一遍。”

首轮启动 5 路只读审计子代理：Core SoC / Display GPU / Connectivity Modem / Camera Media APUSYS / Periph Audio USB DTS。Camera 路多次 405 后由主代理接手静态快扫。

### 4.1 Scene 限频 ABI

- `drivers/misc/mediatek/performance/powerhal_cpu_ctrl/powerhal_cpu_ctrl.c`
  - 将 `perfserv_freq` 从 `mediatek-cpufreq-hw.c` 迁入该文件，复用已有 `/proc/powerhal_cpu_ctrl` 目录。
  - 修掉 v13 `proc_dir_entry already registered` 导致节点缺失的问题。

### 4.2 Display / DRM / GPU（已修）

- `mtk_debug.c`
  - `mtk_drm_del_cb_data()` 链表未命中时对 `.bss` 链表头 `kfree`；改为命中后释放 `target`。
- `mtk-mml-pq-core.c`
  - 5 处 AAL/HDR/WROT/Clarity/DC readback ioctl 先放引用再访问子任务的 UAF；改成先 `dump_sub_task()` / `cancel_sub_task()`，最后 `mml_pq_put_pq_task()`。
- `mtk_disp_oddmr.c`
  - `panel_id_len` 增加 `sizeof(expect_panel_id.data)` 上界校验。
- `mtk_vdisp.c`
  - MMINFRA unvote 超时/短路时不再清 `mminfra_voted`，避免硬件 VLP vote 滞留导致无法下电。

### 4.3 Connectivity / Modem（已修）

- `port_proxy.c`
  - 部分读 `skb` 改锁内 `__skb_unlink`，完成后按需重新入队或释放。
- `btmtktty.c`
  - 修正反向 `kfree` 条件；`wakeup_source_unregister()` 移入安全分支，避免 open/closing 期间 UAF。
- `8250_mtk.c`
  - DMA RX error 回调用 `tty_port_tty_get()` / `tty_kref_put()`。
- `btmtk_main.c`
  - SCO TX/RX 短包 `< 4` 校验。
- `ccci_fsm.c`
  - `needforcestop` 早退补 `__pm_relax()`。
- `hal_pdma.c`
  - 两个早退分支改 `goto release_wakelock`。

### 4.4 USB / OTG / SensorHub / IR（已修）

- `tcpci_core.c`
  - `device_register()` 失败时不再 `kfree(devm_kzalloc)`；改 `destroy_workqueue()` + `put_device()`。
- `mux_switch.c`
  - mux/switch 注销改 `list_for_each_entry_safe`，仅命中释放。
- `aol_geofence.c` / `aol_flp.c`
  - SCP 消息长度上界校验。
- `conap_scp_core.c`
  - IPI 分片重组边界校验并重置状态。
- `rt-regmap.c`
  - 注销前 `cancel_delayed_work_sync(&rd->rt_work)`。
- `extcon-mtk-usb.c`
  - Sink 切换覆盖 PD PR_SWAP，并同步关 VBUS。
- `mtk_irtx_pwm.c`
  - `invert` 不再翻转末尾 4 字节 trailer。

### 4.5 Core / Thermal / DMA-Buf / ReKernel（已修）

- `thermal_interface.c`
  - `pid_info_store()` 增加 `num` 范围校验；释放旧数组后清空全局指针与计数。
- `mtk_sec_heap.c`
  - `get_device()` / `put_device()` 配对；错误路径补 `sg_free_table()`。
- `mtk_system_heap.c`
  - `system_heap_detach()` 锁内摘链并清 `mapped`，解锁后 unmap。
- `rkx_binder_queue.c`
  - `length` 4 字节向下对齐，增加 `length > RKX_PARCEL_OFFSET`。

### 4.6 刻意未修

- `drivers/pmdomain/mediatek/mt6989/mtk-scpsys.c` 的 spinlock 内长忙等问题，首轮报告建议改 mutex/usleep，但**刻意未修入 v14**。
- 原因：v11 把该路径改成 mutex/usleep 曾直接引发严重卡顿，v12 回退后恢复；不能重犯。

---

## 5. 首轮报告指出但 v14 未修 / 需继续复核

### 5.1 Display / GPU

- `mtk_disp_pq_helper.c`
  - `mtk_drm_ioctl_pq_proxy()` 仅有 `size <= SZ_1M`，无各命令最小长度表。
  - `mtk_pq_helper_frame_config()` 对 `requests[k].size` 无上下限，`kdata` 未清零。
  - 129~192B 正好落入 `kmalloc-192`，与现场 panic 关联度高。
- `mtk_disp_oddmr.c`
  - `FPS_num * DBV_num * reg_num` 32 位乘法溢出未修。
  - 失败路径残留用户指针到全局 `g_oddmr_priv` 未修。
- `mali_kbase_config_mt6989.c`
  - `pm_callback_power_on()` 失败时返回 `0` 且不回滚 SLBC。
- `ged_kpi.c`
  - `ged_kpi_queue_buffer_ts()` 三个错误路径泄漏 `dma_fence` / `psMonitor`。
- `rothko_fod.c`
  - delayed_work 非同步取消；`class_destroy()` 早于 `put_device()`。

### 5.2 Core / misc / 外设

- `rkx_netfilter.c`
  - `for_each_net` 用 `rtnl_lock` 保护不正确，建议 `register_pernet_subsys` 或直接 `init_net`。
- `rkx_netuid.c`
  - `kfree_rcu` 后缺 `rcu_barrier()`。
- `thermal_interface.c`
  - `md_sensor_info` / `md_actuator_info` 无锁，`snprintf` 累加可能下溢。
- `conninfra/base/osal.c`
  - `_osal_fifo_init` 未判空；`_osal_fifo_deinit` 只 `kfifo_free` 未 `kfree(fifo)`。
- `i2c-mt65xx.c`
  - 连续写优化分支在 `msgs->buf` 空指针检查前已 `memcpy`。
- `mtk-afe-fe-dai.c`
  - 非 DRAM 路径重复 `hw_params` 可能泄漏 `snd_dma_buffer`。

### 5.3 Camera / Imgsys / Vcodec / APUSYS

第一轮因 Camera 路多次启动失败，仅主代理静态快扫：

- `mtk_imgsys-v4l2.c:1480,1514`
  - `copy_from_user` 未检查返回值。
- `camera_dpe.c`
  - 大量 `_mmu` buffer `kfree` 与 DMA 解映射/句柄生命周期需逐条复核。
- `rothko-apusys/hw_logger.c`
  - 多处 `dma_map_single`、`copy_from_user(tmp, buffer, count)` 的 count 上界与 DMA 生命周期需复核。
- `geniezone/gz-trusty/gz-log.c`
  - `kfree(gls)`、`kfree(glctx.virt)` 路径需核对重复释放。

---

## 6. 第二轮深度审计状态

用户撤销关机，要求“继续子代理审核”。启动 3 路第二轮：

| 路 | 范围 | 状态 |
|---|---|---|
| 二轮 A | Display / DRM / GPU / PQ / FOD / VisDisplay + v14 补丁复核 | 启动后 405，补拉后 403 `insufficient_user_quota`，无报告 |
| 二轮 B | WLAN / BT / Modem / Core Power / Perf / Thermal + v14 补丁复核 | 405，补拉后 403 额度不足，无报告 |
| 二轮 C | Camera / Imgsys / Vcodec / Vdec / APUSYS / TrustedMem / GenieZone 完整细审 | 403 额度不足，无报告 |

系统通知：服务器重启后所有子代理和后台任务均已停止。旧任务 `task-1005/1015/1086` 因早期命令引号错误或重启异常结束，无有效结果，可忽略。

> [!CAUTION]
> 不要认为第二轮已完成；它未产出任何报告。额度恢复后需重新拉起，并建议仍控制 3 路以内。

---

## 7. 用户明确纠正与偏好记录

1. 用户说“说怎么样就好了”时，要先给结论，不铺长篇。
2. 截图曾“不小心附带”，与任务无关；不要基于截图推断任务。
3. 用户明确说“我这是 windows啊”“不要循环了说句话啊”，后续避免 Linux-only 命令与重复循环。
4. 用户问“为什么会串呢”“子代理怎么卡了”，说明对 405/循环/串扰敏感；子代理要控数量、避免重复补拉无限循环。
5. 用户说“不要编译 v14，开完子代理实锤以后编译”，实际执行为先审计再编译，符合意图。
6. 用户后又明确“不该关机电脑 继续子代理审核”，所以**不要关机**。
7. 用户质疑“我一开始的内核降压可没这些问题，包括官方内核”，因此不能把 panic 简单甩锅给降压；必须保留 CCI/共轨/Scene 限频叠加假设。
8. 用户要求“只看适配代码不看内核原本”，审计时只审移植/适配代码，原厂 6.1 只作为对照依据。

---

## 8. ADB 与日志产物

### 8.1 v11 卡顿现场

路径：

`C:\Users\Administrator\.gemini\antigravity-cli\brain\8dde03ae-0af8-42b3-b519-d880eca1e6b7\scratch\lag_capture\`

包含：`state.txt`、`dmesg.txt`、`logcat.txt`、`bench.txt`、`cycles.txt`、`deep.txt`、`gfx.txt`、`prof.txt`、`kprof.txt`。

### 8.2 v13 验证与 panic

路径：

`C:\Users\Administrator\.gemini\antigravity-cli\brain\8dde03ae-0af8-42b3-b519-d880eca1e6b7\scratch\v13_verify\`

关键文件：

- `out.txt`：v13 首发验证。
- `detail.txt`：dmesg call trace 与 powerhal 目录冲突。
- `live_log.txt`：第一次 `kmalloc-192` panic。
- `live_log_2.txt`：第二次 stack-protector panic。
- `live_log_3.txt`：第三次 CFI failure panic。
- `grab_live.sh`：pstore/dmesg/dropbox 抓取脚本。

### 8.3 构建与审计脚本

路径：

`C:\Users\Administrator\.gemini\antigravity-cli\brain\8dde03ae-0af8-42b3-b519-d880eca1e6b7\scratch\v14_audit\`

包含：v14 修复脚本、核验脚本、构建脚本、打包脚本、批次源码上下文、审计中间输出。

---

## 9. 下一步建议

1. **先决定 v14 是否刷机。** 当前 v14 未真机刷入。
2. 若继续验证 panic：
   - A 组：v14 + 当前降压 `mcupm_a=2377dcee`。
   - B 组：v14 + 原厂 `mcupm_a=bd484da2`。
   - 对比是否还与 Scene 限频相关。
3. 若 v14 仍随机 panic：优先修第五节未修项，尤其：
   - `mtk_disp_pq_helper.c` 的 `params->size` 最小长度表；
   - Camera / Imgsys / APUSYS 完整细审；
   - `mali_kbase_config_mt6989.c` 上电失败回滚。
4. 额度恢复后重启第二轮 3 路审计，每路只报代码级实锤，不猜不凑。
5. 继续验证原始诉求：
   - OTG 开关与外设枚举；
   - 息屏 Wi-Fi 随机死亡；
   - Scene 限频是否真实降低功耗且不影响流畅度；
   - CPU 7 长期稳定性。
6. v14 稳定后再考虑真正 `CONFIG_LTO_CLANG_THIN=y`，不要在稳定验证前混入变量。

---

## 10. 结论

- v14 是当前最完整交付：包含 Scene 限频补齐、v12 流畅度基线、首轮全量审计 P0/P1 修复。
- v14 已构建打包校验通过，但**未真机验证**。
- v13 三次 panic 更像随机内存损坏，真凶未最终闭环；降压、CCI 固定策略、Scene 限频三者叠加是主要假设。
- 第二轮深度审计未完成，未修清单仍在，需额度恢复后继续。
- **不要关机电脑。**
