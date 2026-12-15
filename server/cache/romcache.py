"""
ROM の一時キャッシュ。ROM は永続保存しない。

- 基本は RAM に置く。ram_limit を超えるときだけ tmp_dir に一時ファイル (所有者だけ読める) を作る
- カートリッジが抜かれた / 差し替えられた (cart session が変わった) ら消す
- ゲーム終了時 (drop_after_game)、サーバー終了時、起動時 (異常終了の後始末) に消す
"""

import hashlib
import os
import threading
from dataclasses import dataclass
from pathlib import Path

TMP_PREFIX = "rom-"


@dataclass
class RomEntry:
    slot: int
    session: int
    sha256: str
    size: int
    platform: str
    ext: str
    meta: dict
    data: bytes = None
    path: Path = None

    def read(self):
        if self.data is not None:
            return self.data
        b = self.path.read_bytes()
        if hashlib.sha256(b).hexdigest() != self.sha256:
            raise IOError("一時ファイルの ROM が壊れています")
        return b


class RomCache:
    def __init__(self, tmp_dir, ram_limit):
        self.tmp_dir = Path(tmp_dir)
        self.ram_limit = ram_limit
        self._entries = {}
        self._lock = threading.Lock()
        self.cleanup_tmp()

    def cleanup_tmp(self):
        """異常終了で残った一時 ROM を消す。"""
        n = 0
        for f in self.tmp_dir.glob(TMP_PREFIX + "*"):
            try:
                f.unlink()
                n += 1
            except OSError:
                pass
        return n

    def put(self, slot, session, rom, platform, ext, meta=None):
        sha = hashlib.sha256(rom).hexdigest()
        e = RomEntry(slot, session, sha, len(rom), platform, ext, meta or {})
        if len(rom) <= self.ram_limit:
            e.data = bytes(rom)
        else:
            p = self.tmp_dir / f"{TMP_PREFIX}{slot}-{session}-{sha[:12]}{ext}"
            fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
            with os.fdopen(fd, "wb") as f:
                f.write(rom)
            e.path = p
        with self._lock:
            self.drop(slot, _locked=True)
            self._entries[slot] = e
        return e

    def get(self, slot, session=None):
        with self._lock:
            e = self._entries.get(slot)
        if e is None or (session is not None and e.session != session):
            return None
        return e

    def drop(self, slot, _locked=False):
        if not _locked:
            self._lock.acquire()
        try:
            e = self._entries.pop(slot, None)
            if e and e.path:
                try:
                    e.path.unlink()
                except OSError:
                    pass
            return e is not None
        finally:
            if not _locked:
                self._lock.release()

    def clear(self):
        for s in list(self._entries):
            self.drop(s)
        self.cleanup_tmp()

    def stats(self):
        with self._lock:
            return [{"slot": e.slot, "session": e.session, "size": e.size, "sha256": e.sha256,
                     "where": "ram" if e.data is not None else "tmpfile"} for e in self._entries.values()]
