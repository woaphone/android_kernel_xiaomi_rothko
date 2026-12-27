"""Combine verified AK3 packages from one workflow run into a Chinese prerelease."""

import hashlib
import json
import os
import shutil
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo


PROFILES = {
    "noksu": ("NoKSU", None),
    "ksu": ("KernelSU", "tiann/KernelSU"),
    "sukisu": ("SukiSU-Nova", "SukiSU-Nova/SukiSU-Nova"),
}
SYSTEMS = {
    "android14-11": ("Android 14–16 兼容版", "34"),
    "android17-6": ("Android 17 版", "37"),
}


def read_package(folder):
    meta = dict(line.split("=", 1) for line in (folder / "build-metadata.txt").read_text().splitlines())
    package = next(folder.glob("*-AK3.zip"))
    with package.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    return meta, package, digest


def main():
    env = os.environ
    builds = json.loads(env["EXPECTED_BUILDS"])
    now = datetime.now(ZoneInfo("Asia/Shanghai"))
    repo = f"{env['GITHUB_SERVER_URL']}/{env['GITHUB_REPOSITORY']}"
    run_id = env["GITHUB_RUN_ID"]
    tag = env["BUILD_TAG"]
    assets = Path("release-assets")
    assets.mkdir()
    rows, details, checksums = [], [], []
    versions = set()
    for build in builds:
        release, profile = build["release"], build["profile"]
        system, _ = SYSTEMS[release]
        name, upstream = PROFILES[profile]
        label = f"{system} | `{release}` | {name}"
        folder = Path("packages") / f"ak3-{release}-{profile}"
        try:
            meta, package, digest = read_package(folder)
        except (OSError, StopIteration, ValueError):
            rows.append(f"| {label} | — | — | 未产出，详见构建记录 |")
            continue
        versions.add(meta["ack_version"])
        shutil.copyfile(package, assets / package.name)
        checksums.append(f"{digest}  {package.name}")
        root = "无内置 Root"
        if upstream:
            sha = meta["kernelsu_sha" if profile == "ksu" else "sukisu_sha"]
            root = f"`{meta['root_version']}` · [`{sha[:12]}`](https://github.com/{upstream}/commit/{sha})"
        url = f"{repo}/releases/download/{tag}/{package.name}"
        rows.append(f"| {label} | {root} | {meta['built_at']} | [下载 AK3]({url}) |")
        details.append(f"| {release} · {name} | `{meta['release']}` | `{meta['build_id']}` |")

    summary = Path(env["GITHUB_STEP_SUMMARY"])
    if not checksums:
        summary.write_text("本轮未产出 AK3 包，已跳过预发布。\n")
        return
    version = " / ".join(sorted(versions))
    count = f"{len(checksums)}/{len(builds)}"
    title = f"红米 K70 至尊版 · Linux {version} · {now:%Y-%m-%d} · 预发布 {count} · #{env['GITHUB_RUN_NUMBER']}"
    ack = env["ACK_SHA"]
    notes = [
        f"## Redmi K70 至尊版（rothko） · Linux {version}",
        "",
        f"**{now:%Y年%m月%d日 %H:%M}（北京时间）** · 已通过构建与打包校验 **{count}** · [查看构建记录]({repo}/actions/runs/{run_id})",
        "",
        f"Android Common Kernel（ACK）**{version}** · `{env['ACK_REF']}` · [`{ack[:12]}`](https://android.googlesource.com/kernel/common/+/{ack})",
        "",
        "### 选择刷入包",
        "",
        "| 目标系统 | 版本标识 | 方案 | Root 版本号与源码 | 构建完成时间（北京时间） | 下载或状态 |",
        "|---|---|---|---|---|---|",
        *rows,
        "",
        "### 系统兼容说明",
        "",
        "- Android 14、15、16 对应 `android14-11` 兼容版，安装脚本要求 API 34 及以上。",
        "- Android 17 对应 `android17-6`，安装脚本要求 API 37 及以上。",
        "- 两组均基于 Linux 6.18 的 Android 17 ACK（KMI 6）。`android14-11` 是旧版 ROM 的兼容标识。",
        "- NoKSU 无内置 Root，KernelSU 内置原版 KernelSU，SukiSU-Nova 内置 KPM 与 NoMount。",
        "",
        "本次为自动构建的预发布版，尚待实机验证。请按系统和 Root 方案选择一个 AK3 ZIP，使用 `SHA256SUMS.txt` 校验下载文件。",
        "",
        "### 内核版本与构建标识",
        "",
        "| 构建 | 内核发布串（uname -r） | Build ID |",
        "|---|---|---|",
        *details,
        "",
    ]
    (assets / "SHA256SUMS.txt").write_text("\n".join(checksums) + "\n")
    Path("release-notes.md").write_text("\n".join(notes))
    summary.write_text("\n".join(notes))
    with Path(env["GITHUB_OUTPUT"]).open("a") as output:
        print(f"tag={tag}", file=output)
        print(f"title={title}", file=output)


if __name__ == "__main__":
    main()
