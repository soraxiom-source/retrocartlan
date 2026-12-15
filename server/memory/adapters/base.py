"""つなぎ先の共通インターフェース。"""

import socket
import threading


class AdapterError(Exception):
    pass


class MemoryAdapter:
    kind = "base"

    def __init__(self, host="127.0.0.1", port=0, timeout=3.0):
        self.host, self.port, self.timeout = host, int(port), float(timeout)
        self._sock = None
        self._buf = b""
        self._lock = threading.Lock()   # 1 本の接続を複数スレッドで使うので、1 往復ずつ
        self.info = {}

    # ---- 接続
    def connect(self):
        try:
            self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
        except OSError as e:
            raise AdapterError(f"{self.host}:{self.port} に接続できません: {e}") from e
        self._buf = b""
        self.info = self.handshake()
        return self.info

    def close(self):
        if self._sock:
            try:
                self._sock.close()
            except OSError:
                pass
        self._sock = None

    @property
    def connected(self):
        return self._sock is not None

    def handshake(self):
        return {}

    # ---- 行単位の送受信
    def _send(self, line):
        if not self._sock:
            raise AdapterError("接続していません")
        try:
            self._sock.sendall(line.encode("ascii"))
        except OSError as e:
            self.close()
            raise AdapterError(f"送信に失敗しました: {e}") from e

    def _recv_line(self):
        while b"\n" not in self._buf:
            try:
                chunk = self._sock.recv(65536)
            except OSError as e:
                self.close()
                raise AdapterError(f"受信に失敗しました: {e}") from e
            if not chunk:
                self.close()
                raise AdapterError("相手が接続を切りました")
            self._buf += chunk
        line, self._buf = self._buf.split(b"\n", 1)
        return line.rstrip(b"\r").decode("ascii", "replace")

    # ---- 読み書き (派生クラスで実装)
    def read(self, addr, size):
        raise NotImplementedError

    def write(self, addr, data):
        raise NotImplementedError

    def read_u32(self, addr):
        return int.from_bytes(self.read(addr, 4), "little")

    def describe(self):
        return {"kind": self.kind, "host": self.host, "port": self.port, "connected": self.connected, "info": self.info}
