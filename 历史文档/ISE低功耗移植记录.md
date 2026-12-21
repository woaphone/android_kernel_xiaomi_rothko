# rothko / MT6989 ISE LPM 6.18 暂存移植

本批将真实 `ise_lpm` 电源控制源适配到 Android17 / 6.18.33 与已迁入的 Tinysys SCMI 客户端接口。源码保存在 `过程资料/ISE移植待用`，未修改 common、未单独 build、未执行设备写入或 ISE/RPMB 调用。正式可构建结论由主代理下一轮官方 Kleaf dist 给出。

## 固定来源与文件

来源仓库 `/home/ubuntu/android_kernel_modules_and_devicetree_oneplus_mt6989`，HEAD `d60d564c82de298fe4909657c31c29c73ba25aba`，已跟踪状态干净。其模块根为 `kernel/kernel_device_modules-6.1`。技术目录与接口文件名保留：

- `drivers/misc/mediatek/ise_lpm/ise_lpm.c`
- `drivers/misc/mediatek/ise_lpm/Kconfig`
- `drivers/misc/mediatek/ise_lpm/Makefile`
- `include/linux/soc/mediatek/mtk_ise.h`
- `include/linux/soc/mediatek/mtk_ise_lpm.h`

源文件、适配文件、依赖 Tinysys 头、stock 模块、DT 及 caller 的 SHA256 见待用目录 `来源与文件哈希.json`。每次正式整合应以此清单复核文件。

## 电源执行路径

`mtk_ise_awake_lock()` 在 mutex 内更新原 user 和总引用。第一次引用调用 `ise_power_on()`：先执行 MediaTek SiP function `0x53D`，module `ISE_MODULE_LPM=1`、operation `REQ_DRAM=0`，再调用 `scmi_tinysys_common_get(ph, feature_id, command, &rvalue)`。

feature 从 Tinysys SCMI device 对应 protocol 节点的 `scmi-ise` 属性读取。实机运行 DT 的 `firmware/scmi/protocol@80` 中该值为 `12`，即私有 protocol `0x80` 的 GET message 4：请求为 LE32 feature、command、reserved=0；响应为 r1/r2/r3 三个 LE32。编码由 Tinysys 实现，ISE 不另造 wire format。

| 操作 | command | 目标 r1 | 原轮询次数和间隔 | DRAM 操作 |
|---|---:|---:|---|---|
| POWER_ON | 1 | ACTIVE=1 | 20 次，500us | 请求前 REQ_DRAM |
| POWER_OFF | 2 | POWER_OFF=4 | 400 次，1000us | 仅确认 POWER_OFF 后 REL_DRAM=1 |
| BOOT_DEINIT | 3 | DEINIT=5 | 5 次，1000us | 原机制无额外 DRAM release |

GET 传输实际失败即返回其错误，不读取未初始化响应；未在原次数内到达状态返回 `-ETIMEDOUT`。REQ/REL DRAM 的 SMCCC a0 按 32 位返回接口传递真实状态值。power-on 失败撤销本次软件引用并将非零错误传给调用者；失败后不擅自 release DRAM，因为只有 POWER_OFF 状态才授权原 release 路径。原 power-off 异常保留 DRAM 的语义仍在。

`mtk_ise_awake_unlock()` 将引用减为零时保留原 1 秒 debounce timer，之后在单线程 workqueue 执行 POWER_OFF。它返回的是释放软件引用/安排请求的结果；异步 POWER_OFF 的失败在 worker 里报告，无法通过已经返回的 unlock 调用同步回传。未改成同步断电。

## ABI 与真实 caller

实机 A15 `ise_lpm.ko` 只有两个 GPL 导出：`mtk_ise_awake_lock`、`mtk_ise_awake_unlock`；硬模块依赖仅 `tinysys-scmi`。适配保留原两个 enum-return 函数签名、参数以及原 ACK 0–4 数值，没有新增枚举常量。SCMI/SMCCC 非零错误或负 errno 通过原 32 位返回 ABI 传递。原 enum 可能以 unsigned 表示负值，但下列调用者只判断是否为零，因此拒绝分支不依赖负值的显示形式。

准确 caller 路径均以固定 OPDEV 模块根为基准：

- `drivers/ufs/ufs-mediatek-ise.c:89` 为 `if (mtk_ise_awake_lock(ISE_REE))`，非零直接转到 out；`:104` 也只检查 unlock 非零。后续 `:97` 才发送 REQUEST_RPMB。此处是永久 RPMB key programming 路径，本批只读取证，没有移植或执行该 caller。
- `drivers/misc/mediatek/trusty/trusty.c:84` 为同一非零 lock 判断，失败转到 out；`:100` 是非零 unlock 判断。`:95` 才调用 `ise_mailbox_request(... REQUEST_TRUSTY ...)`，SMC payload 包含四个字段。

