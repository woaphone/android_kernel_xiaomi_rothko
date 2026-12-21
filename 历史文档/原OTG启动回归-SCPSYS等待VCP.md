# 原OTG启动回归：SCPSYS等待VCP

输入：`交付/Android15-6.18.33-用户态USB修复/原OTG模式/console-ramoops-0`。这是原pstore布局的6.18实测，日志从0秒到29.732534秒。

ramoops在0.086秒正常注册。0.361秒开始SCPSYS初始化，1.410秒第一个mm-infra域等待VCP超时。随后isp、视频、相机、显示、mml、ovl、dp-tx等28个域各等待约1.05秒，返回`-110`。反复打印的寄存器/调用栈来自`mt6989_register_power_domains()`中`WARN_ON(genpd->power_on(genpd) < 0)`；这份日志没有panic行，也没有用户态或MTU3/UDC记录。最后的WARN不能单独说明最终复位原因。

原厂模块加载顺序中`vcp_status.ko`、`vcp.ko`在41/42行，`mtk-scpsys-mt6989.ko`在65行。移植把SCPSYS改为builtin后，注册时同步给全域上电，执行早于VCP就绪，形成了本次启动回归。OTG是USB双角色；固定USB设备模式和扩大pstore都不能消除这个前置等待。

日志紧跟VCP超时打印的`Failed to enable clk`、`Failed to hwv vote`等多条消息，来自同一函数错误标签的顺序落入，并不各自证明一次独立时钟或regulator故障；本轮首个错误仍是等待VCP返回`-110`。

实际修改在`common/drivers/pmdomain/mediatek/mt6989/mtk-scpsys.c`的`mt6989_register_power_domains()`。强制上电循环之前检查具有`MTK_SCPD_WAIT_VCP`的域，调用原有`mtk_check_vcp_is_ready()`读取真实HWV readiness；未就绪时以`-EPROBE_DEFER`延期probe。VCP就绪后仍执行完整原电源握手。没有把未上电域标成上电成功。

VCP固件通过SMC RESET_RELEASE启动后异步发送READY IPI。内核延期probe的最后timeout重试并不能覆盖所有固件就绪时序，因此本轮又在`mtk-scpsys-mt6989.c`接入已有`VCP_EVENT_READY` notifier，只对本驱动尚未绑定的匹配设备执行`device_attach()`。该调用仍进入上述真实HWV检查与电源握手；没有新轮询、工作队列或解绑已工作的provider。

VCP/TEE代理已核对实际Android15运行设备树：`vcp@1ec00000`使用`vcp-ao-feature`，没有`power-domains`、`mediatek,smi`或`clocks`属性；VCP共享内存与MM SMMU也无SCPSYS电源域依赖。AO启动路径不调用`pm_runtime_get_sync()`，所以本机没有VCP与SCPSYS的genpd依赖环。`init_scp()`的资源与clock获取使用devm，延期发生于任何上电及genpd注册前。

本修改尚未经过新镜像实机测试；新显示、GPU、触摸与TEE源码也尚未成功集中编译。配置阶段已通过，随后真实C编译给出IOMMU和GPU的6.18 API/声明错误，已分派修复。下一次实测需要确认不再出现连续28次VCP超时，然后查看VCP ready、SCPSYS provider、MTU3/UDC和用户态记录。
