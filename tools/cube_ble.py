#!/usr/bin/env python3
"""BLE 传输层：bleak（BlueZ D-Bus）扫描、连接、握手、收发。

和串口通道使用同一套文本行协议，所以 daemon 只把它当成另一种 transport：

    E happy 0\\n  ->  GATT RX write
    @V 2 cube ... <-  GATT TX notify（按 \\n 重组）

后台线程跑自己的 asyncio 事件循环；daemon 主循环只调用同步方法
send()/drain_lines()，不会被扫描或连接阻塞。
"""

import asyncio
import queue
import threading
import time

import cube_link

SERVICE_UUID = "c0be0001-2f6a-4d3b-9a8e-1d2c3b4a5f60"
RX_UUID = "c0be0002-2f6a-4d3b-9a8e-1d2c3b4a5f60"
TX_UUID = "c0be0003-2f6a-4d3b-9a8e-1d2c3b4a5f60"
NAME_PREFIX = "AI-CUBE"

SCAN_TIMEOUT = 4.0
CONNECT_TIMEOUT = 8.0
HANDSHAKE_TIMEOUT = 2.5
RETRY_DELAY = 2.0
WRITER_POLL = 0.02


def bleak_available():
    try:
        import bleak  # noqa: F401
        return True
    except ImportError:
        return False


def bleak_version():
    try:
        from importlib.metadata import version
        return version("bleak")
    except Exception:
        return "?"


def scan_devices(timeout=3.0):
    """同步扫描一次，返回 [(name, address, rssi)]，供 doctor 使用。"""
    from bleak import BleakScanner

    async def _scan():
        found = await BleakScanner.discover(
            timeout=timeout, return_adv=True, service_uuids=[SERVICE_UUID])
        return [
            (dev.name or "", dev.address, adv.rssi)
            for dev, adv in found.values()
        ]

    return asyncio.run(_scan())


class BleTransport:
    def __init__(self, address=None, log=print):
        self.address = address
        self._log = log
        self.state = "idle"
        self.device = None
        self.peer_name = None
        self.mtu = None

        self._thread = None
        self._stop = threading.Event()
        self._loop = None
        self._client = None
        self._out = queue.Queue()
        self._lines = []
        self._buf = bytearray()
        self._lock = threading.Lock()

    # --- 同步接口（daemon 调用） -----------------------------------------

    @property
    def connected(self):
        return self.state == "connected"

    def start(self):
        if self._thread is not None:
            return
        self._thread = threading.Thread(target=self._thread_main, name="cube-ble", daemon=True)
        self._thread.start()

    def send(self, line):
        if not self.connected:
            return False
        self._out.put(line)
        return True

    def drain_lines(self):
        with self._lock:
            lines, self._lines = self._lines, []
        return lines

    def status(self):
        if self.connected:
            return "addr=%s name=%s mtu=%s" % (
                self.address or "?", self.peer_name or "?", self.mtu or "?")
        return "state=%s" % self.state

    def close(self):
        self._stop.set()
        # 显式断开：只靠 async with 退出，进程被回收时 BlueZ 可能留下半开连接，
        # 方块会一直以为已连接、不再广播。
        loop, client = self._loop, self._client
        if loop is not None and client is not None:
            try:
                fut = asyncio.run_coroutine_threadsafe(client.disconnect(), loop)
                fut.result(timeout=3.0)
            except Exception:
                pass
        if self._thread is not None:
            self._thread.join(timeout=5.0)
            self._thread = None

    # --- 后台线程 ---------------------------------------------------------

    def _thread_main(self):
        self._loop = asyncio.new_event_loop()
        asyncio.set_event_loop(self._loop)
        try:
            self._loop.run_until_complete(self._run())
        finally:
            self._loop.close()

    def _set_state(self, state):
        if state != self.state:
            self.state = state
            if state == "connected":
                self._log("ble connected: %s" % self.status())
            elif state == "connecting" and self.address:
                self._log("ble connecting to %s" % self.address)

    async def _run(self):
        while not self._stop.is_set():
            try:
                await self._session()
            except Exception as exc:  # bleak/BlueZ 的异常类型很杂，统一兜底
                if not self._stop.is_set():
                    self._log("ble session error: %s" % exc)
            self._set_state("disconnected")
            self.device = None
            self._client = None
            if not self._stop.is_set():
                await asyncio.sleep(RETRY_DELAY)

    async def _session(self):
        from bleak import BleakClient

        self._set_state("scanning")
        dev = await self._find_device()
        if dev is None:
            return

        self._set_state("connecting")
        async with BleakClient(dev, timeout=CONNECT_TIMEOUT) as client:
            self._client = client
            self._buf.clear()
            while True:
                try:
                    self._out.get_nowait()
                except queue.Empty:
                    break
            import warnings
            with warnings.catch_warnings():
                # bleak 在没主动协商 MTU 时会发 UserWarning，这里只是读当前值
                warnings.simplefilter("ignore")
                self.mtu = getattr(client, "mtu_size", None)
            self.address = dev.address
            self.peer_name = dev.name

            await client.start_notify(TX_UUID, self._on_notify)
            await client.write_gatt_char(RX_UUID, b"V\n", response=False)
            info = await self._wait_identity()
            if info is None:
                raise RuntimeError("handshake timeout")

            self.device = cube_link.format_identity(info)
            self._set_state("connected")

            writer = asyncio.create_task(self._writer(client))
            try:
                while client.is_connected and not self._stop.is_set():
                    await asyncio.sleep(0.2)
            finally:
                writer.cancel()
                try:
                    await writer
                except (asyncio.CancelledError, Exception):
                    pass
                try:
                    await client.stop_notify(TX_UUID)
                except Exception:
                    pass
                self._client = None

    async def _find_device(self):
        from bleak import BleakScanner

        if self.address:
            return await BleakScanner.find_device_by_address(
                self.address, timeout=SCAN_TIMEOUT)

        # find_device_by_filter 匹配到就返回，比 discover 等满整个超时快
        def match(dev, adv):
            return (SERVICE_UUID in (adv.service_uuids or [])
                    or (dev.name or "").startswith(NAME_PREFIX))

        return await BleakScanner.find_device_by_filter(
            match, timeout=SCAN_TIMEOUT)

    def _on_notify(self, _sender, data):
        with self._lock:
            self._buf.extend(data)
            while b"\n" in self._buf:
                raw, _, rest = self._buf.partition(b"\n")
                self._buf = bytearray(rest)
                line = raw.strip().decode("ascii", "ignore")
                if line:
                    self._lines.append(line)

    async def _wait_identity(self):
        deadline = time.monotonic() + HANDSHAKE_TIMEOUT
        while time.monotonic() < deadline:
            for line in self.drain_lines():
                info = cube_link.parse_identity(line)
                if info:
                    return info
            await asyncio.sleep(0.05)
        return None

    async def _writer(self, client):
        while True:
            try:
                line = self._out.get_nowait()
            except queue.Empty:
                await asyncio.sleep(WRITER_POLL)
                continue
            try:
                await client.write_gatt_char(
                    RX_UUID, (line + "\n").encode("ascii"), response=False)
            except Exception as exc:
                self._log("ble write failed: %s" % exc)
                raise
