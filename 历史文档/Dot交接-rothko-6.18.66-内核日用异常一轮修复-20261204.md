# Dot 一轮交接｜rothko 6.18.66 内核启动与日用异常修复

日期 2026-12-04。设备为 Redmi K70 至尊版（rothko / MT6989）。用户已自行刷入 USB 断连修复版并正常开机。本轮委托是基于该版修复前两次日志分析指出的**有实际功能影响的内核问题**，完成源码、官方构建、验包与交付。**原厂 KO 的 ABI 不匹配已由用户明确排除。** 用户决定让 Dot 接手，本交接生成时尚未派出修复子代理、尚未修改内核源码或重编。

## 1. 首先锁定三种身份

| 对象 | 已核验值 |
| --- | --- |
| 实机显示的 UTS release | `6.18.33-android14-11-gf9c84f40b6ba-ab14657223-woaphone-4k` |
| 实际内核基线 | Android ACK 6.18.66。该树用 `CONFIG_ROTHKO_KERNEL_RELEASE` 保持兼容字符串 |
| 实机 Build ID | `2dd6e1f6d1d2f16be239252f03bdf875017423d9` |
| WSL 构建根 | `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw` |
| WSL 源码 | 上述根下的 `common/`，交接时 `git status --porcelain=v1` 无输出 |
| 已刷版本对应源码提交 | `83c26aeba13be726be62133f9b5ef9985b987a3a`，`rothko: preserve USB data role across charger reclassification` |
| 已刷版本离线 dist | `/mnt/d/tmp/rothko-6.18.66-usb-dist.OnfQHPPK`，已实测 `readelf -n vmlinux` 输出同一完整 Build ID |
| 已刷版本的历史交付镜像 | `交付/rothko-6.18.66-USB断连修复-2dd6e1f6/boot.img`，已复算 SHA-256 `bf0f0da0a8ad7114bde083973f0bb41fa67d5c99f0f049653734cad1237e7f16` |
| 对应官方构建日志 | `构建记录/构建日志-rothko-6.18.66-USB断连修复-83c26aeba13b.log`，成功并导出到上述 dist |

实机 Build ID 取自后续内核日志第 2154、2186 行，与 dist 的 GNU note 完整匹配。版本串里的 `f9c84f40b6ba` 是兼容标识，拿它做 Git checkout 会找不到正确源码。早期定位用了另一棵默认树，后续已纠正。老 GKI 拆分树 `/home/ubuntu/rothko-android17-6.18/common` 只作为已知工具链根的参照。旧 144Hz/reKernel 6.18.33 树带 177 个已修改文件，`b38e9cc3` 和 `d70c43fe` 也是旧构建身份。既有 6.18.66 交接手册主要描述 USB 补丁前的 `550d5b5c` / `007b3119`，本轮应从其已含 USB 修复的后续提交 `83c26aeba13b` 继续。每次现场读回源码 HEAD、实际路径、Git 状态和设备 Build ID，再判断当前环境是否发生变化。

## 2. 原始日志和证据入口

Windows 项目根为 `D:/刷机相关项目/rothko_红米K70至尊版/6.18`。本节链接相对该交接文件。

