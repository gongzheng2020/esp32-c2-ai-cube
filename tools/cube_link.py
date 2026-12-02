#!/usr/bin/env python3
"""AI Cube 串口协议层：候选端口枚举、安全打开、握手识别。

主机侧只认「能对 V 命令回 @V 的板子」，不靠固定设备名或 CH340 的 VID。
CH340 的 by-id 名字只用来决定扫描顺序，真正的身份由握手应答确认。

协议（与 firmware/main/face_link.c 对应）：
    主机 -> 板子   V
    板子 -> 主机   @V <proto> cube [<12 位 MAC>]
                 proto=1 无 MAC（旧固件），proto=2 带 MAC
"""

import glob
import os
import re
import time

import serial

BAUD = 74880
PROTO_VERSION = 2
PROBE_TIMEOUT = 1.5       # 单次握手总时长；够板子完成一次复位启动
PROBE_INTERVAL = 0.2      # 重发 V 的间隔
READ_CHUNK = 256

IDENTITY_RE = re.compile(r"^@V (\d+) cube(?: ([0-9a-f]{12}))?$", re.IGNORECASE)


def candidate_ports():
    """按优先级返回候选串口。

    /dev/serial/by-id 的名字跨插拔稳定，CH340 的 1a86 设备排在最前；
    再补 ttyUSB/ttyACM 兜底非 CH340 的 USB 串口。按 realpath 去重，
    但保留 by-id 路径方便日志辨认。
    """
    seen = set()
    ports = []

    def add(path):
        try:
            real = os.path.realpath(path)
        except OSError:
            return
        if real in seen or not os.path.exists(real):
            return
        seen.add(real)
        ports.append(path)

    for path in sorted(glob.glob("/dev/serial/by-id/usb-1a86_*")):
        add(path)
    for pattern in ("/dev/ttyUSB*", "/dev/ttyACM*"):
        for path in sorted(glob.glob(pattern)):
            add(path)
    return ports


def open_port(path, baud=BAUD):
    """打开串口，尽量不触发 CH340 的自动下载/复位电路。

    pyserial 在 open() 里会把 DTR/RTS 拉成配置状态，所以要在 open 之前
    先把两条线置 False；打开后再清一次输入缓冲，丢掉复位期间的启动日志。
    """
    ser = serial.Serial()
    ser.port = path
    ser.baudrate = baud
    ser.timeout = 0
    ser.write_timeout = 0.5
    ser.dtr = False
    ser.rts = False
    ser.open()
    try:
        ser.reset_input_buffer()
    except (serial.SerialException, OSError):
        pass
    return ser


def parse_identity(line):
    """把一行应答解析成身份字典，不是 @V 行就返回 None。"""
    if isinstance(line, bytes):
        line = line.decode("ascii", "ignore")
    match = IDENTITY_RE.match(line.strip())
    if not match:
        return None
    return {
        "proto": int(match.group(1)),
        "model": "cube",
        "uid": (match.group(2) or "").lower(),
    }


def format_identity(info):
    """还原成便于日志阅读的一行，例如 @V 2 cube a0b1c2d3e4f5。"""
    uid = info.get("uid") or ""
    return ("@V %d %s %s" % (info["proto"], info["model"], uid)).rstrip()


def identify(ser, timeout=PROBE_TIMEOUT):
    """在 timeout 内反复发 V，直到收到合法的 @V 应答。

    打开端口可能让板子复位一次，这段窗口里会混着启动日志和乱码，
    所以逐行扫描、只认 @V。失败返回 None，不关闭串口（由调用方决定）。
    """
    deadline = time.monotonic() + timeout
    buf = b""
    last_probe = 0.0

    while time.monotonic() < deadline:
        now = time.monotonic()
        if now - last_probe >= PROBE_INTERVAL:
            try:
                ser.write(b"V\n")
            except (serial.SerialException, OSError):
                return None
            last_probe = now

        try:
            chunk = ser.read(READ_CHUNK)
        except (serial.SerialException, OSError):
            return None

        if chunk:
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                info = parse_identity(line)
                if info:
                    return info
        else:
            time.sleep(0.02)

    return None


def handshake(path, baud=BAUD, timeout=PROBE_TIMEOUT):
    """打开并识别一个端口，返回 (ser, info)；失败返回 (None, None)。"""
    try:
        ser = open_port(path, baud)
    except (serial.SerialException, OSError):
        return None, None

    info = identify(ser, timeout)
    if info is None:
        try:
            ser.close()
        except (serial.SerialException, OSError):
            pass
        return None, None
    return ser, info
