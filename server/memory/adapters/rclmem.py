"""
RCL-MEM プロトコル v1 のクライアント。

Mac 版 mGBA の Lua スクリプト (scripts/mgba/rcl_memory.lua) と、将来 Switch の player.c が同じ形で話す。
1 行 1 命令、ASCII、改行区切り。アドレスはゲーム機のバス上のアドレス (GBA なら 0x02000000 が EWRAM)。

  HELLO                → OK rclmem 1 <system> <game_code> <title...>
  R <addr hex> <len>   → OK <data hex>
  W <addr hex> <hex>   → OK
  失敗したとき          → ERR <理由>
"""

from .base import AdapterError, MemoryAdapter

MAX_READ = 0x40000


class RclMemAdapter(MemoryAdapter):
    kind = "rclmem"

    def __init__(self, host="127.0.0.1", port=39390, timeout=3.0):
        super().__init__(host, port, timeout)

    def _call(self, line):
        with self._lock:
            self._send(line + "\n")
            resp = self._recv_line()
        if resp.startswith("ERR"):
            raise AdapterError(resp[3:].strip() or "相手がエラーを返しました")
        if not resp.startswith("OK"):
            raise AdapterError(f"知らない応答です: {resp[:80]}")
        return resp[2:].strip()

    def handshake(self):
        parts = self._call("HELLO").split(" ", 4)
        if len(parts) < 2 or parts[0] != "rclmem":
            self.close()
            raise AdapterError("RCL-MEM の相手ではありません")
        parts += [""] * (5 - len(parts))
        return {"protocol": int(parts[1]), "system": parts[2], "game_code": parts[3], "title": parts[4].strip()}

    def read(self, addr, size):
        out = b""
        while size > 0:
            n = min(size, MAX_READ)
            data = bytes.fromhex(self._call(f"R {addr:X} {n}"))
            if len(data) != n:
                raise AdapterError(f"{addr:#x} から {n} バイト読むはずが {len(data)} バイトでした")
            out += data
            addr += n
            size -= n
        return out

    def write(self, addr, data):
        if not data:
            return
        self._call(f"W {addr:X} {bytes(data).hex().upper()}")