两类 caller 均另外依赖 `mtk-ise-mailbox.ko`，这是独立 mailbox 驱动，不是本批 Tinysys mailbox，也不是 ISE LPM 的硬符号依赖。stock `ise-trusty.ko` 依赖 `ise_lpm,mtk-ise-mailbox`；`ufs-mediatek-mod-ise.ko` 也包含这两个依赖。ISE LPM 暂存完成不代表 Trusty/RPMB 整链已覆盖，尚需在其各自任务中处理独立 mailbox 及其 caller。

## DT 默认分支和 readiness

实机 `取证结果/设备树/实机运行.dts:3451` 是 `scmi-ise=<0x0c>`。`:5773` 的 `/ise-lpm` 只有 `compatible="mediatek,ise-lpm"` 和 phandle，没有 `ise-wakelock`、`ise-lpm-freerun`。因此两 flag 仍默认 0：导出 awake 操作返回原 `ISE_ERR_WAKELOCK_DISABLE`，probe 只安排原 **10 秒后一次 BOOT_DEINIT**。没有改 DT，没有为了满足 caller 自动开启 ISE。

可选原分支保留：wakelock 启用时用 BL2 已启动事实初始化 INIT 引用为 1，并创建原 `ise_lpm_dbg` proc；freerun 启用时安排原 7 秒后一次解除 INIT 引用。定时器均不自行 rearm；并非周期任务。原 proc 名、权限 0664 和命令格式保留。

6.1 源在 worker 才读取全局 Tinysys info，wake caller 可能先解引用空指针。适配将 `get_scmi_tinysys_info()` 和 `scmi-ise` 读取提前到 probe：info 尚未发布时返回 `-EPROBE_DEFER`，属性错误原样返回。Tinysys probe 已在获取协议 handle 后发布 info；本批不猜 firmware vendor 字符串，不向冻结的 Tinysys 添加接口。ISE consumer 注册 managed device link，supplier 解绑时按依赖关系先停 consumer，避免已运行 work 使用释放后的协议 handle。

## 最小 API 与生命周期修改

将旧 DEVICE_MODULES_PATH 私有 include 改成标准 `include/linux/soc/mediatek` 头；Kconfig 必须依赖 `MTK_TINYSYS_SCMI && OF`，不会在 SCMI 关闭时编出空电源函数而返回成功。模块名仍 `ise_lpm.ko`，主代理需将该子目录的 Kconfig/Makefile接到最终树并声明实际 KO 输出。

6.18 platform remove 使用 `void`。workqueue 分配与 INIT_WORK 均先于任何 timer arm。原三类命令共享可变 flags，可能覆盖已排队命令；改成同一个单线程 workqueue 中三个固定 command 的 work，触发时刻不变。总引用与 per-user 检查均在同一个原 mutex 内，避免 unlock 检查后发生竞争而下溢。

remove 先停 wakelock 入口和原 proc，使用 `timer_shutdown_sync()` 停三项 timer，再 drain/destroy workqueue，最后清空私有 info；shutdown 保留停 wakelock 的原行为并加同一 mutex。纯内部 worker/debug函数改 static，添加匹配现有 compatible 的 OF module alias。没有 stub 或新增周期机制。

## 已运行校验与边界

- 对完整暂存 `ise_lpm.c` 运行 6.18 `scripts/checkpatch.pl --no-tree --file`：0 errors / 0 warnings。
- 对 stock `ise_lpm.ko` 读取 ELF symbol 与 `.modinfo`，确认两个 exports、实际 Tinysys 依赖和 undefined 接口。
- 对指定 DT 和两个固定源码 caller 核验命令、feature、默认 flags 与非零拒绝路径。
- 未进行单独 Kbuild、Kleaf 或设备运行测试。正式模块编译与最终加载顺序由主代理下一轮官方 dist 与真实 modules.dep 校验。

未增加额外持久化、启动或后台行为。仅保留原驱动已经存在的可选 proc、工作队列及一次性定时触发；本批在电脑上生成任务授权的待用源码、报告和来源清单，没有访问手机执行电源控制或写入。

本轮工具调用曾有一次 apply_patch 输入被错误嵌套为 JSON 文本，返回“first line must be Begin Patch”，未修改文件；已用标准 patch 重发成功。主代理共享规划不由本工作代理改写。
