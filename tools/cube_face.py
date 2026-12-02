#!/usr/bin/env python3
"""给 cube_daemon 发一条表情命令，供 CodeBuddy hook 调用。

    ./cube_face.py happy          # 一直保持，直到下一条命令或 5 s 超时
    ./cube_face.py dead 2000      # 2 s 后自动回落 happy
    ./cube_face.py work           # 进入工作模式，固件每 1 s 自行播放表情序列
    ./cube_face.py happy --ensure-daemon   # 顺便拉起守护进程（SessionStart 用）
    ./cube_face.py --auto         # PreToolUse 用：读 stdin，提问 -> x x，其余 -> work

运维（不在 hook 路径上）：
    ./cube_face.py --status       # 打印守护进程绑定的串口和设备标识
    ./cube_face.py --doctor       # 自检：Python/pyserial/权限/扫描握手
    ./cube_face.py --stop         # 让守护进程退出

设计原则：**hook 路径永远返回 0、默认不输出**。hook 失败（守护进程没起来、
串口掉了）不能变成一个非 0 退出码去阻塞或中断 CodeBuddy 的工具调用。
调试时加 --strict 让错误可见。
"""

import argparse
import glob
import json
import os
import socket
import subprocess
import sys
import time

DEFAULT_SOCKET = os.environ.get("CUBE_SOCKET", "/tmp/cube.sock")
DAEMON_LOG = "/tmp/cube_daemon.log"
NAMES = (
    "neutral", "happy", "laugh", "smug", "left",
    "squint", "surprised", "dead", "dizzy",
)

# 工作模式：固件收到 "E work" 后自己按固定间隔播放 > < / > _ / > < / _ <
WORK = "work"


def daemon_reachable(path):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(0.2)
    try:
        sock.connect(path)
        return True
    except OSError:
        return False
    finally:
        sock.close()


def request(path, line, timeout=0.4):
    """发一条命令并返回应答；连不上返回 None。"""
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
            sock.settimeout(timeout)
            sock.connect(path)
            sock.sendall((line + "\n").encode("ascii"))
            return sock.recv(128).decode("ascii", "ignore").strip()
    except OSError:
        return None


def ensure_daemon(path):
    """守护进程没在跑就拉起一个脱离 hook 进程组的副本。"""
    if daemon_reachable(path):
        return True

    script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "cube_daemon.py")
    with open(DAEMON_LOG, "ab") as log:
        subprocess.Popen(
            [sys.executable, script, "--socket", path],
            stdin=subprocess.DEVNULL,
            stdout=log,
            stderr=log,
            start_new_session=True,  # 脱离 CodeBuddy hook 的进程组，会话结束不会被回收
            close_fds=True,
        )

    # 等 socket 建好再发表情，最多 ~1 s
    for _ in range(20):
        if daemon_reachable(path):
            return True
        time.sleep(0.05)
    return False


def hook_face():
    """PreToolUse：向用户提问时是 x x，其他工具一律进入工作模式。"""
    if sys.stdin.isatty():
        return "work"
    try:
        data = json.load(sys.stdin)
    except (ValueError, OSError):
        return "work"
    if data.get("tool_name") == "AskUserQuestion":
        return "dead"
    return "work"


