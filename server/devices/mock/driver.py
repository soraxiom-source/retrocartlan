"""
モック装置。実機が無くても、サーバーと Switch クライアントの全経路を試すためのもの。

- carts.json (または API) で「挿さっているカートリッジ」を決める。ROM は次のどちらか:
    * file: 公開されている Homebrew ROM や自作テスト ROM のパス
    * synth: 機種ごとのヘッダだけ正しい合成 ROM (中身は乱数。エミュレーターでは動かない)
- 抜き差し・読み出しエラー・書き込み照合エラーを API から起こせる (異常系のテスト用)
- 書き戻しは本物のドライバと同じ順序 (2 回読み → バックアップ → 確認 → 書き込み → 2 回読み直し照合)

市販ソフトの ROM は同梱しないこと。
"""

import hashlib
import json
import random
import struct
import threading
import time
from pathlib import Path

from ..base import Capabilities, CartInfo, CartridgeReader, DeviceError, SlotState
from ...cartridges import identify

GBA_LOGO_PLACEHOLDER = bytes(156)   # 本物のロゴは任天堂の著作物なので入れない (エミュレーターは検査しない)


def _rnd(n, seed):
    r = random.Random(seed)
    return bytes(r.getrandbits(8) for _ in range(n))


def synth_rom(family, title="RCLAN TEST", code="RCLT", size=None, seed=1, region="JP"):
    """機種ごとのヘッダを持つ合成 ROM を作る (テスト専用)。"""
    if family == "GBA":
        rom = bytearray(_rnd(size or 0x40000, seed))
        rom[0:4] = b"\x2e\x00\x00\xea"
        rom[4:0xA0] = GBA_LOGO_PLACEHOLDER
        rom[0xA0:0xAC] = title.encode()[:12].ljust(12, b"\0")
        rom[0xAC:0xB0] = code.encode()[:4].ljust(4, b"0")
        rom[0xB0:0xB2] = b"01"
        rom[0xB2] = 0x96
        rom[0xB3:0xBD] = bytes(10)
        rom[0xBD] = (-(sum(rom[0xA0:0xBD]) + 0x19)) & 0xFF
        return bytes(rom)
    if family == "GB":
        rom = bytearray(_rnd(size or 0x8000, seed))
        rom[0x134:0x144] = title.encode()[:15].ljust(16, b"\0")
        rom[0x143] = 0x80 if region == "CGB" else 0x00
        rom[0x147] = 0x03   # MBC1+RAM+BATTERY
        rom[0x148] = 0
        rom[0x149] = 2
        c = 0
        for b in rom[0x134:0x14D]:
            c = (c - b - 1) & 0xFF
        rom[0x14D] = c
        return bytes(rom)
    if family == "SNES":
        rom = bytearray(_rnd(size or 0x80000, seed))
        h = 0x7FC0
        rom[h:h + 21] = title.encode()[:21].ljust(21, b" ")
        rom[h + 0x15] = 0x20
        rom[h + 0x17] = 0x09
        rom[h + 0x18] = 0x03
        rom[h + 0x19] = 0 if region == "JP" else 1
        rom[h + 0x1C:h + 0x20] = struct.pack("<HH", 0x1234 ^ 0xFFFF, 0x1234)
        return bytes(rom)
    if family == "MD":
        rom = bytearray(_rnd(size or 0x80000, seed))
        rom[0x100:0x110] = b"SEGA MEGA DRIVE ".ljust(16)
        rom[0x120:0x150] = title.encode()[:48].ljust(48)
        rom[0x150:0x180] = title.encode()[:48].ljust(48)
        rom[0x180:0x18E] = b"GM 00000000-00"
        rom[0x1F0:0x1F3] = b"J  " if region == "JP" else b"U  "
        return bytes(rom)
    if family == "NES":
        prg = _rnd(size or 0x8000, seed)
        chr_ = _rnd(0x2000, seed + 1)
        return b"NES\x1a" + bytes([len(prg) // 0x4000, len(chr_) // 0x2000, 0, 0x08]) + bytes(8) + prg + chr_
    if family == "PCE":
        return _rnd(size or 0x40000, seed)
    raise ValueError(family)


SAVE_SIZES = {"GBA": 0x8000, "GB": 0x2000, "NES": 0x2000, "SNES": 0x2000, "MD": 0x4000, "PCE": 0}


class MockCart:
    def __init__(self, family, rom, save=None, title=None, code=None, save_type="sram", options=None):
        self.family = family
        self.rom = rom
        self.save = bytearray(save if save is not None else b"\xff" * SAVE_SIZES[family])
        self.info = identify.identify(family, rom)
        if title:
            self.info["title"] = title
        if code:
            self.info["code"] = code
        self.save_type = save_type
        self.options = options or {}

    @classmethod
    def from_spec(cls, spec, base=Path(".")):
        fam = spec["family"]
        if "file" in spec:
            rom = (base / spec["file"]).read_bytes()
        else:
            rom = synth_rom(fam, spec.get("title", "RCLAN TEST"), spec.get("code", "RCLT"), spec.get("size"),
                            spec.get("seed", 1), spec.get("region", "JP"))
        save = (base / spec["save_file"]).read_bytes() if "save_file" in spec else None
        return cls(fam, rom, save, spec.get("title"), spec.get("code"), spec.get("save_type", "sram"))


class MockReader(CartridgeReader):
    name = "mock"
    capabilities = Capabilities(slots=2, hotplug_detect=True, poll_safe=True,
                                families=("GBA", "GB", "NES", "SNES", "MD", "PCE"),
                                save_write=("GBA", "GB", "NES", "SNES", "MD"))

    def __init__(self, slots=2, read_delay=0.0):
        self.slots = [None] * slots
        self.capabilities = Capabilities(**{**self.capabilities.__dict__, "slots": slots})
        self.read_delay = read_delay
        self.attached = True
        self.faults = set()     # "rom_unstable", "save_unstable", "write_verify", "io"
        self._lock = threading.RLock()
        self.write_log = []

    # ---- テスト / API 用の操作
    def insert(self, slot, cart):
        with self._lock:
            self.slots[slot] = cart

    def remove(self, slot):
        with self._lock:
            self.slots[slot] = None

    def load_config(self, path):
        path = Path(path)
        cfg = json.loads(path.read_text(encoding="utf-8"))
        for i, spec in enumerate(cfg.get("slots", [])):
            if spec and i < len(self.slots):
                self.insert(i, MockCart.from_spec(spec, path.parent))

    def _cart(self, slot):
        if not self.attached:
            raise DeviceError("モック装置が外されています")
        if "io" in self.faults:
            raise DeviceError("模擬 USB エラー")
        c = self.slots[slot] if 0 <= slot < len(self.slots) else None
        if c is None:
            raise DeviceError("カートリッジが挿さっていません")
        return c

    # ---- CartridgeReader
    def connected(self):
        return self.attached

    def device_info(self):
        return {"name": "モック装置", "connected": self.attached, "slots": len(self.slots), "mock": True}

    def poll(self):
        if not self.attached:
            return [SlotState(i, False) for i in range(len(self.slots))]
        return [SlotState(i, c is not None, c.family if c else "") for i, c in enumerate(self.slots)]

    def probe(self, slot, options=None):
        c = self._cart(slot)
        i = c.info
        return CartInfo(family=c.family, platform=i["platform"], title=i.get("title", ""), code=i.get("code", ""),
                        rom_size=len(c.rom), save_size=len(c.save), header_ok=i.get("header_ok"),
                        save_desc=f"{c.save_type} ({len(c.save)} バイト)" if c.save else "なし",
                        detail="モックのカートリッジ")

    def read_rom(self, slot, progress=None, options=None, cancel=None):
        c = self._cart(slot)
        total = len(c.rom)
        step = max(total // 16, 1)
        for o in range(0, total, step):
            if cancel and cancel():
                raise DeviceError("中止しました")
            if self.read_delay:
                time.sleep(self.read_delay / 16)
            if self.slots[slot] is not c:
                raise DeviceError("読み出し中にカートリッジが抜かれました")
            if progress:
                progress(min(o + step, total), total)
        if "rom_unstable" in self.faults:
            raise DeviceError("ROM を何度読んでも内容が一致しません。端子を掃除して挿し直してください。")
        return c.rom, {"crc32": "", "sha1": hashlib.sha1(c.rom).hexdigest().upper(), "verified": True}

    def read_save(self, slot, options=None):
        c = self._cart(slot)
        if "save_unstable" in self.faults:
            raise DeviceError("カートリッジのセーブを読むたびに内容が変わります。")
        return bytes(c.save), f"{c.save_type} ({len(c.save)} バイト)" if c.save else "なし"

    def write_save(self, slot, data, backup_dir, confirm, options=None):
        c = self._cart(slot)
        if not c.save:
            raise DeviceError("このカートリッジにはセーブ用メモリがありません")
        if len(data) != len(c.save):
            raise DeviceError(f"ファイルの大きさ ({len(data)}) がカートリッジのセーブ ({len(c.save)}) と合いません。書き込みは行っていません。")
        cur = bytes(c.save)
        backup_dir = Path(backup_dir)
        backup_dir.mkdir(parents=True, exist_ok=True)
        bak = backup_dir / f"device-backup-{time.strftime('%Y%m%d-%H%M%S')}-{int(time.time() * 1000) % 1000:03d}.sav"
        bak.write_bytes(cur)
        if cur == data:
            return {"written": False, "verified": True, "changed": 0, "backup": str(bak), "hardware_tested": False}
        changed = sum(1 for a, b in zip(cur, data) if a != b)
        if confirm and not confirm({"changed": changed, "backup": str(bak), "size": len(data), "tested": False}):
            raise DeviceError("書き込みを取り消しました (カートリッジは変更していません)")
        c.save[:] = data
        self.write_log.append((slot, len(data)))
        if "write_verify" in self.faults:
            c.save[:] = cur   # 照合に失敗した想定。本物のドライバと同じくバックアップへ戻す
            raise DeviceError(f"書き込みの照合に失敗したので、元のセーブに戻しました。バックアップは {bak} にあります。")
        return {"written": True, "verified": bytes(c.save) == data, "changed": changed, "backup": str(bak),
                "hardware_tested": False}
