"""
ステートセーブ (どこでもセーブ) の保管。通常セーブとは別の場所・別の形式で持ち、カートリッジには絶対に書かない。

data_dir/games/<game_key>/states/
  <slot>.state   エミュレーターのステート (retro_serialize の出力そのまま)
  <slot>.json    メタデータ
  <slot>.png     保存時のスクリーンショット (任意)

slot 名: "auto" (自動保存)、"quick" (クイックセーブ)、"1"〜"99" (手動)
自動保存用と手動保存用は名前で分けている (auto は手動スロットの一覧に出さない)。

メタデータ (必須): rom_sha256, emulator, core, core_version, state_format, created
互換性: 読み込むときは rom_sha256・core・core_version・state_format がすべて一致するものだけ返す
        (クライアントが compatible=1 で問い合わせる)。
"""

import hashlib
import re
import threading
import time
from pathlib import Path

from ..saves.store import atomic_write, read_json, write_json

SLOT_RE = re.compile(r"^(auto|quick|[1-9][0-9]?)$")
REQUIRED = ("rom_sha256", "emulator", "core", "core_version", "state_format")
MAX_STATE = 64 * 1024 * 1024
MAX_PNG = 4 * 1024 * 1024


class StateError(ValueError):
    pass


def compatible(meta, rom_sha256, core, core_version, state_format):
    return (meta.get("rom_sha256") == rom_sha256 and meta.get("core") == core
            and meta.get("core_version") == core_version and meta.get("state_format") == state_format)


class StateStore:
    def __init__(self, games_dir):
        self.root = Path(games_dir)
        self._lock = threading.Lock()

    def _dir(self, key):
        if not key or "/" in key or ".." in key:
            raise StateError("bad game key")
        d = self.root / key / "states"
        d.mkdir(parents=True, exist_ok=True)
        return d

    @staticmethod
    def _slot(slot):
        slot = str(slot)
        if not SLOT_RE.match(slot):
            raise StateError(f"スロット名が正しくありません: {slot}")
        return slot

    def list(self, key, include_auto=True):
        d = self._dir(key)
        out = []
        for j in sorted(d.glob("*.json"), key=lambda p: (len(p.stem), p.stem)):
            m = read_json(j, None)
            if m and (include_auto or m.get("slot") != "auto"):
                m["has_screenshot"] = (d / f"{j.stem}.png").exists()
                out.append(m)
        return out

    def put(self, key, slot, data, meta):
        slot = self._slot(slot)
        if not data or len(data) > MAX_STATE:
            raise StateError("ステートの大きさが正しくありません")
        missing = [k for k in REQUIRED if not meta.get(k)]
        if missing:
            raise StateError("メタデータが足りません: " + ", ".join(missing))
        d = self._dir(key)
        with self._lock:
            old = read_json(d / f"{slot}.json", {})
            m = {
                "slot": slot, "name": meta.get("name") or old.get("name") or "",
                "rom_sha256": meta["rom_sha256"], "emulator": meta["emulator"], "core": meta["core"],
                "core_version": meta["core_version"], "state_format": meta["state_format"],
                "created": meta.get("created") or time.strftime("%Y-%m-%dT%H:%M:%S%z"),
                "play_seconds": int(meta.get("play_seconds") or 0),
                # 作ったときに使っていた通常セーブ (古いステートで新しいセーブを上書きしないための目印)
                "save_base_sha256": meta.get("save_base_sha256"),
                "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                "client": meta.get("client"),
            }
            atomic_write(d / f"{slot}.state", data)
            write_json(d / f"{slot}.json", m)
        return m

    def put_screenshot(self, key, slot, png):
        slot = self._slot(slot)
        if not png.startswith(b"\x89PNG") or len(png) > MAX_PNG:
            raise StateError("PNG ではありません")
        atomic_write(self._dir(key) / f"{slot}.png", png)

    def meta(self, key, slot):
        return read_json(self._dir(key) / f"{self._slot(slot)}.json", None)

    def get(self, key, slot):
        slot = self._slot(slot)
        m = self.meta(key, slot)
        if m is None:
            raise KeyError(slot)
        b = (self._dir(key) / f"{slot}.state").read_bytes()
        if hashlib.sha256(b).hexdigest() != m["sha256"]:
            raise StateError("ステートのファイルが壊れています")
        return b, m

    def screenshot(self, key, slot):
        p = self._dir(key) / f"{self._slot(slot)}.png"
        return p.read_bytes() if p.exists() else None

    def rename(self, key, slot, name):
        slot = self._slot(slot)
        d = self._dir(key)
        with self._lock:
            m = read_json(d / f"{slot}.json", None)
            if m is None:
                raise KeyError(slot)
            m["name"] = str(name)[:40]
            write_json(d / f"{slot}.json", m)
        return m

    def delete(self, key, slot):
        slot = self._slot(slot)
        d = self._dir(key)
        with self._lock:
            found = False
            for ext in (".state", ".json", ".png"):
                p = d / f"{slot}{ext}"
                if p.exists():
                    p.unlink()
                    found = True
        return found