- [内核第二次快照](<../过程资料/开机日志-rothko-20261204-2301/后续内核.txt>) 从开机第 0 秒起覆盖本次启动，是探测顺序和调用栈的主证据。第一份 [内核快照](<../过程资料/开机日志-rothko-20261204-2301/内核.txt>) 覆盖约 70 秒。
- [Android 首份快照](<../过程资料/开机日志-rothko-20261204-2301/安卓.txt>) 保留早期过程，[Android 第二次快照](<../过程资料/开机日志-rothko-20261204-2301/后续安卓.txt>) 覆盖到 23:02:40 左右。两份环形缓冲区快照有重叠，按时间、PID、标签及正文核对。
- [首次状态](<../过程资料/开机日志-rothko-20261204-2301/状态.txt>) 在第 71 秒确认 `sys.boot_completed=1`、`tainted=512`。 [复查状态](<../过程资料/开机日志-rothko-20261204-2301/复查状态.txt>) 在第 134 秒确认 boot ID 仍为 `b511a19c-ab68-4214-aaa9-6d0240ec588a`，zram 已启用、主声卡已注册、PCIe 已绑定。该 boot ID 是一次开机实例的 UUID。
- [崩溃缓冲](<../过程资料/开机日志-rothko-20261204-2301/崩溃.txt>)、[DropBox 目录](<../过程资料/开机日志-rothko-20261204-2301/系统记录.txt>)、[全部异常候选](<../过程资料/开机日志-rothko-20261204-2301/异常候选分类清单.txt>)。候选表将 26,544 条命中按等级、标签、正文合并为 12,968 项，其中包含厂商正常调试输出。pstore 以及启动前的 tombstone/ANR 只能作为历史旁证。
- [原版 6.18.66 构建、打包及板级输入手册](<Rothko-6.18.66-Agent交接手册.md>) 第 2、4、5 节和附录；[USB 断连修复版官方构建日志](<../构建记录/构建日志-rothko-6.18.66-USB断连修复-83c26aeba13b.log>)。原厂 Android 14/15/16 固件取证位于 WSL `/home/ubuntu/rothko-6.18-适配/固件取证`，先按当前 ROM fingerprint 和硬件变体筛选。
- 本轮快照确认到 Android 完成启动且未再次重启，采样止于第 134 秒。挂起、长期稳态、温控负载和各实际功能仍需对应测试。

## 3. 任务清单与逐项收口

### P0-A｜IOMMU 两个实例分别追踪

- 内核第 778–779 行（0.472 秒），`19c00000.iommu` 报 `Failed to register iommu` 并返回 `-5`。第 134 秒 driver 链接不存在。
- 第 1393 行起（1.688～5.884 秒），`13a00000.iommu` 的 `CMD_SYNC timeout` 共 5 次，日志里软件生产者索引递增，硬件消费者位置在记录中为 `0x01000000`。该实例和前者先独立追根因，随后核对有无共同的板级初始化条件。
- 对照实际活动槽 DT/overlay 与同 ROM 原厂 DT，区分候选 DTS 和运行态已合并 DT；从每个实例的 phandle、`iommus`、`iommu-map`、stream ID 追到对应 DMA 客户端。核对 compatible、寄存器资源、clock/PD/reset、IRQ、设备初始化顺序及 command queue 的启停条件。检查哪个实际调用点返回 `-5`，5 次等待分别由谁触发。
- 有证据支持时修正真实资源/依赖/队列初始化。验收记录每个启用实例和对应客户端的绑定，复查开机无同样命令超时、无新增 IOMMU fault，再做已映射客户端的功能回归。若发现某节点仅用于当前硬件未启用的路径，提交原厂及实机活动 DT/客户端绑定证据。DMA 隔离和现有安全边界保持有效。

### P0-B｜相机链路、供电和实装传感器

- 第 2931 行 CAMISP 缺 `sv common irq`，紧邻 SENINF 缺 `clk_top_ap_step4/5`；第 5187 行 `imgsensor 8-0010` 返回 `-5`，复查仍未绑定。另见 `fan53870-l2/l6` 电压范围不可满足、重复 regulator debugfs 名称、CCU/CAM RAW/YUV/CAMSV/MRAW/PDA 相关缺失 phandle。
- 先按运行态 DT 建立物理镜头 → i2c adapter/设备节点 → 电源/时钟 → GPIO/IRQ → CSI/SENINF/CAMSV/CAMISP → Camera HAL ID 的映射。I²C adapter 编号只在当前启动实例有效。CameraService 枚举 8 路，其中 2 路公开，枚举和实际出图分别留证。
- 对照相同板型/传感器组合以及原厂 EEPROM、传感器地址、regulator 电压约束、可选资源。只有在确认硬件确实使用该资源时补接。核对 12 月 3 日先前的 CMDQ、LARB7、AOV 停流等改动是否已经在当前树里，保留已验证的行为。
- 验收范围含前摄、后摄及各可切换实装镜头，分别验证预览、拍照、录像启停、反复切换和相机关闭后唤醒源释放；有独立高帧率/HDR 模式时验证相关通路。若 `8-0010` 是备选器件，提供相同 ROM 原厂活动 DT/绑定及实装镜头对应证据。有供电改动时比对实际电压档位和失败回收。

