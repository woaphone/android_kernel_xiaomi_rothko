# Redmi K70 至尊版 · Linux 7.3 · Android 18 ACK

设备为 **rothko / MT6989 / 4 KiB**。板级适配来自已开机的 7.3.6 v12，使用内置 KernelSU 32776。真实内核版本以 Makefile 和构建记录为准。为兼容现有 ROM，7.3.6 的内核发布串以 `6.18.73.6-android14-0-` 开头。安装脚本最低要求 API 34，Android 14–17 各版 ROM 的兼容性仍需分别验证。

[GitHub Actions 构建与上游更新](https://github.com/woaphone/android_kernel_xiaomi_rothko/actions/workflows/build-7.3.yml) · [预发布下载](https://github.com/woaphone/android_kernel_xiaomi_rothko/releases) · [Google ACK](https://android.googlesource.com/kernel/common/+/refs/heads/android18-7.3-lts)

## 构建与更新

- 在 Actions 选择 **Rothko 7.3 构建与上游更新**，使用默认分支运行。工作流从 `android18-7.3-kg0` 读取内核源码。上游无变化时，手动运行构建当前基线，生成 AK3、中文说明和 SHA-256，并上传预发布版。
- 每小时第 37 分钟检查 Google `android18-7.3-lts`。仅接受 7.3、KMI 0 且历史连续的更新。上游有变化时，将差异同步到 `rolling-7.3`，编译与验包成功后向本分支提交 PR。已有 PR 时暂停，失败后等待新版本或手动重试。合并时请保留提交历史。
- 内核编译步骤上限 270 分钟，构建任务上限 345 分钟。编译采用 `rothko_pmsg_ksu_v33_defconfigs`，保留 11 项固件。7.3 使用随源码提供的 KernelSU，不跟随 6.18 的每日六版本矩阵。

## 适配范围

- 保留板级时钟门控、Mali SLC、N12 高刷、pstore、调度和双泵快充适配。
- 修复预加载 APU 的挂接状态、ADSP 消息与工作队列标志。仅跳过缺少匹配 ADC 选择器且未被温区引用的 NTC6 节点。
- MM-SMMU 在固件确认取电后处理组合中断，避免把空中断计入风暴。实机仍偶有取电失败，原厂样本也出现过同类日志。
- Gamma 按串行化的 LUT 状态切换 SRAM。v12 开机复核中未再看到此前的两类 Gamma 错误。

本地 v12 的 Build ID 为 `8fa8e16f38e497ebb9c811bbd75e1daab40a6fa2`。每次云端构建单独记录 Build ID，尚需实机验证。仅适用于 Redmi K70 至尊版，刷入前请备份与当前 ROM 匹配的原厂 boot 并确认恢复方法。

---

# How do I submit patches to Android Common Kernels

1. BEST: Make all of your changes to upstream Linux. If appropriate, backport to the stable releases.
   These patches will be merged automatically in the corresponding common kernels. If the patch is already
   in upstream Linux, post a backport of the patch that conforms to the patch requirements below.
   - Do not send patches upstream that contain only symbol exports. To be considered for upstream Linux,
additions of `EXPORT_SYMBOL_GPL()` require an in-tree modular driver that uses the symbol -- so include
the new driver or changes to an existing driver in the same patchset as the export.
   - When sending patches upstream, the commit message must contain a clear case for why the patch
is needed and beneficial to the community. Enabling out-of-tree drivers or functionality is not
a persuasive case.

2. LESS GOOD: Develop your patches out-of-tree (from an upstream Linux point-of-view). Unless these are
   fixing an Android-specific bug, these are very unlikely to be accepted unless they have been
   coordinated with kernel-team@android.com. If you want to proceed, post a patch that conforms to the
   patch requirements below.

# Common Kernel patch requirements

- All patches must conform to the Linux kernel coding standards and pass `scripts/checkpatch.pl`
- Patches shall not break gki_defconfig or allmodconfig builds for arm, arm64, x86, x86_64 architectures
(see  https://source.android.com/setup/build/building-kernels)
- If the patch is not merged from an upstream branch, the subject must be tagged with the type of patch:
`UPSTREAM:`, `BACKPORT:`, `FROMGIT:`, `FROMLIST:`, or `ANDROID:`.
- All patches must have a `Change-Id:` tag (see https://gerrit-review.googlesource.com/Documentation/user-changeid.html)
- If an Android bug has been assigned, there must be a `Bug:` tag.
- All patches must have a `Signed-off-by:` tag by the author and the submitter

Additional requirements are listed below based on patch type

## Requirements for backports from mainline Linux: `UPSTREAM:`, `BACKPORT:`

- If the patch is a cherry-pick from Linux mainline with no changes at all
    - tag the patch subject with `UPSTREAM:`.
    - add upstream commit information with a `(cherry picked from commit ...)` line
    - if applicable, prefer to cherry-pick the commit from the corresponding LTS branch.
    - append new signature tags (e.g. `Bug:`, `Change-Id:`, etc.) at the end to keep the
      chronological order.
    - Example:
        - if the upstream commit message is
```
        important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>
```
>- then Joe Smith would upload the patch for the common kernel as
```
        UPSTREAM: important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>

        Bug: 135791357
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        (cherry picked from commit c31e73121f4c1ec41143423ac6ce3ce6dafdcec1)
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```

- If the patch requires any changes from the upstream version, tag the patch with `BACKPORT:`
instead of `UPSTREAM:`.
    - use the same tags as `UPSTREAM:`
    - add comments about the changes under the `(cherry picked from commit ...)` line
    - Example:
```
        BACKPORT: important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>

        Bug: 135791357
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        (cherry picked from commit c31e73121f4c1ec41143423ac6ce3ce6dafdcec1)
        [joe: Resolved minor conflict in drivers/foo/bar.c ]
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```

## Requirements for other backports: `FROMGIT:`, `FROMLIST:`,

- If the patch has been merged into an upstream maintainer tree, but has not yet
been merged into Linux mainline
    - tag the patch subject with `FROMGIT:`
    - add info on where the patch came from as `(cherry picked from commit <sha1> <repo> <branch>)`.
This must be a branch on a tree which is normally merged into Linus's tree and is not rebased. For
example, don't use `linux-next` which is rebased and never directly merged into Linus's tree, but
you *can* use SHAs from `net` *or* `net-next`, which are merged into Linus's tree at various points
in the release.
    - if changes were required, use `BACKPORT: FROMGIT:`
    - Example:
        - if the commit message in the maintainer tree is
```
        important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>
```
>- then Joe Smith would upload the patch for the common kernel as
```
        FROMGIT: important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>

        Bug: 135791357
        (cherry picked from commit 878a2fd9de10b03d11d2f622250285c7e63deace
         https://git.kernel.org/pub/scm/linux/kernel/git/foo/bar.git test-branch)
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```


- If the patch has been submitted to LKML, but not accepted into any maintainer tree
    - tag the patch subject with `FROMLIST:`
    - add a `Link:` tag with a link to the submittal on lore.kernel.org
    - add a `Bug:` tag with the Android bug (required for patches not accepted into
a maintainer tree)
    - if changes were required, use `BACKPORT: FROMLIST:`
    - Example:
```
        FROMLIST: important patch from upstream

        This is the detailed description of the important patch

        Signed-off-by: Fred Jones <fred.jones@foo.org>

        Bug: 135791357
        Link: https://lore.kernel.org/lkml/20190619171517.GA17557@someone.com/
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```

- If a patch has been submitted to the community, but rejected, do NOT use the
  `FROMLIST:` tag to try to hide this fact.  Use the `ANDROID:` tag as
  described below as this must be considered as an Android-specific submission,
  not an upstream submission as the community will not accept these changes
  as-is.

## Requirements for Android-specific patches: `ANDROID:`

- If the patch is fixing a bug to Android-specific code
    - tag the patch subject with `ANDROID:`
    - add a `Fixes:` tag that cites the patch with the bug
    - Example:
```
        ANDROID: fix android-specific bug in foobar.c

        This is the detailed description of the important fix

        Fixes: 1234abcd2468 ("foobar: add cool feature")
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```

- If the patch is a new feature
    - tag the patch subject with `ANDROID:`
    - add a `Bug:` tag with the Android bug (required for android-specific features)

## Requirements for revert patches:

- Add a reason for the revert
- Do not delete or modify the revert information that is generated when using
`git revert`
- If modifications have been made after creating the revert, include a list of
these in the commit message
- Example:
```
        Revert "ANDROID: fix android-specific bug in foobar.c"

        This reverts commit a57a7913f53e34c8a8d905444b126b3316146e69.

        Reason for revert: Breaks a lot of internal tests

        Additional modifications: Resolved merge conflicts

        Bug: 135791357
        Change-Id: I4caaaa566ea080fa148c5e768bb1a0b6f7201c01
        Signed-off-by: Joe Smith <joe.smith@foo.org>
```
