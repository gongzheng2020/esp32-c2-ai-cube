#!/usr/bin/env python3
"""常驻进程：持有串口，把本地 socket 收到的表情命令转给 ESP32-C2。

为什么要常驻而不是让每个 hook 直接开串口：
  * PreToolUse hook 会阻塞工具执行，每次开串口几十到上百毫秒太慢；
  * CH340K 常见自动下载电路会把 DTR/RTS 接到 EN/GPIO0，反复打开端口
    可能把板子复位甚至带进下载模式。这里只在启动时打开一次，并把
    两条控制线拉回无效电平。

用法：
    ./cube_daemon.py [--port /dev/ttyUSB0] [--socket /tmp/cube.sock]

然后任意进程都可以发一行命令：
    printf 'E happy 2000\\n' | nc -U /tmp/cube.sock
"""

import argparse
import os
import selectors
import signal
import socket
import sys
import time

import serial

DEFAULT_PORT = "/dev/ttyUSB0"
# C2 + 26 MHz 晶振时 IDF 把 console 固定在 74880，控制通道沿用同一速率
DEFAULT_BAUD = 74880
DEFAULT_SOCKET = "/tmp/cube.sock"

CMD_MAX = 64          # 单条命令长度上限
DEDUP_WINDOW = 0.3    # 同一条命令在这个时间窗内只发一次
KEEPALIVE = 3.0       # 无 ttl 的表情每隔这么久重发一次，防止固件判定主机掉线
RECONNECT_DELAY = 2.0


def log(msg):
    print("cube-d: %s" % msg, file=sys.stderr, flush=True)


class CubeLink:
    """串口连接，断线自动重连。"""

    def __init__(self, port, baud):
        self.port = port
        self.baud = baud
        self.ser = None
        self.last_attempt = 0.0
        self.last_line = None
        self.last_sent = 0.0
        self.sticky = None
        self.rx_buf = b""

    def _open(self):
        try:
            ser = serial.Serial(
                port=self.port,
                baudrate=self.baud,
                timeout=0,
                write_timeout=0.5,
            )
            # 打开后再写一次：避免 DTR/RTS 默认拉低触发自动复位
            for attr in ("dtr", "rts"):
                try:
                    setattr(ser, attr, False)
                except (serial.SerialException, OSError):
                    pass
            ser.reset_input_buffer()
            self.ser = ser
            log("serial open %s @ %d" % (self.port, self.baud))
            return True
        except (serial.SerialException, OSError) as exc:
            log("serial open failed: %s" % exc)
            self.ser = None
            return False

    def ensure_open(self):
        if self.ser is not None:
            return True
        now = time.monotonic()
        if now - self.last_attempt < RECONNECT_DELAY:
            return False
        self.last_attempt = now
        return self._open()

    def close(self):
        if self.ser is not None:
            try:
                self.ser.close()
            except (serial.SerialException, OSError):
                pass
            self.ser = None

    def send(self, line, force=False):
        if not self.ensure_open():
            return False

        now = time.monotonic()
        if not force and line == self.last_line and now - self.last_sent < DEDUP_WINDOW:
            return True
        self.last_line = line
        self.last_sent = now

        try:
            self.ser.write((line + "\n").encode("ascii"))
            return True
        except (serial.SerialException, OSError) as exc:
            log("serial write failed: %s" % exc)
            self.close()
            return False

    def note_sticky(self, line):
        """没有 ttl 的 E 命令要周期性重发，否则模型长时间输出期间
        固件会以为主机掉线、切回演示轮播。"""
        parts = line.split()
        if not parts or parts[0] != "E":
            return
        ttl = 0
        if len(parts) > 2 and parts[2].isdigit():
            ttl = int(parts[2])
        self.sticky = line if ttl == 0 else None

    def keepalive(self):
        if self.sticky is not None and time.monotonic() - self.last_sent >= KEEPALIVE:
            self.send(self.sticky, force=True)

    def tick(self):
        """读掉板子回的 @ 行，防止接收缓冲堆积。"""
        if self.ser is None:
            return
        try:
            chunk = self.ser.read(256)
        except (serial.SerialException, OSError):
            self.close()
            return
        if not chunk:
            return
        self.rx_buf += chunk
        while b"\n" in self.rx_buf:
            line, self.rx_buf = self.rx_buf.split(b"\n", 1)
            line = line.strip()
            if line.startswith(b"@"):
                log("dev: %s" % line.decode("ascii", "ignore"))


def make_server(path):
    if os.path.exists(path):
        probe = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            probe.connect(path)
        except OSError:
            os.unlink(path)
        else:
            probe.close()
            log("socket %s already in use, is another daemon running?" % path)
            raise SystemExit(1)
        finally:
            probe.close()

    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(path)
    os.chmod(path, 0o600)
    srv.listen(8)
    srv.setblocking(False)
    return srv


def close_client(sel, conn):
    try:
        sel.unregister(conn)
    except (KeyError, ValueError):
        pass
    try:
        conn.close()
    except OSError:
        pass


def main():
    parser = argparse.ArgumentParser(description="Cube 表情串口守护进程")
    parser.add_argument("--port", default=DEFAULT_PORT)
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--socket", default=DEFAULT_SOCKET)
    args = parser.parse_args()

    link = CubeLink(args.port, args.baud)
    srv = make_server(args.socket)
    log("listening on %s" % args.socket)

    stop = []

    def on_signal(signum, frame):
        stop.append(signum)

    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGTERM, on_signal)

    sel = selectors.DefaultSelector()
    sel.register(srv, selectors.EVENT_READ, data=None)

    try:
        while not stop:
            if link.ser is None:
                link.ensure_open()

            for key, _ in sel.select(0.5):
                if key.data is None:
                    try:
                        conn, _ = srv.accept()
                    except BlockingIOError:
                        continue
                    conn.setblocking(False)
                    sel.register(conn, selectors.EVENT_READ, data=bytearray())
                    continue

                conn = key.fileobj
                buf = key.data
                try:
                    chunk = conn.recv(128)
                except BlockingIOError:
                    continue
                except OSError:
                    close_client(sel, conn)
                    continue

                if not chunk:
                    close_client(sel, conn)
                    continue

                buf += chunk
                if len(buf) > CMD_MAX * 4:
                    close_client(sel, conn)
                    continue
                if b"\n" not in buf:
                    continue

                # 一次连接可能带多条命令（客户端把 E 和 B 一起发）
                lines = []
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    raw = raw.strip()
                    if raw:
                        lines.append(raw.decode("ascii", "ignore"))

                ok = True
                for line in lines:
                    sent = link.send(line)
                    ok = ok and sent
                    if sent:
                        link.note_sticky(line)
                    log("cmd: %s -> %s" % (line, "ok" if sent else "dropped"))

                try:
                    conn.sendall(b"OK\n" if ok else b"ERR link\n")
                except OSError:
                    pass
                close_client(sel, conn)

            link.keepalive()
            link.tick()
    finally:
        sel.close()
        srv.close()
        link.close()
        try:
            os.unlink(args.socket)
        except OSError:
            pass
        log("stopped")


if __name__ == "__main__":
    main()
