#!/usr/bin/env python3
"""常驻进程：持有串口或 BLE，把本地 socket 收到的表情命令转给 ESP32-C2。

为什么要常驻而不是让每个 hook 直接开串口：
  * PreToolUse hook 会阻塞工具执行，每次开串口几十到上百毫秒太慢；
  * CH340K 常见自动下载电路会把 DTR/RTS 接到 EN/GPIO0，反复打开端口
    可能把板子复位甚至带进下载模式。这里只在启动时打开一次，并把
    两条控制线拉回无效电平。
  * BLE 连接建立要几百毫秒到几秒，更不能每个 hook 都做一遍。

传输选择（--transport / CUBE_TRANSPORT）：
  auto    串口优先，串口不可用时用 BLE（默认）
  serial  只用串口
  ble     只用 BLE

串口默认 auto：扫描候选串口并逐个发 V 握手，收到 @V ... cube 才绑定。

用法：
    ./cube_daemon.py [--transport auto|serial|ble] [--port auto|/dev/ttyUSB0]

然后任意进程都可以发一行命令：
    printf 'E happy 2000\\n' | nc -U /tmp/cube.sock
    printf 'STATUS\\n' | nc -U /tmp/cube.sock
"""

import argparse
import os
import selectors
import signal
import socket
import sys
import time

import cube_link

DEFAULT_PORT = os.environ.get("CUBE_PORT", "auto")
# C2 + 26 MHz 晶振时 IDF 把 console 固定在 74880，控制通道沿用同一速率
DEFAULT_BAUD = cube_link.BAUD
DEFAULT_SOCKET = os.environ.get("CUBE_SOCKET", "/tmp/cube.sock")
DEFAULT_TRANSPORT = os.environ.get("CUBE_TRANSPORT", "auto")

CMD_MAX = 64          # 单条命令长度上限
DEDUP_WINDOW = 0.3    # 同一条命令在这个时间窗内只发一次
KEEPALIVE = 3.0       # 无 ttl 的表情每隔这么久重发一次，防止固件判定主机掉线
RECONNECT_DELAY = 3.0


def log(msg):
    print("cube-d: %s" % msg, file=sys.stderr, flush=True)


class SerialTransport:
    """串口连接：自动发现、握手、断线重扫。"""

    def __init__(self, port, baud):
        self.port = port
        self.baud = baud
        self.ser = None
        self.active_port = None
        self.device = None
        self.last_attempt = 0.0
        self.last_line = None
        self.last_sent = 0.0
        self.rx_buf = b""

    def _candidates(self):
        if self.port == "auto":
            return cube_link.candidate_ports()
        return [self.port]

    def connect(self):
        candidates = self._candidates()
        if not candidates:
            log("no serial port found, retry in %.0fs" % RECONNECT_DELAY)
            return False

        for path in candidates:
            try:
                ser = cube_link.open_port(path, self.baud)
            except OSError as exc:  # SerialException 也是 OSError
                log("open %s failed: %s" % (path, exc))
                continue

            info = cube_link.identify(ser)
            if info is None:
                log("no cube on %s" % path)
                try:
                    ser.close()
                except OSError:
                    pass
                continue

            self.ser = ser
            self.active_port = path
            self.device = cube_link.format_identity(info)
            self.rx_buf = b""
            log("cube on %s  %s" % (path, self.device))
            return True

        return False

    def ensure_open(self):
        if self.ser is not None:
            return True
        now = time.monotonic()
        if now - self.last_attempt < RECONNECT_DELAY:
            return False
        self.last_attempt = now
        return self.connect()

    def close(self):
        if self.ser is not None:
            try:
                self.ser.close()
            except OSError:
                pass
            self.ser = None
        self.active_port = None
        self.device = None

    def status(self):
        if self.ser is None:
            return "ERR no device"
        return "OK port=%s dev=%s" % (self.active_port, self.device or "?")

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
        except OSError as exc:
            log("serial write failed: %s" % exc)
            self.close()
            return False

    def tick(self):
        """读掉板子回的 @ 行，防止接收缓冲堆积。"""
        if self.ser is None:
            return
        try:
            chunk = self.ser.read(256)
        except OSError:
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


