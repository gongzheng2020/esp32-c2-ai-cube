#!/usr/bin/env python3
"""给 cube_daemon 发一条表情命令，供 CodeBuddy hook 调用。

    ./cube_face.py happy          # 一直保持，直到下一条命令或 5 s 超时
    ./cube_face.py dead 2000      # 2 s 后自动回落 neutral
    ./cube_face.py neutral --blink

设计原则：**永远返回 0、默认不输出**。hook 失败（守护进程没起来、
串口掉了）不能变成 2 号退出码去阻塞或中断 CodeBuddy 的工具调用。
调试时加 --strict 让错误可见。
"""

import argparse
import os
import socket
import sys

DEFAULT_SOCKET = "/tmp/cube.sock"
NAMES = (
    "neutral", "happy", "laugh", "smug", "left",
    "squint", "surprised", "dead", "dizzy",
)


def main():
    parser = argparse.ArgumentParser(description="设置 Cube 表情")
    parser.add_argument("expr", choices=NAMES)
    parser.add_argument("ttl_ms", nargs="?", type=int, default=0)
    parser.add_argument("--blink", choices=("0", "1"))
    parser.add_argument("--socket", default=os.environ.get("CUBE_SOCKET", DEFAULT_SOCKET))
    parser.add_argument("--strict", action="store_true", help="失败时打印原因并返回非 0")
    args = parser.parse_args()

    lines = ["E %s %d" % (args.expr, args.ttl_ms)]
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
