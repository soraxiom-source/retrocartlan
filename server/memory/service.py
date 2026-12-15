"""
メモリビューアの中心部分。つなぎ先 1 つとゲーム定義 1 つを持ち、決まった間隔で読み取って変化を知らせる。

設定 (settings.json の "memory"):
  poll_interval  読み取りの間隔 (秒)
  write_enabled  書き換えを許すか。初期状態は無効 (カートリッジの書き戻しと同じ考え方)
"""

import logging
import threading
import time

from . import adapters, games
from .adapters import AdapterError
from .games import GameError

log = logging.getLogger("rclan.memory")

DEFAULTS = {"poll_interval": 0.25, "write_enabled": False}


class MemoryWriteDisabled(Exception):
    pass


class MemoryService:
    def __init__(self, cfg=None, adapter_factory=adapters.create):
        conf = dict(DEFAULTS)
        if cfg is not None:
            conf.update(cfg.get("memory", default={}) or {})
        self.conf = conf
        self.adapter_factory = adapter_factory
        self.mem = None
        self.game = None
        self.snapshot = None
        self.error = None
        self.listeners = []
        self._lock = threading.RLock()
        self._stop = threading.Event()
        self._thread = None
        self._seq = 0

    # ---- 状態
    @property
    def write_enabled(self):
        return bool(self.conf.get("write_enabled"))

    def status(self):
        with self._lock:
            return {"connected": bool(self.mem and self.mem.connected),
                    "adapter": self.mem.describe() if self.mem else None,
                    "game": self.game.describe() if self.game else None,
                    "write_enabled": self.write_enabled,
                    "poll_interval": self.conf["poll_interval"],
                    "error": self.error, "seq": self._seq}

    def _emit(self, ev):
        for cb in list(self.listeners):
            try:
                cb(ev)
            except Exception:  # noqa: BLE001  1 つの画面の失敗で全体を止めない
                log.exception("memory listener")

    # ---- 接続
    def connect(self, kind, **opts):
        self.disconnect()
        mem = self.adapter_factory(kind, **opts)
        info = mem.connect()
        with self._lock:
            self.mem = mem
            self.game = games.detect(info)
            self.snapshot = None
            self.error = None if self.game else "このゲームの定義がまだありません (生のメモリ表示だけ使えます)"
        self._stop.clear()
        self._thread = threading.Thread(target=self._loop, name="memory-poll", daemon=True)
        self._thread.start()
        self._emit({"event": "memory_status", **self.status()})
        return self.status()

    def disconnect(self):
        self._stop.set()
        if self._thread and self._thread is not threading.current_thread():
            self._thread.join(timeout=3)
        self._thread = None
        with self._lock:
            if self.mem:
                self.mem.close()
            self.mem = None
            self.game = None
            self.snapshot = None
        self._emit({"event": "memory_status", **self.status()})

    # ---- 定期読み取り
    def poll_once(self):
        with self._lock:
            if not self.mem or not self.game:
                return None
            try:
                snap = self.game.snapshot(self.mem)
                err = None
            except (AdapterError, GameError) as e:
                snap, err = None, str(e)
            changed = snap is not None and snap != self.snapshot
            if snap is not None:
                self.snapshot = snap
            err_changed = err != self.error
            self.error = err
            if changed:
                self._seq += 1
        if changed:
            self._emit({"event": "memory_snapshot", "seq": self._seq, "snapshot": snap})
        elif err_changed:
            self._emit({"event": "memory_status", **self.status()})
        return snap

    def _loop(self):
        while not self._stop.is_set():
            t = time.monotonic()
            self.poll_once()
            if self.mem is None or not self.mem.connected:
                self._emit({"event": "memory_status", **self.status()})
                break
            self._stop.wait(max(0.02, self.conf["poll_interval"] - (time.monotonic() - t)))

    # ---- 生のメモリ
    def read_raw(self, addr, size, **kw):
        if size <= 0 or size > 0x10000:
            raise GameError("一度に読めるのは 1〜65536 バイトです")
        with self._lock:
            if not self.mem:
                raise AdapterError("接続していません")
            return self.mem.read(addr, size, **kw)

    def write_raw(self, addr, data, **kw):
        if not self.write_enabled:
            raise MemoryWriteDisabled()
        with self._lock:
            if not self.mem:
                raise AdapterError("接続していません")
            self.mem.write(addr, data, **kw)
            log.info("memory write %08X %s", addr, bytes(data).hex())

    # ---- ゲーム定義を通した書き換え
    def write_field(self, target, field, value):
        if not self.write_enabled:
            raise MemoryWriteDisabled()
        with self._lock:
            if not self.mem or not self.game:
                raise GameError("ゲームに接続していません")
            result = self.game.write(self.mem, target, field, value)
            log.info("memory edit %s %s=%s", target, field, value)
        self.poll_once()
        return result
