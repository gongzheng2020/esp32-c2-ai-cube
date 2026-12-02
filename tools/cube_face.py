#!/usr/bin/env python3
"""给 cube_daemon 发一条表情命令，供 CodeBuddy hook 调用。

    ./cube_face.py happy          # 一直保持，直到下一条命令或 5 s 超时
    ./cube_face.py dead 2000      # 2 s 后自动回落 happy
    ./cube_face.py work           # 工作中三态轮换：> _ / > < / _ <
    ./cube_face.py --auto         # PreToolUse 用：读 stdin，提问 -> x x，其余 -> work
    ./cube_face.py neutral --blink

设计原则：**永远返回 0、默认不输出**。hook 失败（守护进程没起来、
串口掉了）不能变成一个非 0 退出码去阻塞或中断 CodeBuddy 的工具调用。
调试时加 --strict 让错误可见。
"""

import argparse
import fcntl
import json
import os
import socket
import sys

DEFAULT_SOCKET = "/tmp/cube.sock"
NAMES = (
    "neutral", "happy", "laugh", "smug", "left",
    "squint", "surprised", "dead", "dizzy",
)

# 工作时的三张脸：> _ 、> < 、_ <
WORK_FACES = ("neutral", "squint", "left")
WORK_STATE = "/tmp/cube_faces.idx"


def next_work_face():
    """按调用次数轮换工作脸。hook 是独立进程，用带锁的状态文件存索引。"""
    fd = os.open(WORK_STATE, os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        raw = os.read(fd, 16).decode("ascii", "ignore").strip()
        try:
            idx = int(raw)
        except ValueError:
            idx = 0
        face = WORK_FACES[idx % len(WORK_FACES)]
        os.lseek(fd, 0, os.SEEK_SET)
        os.ftruncate(fd, 0)
        os.write(fd, str((idx + 1) % len(WORK_FACES)).encode("ascii"))
        return face
    finally:
        fcntl.flock(fd, fcntl.LOCK_UN)
        os.close(fd)


def hook_face():
    """PreToolUse：向用户提问时是 x x，其他工具一律走工作三态。"""
    if sys.stdin.isatty():
        return "work"
    try:
        data = json.load(sys.stdin)
    except (ValueError, OSError):
        return "work"
    if data.get("tool_name") == "AskUserQuestion":
        return "dead"
    return "work"


def main():
    parser = argparse.ArgumentParser(description="设置 Cube 表情")
    parser.add_argument("expr", nargs="?", choices=NAMES + ("work",))
    parser.add_argument("ttl_ms", nargs="?", type=int, default=0)
    parser.add_argument("--blink", choices=("0", "1"))
    parser.add_argument("--auto", action="store_true",
                        help="从 stdin 的 hook JSON 判断表情（用于 PreToolUse）")
    parser.add_argument("--socket", default=os.environ.get("CUBE_SOCKET", DEFAULT_SOCKET))
    parser.add_argument("--strict", action="store_true", help="失败时打印原因并返回非 0")
    args = parser.parse_args()

    name = hook_face() if args.auto else args.expr
    if name is None:
        parser.error("需要 expr，或使用 --auto")
    if name == "work":
        name = next_work_face()

    lines = ["E %s %d" % (name, args.ttl_ms)]
    if args.blink is not None:
        lines.append("B %s" % args.blink)

    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
            sock.settimeout(0.4)
            sock.connect(args.socket)
            sock.sendall(("\n".join(lines) + "\n").encode("ascii"))
            reply = sock.recv(64).decode("ascii", "ignore").strip()
        if reply != "OK" and args.strict:
            print("cube not acknowledged: %r" % reply, file=sys.stderr)
            return 1
    except OSError as exc:
        if args.strict:
            print("cube link failed: %s" % exc, file=sys.stderr)
            return 1
        return 0

    return 0


if __name__ == "__main__":
    sys.exit(main())
