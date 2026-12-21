# rothko 6.18 GKI 四分区拆分与自定义 AVB 交接（2026-11-28 14:14）

## 一、当前状态（先看这里）

- 四分区拆分已离线完成，也已用用户自定义 AVB 密钥签好。**还没刷机**，没有任何实机结果。
- 用户反馈：Recovery 进不去，所以新包还没刷。**这次 Recovery 故障发生在当前机内的旧版本上**，不是新四分区包导致的。旧版本的具体 Build ID 还没核实。
- 本轮想抓 pstore 查 Recovery 故障，但 `adb devices -l` 没有任何设备（14:13），**pstore 没抓到，根因不明**。
- 源码分支 `rothko-gki-split` 只在本地提交，没有 `git push`。

## 二、源码与分支

| 项 | 值 |
| --- | --- |
| WSL 源码树 | `Ubuntu2404:/home/ubuntu/rothko-android17-6.18/common` |
| 当前分支 / HEAD | `rothko-gki-split` @ `ece4470e5`（工作树干净） |
| 单包基线快照 | `rothko-monolithic-9b485e15` @ `61cd42a53`（120W 单 boot 版） |
| 上游 ACK | `android17-6.18` @ `76bdb627c` |
| 已发布单包分支 | GitHub `woaphone/android_kernel_xiaomi_rothko` 分支 `rothko-android17-6.18`，Release `ack-6.18.33-9b485e15` |

分支提交顺序：`f36611311`（GKI 基础核 + system_dlkm）→ `6321c80bc`（253 个主板驱动模块化）→ `ebb858871`（声明 cmdq-test，vendor_dlkm 传入 vendor_boot 列表）→ `ece4470e5`（`TRIM_UNUSED_MODULES="1"`，vendor_dlkm 打包暂存目录）。

正式构建命令（必须带 `--config=stamp`，否则版本号会带 `-maybe-dirty`）：

```bash
cd /home/ubuntu/rothko-android17-6.18
tools/bazel run --config=fast --config=stamp --jobs=8 --lto=none \
  --incompatible_autoload_build_config_constants=if_unset \
  --defconfig_fragment=//common:rothko_gki_nogz_vhe_ksu_defconfigs \
  //common:rothko_gki_split_dist -- --destdir=out/rothko/gki-split-dist
```

内核版本号：`6.18.33-woaphone-gki-4k`。配置：Android 15（HyperOS 2）+ NoGZ VHE + KernelSU 32680 + SELinux permissive。

## 三、四分区划分

| 分区 | 内容 | 模块数 |
| --- | --- | --- |
| `boot` | 标准 GKI 基础核 `Image.lz4`（21 MiB），没有编进 MT6989 主板驱动 | — |
| `vendor_boot` | 原厂 `dtb` + 原厂 recovery ramdisk（`vendor_ramdisk01`）+ 重新打包的 platform ramdisk（`vendor_ramdisk00`） | 143 个首阶段模块（Recovery 加载 140 个） |
| `system_dlkm` | 已签名的 GKI 模块（EROFS，lz4hc 压缩） | 88 |
| `vendor_dlkm` | 二阶段主板模块（EROFS，lz4hc 压缩） | 110 |

- 模块清单：`common/arch/arm64/configs/rothko_vendor_boot.modules_list`、`rothko_vendor_dlkm.modules_list`；Kleaf 声明在 `common/bazel/rothko_gki_modules.bzl`。
- Recovery 列表 `modules.load.recovery` 只去掉了 `slbc_mt6989`、`slbc_ipi`、`slbc_trace`。`mtk_slbc.ko` 要保留，因为 `mediatek-drm.ko` 和 `mtk-mml.ko` 依赖它。

## 四、交付物

### 1. 自定义 AVB 签名版（用户要求的版本，优先用这个）

目录：`交付/rothko-GKI四分区拆分-自定义AVB签名-ece4470e5-20261128/`

- 签名密钥：`d:\rothko_os2_avb_ready_20261108\avb_custom_rsa2048.pem`，公钥 SHA-1 `2e03082b97d1341f79f541ec937f06f498f55329`
- `vbmeta.img`：`Flags 0`，**不关闭校验**。基于 `d:\rothko_os2_avb_ready_20261108\vbmeta.img` 生成：
  - 原样保留：`countrycode`、`dtbo`、`init_boot`、`pvmfw`、`mi_ext`、`odm`、`odm_dlkm` 的描述符，以及 `vbmeta_system`、`vbmeta_vendor` 两条 chain
  - 改了：`boot` chain 的公钥从原厂 `b2a02f1e…` 换成自定义 `2e03082b…`；`vendor_boot`、`system_dlkm`、`vendor_dlkm` 三个描述符换成新镜像的值
- SHA-256：

| 文件 | SHA-256 |
| --- | --- |
| `vbmeta.img` | `9c6453d93845ffbb3515ad81e964d84d84bf8467d56ad6dbda129f7bdc61fcd8` |
| `boot.img` | `67f0f1bde9bf7c855493c42c3232447a78eaa0af6e18309caf9d7a9eac328c0e` |
| `vendor_boot.img` | `d2c2d937ffcc2eb55681fdf6a42736819f792d10536c8f797e29511ec1930546` |
| `system_dlkm.img` | `ba30f6cba6532454d3e13846c48b3c1654424b07aaf465bb4db159500b0cec4e` |
| `vendor_dlkm.img` | `bb019f93534d2108c4c201e764f3e130f7c1bb79ba2c704c6834776a1555817b` |