### P0-C｜温度采样与保护策略

- 第 3313 行 `thermal-ntc6` 返回 `-22`。另外 `camera1` 缺 `#thermal-sensor-cells` 或 thermal sensor 定义，`consys`、`sensor1`、`sensor2` 有 thermal zone 查找失败。
- 追踪错误至 DT、ADC/IIO channel、热敏转换表或注册顺序。对比原厂运行时 thermal zone 的 `type`、读数、trip、cooling-device 绑定和 vendor thermal 配置，确认哪些为必需保护或策略输入。保留已有充电温控和热保护行为；不使用固定假温度填充缺失传感器。
- 验收相应 zone 可稳定读数，空闲和正常持续录像/游戏/充电负载下数值变化合理、区域能绑定既有策略；不把一次常温读数当保护动作验证。原厂无硬件和调用方的占位节点，只记录对照证据。日志仅证明部分采样路径异常，CPU 和电池主温控失效仍无证据。

### P1-D｜音频 DSP、VOW、视频解码和协处理器

- `snd-audio-dsp` 缺 IRQ 0/1，第 7182 行起出现多次 ASoC component open `-53`，是已经进入打开路径的失败。主声卡 `mt6989-mt6681` 已注册，仍需定位失败 PCM/DPCM 链路与用户场景。
- ADSP/SCP/VCP 报 `invalid resource (null)`，部分 mailbox 找不到初始寄存器；VDEC 缺 IRQ 2/3/4。逐项对照原厂对应固件、DTS 中断角色、mailbox 归属和资源命名，定位哪些为可选途径、哪些是真实通路前置条件。不要根据编号直接拼中断。
- 验收对应场景的外放、录音、音效/DSP 路径、蓝牙音频、USB 耳机，以及硬解视频。核对 `dumpsys media.audio_flinger` 或 codec 的实际使用情况，保留已工作路径。VDEC 的缺 IRQ 目前只有资源日志，硬解功能状态留待测试。

### P1-E｜触觉、定位、仍未就绪的设备

- 第 1940 行 `sih_haptic_688X 1-006b` 返回 `-16`。先查地址占用、活动节点和真正绑定的马达驱动，并对照项目既有 SIH6887/AW86927 双变体、`f0_value`、`custom_wave` 的 ABI 记录。若当前实装马达由另一条路径正常驱动，记录其绑定以及系统点击、返回手势、通知振动或原厂诊断结果。
- 第 1838 行 GPS 缺 IRQ 10 与 pinctrl，先查该 index 在原厂 DT 和当前 driver 条件中的角色。需要时验证启动定位会话、搜星、冷/热启动和唤醒恢复。任何功能主动测试需要用户操作或明确授权。
- 第 71 秒和 134 秒均有同一组 6 个 deferred 项：两个安全 GCE mailbox 等待 `/trusty/trusty-virtio`，三个 `rt5133-gpio` 等待 `LDO1`，`debug-kinfo` 无原因文本。供应关系按同版本实机拓扑查明。安全 mailbox 保持原安全配置和正常接口。RT5133 对照芯片实装、供应关系和外设使用；`debug-kinfo` 记录实际依赖和功能影响。

### P1-F｜显示增强、显示缓冲区与 ESD

- `MDP_RSZ1` / `DPTX` 缺时钟，MML 申请 MMIO `-EBUSY`、读 `mutex_hint` 失败，PQ 报 `unknown comp_type:34`，C3D SRAM 无效，ESD context 无效（第 7266 行）。主屏仍有 DSI scanout。
- Android 第二份日志的 `getDispDump Enable` 首次返回 `-44` 共 44 次，末段样本约 10 ms 后重试返回 0，23:02:39 仍有复现。从 HAL 调用追到 driver 边界，确定 `-44` 的实际产生点及与面板 blank、休眠/唤醒、CWB 启停的时间关系。按证据修正资源定义、状态生命周期或同步。保留错误传播和硬件接续路径。
- 验收主屏开关屏、亮度、刷新率、息屏/亮屏、指纹所需显示时序与受影响功能；已有 165 Hz、VIS、绿帧和 USB 兼容补丁保持完好。实装面板及启用通路决定何者可修，单纯删日志或把所有失败改成成功不能作为修复。

