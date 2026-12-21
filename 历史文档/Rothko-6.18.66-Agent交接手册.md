# Rothko 6.18.66 Agent 交接手册

更新于 2026-12-04。设备为 Redmi K70 至尊版 `rothko`，SoC 为 MT6989。维护起点是已经实机启动过的 **6.18.66 单内核版本**。本手册含本地构建路径和设备输入清单，供接手者在工作区使用。

## 1. 接手时确认这四个标识

| 标识 | 值 | 用途 |
| --- | --- | --- |
| GitHub 发布分支 | `rothko-android17-6.18.66`，发布提交 `8cb9eed847f5cc48657f390a998d9719557cc8bc` | 对外克隆、开发和提交 |
| 原始构建源码 | `550d5b5c5a4aab5b4a2d21a4da10fce7e28151c0`，Git 树 `e4d7350052fffdc2b9099ced040d650da2477a9c` | 对照原版、精确回放 |
| 官方 ACK 基线 | `841e14e620234600bd125d0a860a7a8039446620`，`android17-6.18-lts` | 检查上游差异、应用内部适配包 |
| 实机内核 Build ID | `007b31193532a9eedc656efd0b626be5c87dfdab` | 从 `vmlinux` 和实机 notes 确认实际启动的内核 |

公开分支的 Git 父提交是旧公开分支的 `9464c196cbe75ba5304b15d5851bb104706d4381`。原始 ACK 浅历史在推送时被 GitHub 拒绝，Google 端补历史请求也失败，因此将审过的 6.18.66 文件树提交在仓库现有历史上。相对原始构建树，公开提交增加 ACK 说明、更新 README，并移除 8 个未用的 `Android.mk`、1 个受限且未引用的 Mali 头和 4 项设备输入。另有 7 项固件原本就被 Git 忽略。公开分支的默认参照点用上表中的完整 SHA，`HEAD^` 用于查看发布增量。

源码的 `Makefile` 是 `6.18.66`。原 build 的 `CONFIG_ROTHKO_KERNEL_RELEASE` 将 UTS release 固定为 `6.18.33-android14-11-gf9c84f40b6ba-ab14657223-woaphone-4k`，用于兼容现有 ROM。`uname -r` 与旧包可能相同，验收要核对 Build ID。已核验 Android 15 `OS2.0.207.0.VNNTWXM` 实机完成启动、SELinux Enforcing、USB device 角色已配置。其余 ROM、面板和 Recovery 要分别核验。公开分支未从全新环境完整复建，GitHub 当前发布的是源码，原 AK3 和 boot 镜像由本地交付目录保管。

