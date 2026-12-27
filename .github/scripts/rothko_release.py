"""Combine verified AK3 packages from one workflow run into a Chinese prerelease."""

import hashlib
import json
import os
import re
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
STATUS = {"failure": "构建失败", "timed_out": "构建超时", "cancelled": "已取消", "skipped": "已跳过"}


def read_package(folder, release, profile):
    meta = dict(line.split("=", 1) for line in (folder / "build-metadata.txt").read_text().splitlines())
    board = os.environ["SU_BOARD_SHA" if profile == "sukisu" else "BOARD_SHA"]
    version = meta["ack_version"]
    kernel = f"{version}-{release}-g{board[:12]}-rain.buyaowole-woaphone-4k"
    expected = {
        "release": kernel,
        "profile": profile,
        "min_api": SYSTEMS[release][1],
        "board_sha": board,
        "ack_sha": os.environ["ACK_SHA"],
        "ack_ref": os.environ["ACK_REF"],
        "kernelsu_sha": os.environ["KSU_SHA"],
        "sukisu_sha": os.environ["SUKISU_SHA"],
    }
    if not re.fullmatch(r"6\.18\.\d+", version) or any(meta[k] != v for k, v in expected.items()):
        raise ValueError(f"{folder} 的构建信息与本次任务不一致")
    if not re.fullmatch(r"[0-9a-f]{16,64}", meta["build_id"]):
        raise ValueError(f"{folder} 缺少有效的内核 Build ID")
    datetime.strptime(meta["built_at"], "%Y-%m-%d %H:%M:%S")
    if profile != "noksu" and not re.fullmatch(r"\d+(?: \(v[\w.@+-]+\))?", meta["root_version"]):
        raise ValueError(f"{folder} 的 Root 版本格式错误")

    package = folder / f"rothko-{kernel}-{profile}-AK3.zip"
    checksums = (folder / "SHA256SUMS").read_text().splitlines()
    for file in (folder / "build-metadata.txt", package):
        with file.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if f"{digest}  ./{file.name}" not in checksums:
            raise ValueError(f"{file.name} 的 SHA-256 校验失败")
    return meta, package, digest


def main():
    env = os.environ
    builds = json.loads(env["EXPECTED_BUILDS"])
    jobs = json.loads(Path("jobs.json").read_text())
    now = datetime.now(ZoneInfo("Asia/Shanghai"))
    repo = f"{env['GITHUB_SERVER_URL']}/{env['GITHUB_REPOSITORY']}"
    run_id = env["GITHUB_RUN_ID"]
    tag = f"rothko-{now:%Y%m%d}-{run_id}-{env['GITHUB_RUN_ATTEMPT']}"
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
        result = jobs.get(f"6.18 · {release} · {profile}")
        if result in STATUS or not folder.is_dir():
            status = STATUS.get(result, "未产出校验通过的包")
            rows.append(f"| {label} | — | — | {status} |")
            continue

        try:
            meta, package, digest = read_package(folder, release, profile)
        except (OSError, KeyError, ValueError) as error:
            print(f"::error::{release}-{profile} 校验失败，{error}")
            rows.append(f"| {label} | — | — | 校验失败 |")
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
        summary.write_text("本轮所有构建均未产出通过校验的 AK3 包，已跳过预发布。\n")
        raise SystemExit("本轮无可发布的 AK3 包")
    if len(versions) != 1:
        raise ValueError("同一批次出现了不同的 ACK 版本")
    version = versions.pop()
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