### P2-G｜ICC WARN、剩余 DT 和运行态回归

- 第 2152、2184 行，两条 `icc_init → icc_debugfs_client_init → debugfs_create_str` WARN，内核标记 `W`。检查实际 API 对字符串生命周期、参数和 mode 的要求，修复两个调用点后检查相应 debugfs 节点读取结果及原 interconnect vote。启动采样暂无互连带宽功能失效证据，风险排序低于 IOMMU。
- 共 38 条缺 phandle，涉及显示、相机、MML/MDP、JPEG。按功能归并，每组留活动 DT 父节点、缺失 provider、客户端和处理结果。另有 0 MiB 的 MKP reserved-memory 错误，确认同 ROM 的映射和使用方，保留现有内核保护与访问控制。
- `touch_boost` 第 35.135 秒收到来自自身 PID 的信号 9，复查服务为 stopped。仅在证据指向已缺失的内核接口或错误返回时改驱动。Android 名称为 init 的 PID 915 于 23:00:42.513 SIGABRT，crash helper 失败，目前没有对应新 tombstone。MiTEE UI 退出一次、复查已恢复 running。这些条目各自保留证据和归因状态，用户态无内核关联的噪声到此结束。
- GPU 第 6.889 秒已 probe 成功，PCIe 早期 `-110` 后已绑定，蓝牙/Wi‑Fi 第 19.40 秒已完成预校准。作为同版回归观察，并检查连接、唤醒和数据传输。原厂 KO 的 38 个模块 / 88 条 `module_layout` 拒绝按用户要求排除。按消费者筛读 AVC，遇到真实功能阻塞时查调用、主体和目标标签的准确归属，保留 SELinux Enforcing 和既有权限边界。

## 4. 工作方式

1. 先读用户的本机 `AGENTS.md` 和项目约定。Windows 用 PowerShell 7、使用 `rg` 做定向查找，WSL 操作只用已确认的 `Ubuntu2404`。读取设备时用当前 `adb devices -l` 的 serial，KernelSU 用交互 stdin 的 `adb -s <serial> shell su`。手机保持只读，刷机、重启、改设备配置或主动功能操作先取得用户明确授权。用户发起实测时，记录相应镜像 Build ID。
2. 同时检查宿主 E/D 盘与 WSL 实际剩余量。交接时 **E 盘只剩 1,376,047,104 字节，D 盘约 91 GB 可用**。WSL 动态 VHDX 位于 E 盘，WSL 内的虚拟余量不能代表宿主可增长空间。优先用已核对的工作树和已有 Bazel 缓存，dist 选 D 盘的独立目录。官方构建确因空间受阻时，先保全现有构建成果和代码，精确报告可用空间、报错路径及还需资源。涉及删除既有文件或迁移 VHDX，先取得授权。
3. Dot 有可用子代理时可并行三路，但由一个主代理管理源码集成。A 路 IOMMU 与 ICC，B 路相机与温控，C 路音频、显示、GPS、触觉。先报告各自涉及的文件，再分配写入范围。共同 DTS、板级配置、Kleaf、打包和最终验收由主代理处理。若模型入口不可用，Dot 继续完成可执行的工作。
4. 优先跑能定位实际调用者的对照。用原厂输入、当前活动 DT、sysfs 绑定、确切函数/返回值、基线实机行为串成证据链。当前观测窗口若已过很久，可只读再采一次 `uname`、boot ID、dmesg、deferred、thermal、audio、camera 状态。所有来源分开保存，记录设备时间、uptime、Build ID，避免混入重启前缓冲区。
5. 在真实代码路径上做最小修复。为每项写明实际原因、改动文件和行号、触发情形、失败返回、使用者以及回归项。证据仍不足的项目标 `待证据` 并写出所缺的具体材料；有原厂和实机对照证实未使用的项目标 `确认未使用`。每条从问题到代码或证据闭合，避免处理一项就交还用户。
6. 共享源码路径中保留他人改动。子代理提交的变更先审 diff，再由主代理集成。官方一次完整编译遇到真实失败，沿原路径修好后重跑。显著行为变化与用户授权范围不一致时停在该边界，继续做独立的在范围工作。