def run_doctor(socket_path):
    """部署自检。允许返回非 0，因为它只由用户手动调用。"""
    print("python   %s (%s)" % (sys.version.split()[0], sys.executable))
    if sys.version_info < (3, 7):
        print("  [!!] 需要 Python >= 3.7")
        return 1

    try:
        import serial
    except ImportError:
        print("  [!!] 未安装 pyserial：python3 -m pip install --user 'pyserial>=3.5'")
        return 1
    print("pyserial %s" % serial.__version__)

    try:
        import grp

        groups = {grp.getgrgid(gid).gr_name for gid in os.getgroups()}
    except (ImportError, KeyError):
        groups = set()
    granted = groups & {"dialout", "uucp"}
    if granted:
        print("groups   ok (%s)" % ",".join(sorted(granted)))
    else:
        print("  [!!] 当前会话不在 dialout/uucp 组，串口可能打不开")
        print("       sudo usermod -aG dialout $USER   然后重新登录")

    import cube_link

    cube_ble = None
    ble_ok = False
    try:
        import cube_ble

        ble_ok = cube_ble.bleak_available()
    except ImportError:
        pass

    if ble_ok:
        print("bleak    %s" % cube_ble.bleak_version())
        adapters = sorted(
            os.path.basename(p) for p in glob.glob("/sys/class/bluetooth/hci*")
            if ":" not in os.path.basename(p))
        print("adapter  %s" % (", ".join(adapters) if adapters else "none"))
    else:
        print("  [!!] BLE 不可用：python3 -m pip install --user 'bleak>=0.21,<1'")

    transport = os.environ.get("CUBE_TRANSPORT", "auto")
    print("transport %s" % transport)

    forced = os.environ.get("CUBE_PORT")
    ports = [forced] if forced else cube_link.candidate_ports()
    if transport != "ble":
        if ports:
            print("ports    %s" % " ".join(ports))
        else:
            print("  [--] 没找到 /dev/ttyUSB* 或 /dev/ttyACM*")

    reply = request(socket_path, "STATUS")
    if reply is not None:
        print("daemon   running")
        print("  %s" % reply)
        return 0 if reply.startswith("OK") else 1

    if transport != "ble":
        print("daemon   not running，扫描串口：")
        for path in ports:
            print("  %s ... " % path, end="", flush=True)
            ser, info = cube_link.handshake(path)
            if info is None:
                print("no")
                continue
            print(cube_link.format_identity(info))
            try:
                ser.close()
            except OSError:
                pass
            return 0

    if transport != "serial" and ble_ok:
        print("ble      扫描 AI-CUBE ...")
        try:
            found = cube_ble.scan_devices(3.0)
        except Exception as exc:
            print("  [!!] BLE 扫描失败：%s" % exc)
            found = []
        for name, addr, rssi in found:
            print("  %s %s rssi=%s" % (name or "?", addr, rssi if rssi is not None else "?"))
        if not found:
            print("  [--] 没扫到 AI-CUBE")
        else:
            print("ble      连接并握手 ...")
            dev = cube_ble.BleTransport(log=lambda msg: print("    " + msg))
            dev.start()
            try:
                for _ in range(100):
                    if dev.connected:
                        break
                    time.sleep(0.1)
                if dev.connected:
                    print("  [ok] %s  %s" % (dev.status(), dev.device or ""))
                    return 0
                print("  [!!] 扫到了但连不上，检查适配器/权限")
            finally:
                dev.close()

    print("  [!!] 没有板子应答：检查固件、串口/BLE 权限和 CUBE_TRANSPORT")
    return 1


def main():
    parser = argparse.ArgumentParser(description="设置 Cube 表情")
    parser.add_argument("expr", nargs="?", choices=NAMES + ("work",))
    parser.add_argument("ttl_ms", nargs="?", type=int, default=0)
    parser.add_argument("--blink", choices=("0", "1"))
    parser.add_argument("--auto", action="store_true",
                        help="从 stdin 的 hook JSON 判断表情（用于 PreToolUse）")
    parser.add_argument("--ensure-daemon", action="store_true",
                        help="守护进程没在跑就先拉起（用于 SessionStart）")
    parser.add_argument("--socket", default=DEFAULT_SOCKET)
    parser.add_argument("--strict", action="store_true", help="失败时打印原因并返回非 0")
    parser.add_argument("--status", action="store_true", help="打印守护进程与设备状态")
    parser.add_argument("--doctor", action="store_true",
                        help="自检部署（依赖/串口/BLE 扫描与握手）")
    parser.add_argument("--stop", action="store_true", help="让守护进程退出")
    args = parser.parse_args()

    if args.status:
        reply = request(args.socket, "STATUS")
        if reply is None:
            print("daemon not running (socket %s)" % args.socket)
            return 1
        print(reply)
        return 0 if reply.startswith("OK") else 1

    if args.stop:
        reply = request(args.socket, "QUIT", timeout=1.0)
        if reply is None:
            print("daemon not running")
        else:
            print("daemon stopped")
        return 0

    if args.doctor:
        return run_doctor(args.socket)

    if args.ensure_daemon and not ensure_daemon(args.socket) and args.strict:
        print("daemon start failed, see %s" % DAEMON_LOG, file=sys.stderr)
        return 1

    name = hook_face() if args.auto else args.expr
    if name is None:
        if args.ensure_daemon:
            return 0
        parser.error("需要 expr、--auto 或 --ensure-daemon")

    # 工作模式由固件按时间轮换，ttl 对它没有意义
    lines = ["E work"] if name == WORK else ["E %s %d" % (name, args.ttl_ms)]
    if args.blink is not None:
        lines.append("B %s" % args.blink)

    reply = request(args.socket, "\n".join(lines))
    if args.strict and reply != "OK":
        print("cube link failed: %r" % reply, file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
