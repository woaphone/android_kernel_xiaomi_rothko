# rothko 6.18：GenieZone 实测后的启动修复

## 实测结论

用户补充：最初测试使用 NoGZ、Linux EL2 入口；恢复 GenieZone 后，同一首轮 6.18 boot 已产生有效 pstore。两次环境应分别分析。

输入为 `交付/Android15-6.18.33首次启动测试/pstore6.18.txt`，84524 字节。

| 日志行 | 证据 | 含义 |
|---|---|---|
| 2 | Linux 6.18.33-android17-6 | 已执行真实新内核 |
| 238 | All CPU(s) started at EL1 | GenieZone 环境下完成八核启动 |
| 283–287 | ramoops 0xe0000@0x48090000 注册成功 | 现有 pstore 地址与配置可用 |
| 430–434 | axi_sel 缺 .determine_rate，TOPCKGEN probe -22 | 确定的时钟移植接口错误 |
| 444–448 | vlp_scp_sel 缺 .determine_rate，VLP probe -22 | 同一错误使另一组 provider 失败 |
| 696–698 | VBUCK4_UFS 约束错误，MT6373 provider probe -22 | 移植的错误返回策略使整组电源失效 |
| 714–1147 | disable_unused，包括 UFS、显示和 AFE gates | 对应 callback 实际写寄存器关钟；末行不是异常 PC |

日志没有明确 panic 或异常寄存器。它证明内核已越过入口、页表、PSCI、内存与 ramoops，不支持在这次 GenieZone 测试里盲改 ARM64 入口或关闭全部 CPU 特性。

## 最小修改

1. `drivers/clk/mediatek/clk-mt6989-mux.c`：七组普通 mux ops 增加 `.determine_rate = __clk_mux_determine_rate`。这是 6.18 已导出的 CCF 普通 mux 回调，按父时钟和 flags 计算请求，不在计算阶段直接改硬件。两组 DFS 与原有 closest callback 保留。
2. `drivers/regulator/mt6373-regulator.c`：`devm_regulator_register()` 单路失败后恢复原厂 `continue`，继续注册其余电源。原机 KO 的 probe 反汇编和 OnePlus 6.1 donor 都采用该行为。VBUCK4_UFS 的原 DT 最小值 0、最大值 2650125 µV、电压表 192 个 selector 均未改；这一路仍可能打印约束错误，但不会再撤销整个 MT6373 provider。
3. `arch/arm64/configs/rothko_gki.fragment`：现有内置命令行追加原生 `clk_ignore_unused`。当前 6.18 消费者尚未完整接管 bootloader 的时钟，暂时跳过 late init 的 unused 遍历；显式 clock enable/disable 和运行期电源管理仍使用原路径。

本机 UFS `vcc-supply=0x159` 实际指向 MT6363 VEMC；MT6373 VBUCK4_UFS 的 phandle `0x20e` 没有消费者引用。因此不能将 MT6373 错误单独称为本机 UFS vcc 的直接原因。

## 构建与测试范围

使用官方 Kleaf：

```bash
cd /home/ubuntu/rothko-android17-6.18
tools/bazel run --config=fast --jobs=8 --lto=none //common:rothko_dist -- \
  --destdir=/home/ubuntu/rothko-android17-6.18/out/rothko/geniezone-fix-dist
```

编译日志：`/home/ubuntu/rothko-6.18-适配/构建记录/GenieZone时钟与供电修复-Kleaf编译.log`。

本轮构建已成功：Kleaf exit 0，145.879 秒，`Build completed successfully`。以固定 AOSP mkbootimg 和官方 avbtool 完成新 boot 打包，保留首轮镜像。当前没有刷写或重启手机。

交付目录为 `交付/Android15-6.18.33-GenieZone启动修复/`，包含 `boot.img`、AVB 核验、Kleaf 编译日志和本轮三文件源码 diff。

| 产物 | SHA256 |
|---|---|
| Image | `8c4b66fb95b9eb76bc4340b8cf911ff108cec525a34e5ad11dda871af3ae6039` |
| Image.lz4 | `b670624771bb851cee4522be9de46dc08797a20515d0e4ed03f8190befb815b9` |
| boot.img | `d2640da4416f7cf2063b58818add014d21affc72118c621f32bb5868e1c116d5` |

boot 为 67108864 字节，header v4、legacy LZ4、无 ramdisk、无 header cmdline 或 GKI signature。`clk_ignore_unused` 在新 Image 的内置 cmdline 中，实际 dist `.config` 已核对为 `CONFIG_CMDLINE_EXTEND=y`。AVB 为 NONE、flags 0、rollback 0，官方 `verify_image` 确认 footer 与自包含 SHA256 descriptor 通过。保留原机三项 AVB 构建属性，不表示拥有 OEM 签名。Windows 交付镜像 SHA256 与 WSL 打包结果一致。

测试继续使用用户已经恢复的 GenieZone 环境。重点验证 TOPCKGEN/VLP 不再出现缺回调的 -EINVAL、MT6373 不再整组 probe 失败，以及日志越过此前 0.521 秒的 unused 关钟阶段。

没有修改 KO 源码或 vendor_boot/init_boot/dtbo/vbmeta。原厂 6.1 模块仍有 ABI 不兼容问题，本轮不能据静态构建宣称 Android 已成功启动。未增加额外持久化、启动或后台行为；测试内核的启动阶段时钟处理按上述参数改变。

## 单独保留的 NoGZ / EL2 分支

6.18 对比 6.1 新增了 HCRX_EL2、BRBE、MPAM 等初始化访问与 EL3 授权要求，也新增或提前了部分 SMCCC 查询。当前 GenieZone pstore 已越过早期 SMCCC，且八核全部在 EL1 启动。此前 NoGZ expdb 的 type9 仍需在 EL2 环境独立定位，未将这些候选混入本轮源码修复。