class Link:
    """串口 + BLE 的门面：选择通道、去重、keepalive。"""

    def __init__(self, port, baud, transport):
        self.mode = transport
        self.serial = SerialTransport(port, baud) if transport in ("auto", "serial") else None
        self.ble = None
        self.ble_unavailable = False
        self.active = None
        self.sticky = None
        self.last_line = None
        self.last_attempt = 0.0
        self.last_sent = 0.0

    def _ensure_ble(self):
        if self.ble is not None or self.ble_unavailable:
            return self.ble
        try:
            import cube_ble
        except ImportError as exc:
            log("ble module unavailable: %s" % exc)
            self.ble_unavailable = True
            return None
        if not cube_ble.bleak_available():
            log("bleak not installed, BLE disabled (pip install --user bleak)")
            self.ble_unavailable = True
            return None
        self.ble = cube_ble.BleTransport(
            address=os.environ.get("CUBE_BLE_ADDR") or None, log=log)
        return self.ble

    def _drop_active(self):
        if self.active == "serial" and self.serial is not None:
            self.serial.close()
        # BLE transport 自己负责重连，这里只是取消选中
        self.active = None

    def ensure_open(self):
        if self.active == "serial" and self.serial is not None and self.serial.ser is not None:
            return True
        if self.active == "ble" and self.ble is not None and self.ble.connected:
            return True

        self.active = None
        if self.serial is not None and self.serial.ensure_open():
            self.active = "serial"
            return True

        if self.mode in ("auto", "ble"):
            ble = self._ensure_ble()
            if ble is not None:
                ble.start()
                if ble.connected:
                    self.active = "ble"
                    return True
        return False

    def _raw_send(self, line):
        if self.active == "serial" and self.serial is not None:
            return self.serial.send(line, force=True)
        if self.active == "ble" and self.ble is not None:
            return self.ble.send(line)
        return False

    def note_sticky(self, line):
        """没有 ttl 的 E 命令要周期性重发，否则模型长时间输出期间
        固件会以为主机掉线、切回默认脸。"""
        parts = line.split()
        if not parts or parts[0] != "E":
            return
        ttl = 0
        if len(parts) > 2 and parts[2].isdigit():
            ttl = int(parts[2])
        self.sticky = line if ttl == 0 else None

    def send(self, line, force=False):
        now = time.monotonic()
        if not force and line == self.last_line and now - self.last_attempt < DEDUP_WINDOW:
            return True
        self.last_line = line
        self.last_attempt = now
        self.note_sticky(line)

        for _ in range(2):
            if not self.ensure_open():
                return False
            if self._raw_send(line):
                self.last_sent = now
                return True
            self._drop_active()
        return False

    def keepalive(self):
        if self.sticky is None:
            return
        interval = KEEPALIVE if self.active else 1.0
        if time.monotonic() - self.last_attempt >= interval:
            self.send(self.sticky, force=True)

    def tick(self):
        if self.active == "serial" and self.serial is not None:
            self.serial.tick()
        elif self.ble is not None:
            # 没选中 BLE 时也要清空，避免重连后一次性涌出旧行
            for line in self.ble.drain_lines():
                log("dev(ble): %s" % line)

    def status(self):
        if self.active == "serial" and self.serial is not None:
            detail = self.serial.status()
            if detail.startswith("OK "):
                return "OK transport=serial " + detail[3:]
            return detail
        if self.active == "ble" and self.ble is not None:
            return "OK transport=ble %s dev=%s" % (self.ble.status(), self.ble.device or "?")
        extra = ""
        if self.ble is not None:
            extra = " ble=%s" % self.ble.state
        return "ERR no device" + extra

    def close(self):
        if self.serial is not None:
            self.serial.close()
        if self.ble is not None:
            self.ble.close()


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
    parser = argparse.ArgumentParser(description="Cube 表情串口/BLE 守护进程")
    parser.add_argument("--port", default=DEFAULT_PORT,
                        help="串口路径，或 auto 自动扫描（默认）")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--transport", default=DEFAULT_TRANSPORT,
                        choices=("auto", "serial", "ble"),
                        help="auto 串口优先、串口不可用时用 BLE（默认）")
    parser.add_argument("--socket", default=DEFAULT_SOCKET)
    args = parser.parse_args()

    link = Link(args.port, args.baud, args.transport)
    srv = make_server(args.socket)
    log("listening on %s (transport=%s)" % (args.socket, args.transport))

    stop = []

    def on_signal(signum, frame):
        stop.append(signum)

    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGTERM, on_signal)

    sel = selectors.DefaultSelector()
    sel.register(srv, selectors.EVENT_READ, data=None)

    try:
        while not stop:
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

                reply = None
                ok = True
                for line in lines:
                    # STATUS / QUIT 是守护进程自己的命令，不转发给固件
                    if line == "STATUS":
                        reply = link.status()
                        continue
                    if line == "QUIT":
                        reply = "OK"
                        stop.append("quit")
                        continue

                    sent = link.send(line)
                    ok = ok and sent
                    log("cmd: %s -> %s" % (line, "ok" if sent else "dropped"))

                if reply is None:
                    reply = "OK" if ok else "ERR link"
                try:
                    conn.sendall((reply + "\n").encode("ascii"))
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
