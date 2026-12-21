# Tinysys 邮箱与 SCMI 0x80 移植记录

2026-11-22，rothko / MT6989 / Android17-6.18.33。本批源码仅在 `过程资料/Tinysys移植待用` 暂存，尚未迁入 common，未编译或操作手机。已读《启动模块顺序与冻结核验》的 Tinysys 派单，和 boot_dtb_sol 协调：SCPSYS 暂存不依赖本批 common_set/get，不重复移植 SCPSYS。

## 来源与布局

OPDEV 为 `/home/ubuntu/android_kernel_modules_and_devicetree_oneplus_mt6989/kernel/kernel_device_modules-6.1`，仓库固定 HEAD `d60d564c82de298fe4909657c31c29c73ba25aba`。参考源是 `drivers/mailbox/mtk-mbox-mailbox.c`、`drivers/misc/mediatek/tinysys_scmi/{tinysys.c,tinysys-scmi-drv.c,protocol.h,tinysys-scmi.h,Kconfig,Makefile}`。

暂存区按最终 common 相对路径组织：

- `drivers/mailbox/mtk-mbox-mailbox.c`：实际双通道 provider。
- `drivers/firmware/arm_scmi/tinysys.c`、`tinysys-scmi-drv.c`：协议实现与原厂 client 接口 composite。
- `include/linux/soc/mediatek/tinysys-protocol.h`、`tinysys-scmi.h`：专用 vendor 头；不覆盖公共 `linux/scmi_protocol.h`、SCMI `protocols.h` 或 `notify.h`。
- mailbox 与 arm_scmi 目录各有 `Kconfig.tinysys`、`Makefile.tinysys`：待主代理纳入现有入口的小片段。

完整来源 SHA、6.18 实际 API 文件 SHA 与9个待用技术文件 SHA 保存在 `过程资料/Tinysys移植待用/来源与文件哈希.json`。该清单 SHA-256 是 `7f2fe6e7c79946a1dea1fb9f2d5b995da75fcf1586b52733035d99baa0d0a810`。

| 暂存 C 文件 | SHA-256 |
| --- | --- |
| `drivers/mailbox/mtk-mbox-mailbox.c` | `3bfc2c004c360884f0d637eadde58c8ea05ff3f8a2bab40dc5e43ed2dacb7f0b` |
| `drivers/firmware/arm_scmi/tinysys.c` | `7a1d5a1078bdd2fcd1dacc425c2cb5969120b88f5f0c77cdd0d04d412a5fe012` |
| `drivers/firmware/arm_scmi/tinysys-scmi-drv.c` | `95c532e75bf34caa7ced2dc45b49e6b82ba907a6f315e065aec6766687614ec7` |

## 真实 mailbox 执行路径

仍匹配 `mediatek,tinysys_mbox`。probe 分别映射两个 DT MMIO resource、取得两个 IRQ、建立两个 mbox channel，并注册 mailbox controller；MMIO/IRQ/内存/注册失败返回原错误。当前运行 DT 的 MMIO 为0x1c351000/0x1c361000、IRQ424/425、#mbox-cells=1，provider 不自行修改 DT。

`send_data` 保留 shared-memory 消息发布屏障，随后向本 channel 的 INTR_SET+0x0 写1；`last_tx_done` 轮询同一寄存器变0。保留 txdone_poll=true、1ms polling。IRQ 读取 INTR_CLR+0x4；无 pending 返回 IRQ_NONE。secure-sspm-mbox-clr 非零时调用真实 `MTK_SIP_SMC_CMD(0x53c)`、operation0、channel0/1 清中断；非 secure 模式仍写 INTR_CLR。清中断成功后才调用 `mbox_chan_received_data`。

SiP function 由 OPDEV `mtk_sip_svc.h` 的 `MTK_SIP_TINYSYS_SSPM_CONTROL` 固定，使用6.18已有 `MTK_SIP_SMC_CMD` 编码，未增加公共 SiP 头改动。SiP 清中断失败会输出限频错误并返回 IRQ_NONE，不伪造 SCMI 收包成功，也不自行切换到未经固件允许的直接清 IRQ 路径。

去除了原文件可选 MBOX_TIMESTAMP 对 shared-memory 尾部的调试写入、timeout trace hook 与不参与硬件路径的 match-data。TX/RX 两份0x80 shared-memory 由6.18现有 `transports/mailbox.c` 和 `shmem.c` 映射/编码，provider 只负责 doorbell；没有把其它 MTK mailbox 冒充 Tinysys。

## 0x80 wire protocol 与错误路径

保留实际 protocol ID0x80：

| Message | 请求/响应 |
| --- | --- |
| 3 COMMON_SET | reserved+p0..p5，共28bytes；原参数顺序 |
| 4 COMMON_GET | reserved+p0+p1，请求12bytes；r1..r3，响应12bytes |
| 5 POWER_STATE_NOTIFY | reserved+feature ID+notify-enable，共12bytes |
| event0 | feature ID+p1..p4，共20bytes，产生 timestamp 与四状态 report |

请求 reserved 显式为0，所有参数和 feature ID 编码 LE；GET 使用 get_unaligned_le32 解码三个输出，事件的 src_id 使用已解码 feature ID。保留 xfer_get_init/do_xfer/xfer_put；传输、固件 SCMI status、version_get、attributes_get 的失败返回原 errno。短响应或非法 source-count 返回 -EPROTO，GET 失败时不写出看似成功的默认结果。