- 刷写说明：同目录 `刷写与校验说明.md`。顺序是：普通 fastboot 刷 `boot`、`vendor_boot`、`vbmeta`；然后 `fastboot reboot fastboot`，在 fastbootd 里刷 `system_dlkm`、`vendor_dlkm`。

### 2. 测试钥匙版（旧版，已被上面取代）

`交付/rothko-GKI四分区拆分-ece4470e5-20261128/` 用的是 AVB 测试密钥（`cdbb7717…`），vendor_boot 没签名，需要关闭 vbmeta 校验才能用。**不要和自定义签名版的镜像混着刷。**

### 3. 脚本

- `过程资料/GKI四分区拆分脚本/打包四分区镜像.py`：从 Kleaf 产物打包四个镜像
- `过程资料/GKI四分区拆分脚本/自定义AVB重签与生成vbmeta.py`：用自定义密钥重签并生成 vbmeta

## 五、已做的离线验证

- 四个镜像和新 vbmeta 都通过 `avbtool verify_image`；vbmeta 的三条 chain（boot、vbmeta_system、vbmeta_vendor）都验过
- `vendor_boot` 解包后，`dtb`、`vendor_ramdisk01`、`fstab.mt6989`、`sepolicy` 与原厂逐字节一致
- 341 个模块：没有跨分区重复；`vermagic` 全部相同；`module_layout` CRC 全部为 `0x2d654ed3`
- 模拟正常启动加载（143 → 88 → 110）和 Recovery 加载（140）：没有找不到的符号，没有 CRC 不匹配，加载顺序没有违反依赖
- **这些都只是离线检查，不能代替上机验证。**

## 六、未验证的风险

1. **自定义 boot 公钥能不能被 bootloader 接受**：新 vbmeta 把 `boot` chain 指向了自定义公钥，原来那份 `d:\rothko_os2_avb_ready_20261108\vbmeta.img` 的 boot chain 指向原厂公钥。如果 bootloader 是锁定状态，要先确认它信任自定义根密钥。
2. **没测过真机加载顺序**：fstab 里 `system_dlkm` 和 `vendor_dlkm` 都是 `first_stage_mount`，不过实际挂载时机和模块加载顺序还没在手机上验证过。
3. **Recovery 用的新列表没测过**：Recovery 用的是 `boot` 内核 + `vendor_boot` 里的 recovery ramdisk + 新的 `modules.load.recovery`，没有真机验证。
4. **当前 Recovery 进不去的原因还没查**（见第七节）。

## 七、下一步：Recovery 进不去，抓 pstore

前提：手机要能被 adb 识别（能进系统，或能进 KernelSU 授权的 shell）。14:13 检查时没有任何设备。

1. 让手机在 Recovery 卡住或重启一次，然后**马上**正常开机进系统（pstore 只保存上一次启动的日志）。
2. 先核实身份：当前和上一次启动分别是哪个 Build ID（用 `/sys/kernel/notes`，或 pstore 里的 `Linux version` 行），确认上一次确实是进 Recovery 的那次。
3. 只读拷出：`/sys/fs/pstore/` 下的全部文件（`console-ramoops-0`、`dmesg-ramoops-*`、`pmsg-ramoops-0`），以及 `ro.boot.bootreason`、`sys.boot.reason`、`persist.sys.boot.reason.history`。拷完核对手机端和电脑端的 SHA-256。
4. 优先看这些：
   - 是否进入 PID1、是否打印 `init` first stage
   - UFS 有没有 probe 成功、在等什么设备（以前出现过：UFS 在等 `dvfsrc-vcore`）
   - 有没有 `Exec format error`、`.gnu.linkonce.this_module` 大小不匹配、`Unknown symbol`、`disagrees about version` 这类模块报错
   - 是否 panic 或被看门狗复位
   - 是否是 OrangeFox 的 LZ4 + gzip 混合 initrd 解包失败（这是以前出现过的另一类问题）
5. 如果 pstore 是空的：再看 expdb / AEE 的复位记录，或同一 boot index 的 bootprof。
6. 能用桌面的 `一键抓取rothko日志.lnk` 采集；pstore 原件放到 `过程资料/Recovery进不去-pstore-<时间>/`。

已知相关历史（可能有关，但没核实）：
- `cf824ff1` 补过原厂 Recovery 的 DVFSRC 禁用分支
- `e2d6ae6f` 修过 OrangeFox 混合 initrd 的成员边界
- 外部 GZ 样本出现过：首阶段 `bootprof.ko` ABI 不匹配，导致 init 退出

## 八、约束

- 不删文件，不 `git push`，不写入或刷写手机——除非用户明确同意
- 新文件用中文命名；规划记录在 `.planning/rothko-6.18/{task_plan,findings,progress}.md`
- 从 PowerShell 调 WSL 脚本时用 base64 传，避免 CRLF 和变量被提前展开