## 5. 官方构建与交付

从上述 WSL 6.18.66 根执行。原手册第 4 节的官方目标是 `//common:rothko_dist`，板 fragment 为 `//common:rothko_nogz_vhe_n12_165_rekernel_defconfigs`。以下复用原手册的板配置、Kleaf 及 GBL 本地覆盖，将新 dist 指向 D 盘。开跑前用原树 `BUILD.bazel`、`tools/bazel` 和历史成功日志核对；后续运行记录保留实际命令及退出码。

~~~bash
cd /home/ubuntu/rothko-6.18.66-port-XPAaUfkw
git -C common diff --check
git -C common status --short
test -x tools/bazel && test -d build/kernel/kleaf/bzlmod/dev_fake_modules/gbl || exit 1
dist="/mnt/d/tmp/rothko-6.18.66-runtime-fix-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$dist" || exit 1
set -o pipefail
tools/bazel run --config=fast --jobs=8 --lto=none \
  --repository_disable_download \
  --incompatible_autoload_build_config_constants=if_unset \
  --override_module=gbl="$PWD/build/kernel/kleaf/bzlmod/dev_fake_modules/gbl" \
  --defconfig_fragment=//common:rothko_nogz_vhe_n12_165_rekernel_defconfigs \
  //common:rothko_dist -- --destdir="$dist" 2>&1 | tee "$dist.kleaf.log"
~~~

编译后应与 `2dd6e1f6` 基线 dist 对比 `.config`、built-in 清单、`System.map` 与涉及路径的符号；记录任何预期外差异。用 `readelf -n` 提取本次完整 Build ID，`lz4 -dc "$dist/Image.lz4" | cmp - "$dist/Image"` 验证载荷一致。核对配置里实际的 UTS 兼容标识、固件载荷及 USB 断连修复仍在。仅在能安全复用项目既有打包流程时交付单内核 AK3/boot，并按手册核实安装器、活动槽、载荷、启动镜像版式、ZIP CRC、SHA-256，与新 dist 逐字节对应。保留原版产物作为可识别的参照。已有镜像和打包输入均使用同设备、同构建线的版本。

归档位置遵循项目现有的 `构建记录/`、`交付/`、`过程资料/`。最终给出一张表，每行至少含问题、用户影响、证据、根因、修改位置、验证结果。状态使用 `已构建，待实机`、`实机通过`、`确认未使用`、`未复现`、`待证据` 或 `明确阻塞`，说明什么条件满足时才能关闭。每个包带新 Build ID、完整路径和 SHA-256。应能从交付报告直接找回原始证据和对应构建产物。

## 6. 可直接贴给 Dot 的提示词

> 接手 Redmi K70 至尊版 rothko / MT6989 的实际 6.18.66 内核。先完整阅读本文件，再以实机 Build ID `2dd6e1f6d1d2f16be239252f03bdf875017423d9` 对应的 `83c26aeba13be726be62133f9b5ef9985b987a3a` 为起点。WSL 源码在 `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/common`，uname 显示 6.18.33 是兼容串。目标是一次把第 3 节内核问题逐项定位、修复并完成官方 Kleaf 构建及验包，原厂 KO ABI 不匹配排除。可并行分派 IOMMU/ICC、相机/温控、音频/显示/外设，由主代理处理共享 DTS/配置、合并、编译及交付。保留 USB 断连修复与其它已完成适配。先对照活动 DT、原厂同 ROM 与实际硬件，优先修能确认影响实装设备或正常功能的根因。已经恢复的启动告警、没用上的可选节点、需要实机补证的路径也逐项说明。手机只读，刷写或重启另等用户明确授权。E 盘可能只剩约 1.3 GB，先复查，复用现有官方构建链和缓存，新 dist 落 D 盘。执行到源码+构建+验包能达到的终点，遇编译错误继续定位重试。最终交付逐项状态表、实际改动、构建日志、新 Build ID、产物路径与 SHA-256，以及刷入后尚需实测的明确条目。
