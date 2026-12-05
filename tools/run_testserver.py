#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""在 .testserver 副本服上跑一次 Mtps 冒烟测试。

做法: 把 plugins/Mtps 的产物拷进副本服的插件目录 -> 启动服务器 -> 等到日志里出现
指定标记(或超时) -> 发 stop -> 收集日志里的 Mtps / 关键行。

用法:
    python plugins/Mtps/tools/run_testserver.py [--wait 90] [--until "标记1;标记2"] [--no-copy]
"""
import argparse
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
TEST = os.path.join(ROOT, ".testserver")
SRC = os.path.join(ROOT, "plugins", "Mtps")
DST = os.path.join(TEST, "plugins", "Mtps")
IMAGE_MARKERS = ("Mtps", "RTP", "错误", "ERR", "WRN", "enabled", "enable failed", "Loaded", "loaded")


def copy_plugin():
    os.makedirs(DST, exist_ok=True)
    for name in ("Mtps.dll", "manifest.json"):
        s = os.path.join(SRC, name)
        if os.path.exists(s):
            shutil.copy2(s, os.path.join(DST, name))
    # pdb 是可选调试信息, 拷了便于崩溃定位
    pdb = os.path.join(SRC, "Mtps.pdb")
    if os.path.exists(pdb):
        try:
            shutil.copy2(pdb, os.path.join(DST, "Mtps.pdb"))
        except Exception:
            pass


def main():
    global TEST, DST
    ap = argparse.ArgumentParser()
    ap.add_argument("--wait", type=int, default=90, help="最多等多少秒")
    ap.add_argument("--until", default="", help="等到日志里出现任意一个标记(分号分隔)就提前 stop")
    ap.add_argument("--no-copy", action="store_true")
    ap.add_argument("--root", action="store_true", help="在服务器根目录跑（不用副本服）")
    ap.add_argument("--grep", default="Mtps|RTP|ERR|WRN", help="收尾时过滤日志用的正则")
    args = ap.parse_args()

    if args.root:
        TEST = ROOT
        DST = os.path.join(ROOT, "plugins", "Mtps")

    if not args.no_copy:
        copy_plugin()
        print("[test] 已拷入", DST)

    log_path = os.path.join(TEST, "logs", "latest.log")
    if os.path.exists(log_path):
        os.remove(log_path)

    env = dict(os.environ)
    proc = subprocess.Popen(
        [os.path.join(TEST, "bedrock_server_mod.exe")],
        cwd=TEST,
        stdin=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
        env=env,
    )
    marker_list = [m for m in args.until.split(";") if m]
    started = time.time()
    hit = None
    while time.time() - started < args.wait:
        time.sleep(2)
        if proc.poll() is not None:
            print("[test] 服务器进程已退出, code =", proc.returncode)
            break
        if marker_list and os.path.exists(log_path):
            try:
                with open(log_path, "r", encoding="utf-8", errors="ignore") as f:
                    text = f.read()
                for m in marker_list:
                    if m in text:
                        hit = m
                        break
            except Exception:
                pass
            if hit:
                print("[test] 命中标记 %r, 提前 stop (%.0fs)" % (hit, time.time() - started))
                break
    # 优雅关服
    try:
        if proc.poll() is None:
            proc.stdin.write(b"stop\n")
            proc.stdin.flush()
    except Exception as e:
        print("[test] 写入 stop 失败:", e)
    try:
        proc.wait(timeout=120)
    except Exception:
        print("[test] 60 秒内没退出, 强杀")
        proc.kill()
        proc.wait()
    print("[test] 服务器已退出, code =", proc.returncode)

    if not os.path.exists(log_path):
        print("[test] 没有日志")
        return 1
    import re
    rx = re.compile(args.grep)
    with open(log_path, "r", encoding="utf-8", errors="ignore") as f:
        lines = f.read().splitlines()
    print("=" * 30, "关键日志", "=" * 30)
    n = 0
    for line in lines:
        if rx.search(line):
            print(line)
            n += 1
    print("=" * 30, "共 %d 行 (日志 %d 行)" % (n, len(lines)), "=" * 30)
    return 0


if __name__ == "__main__":
    sys.exit(main())