[发布分支](https://github.com/woaphone/android_kernel_xiaomi_rothko/tree/rothko-android17-6.18.66) · [发布提交](https://github.com/woaphone/android_kernel_xiaomi_rothko/commit/8cb9eed847f5cc48657f390a998d9719557cc8bc) · [ACK 基线](https://android.googlesource.com/kernel/common/+/841e14e620234600bd125d0a860a7a8039446620) · [实机与 TUI 核验](<../交付/6.18.66-007b3119-实机健康-20261204-131148/6.18.66-MiTEE-TUI移植核验.md>)

## 2. 本机路径和接手机制

| 路径 | 内容 |
| --- | --- |
| `D:\刷机相关项目\rothko_红米K70至尊版\6.18` | 文档、构建记录、交付和过程资料 |
| `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/common` | 原始 6.18.66 Git 工作树，`HEAD=550d5b5c` |
| `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw` | 该版 Bazel 工作区根。`build`、`external`、`prebuilts` 链向下方的工具链根 |
| `/home/ubuntu/rothko-android17-6.18` | 旧 6.18 工具链和 Repo 元数据来源。此处的 `common` 属于旧 GKI 拆分工作线 |
| `/home/ubuntu/rothko-6.18.66-publish.BcHcomb5` | 本次独立发布树。`origin` 指 GitHub，`local-source` 指原始构建树 |
| `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/out/rothko/dist-6.18.66` | 原版 `Image`、`Image.lz4`、`vmlinux`、`System.map`、`Module.symvers`、`.config` |
| `/home/ubuntu/rothko-6.18.66-port-XPAaUfkw/audit` | 合并记录、固件 SHA-256、Kleaf 构建与导出日志及试验记录 |
| `/home/ubuntu/rothko-6.18-适配/固件取证` | Android 14、15、16 设备输入及来源哈希。Android 15 的 stock boot 存在其对应子目录 |
| `交付/Rothko-适配移植工具-20261204` | 完整与分层补丁、回放工具、两套 ACK 的核验 JSON 和内部输入清单 |

先读本机 `AGENTS.md`。Windows 用 PowerShell 7，进入 `wsl.exe -d Ubuntu2404` 后用 Bash。内核、Repo 和 Bazel 工作区用 WSL ext4 上的 ASCII 路径，Windows 的中文目录用于归档。跑克隆或编译前，分别看 Windows 的 `Get-PSDrive -Name E,D` 和 WSL 的 `df -h "$HOME"`。交接时 E: 仅约 1.28 GiB 可用，Ubuntu2404 的动态 VHDX 在 E:，WSL 显示的虚拟余量不能用于判断宿主能否继续增长。大规模同步和干净构建先在有足够真实空间的环境执行。

本机 GitHub 走 Clash Verge 的 `http://127.0.0.1:7897`。HTTP 命令在当前会话设代理。GitHub SSH 使用该代理的 CONNECT，`nc` 需支持 `-X connect`。测试 SSH 登录时，GitHub 的 “successfully authenticated” 是成功认证，`ssh -T` 仍可能返回 1。把接手人的 GitHub 账号加到仓库后，用其自己的 SSH key 验证权限。

~~~bash
export http_proxy=http://127.0.0.1:7897 https_proxy=http://127.0.0.1:7897
export GIT_SSH_COMMAND="ssh -o BatchMode=yes -o ConnectTimeout=15 -o ServerAliveInterval=20 -o ServerAliveCountMax=15 -o 'ProxyCommand=nc -X connect -x 127.0.0.1:7897 %h %p'"
command -v git
command -v nc
git ls-remote https://github.com/woaphone/android_kernel_xiaomi_rothko.git \
  refs/heads/rothko-android17-6.18.66
~~~

只读排查手机用已确认的 adb serial。保管原厂输入、签名材料和实机日志。设备写入或刷写先获得用户明确同意，外发资料按本机规则确认。`yunluo` 和 `rothko` 是独立项目。源码、固件、设备树、Bazel 输出及缓存都按设备和版本使用。

## 3. 克隆和搭建构建目录

### 3.1 只做读码或准备补丁

从 WSL 的 ASCII 路径执行。只读验证可用 `--depth=1`。要继续发布和比较旧历史，保留完整的分支历史。

~~~bash
git clone --single-branch --branch rothko-android17-6.18.66 \
  https://github.com/woaphone/android_kernel_xiaomi_rothko.git \
  "$HOME/rothko-6.18.66-src"
git -C "$HOME/rothko-6.18.66-src" show -s --format='%H%n%P%n%T'
git -C "$HOME/rothko-6.18.66-src" show 8cb9eed847f5:Makefile | sed -n '1,6p'
~~~

### 3.2 现有机器最快复现

用第 2 节的原版工作区读日志和复用已在的构建结果。需要写代码时，在有空间的 WSL ext4 新建独立 ASCII 工作区，克隆公开分支为其 `common/`，或按 3.4 回放内部树。仅查看和复用本机已在的构建依赖时，可按下方接链接。新工作区拥有自己的 `out/`。改造 Kleaf 之前，应为该改动新建工具链工作副本。

~~~bash
old="$HOME/rothko-6.18.66-port-XPAaUfkw"
root="$HOME/rothko-6.18.66-dev"
mkdir -p "$root/tools"
for dep in build external prebuilts; do
  ln -s "$(realpath "$old/$dep")" "$root/$dep"
done
ln -s ../build/kernel/kleaf/bazel.sh "$root/tools/bazel"
ln -s build/kernel/kleaf/bzlmod/bazel.MODULE.bazel "$root/MODULE.bazel"

git clone --single-branch --branch rothko-android17-6.18.66 \
  https://github.com/woaphone/android_kernel_xiaomi_rothko.git "$root/common"
git -C "$root/common" switch -c rothko/usb-audio
~~~

将示例分支 `rothko/usb-audio` 换成本次工作对应的名称。接手只复现固定版本时，可以在检出 `8cb9eed847f5` 后再开分支。

### 3.3 新机取得固定的 Kleaf 和预编译工具链

原工具链来自官方 manifest `46a1a5274ff0b40419952c861a8958bba5f28cfc`，原 manifest 分支为 `common-android17-6.18`，实际工具链项目已固定到附录 A 的各自 SHA。`build/kernel` 是 `cdaf8a663270411b6864193b32c30f0166756677`，内置 Bazel 8.7.0，原编译器为 Android Clang 22.0.2 `r596125`。只克隆第 3.1 节的 `common` 无法得到这些工具。

1. 确认有 `git`、`python3`、`repo`、`unzip`、`readelf`、`sha256sum` 和 `lz4`。若 `repo` 尚未安装，按官方文档安装 Repo launcher。原环境的 Repo 为 v2.73。
2. 从新目录执行下面的 `repo init`，再执行附录 A。附录把已核验的依赖固定到分支上的具体提交，并只同步工具链项目。
3. 将公开分支检出到 `common/`。如果要精确复现原内部树，改走 3.4。后续限名同步依赖项目，避免 Repo 接管自己克隆的 `common/`。

~~~bash
root="$HOME/rothko-6.18.66-fresh"
mkdir -p "$root"
cd "$root"
repo init -u https://android.googlesource.com/kernel/manifest \
  -b 46a1a5274ff0b40419952c861a8958bba5f28cfc \
  --manifest-upstream-branch common-android17-6.18 \
  --no-use-superproject
test "$(git -C .repo/manifests rev-parse HEAD)" = \
  46a1a5274ff0b40419952c861a8958bba5f28cfc
# 先执行附录 A，然后继续下面三步。
test -x tools/bazel
test "$(git -C build/kernel rev-parse HEAD)" = cdaf8a663270411b6864193b32c30f0166756677
git clone --single-branch --branch rothko-android17-6.18.66 \
  https://github.com/woaphone/android_kernel_xiaomi_rothko.git common
~~~

原机器的 Kleaf 另有一行未提交的 `kernel_env.bzl` 调整，将 `--keep_going` 改成 GNU make 的 `--keep-going`。原 6.18.66 构建未启用这个参数。沿用第 4 节命令时无需带入该修改。新机依赖重拉和整核重编尚待验收。[AOSP 内核构建文档](https://source.android.com/docs/setup/build/building-kernels) · [Repo 命令参考](https://source.android.com/docs/setup/reference/repo) · [锁定的官方 manifest](https://android.googlesource.com/kernel/manifest/+/46a1a5274ff0b40419952c861a8958bba5f28cfc/default.xml)

### 3.4 回放原版内部树和补齐固件

交付目录中的内部包已分别用完整补丁和分层补丁回放，均得到 4,597 个路径变更和原版 Git 树 `e4d7350052fffdc2b9099ced040d650da2477a9c`。回放目标用官方基线，GitHub 发布树已经包含适配代码。

~~~bash
P='/mnt/d/刷机相关项目/rothko_红米K70至尊版/6.18'
T="$P/交付/Rothko-适配移植工具-20261204"
B="$T/Rothko-双ACK离线适配包"
base=841e14e620234600bd125d0a860a7a8039446620
target="$HOME/rothko-6.18.66-port-XPAaUfkw/common"
# 新机可先在另一个空目录 git init，再通过官方 kernel/common fetch 此 SHA。
git -C "$target" cat-file -e "$base^{commit}"
# 不带 --output 执行隔离预检。root 指向已准备好工具链、尚无 common 的构建根。
python3 "$T/rothko_port.py" replay --bundle "$B" --version 6.18.66 \
  --target "$target" --ref "$base" --output "$root/common"
test "$(git -C "$root/common" write-tree)" = e4d7350052fffdc2b9099ced040d650da2477a9c
~~~

回放输出的 `HEAD` 仍是 ACK 基线，适配文件已暂存，Git 对象通过 alternates 引用 `target`。需迁移到另一台机器时，保留原始包和可达的对象库，或提交并完整迁移对象再解除依赖。不同 ACK 只通过路径预检时仍须重新编译和上机验证。

公开克隆需要从匹配的本地设备资料提供 `common/firmware/rothko/` 的 11 个文件。保留原文件名和内容，确保它们不进入暂存区。用 `arch/arm64/configs/rothko_165_rekernel_defconfig` 里的 `CONFIG_EXTRA_FIRMWARE` 对照，`audit/ignored-firmware.sha256` 给出 7 个被忽略固件的哈希，附录 B 给出原树另 4 项。原 WSL 机器的复制示例：

~~~bash
src="$HOME/rothko-6.18.66-port-XPAaUfkw/common"
dest="$root/common"
mkdir -p "$dest/firmware/rothko"
for fw in mali_csffw.bin WIFI_MT6639_PATCH_MCU_dx3_1_hdr.bin \
          WIFI_RAM_CODE_MT6639_dx3_1.bin wifi.cfg txpowerctrl.cfg \
          BT_RAM_CODE_MT6639_dx3_1_hdr.bin lib3a.ccu_dummy remoteproc_scp \
          aw882xx_acf.bin aw8697_haptic.bin aw8697_rtp_1.bin; do
  install -m 0644 "$src/firmware/rothko/$fw" "$dest/firmware/rothko/$fw"
done
(cd "$dest" && sha256sum -c "$src/../audit/ignored-firmware.sha256")
git -C "$dest" status --short -- firmware/rothko
~~~

对原内部回放树，按工具报告确认 7 个忽略文件是否已经恢复，并用哈希核对。公开树中 `wifi.cfg` 等可能显示未跟踪文件，提交时明确暂存源码路径。需要长时间开发时，可在该克隆自己的 `.git/info/exclude` 加入 `/firmware/rothko/`。

[内部适配包说明](<../交付/Rothko-适配移植工具-20261204/先读-双ACK适配怎么移植.md>) · [6.18.66 回放报告](<../交付/Rothko-适配移植工具-20261204/6.18.66-完整补丁-实测回放.json>)

## 4. 构建与出包前核验

从工作区根运行。下方参数来自 6.18.66 原版 Bazel 的实际命令记录。目标 `//common:rothko_dist` 和 fragment 要成对使用。`--repository_disable_download` 配合已经同步的依赖，`gbl` 指向相同 Kleaf 树内的本地模块。新改动每次用独立 dist 路径，保留旧版结果以便比对。命令用 Bash 执行。

~~~bash
cd "$root"
git -C common show -s --format='%H %s'
test -x tools/bazel
test -d build/kernel/kleaf/bzlmod/dev_fake_modules/gbl
dist="$PWD/out/rothko/dist-6.18.66-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$dist"
set -o pipefail
tools/bazel run --config=fast --jobs=8 --lto=none \
  --repository_disable_download \
  --incompatible_autoload_build_config_constants=if_unset \
  --override_module=gbl="$PWD/build/kernel/kleaf/bzlmod/dev_fake_modules/gbl" \
  --defconfig_fragment=//common:rothko_nogz_vhe_n12_165_rekernel_defconfigs \
  //common:rothko_dist -- --destdir="$dist" 2>&1 | tee "$dist.kleaf.log"
~~~

Bazel 成功后执行：

~~~bash
test -s "$dist/Image.lz4" && test -s "$dist/vmlinux" && test -s "$dist/.config"
test -s "$dist/System.map" && test -s "$dist/Module.symvers"
readelf -n "$dist/vmlinux" | rg -i 'build id'
rg '^CONFIG_(ROTHKO_KERNEL_RELEASE|LOCALVERSION|EXTRA_FIRMWARE|MODULES)=' "$dist/.config"
lz4 -dc "$dist/Image.lz4" | cmp - "$dist/Image"
sha256sum "$dist/Image.lz4" "$dist/.config" "$dist/vmlinux"
~~~

核验 `Image.lz4` 解压后等于本批 `Image`，以及配置、符号和 `Module.symvers` 都来自同一 dist。版本串、KMI 和模块符号 CRC 各自检查。原版 `audit/kleaf-6.18.66.log` 与 `audit/kleaf-export-6.18.66.log` 记录了编译与导出。重编获得的新 Build ID 应写入新包名与发布记录。

## 5. 打包教程

### 5.1 单内核 AK3

已交付的 ZIP 以 `Image.lz4` 为载荷，根目录包含 `anykernel.sh`、`META-INF/`、`tools/`、`LICENSE`。安装器从活动槽的 `boot_a` 或 `boot_b` 解包并替换内核。`do.modules=0`、`do.systemless=0`，保持活动槽逻辑与非 boot 分区。原交付包关闭了机型检查。新出包可在确认 Recovery 属性含 `rothko` 后启用机型校验，保留 A/B 分区检查。下方用本项目已经核验的 AK3 当模板，保留对应工具、权限、压缩方法和目录结构。

~~~bash
P='/mnt/d/刷机相关项目/rothko_红米K70至尊版/6.18'
ref="$P/交付/rothko-6.18.66-保留最新适配-007b3119-AK3.zip"
id=$(readelf -n "$dist/vmlinux" | awk '/Build ID:/ {print $3; exit}')
test -n "$id"
label="Rothko 6.18.66 ($(printf '%.8s' "$id"), Android 14 compatibility)"
out="$PWD/out/rothko/rothko-6.18.66-$(printf '%.8s' "$id")-AK3.zip"

python3 - "$ref" "$dist/Image.lz4" "$out" "$label" <<'PY'
from pathlib import Path
import re
import sys
import zipfile

template, kernel, output = map(Path, sys.argv[1:4])
label = sys.argv[4].encode()
image = kernel.read_bytes()

with zipfile.ZipFile(template) as source, zipfile.ZipFile(output, "x") as result:
    required = {"Image.lz4", "anykernel.sh", "tools/ak3-core.sh",
                "META-INF/com/google/android/update-binary"}
    assert required.issubset(source.namelist())
    for entry in source.infolist():
        payload = source.read(entry)
        if entry.filename == "Image.lz4":
            payload = image
        elif entry.filename == "anykernel.sh":
            payload, count = re.subn(rb"(?m)^kernel\.string=.*$", b"kernel.string=" + label, payload)
            assert count == 1 and payload.count(b"do.devicecheck=0") == 1
            payload = payload.replace(b"do.devicecheck=0", b"do.devicecheck=1\ndevice.name1=rothko")
        result.writestr(entry, payload)

with zipfile.ZipFile(output) as packed:
    assert packed.testzip() is None
    assert packed.read("Image.lz4") == image
    assert b"device.name1=rothko" in packed.read("anykernel.sh")
print(output)
PY

unzip -tq "$out"
unzip -p "$out" anykernel.sh | bash -n
sha256sum "$out"
~~~

发布前读回 `anykernel.sh` 的 `BLOCK`、`IS_SLOT_DEVICE`、`SLOT_SELECT` 和槽位检查，确认 `update-binary` 实际使用 `device.name1`，并核对目标 Recovery 提供的设备属性。脚本语法检查与 ZIP CRC 可离线完成。生成 ZIP 和执行安装器是不同操作，验包时不执行安装器。模板支持的引导上下文需与目标设备一致。

### 5.2 读取原 boot 模板并离线重封

用于验证内核能否进入该 ROM 对应的 boot 容器。这里使用同一台 rothko 的 TW207 原厂 `boot.img`，保留 header v4、4 KiB 页与原有组件。仓库已有的已交付镜像见 5.3。新重封结果仅用于离线核对，有独立的 SHA-256，签名状态须按对应 ROM 的 AVB 链另行检查。

~~~bash
stock='/home/ubuntu/rothko-6.18-适配/固件取证/Android15-OS2.0.207.0.VNNTWXM-实机只读/boot.img'
mb="$HOME/k70u_tools/magiskboot"
work=$(mktemp -d /tmp/rothko-boot-verify.XXXXXXXX)
mkdir "$work/source" "$work/check"
(
  set -e
  cd "$work/source"
  "$mb" unpack -n "$stock"
  install -m 0644 "$dist/Image.lz4" kernel
  env -u PATCHVBMETAFLAG "$mb" repack -n "$stock" "$work/boot-test.img"
)
(
  set -e
  cd "$work/check"
  "$mb" unpack -n "$work/boot-test.img"
  cmp kernel "$dist/Image.lz4"
  for component in ramdisk.cpio kernel_dtb second dtb extra recovery_dtbo; do
    if test -f "../source/$component"; then
      cmp "$component" "../source/$component"
    fi
  done
)
stat -c '%s %n' "$stock" "$work/boot-test.img"
sha256sum "$work/boot-test.img"
~~~

交接时已实跑离线 repack，用原版 `Image.lz4` 重新解包后与该载荷逐字节一致，镜像大小为 67,108,864 字节。TW207 这个 stock boot 的 ramdisk 为 0，不能按旧 Android 的 ramdisk 布局推导 `init_boot` 或 `vendor_boot`。新重封结果与历史交付 boot 的 SHA 不同。对需要签名或变动其他引导分区的单独任务，按该 ROM 的已核验镜像、分区大小、描述符、密钥和 rollback 状态重新核对。[原厂镜像和设备树记录](<启动镜像与设备树核验.md>) · [历史 GKI 四分区与 AVB 交接](<GKI四分区拆分与自定义AVB交接.md>)

### 5.3 原交付哈希

| 文件 | 大小 | SHA-256 |
| --- | ---: | --- |
| 原 `Image.lz4` | 36,976,686 B | `e3bc97ae298640175ee520a6f64e4314c2961cc225dcbef680c95dcca298d0cc` |
| `rothko-6.18.66-保留最新适配-007b3119-AK3.zip` | 40,312,413 B | `f0f4c75259a4c91b7bd54bbee2c59d5ed7b55387f12f2ae72c7d67858b3b51eb` |
| `rothko-6.18.66-未拆分-007b3119-未签名-boot.img` | 67,108,864 B | `8754d5ebd3c2f20cff7602eed216e27c62afed90251df024b562b2d42ed9d878` |

已重算 Windows 交付文件 SHA，并核对原 AK3 通过 CRC，压缩包里的内核和原 dist 载荷相等。本次离线新包测试覆盖 ZIP 舱内载荷与机型字段，Recovery 安装未上机验证。

## 6. 踩坑和故障定位

| 现象 | 去哪里查和怎么确认 |
| --- | --- |
| `uname -r` 显示 `6.18.33` | 查 `.config` 的 `CONFIG_ROTHKO_KERNEL_RELEASE` 和源码 `Makefile`。比对 `readelf -n vmlinux` 与实机 `/sys/kernel/notes` 中的 GNU Build ID。原版手机的 notes 留档在 `交付/6.18.66-007b3119-实机健康-20261204-131148/usb-role-exact.txt`。 |
| Bazel 找不到 launcher、registry 或 GBL | 检查自己站在含 `MODULE.bazel` 的工具链根，`tools/bazel` 链接正确，路径为 ASCII，附录 A 中的工具链已完整同步。网络失败先核对代理与出错的项目，然后重试官方 `repo sync`。 |
| 找不到固件、出现设备驱动功能缺失 | 首先比对 11 项固件、正确 fragment 和本批生成的 `.config`。同一个 `rothko_dist` 目标可配不同 fragment，漏参数时可以成功产出另一套配置。 |
| WSL 大量空间可用但构建 I/O 失败 | 同时检查 E: 宿主剩余与 WSL 文件系统。找出具体输出/缓存所属版本，需腾挪时单独确定对象与授权。 |
| 启动失败、亮屏后重启或屏幕无反馈 | 先核对镜像来源、活动槽、ROM、boot header 与 DTB；按阶段读取 LK/TF-A/内核的证据。pstore 可能保留上次数据，旧 expdb strings 可能由 LK 恢复。根据 boot ID、时间和 build ID 确认日志属于本轮。 |
| 新内核拒绝加载原厂或上个版本的 `.ko` | 以当前 `vmlinux`、`Module.symvers` 核对架构、vermagic、符号 CRC、签名和加载顺序。检查实际失败的是普通启动还是 Recovery 清单。保持模块验证，调查 ABI 或依赖本身。 |
| REC/触摸、双面板、USB 耳机、PPS 等回归 | 单次先记录机型、ROM、面板和触摸型号、现象与稳定复现条件。沿对应设备驱动和 config 查路径，合入后重走同一套启动和功能检查；详见下面的历史入口。 |
| `git push` 连接卡死 | 先后检查 `git ls-remote`、SSH CONNECT 代理和登录账号。该机 SSH 直连曾超时，显式 `ProxyCommand` 后恢复。 |
| `remote unpack failed / did not receive expected object` | 检查 shallow 边界和报错对象。此次缺的是上游浅边界处的父对象，补历史失败后使用已公开的 6.18.33 父提交发布相同的已审查 6.18.66 内容。旧默认分支保持原样。 |

历史排查记录：[启动镜像和设备树](<启动镜像与设备树核验.md>) · [首次启动 expdb](<首次启动expdb分析-20261122.md>) · [启动模块顺序](<启动模块顺序与冻结核验.md>) · [触控与 Xiaomi 接口](<FT3683触摸与Xiaomi-v3接口适配.md>) · [USB/SCPSYS 等待 VCP](<原OTG启动回归-SCPSYS等待VCP.md>) · [双泵 PPS](<双电荷泵PPS交接.md>)

## 7. 实机和 GitHub 验收

1. **先在离线记录里填实物身份。** 每次写入测试应保留源码 commit、ACK 基线、Build ID、ROM 指纹、实机 serial、活动槽、原 boot 来源，以及 ZIP、镜像和 `Image.lz4` 的 SHA。先明确回退镜像来自同设备、同 ROM 和正确槽。由用户明确授权后，按其现有启动/Recovery 流程单独执行。
2. **先验收能启动，再测功能。** 检查 `sys.boot_completed`、启动前后 boot ID、`/sys/kernel/notes`、SELinux、USB 枚举和当前槽。把 Wi‑Fi/BT、相机预览/对焦、音频/USB 耳机、充电和复插、休眠唤醒、指纹、触控、面板刷新、Recovery 分别记录为实测通过、实测失败或未测。记录具体操作和复现次数。
3. **只暂存本次修改的源码。** 用 `git diff --cached --stat` 和 `git diff --cached --name-only` 核对范围。审查许可、已有排除记录、固件、签名材料、设备日志和生成物，检查会上传的历史 blob 尺寸。上传的固件输入与正式构建日志均需单独核对公开权限。
4. **推到选定的分支并核对完整 SHA。** 开发迭代可以使用新的 topic 分支。发布时将已验包的 ZIP 对应到具体的 tag 或发布提交，随资产保存 SHA-256 和适用 ROM。对新提交重新标记实机结果。

常用的只读检查如下，`$serial` 是通过 `adb devices -l` 已核对的设备地址。Windows 下直接调用本机 `adb.exe`，WSL 如需调用 Windows 工具用 `wslpath -w` 转换文件参数。

~~~bash
adb -s "$serial" shell getprop ro.build.fingerprint
adb -s "$serial" shell getprop ro.boot.slot_suffix
adb -s "$serial" shell getprop sys.boot_completed
adb -s "$serial" shell uname -r
adb -s "$serial" shell getenforce
adb -s "$serial" shell cat /proc/sys/kernel/random/boot_id
adb -s "$serial" exec-out cat /sys/kernel/notes > /tmp/rothko-kernel-notes.bin
~~~

推送完成检查，`$branch` 是实际发布目标。Release 资产使用同一次构建的实际文件，分支 SHA 用 GitHub API 验证，必要时同时取 SSH refs。

~~~bash
branch=rothko-android17-6.18.66
expected=$(git rev-parse HEAD)
remote=$(git ls-remote origin "refs/heads/$branch" | cut -f1)
test "$remote" = "$expected"
endpoint="https://api.github.com/repos/woaphone/android_kernel_xiaomi_rothko/branches/$branch"
actual=$(curl -fsS "$endpoint" | python3 -c 'import json,sys; print(json.load(sys.stdin)["commit"]["sha"])')
test "$actual" = "$expected"
~~~

## 8. 待接手事项

- **第一优先级是干净环境复建。** 固定公开提交和附录工具链，补齐 11 项输入，跑第 4 节。生成新 Build ID、配置差异、内核和 ZIP 的 SHA。需要继续开发时，从这个已能重建的节点起步。
- **MiTEE TUI 单独推进。** 现有 6.18.66 实机有普通启动记录，缺 `/dev/mitee-tui` 和 `/dev/mitee-tui-supp`。TW207 OEM `tui.ko` 与这个内核的 ABI 不同。TUI 补丁和第二阶段证据在内部交付目录，后续要核实安全通知、设备触控排他及结束/异常回滚，整个链路经验证后再入新版本。[TUI 第二阶段记录](<../交付/6.18.66-TUI-第二阶段后端与排他触控证据.md>)
- **LKM 拆分沿用单独的工作线。** 本地 `/home/ubuntu/rothko-6.18.66-lkm-atqXrf/common` 当前 `d5839214`。留档三镜像 Build ID `f051e97f`，已离线核对首批四个模块的导入 CRC 与签名，但旧 `bootprof.ko` 加载问题和原厂 `vendor_boot` AVB 描述符匹配仍待解决。单内核 AK3 的验收结果不适用于该实验。[LKM 实验交付范围](<../交付/rothko-6.18.66-LKM-stage1-f051e97f-三镜像-未签名离线实验/先读-离线实验与未签名限制.md>)
- **7.3 和旧 6.18.33 各有自己的入口。** 7.3 的开发树和工具链单独保管，双 ACK 内部包可用于对照。遇到旧备忘录与本手册不一致，先使用对应版本的源码 SHA、配置、Build ID 和构建日志确认归属。

## 附录 A. 新机锁定依赖

在第 3.3 节的 `repo init` 成功后，在其根目录执行。这个 lock 来自现有工作区的 `repo manifest -r`。保留原 manifest 的 remote、upstream 和 linkfile 定义。

~~~bash
mkdir -p .repo/local_manifests
cat > .repo/local_manifests/rothko-6.18.66.xml <<'XML'
<manifest>
  <extend-project name="kernel/build" path="build/kernel" revision="cdaf8a663270411b6864193b32c30f0166756677" />
  <extend-project name="kernel/prebuilts/build-tools" path="prebuilts/kernel-build-tools" revision="78af2daf5d9d36fc6e1ddb28ee0d7b6516709eb4" />
  <extend-project name="platform/external/argp-standalone" path="external/argp-standalone" revision="29ae3b2a652d911463989a0274581553ae210bec" />
  <extend-project name="platform/external/avb" path="external/avb" revision="514f55780226bd2832b13442e7d59966153c1283" />
  <extend-project name="platform/external/bazel-contrib-bazel_features" path="external/bazel-contrib-bazel_features" revision="b0305957ee55fc3c2401ec3f2fe476276e350904" />
  <extend-project name="platform/external/bazel-contrib-rules_devicetree" path="external/bazel-contrib-rules_devicetree" revision="1664374016a47b392b1a16df5d460479975c3998" />
  <extend-project name="platform/external/bazel-contrib-supply-chain" path="external/bazel-contrib-supply-chain" revision="23bc331c0a9874dad8a49bcf4fc518613f64c3e1" />
  <extend-project name="platform/external/bazel-skylib" path="external/bazel-skylib" revision="dd13671f0fd8fb53f513e03d56e037a0d88a114f" />
  <extend-project name="platform/external/bazelbuild-bazel-central-registry" path="external/bazelbuild-bazel-central-registry" revision="37c7fdc1ef273e518f1ded9495c5fc3afc2dabe9" />
  <extend-project name="platform/external/bazelbuild-platforms" path="external/bazelbuild-platforms" revision="3898a9b2e50a74bfb160dc4f0bf1272ec069ec4a" />
  <extend-project name="platform/external/bazelbuild-rules_cc" path="external/bazelbuild-rules_cc" revision="404dee97d87af768861d6132d50ff2d05764a330" />
  <extend-project name="platform/external/bazelbuild-rules_license" path="external/bazelbuild-rules_license" revision="299fc8d0c4b73b8b02a13e85bb147a1cc68d54e2" />
  <extend-project name="platform/external/bazelbuild-rules_pkg" path="external/bazelbuild-rules_pkg" revision="dfa24037af2af74ccbe49c71239bf3e1f57e165c" />
  <extend-project name="platform/external/bazelbuild-rules_python" path="external/bazelbuild-rules_python" revision="69d171976d1e64086fc4eaedea0742acf2b431ac" />
  <extend-project name="platform/external/bazelbuild-rules_rust" path="external/bazelbuild-rules_rust" revision="4d485a2924e0fe6d4f6e476fbab76b5dd6d70428" />
  <extend-project name="platform/external/bazelbuild-rules_shell" path="external/bazelbuild-rules_shell" revision="c4e9ac5cc4bcaf43c98deade100a1ab2651ead35" />
  <extend-project name="platform/external/dtc" path="external/dtc" revision="b1b38550eb3c0df409295aa93560356e12c7fb7d" />
  <extend-project name="platform/external/dwarves" path="external/dwarves" revision="d884153887ce06fec729061016f7a0b412f08fc6" />
  <extend-project name="platform/external/kmod" path="external/kmod" revision="720e028e1c864ccfb61b2befad2c38f3f511cf86" />
  <extend-project name="platform/external/lz4" path="external/lz4" revision="1370096b77602666f8e1f2550aaa489b6867939a" />
  <extend-project name="platform/external/obstack" path="external/obstack" revision="d4e6bd505ba5868e89d00cf1613f1629e31c15cb" />
  <extend-project name="platform/external/pigz" path="external/pigz" revision="9bc9fa17d499ddde88b77820f6d063e16c0cdd42" />
  <extend-project name="platform/external/python/absl-py" path="external/python/absl-py" revision="a63f315f9cc96721e6b78e2ca93a562d9ee913a3" />
  <extend-project name="platform/external/toybox" path="external/toybox" revision="7c1c6410fe50cd5b5b1c1d4690a43b15ad80df86" />
  <extend-project name="platform/external/zlib" path="external/zlib" revision="ba77121a327c13eb7a446cde5997df1453a87355" />
  <extend-project name="platform/external/zopfli" path="external/zopfli" revision="a2eb9ba9578db4a4a0c86234483f13d9cd3ce93b" />
  <extend-project name="platform/external/zstd" path="external/zstd" revision="b000196fb5a7988dd038b4b856ab6be0f91c1f9e" />
  <extend-project name="platform/prebuilts/build-tools" path="prebuilts/build-tools" revision="e25d4821f50af3f6e0b87d7751dfd27037445fe5" />
  <extend-project name="platform/prebuilts/clang-tools" path="prebuilts/clang-tools" revision="4155cb466dcd9b53c6f873829c53aa6f905449dd" />
  <extend-project name="platform/prebuilts/clang/host/linux-x86" path="prebuilts/clang/host/linux-x86" revision="4a7d0a5e443c27d8f68fbd46abfab464e1355a69" />
  <extend-project name="platform/prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8" path="prebuilts/gcc/linux-x86/host/x86_64-linux-glibc2.17-4.8" revision="b1d5a0acb5df6aed7db41faedd5ff06496df6141" />
  <extend-project name="platform/prebuilts/rust-toolchain/linux-x86" path="prebuilts/rust-toolchain/linux-x86" revision="844e1621bcf67c25ceae15bdd3ddd698cbe8df7c" />
  <extend-project name="toolchain/prebuilts/ndk/r27" path="prebuilts/ndk-r27" revision="86613fbdf16e5d1528ea2015d8ee00c29cc747ae" />
</manifest>
XML

mapfile -t deps < <(python3 -c '
import xml.etree.ElementTree as ET
doc = ET.parse(".repo/local_manifests/rothko-6.18.66.xml")
for p in doc.findall("extend-project"):
    print(p.attrib["path"])
')
test "${#deps[@]}" -eq 33
repo sync -c -j4 "${deps[@]}"

python3 - <<'PY'
import subprocess
import xml.etree.ElementTree as ET

doc = ET.parse(".repo/local_manifests/rothko-6.18.66.xml")
for p in doc.findall("extend-project"):
    path, want = p.attrib["path"], p.attrib["revision"]
    have = subprocess.check_output(["git", "-C", path, "rev-parse", "HEAD"], text=True).strip()
    if have != want:
        raise SystemExit(f"{path}: expected {want}, got {have}")
PY
~~~

## 附录 B. 原始内部树跟踪过的 4 项设备输入

其余 7 项以原工作区 `audit/ignored-firmware.sha256` 或内部回放包的对应清单为准。

~~~text
fe17e88fc38b47b0d1d3191343b6812900c81f106b3259a03213e80b5308706a  firmware/rothko/lib3a.ccu_dummy
66687aadf862bd776c8fc18b8e9f8e20089714856ee233b3902a591d0d5f2925  firmware/rothko/remoteproc_scp
d75fb33e6b49f1c2480ed990cd5db6be69602785fa64c92c3d47f2476e93e3b1  firmware/rothko/txpowerctrl.cfg
41eb07f3da4621d36b2a5958b9a9bb52dbca590a8b822c8a3c6def12b6abf4c1  firmware/rothko/wifi.cfg
~~~
