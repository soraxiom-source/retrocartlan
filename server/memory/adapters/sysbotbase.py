"""
Switch のゲーム用: sys-botbase (CFW の Switch で動く sysmodule) のクライアント。

sys-botbase は TCP 6000 番で、改行区切りのテキスト命令を受け付ける。
  peek <ofs> <len>          ヒープ先頭からの位置       → 16 進文字列 + 改行
  peekMain <ofs> <len>      メイン実行ファイル先頭から → 同上
  peekAbsolute <addr> <len> 絶対アドレス               → 同上
  poke / pokeMain / pokeAbsolute <ofs> 0x<hex>       応答なし
アドレスは "heap" / "main" / "abs" の 3 種類の空間で指定する。
ゲームのアップデートで位置がずれるので、ゲーム定義ではポインタの経路 (main からたどる) で書く。

まだ Switch 実機では試していない。
"""

from .base import AdapterError, MemoryAdapter

_PEEK = {"heap": "peek", "main": "peekMain", "abs": "peekAbsolute"}
_POKE = {"heap": "poke", "main": "pokeMain", "abs": "pokeAbsolute"}
MAX_READ = 0x8000


class SysBotBaseAdapter(MemoryAdapter):
    kind = "sysbotbase"

    def __init__(self, host="", port=6000, timeout=5.0):
        if not host:
            raise AdapterError("Switch の IP アドレスを指定してください")
        super().__init__(host, port, timeout)

    def handshake(self):
        with self._lock:
            self._send("getTitleID\r\n")
            tid = self._recv_line().strip()
            self._send("getBuildID\r\n")
            bid = self._recv_line().strip()
        return {"system": "switch", "title_id": tid.upper(), "build_id": bid.upper()}

    def read(self, addr, size, space="heap"):
        cmd = _PEEK[space]
        out = b""
        while size > 0:
            n = min(size, MAX_READ)
            with self._lock:
                self._send(f"{cmd} 0x{addr:X} {n}\r\n")
                line = self._recv_line().strip()
            try:
                data = bytes.fromhex(line)
            except ValueError as e:
                raise AdapterError(f"sys-botbase の応答が読めません: {line[:60]}") from e
            if len(data) != n:
                raise AdapterError(f"{addr:#x} から {n} バイト読むはずが {len(data)} バイトでした")
            out += data
            addr += n
            size -= n
        return out

    def write(self, addr, data, space="heap"):
        with self._lock:
            self._send(f"{_POKE[space]} 0x{addr:X} 0x{bytes(data).hex().upper()}\r\n")

    def follow_pointer(self, chain):
        """[main からの位置, ずらし 1, ずらし 2, …] をたどって、最後の絶対アドレスを返す。"""
        if not chain:
            raise AdapterError("ポインタの経路が空です")
        addr = int.from_bytes(self.read(chain[0], 8, "main"), "little")
        for off in chain[1:-1]:
            addr = int.from_bytes(self.read(addr + off, 8, "abs"), "little")
        return addr + (chain[-1] if len(chain) > 1 else 0)