## 6.18 API 对接依据

读取的真实工作源码为 `/home/ubuntu/rothko-android17-6.18/common`，基线 HEAD `76bdb627cab87dfa1d901810e22ee7fae6d3dc89`。实际文件已在清单固定 SHA。

- `protocols.h` 定义 xfer/协议实例结构，`set_priv` 现在是 `(ph, priv, version)`；已使用三个参数，不再引用旧 common.h。
- `notify.h` 仍提供 scmi_event/scmi_event_ops/scmi_protocol_events；事件处理挂入原 SCMI notification core，没有新增自己的后台线程或队列。
- `driver.c:331` 的 vendor check 和 `:353` 的 register 要求0x80提供 vendor_id；`:305` 的 protocol_get 根据 SCMI Base 实际发现的 vendor/subvendor/implementation 匹配。移植按当前 MT6989 machine 限定，在 driver probe 取得 `handle->version->vendor_id` 后注册真实0x80，再调用 public `devm_protocol_get`。不猜 "MediaTek" 字符串，也不把0x80改成标准 PERF0x13。
- `bus.c:260` 的 scmi_dev_probe 先取得 handle 后才调用 client probe，不会在本 driver probe 前强制 acquire0x80，因此上述注册次序能进入真实 vendor lookup。
- public `scmi_notify_ops` 的 managed unregister 现在只有 `(sdev, nb)`。本批按原20个 feature callback slot 保留独立 notifier，防止取消 feature A 时选到 feature B；调用 SCMI managed register/unregister 控制真实 message5。`notify.c:1499` 将传入 src_id 复制进 devres，注册时传值的局部地址不被长期保存。
- probe 的 registry devres action 先登记，protocol-get 和 notification devres 后登记；失败/卸载时逆序释放 notifier、protocol handle、协议 registry。保留原 composite 的 THIS_MODULE owner：绑定期间的 protocol handle 会持有模块引用，不能假设 bound tinysys-scmi 可直接 rmmod。

保留原厂五个 EXPORT_SYMBOL 客户端入口：`get_scmi_tinysys_info`、`scmi_tinysys_common_set/get`、`scmi_tinysys_event_notify`、`scmi_tinysys_register_event_notifier`，原参数/结构字段不变。尚未 probe 或已经 detach 时 info=NULL，SET/GET 返回 -ENODEV；调用者仍须按真实 driver 生命周期使用 info/ph。ISE feature12 客户端与其它 SCMI users 留待各批实际移植，不新增它们的空实现。

## 主代理整合入口与模块位置

在原 mailbox Kconfig 的 MAILBOX 范围内加入 `source "drivers/mailbox/Kconfig.tinysys"`，其 Makefile 加入 `include $(srctree)/drivers/mailbox/Makefile.tinysys`。在原 arm_scmi Kconfig 的 ARM_SCMI_PROTOCOL 范围内加入 `source "drivers/firmware/arm_scmi/Kconfig.tinysys"`，其 Makefile 加入对应 `include $(srctree)/drivers/firmware/arm_scmi/Makefile.tinysys`。待用片段未包含原入口的副本，不覆盖任何其它协议。

当前编译移植阶段建议配置 MAILBOX=y、ARM_SCMI_PROTOCOL=y、ARM_SCMI_TRANSPORT_MAILBOX=y、MTK_TINYSYS_MBOX=y、MTK_TINYSYS_SCMI=y。私有协议 Kconfig 明确依赖 mailbox transport；已有 SMC transport 不能替代运行 DT 的 arm,scmi/mailbox 路径。

外置阶段 MTK_TINYSYS_MBOX=m 输出 `mtk-mbox-mailbox.ko`，MTK_TINYSYS_SCMI=m 仍由两个对象组成 `tinysys-scmi.ko`。SCMI native 框架若为m，还需真实 `scmi-core.ko`、`scmi-module.ko`、`scmi_transport_mailbox.ko`。依赖 Module.symvers/KMI/CFI 和 modules.dep 都必须来自正式6.18构建。provider 与 SCMI DT 绑定没有互相调用的硬导出符号，不能仅靠 modules.dep 推断 provider 已 probe。

与 stock 第21/22行的加载职责一致，mailbox/provider 与 Tinysys protocol 都应在需要 Tinysys 的 first-stage consumer 前可用；本批不把 ISE/UFS 必需前置项放到尚未挂载的 vendor_dlkm。ISE lock/unlock/BOOT_DEINIT 的实际 client 及 UFS/Trusty 关联尚未迁入，本报告不宣称已覆盖完整 UFS-ISE 链。

## 验证与边界

仅运行官方 common/scripts/checkpatch.pl 对本批3个C、2个H的文件检查，检查时均0 errors、0 warnings；client 的信息发布屏障调整后单独复核该文件。两处Kconfig依赖已经按实际 transport 层补齐。没有运行旁路编译或独立模拟测试。主代理仍须把冻结解除后的实际文件接入官方 Kleaf，检查最终配置、真实编译/链接/modpost，以及设备 SCMI Base/0x80协议 probe 和传输结果。

新增文件仅为本批待用源码、构建入口片段、来源哈希与本报告；未增加额外持久化、启动任务或后台行为，没有修改固件/设备分区。
