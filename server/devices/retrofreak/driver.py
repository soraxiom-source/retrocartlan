"""
レトロフリークのカートリッジアダプター (USB f00d:1337) のドライバ。

USB の通信手順そのものは、実機で読み出し・書き戻しを確認済みの吸い出しアプリ
retrofreak-app の rfdump/core.py をそのまま使う (コピーして書き換えない)。
ここで新しい USB コマンドを足してはいけない。rfdump が送るのは、元ツール RetroFreakDumper と同じコマンドだけ。

rfdump の場所は次の順に探す:
  1. 環境変数 RFDUMP_PATH
  2. RetroCartLAN/third_party/rfdump (scripts/fetch_rfdump.sh でコピーしたもの)
  3. ~/Desktop/claude/retrofreak-app
"""

import contextlib
import os
import sys
import tempfile
import threading
from pathlib import Path

from ..base import Capabilities, CartInfo, CartridgeReader, DeviceError, NotSupported, SlotState

ROOT = Path(__file__).resolve().parents[3]


def load_rfdump():
    cands = [os.environ.get("RFDUMP_PATH"), ROOT / "third_party" / "rfdump", Path.home() / "Desktop/claude/retrofreak-app"]
    for c in cands:
        if c and (Path(c) / "rfdump" / "core.py").exists():
            if str(c) not in sys.path:
                sys.path.insert(0, str(c))
            from rfdump import core
            return core
    raise DeviceError("rfdump (retrofreak-app) が見つかりません。RFDUMP_PATH を設定するか scripts/fetch_rfdump.sh を実行してください。")


# rfdump のカートリッジ種別 → ハード系統
FAMILY = {1: "SNES", 2: "MD", 3: "NES", 5: "GB", 6: "GBA", 8: "PCE"}


class _Rep:
    """rfdump の Reporter。ログはサーバーのログへ、進捗はコールバックへ流す。"""

    def __init__(self, core, log=None, progress=None, cancel=None):
        self._base = core.Reporter
        self.logs = []
        self._log, self._progress, self._cancel = log, progress, cancel

    def log(self, msg):
        self.logs.append(msg)
        if self._log:
            self._log(msg)

    def progress(self, done, total, label=""):
        if self._progress:
            self._progress(done, total)

    def info(self, info):
        pass

    def cancelled(self):
        return bool(self._cancel and self._cancel())

    def check(self):
        if self.cancelled():
            raise DeviceError("中止しました")


class RetroFreakReader(CartridgeReader):
    name = "retrofreak"
    capabilities = Capabilities(
        slots=1, hotplug_detect=False, poll_safe=True,
        families=("GBA", "GB", "NES", "SNES", "MD", "PCE"),
        save_write=("GBA", "GB", "NES", "SNES", "MD"),
        rtc=(),   # GB MBC3 / GBA の RTC はアダプターの読み書きコマンドが無いため扱えない (エミュレーター側で保持)
    )

    def __init__(self, port=None, force_usb=False, transport_factory=None, log=None):
        self.core = load_rfdump()
        self.port, self.force_usb = port, force_usb
        self.transport_factory = transport_factory   # テスト用: 模擬アダプターを返す関数
        self.log = log
        self._lock = threading.RLock()
        self._last_ok = False
        self._ids = None

    # rfdump は毎回 open_transport() で装置を開き、終わると閉じる。テストのときだけ差し替える。
    @contextlib.contextmanager
    def _session(self):
        with self._lock:
            if self.transport_factory is None:
                yield
                return
            orig = self.core.open_transport
            self.core.open_transport = lambda *a, **k: self.transport_factory()
            try:
                yield
            finally:
                self.core.open_transport = orig

    def _rep(self, progress=None, cancel=None):
        return _Rep(self.core, self.log, progress, cancel)

    def connected(self):
        return self._last_ok

    def device_info(self):
        d = {"name": "RetroFreak カートリッジアダプター", "usb": "f00d:1337", "connected": self._last_ok}
        if self._ids:
            d.update(build=self._ids[0], product_id=self._ids[1])
        return d

    def poll(self):
        """コマンド 0x04 / 0x01 / 0x06 (元ツールが接続確認で送るもの) だけを送る。カートリッジは読まない。"""
        c = self.core
        with self._session():
            try:
                t = c.open_transport(self.port, self.force_usb, self._rep())
            except Exception:
                self._last_ok = False
                return [SlotState(0, False)]
            try:
                ad = c.Adapter(t)
                ad.t.drop()
                ad.command04(0)
                self._ids = ad.command01()
                ad.cart_type()
                cart = ad.cart_type()
                self._last_ok = True
            except Exception:
                self._last_ok = False
                return [SlotState(0, False)]
            finally:
                t.close()
        fam = FAMILY.get(cart)
        return [SlotState(0, fam is not None, fam or "", cart)]

    def probe(self, slot, options=None):
        with self._session():
            try:
                p = self.core.probe(self.port, self.force_usb, self._rep())
            except self.core.AdapterError as e:
                raise DeviceError(str(e))
        fam = FAMILY.get(p.get("cart"))
        if not fam:
            raise DeviceError("カートリッジが認識されていません")
        info = CartInfo(family=fam, platform=p.get("system", ""), title=p.get("title", ""),
                        code=p.get("code", ""), header_ok=p.get("header_ok"), detail=p.get("detail", ""))
        if fam == "GB":
            info.rom_size = p.get("rom_size", 0)
            info.save_size = 0x200 if p.get("mapper") == "mbc2" else p.get("ram_size", 0)
            info.extra["mapper"] = p.get("mapper")
        if fam == "SNES":
            info.extra["mapper"] = p.get("mapper")
        if fam == "PCE":
            info.title = ""
        if fam == "MD" and not info.code and info.detail:
            info.code = info.detail.split("  ")[0].strip()   # ヘッダのシリアル (例: GM T-48073 -00)
        return info

    def _opts(self, out_dir, rom, save, options):
        o = options or {}
        c = self.core
        return c.DumpOptions(
            out_dir=Path(out_dir), rom=rom, save=save, verify=o.get("verify", True),
            save_type=o.get("save_type"), size_mb=o.get("size_mb"), port=self.port, force_usb=self.force_usb,
            mapper=o.get("mapper"), size_kb=o.get("size_kb"), save_kb=o.get("save_kb"),
            nes_prg_kb=o.get("nes_prg_kb"), nes_chr_kb=o.get("nes_chr_kb"), nes_mirroring=o.get("nes_mirroring", "H"),
        )

    def _dump(self, rom, save, progress, options, cancel=None):
        """rfdump.dump はファイルに書き出すので、非公開の一時フォルダに出してすぐ読み込んで消す。"""
        with tempfile.TemporaryDirectory(prefix="rclan-") as td, self._session():
            try:
                res = self.core.dump(self._opts(td, rom, save, options), self._rep(progress, cancel))
            except (self.core.AdapterError, self.core.Cancelled) as e:
                raise DeviceError(str(e) or "中止しました")
            files = {Path(f).suffix: Path(f).read_bytes() for f in res.files}
        return res, files

    def read_rom(self, slot, progress=None, options=None, cancel=None):
        res, files = self._dump(True, False, progress, options, cancel)
        if res.verified is False:
            raise DeviceError("ROM を何度読んでも内容が一致しません。端子を掃除して挿し直してください。")
        roms = [v for k, v in files.items() if k not in (".sav", ".srm")]
        if not roms:
            raise DeviceError("ROM を読み出せませんでした")
        return roms[0], {"crc32": res.crc32, "sha1": res.sha1, "verified": res.verified,
                         "checksum_ok": res.checksum_ok, "system": res.system, "title": res.title}

    def save_options(self, family, rom):
        """ROM からセーブの読み方を決める。GBA は種別を渡さないと rfdump が ROM 全体を読み直してしまう。"""
        if family == "GBA":
            st = self.core.detect_save_type(rom)
            # ファミコンミニ (ゲームコードが F で始まる) は 4Kbit EEPROM。64Kbit の読み方だとずれた内容が返る (2026-11-26 実機)
            if st == "eeprom64k" and rom[0xAC:0xAD] == b"F":
                st = "eeprom4k"
            return {"save_type": st} if st else {"no_save": True}
        return {}

    def read_save(self, slot, options=None):
        res, files = self._dump(False, True, None, options)
        for ext in (".sav", ".srm"):
            if ext in files:
                return files[ext], res.save_desc
        return b"", res.save_desc or "なし"

    def write_save(self, slot, data, backup_dir, confirm, options=None):
        o = options or {}
        c = self.core
        with tempfile.TemporaryDirectory(prefix="rclan-w-") as td, self._session():
            src = Path(td) / "upload.sav"
            src.write_bytes(data)
            w = c.WriteOptions(sav_path=src, backup_dir=Path(backup_dir), port=self.port, force_usb=self.force_usb,
                               save_type=o.get("save_type"), save_kb=o.get("save_kb"), mapper=o.get("mapper"),
                               nes_prg_kb=o.get("nes_prg_kb"))
            rep = self._rep()
            try:
                r = c.write_save(w, rep, confirm)
            except c.Cancelled:
                raise DeviceError("書き込みを取り消しました (カートリッジは変更していません)")
            except c.AdapterError as e:
                raise DeviceError(str(e))
        return {"system": r.system, "title": r.title, "save_desc": r.save_desc, "backup": str(r.backup) if r.backup else None,
                "written": r.written, "verified": r.verified, "changed": r.changed, "log": rep.logs[-30:],
                "hardware_tested": r.system in c.WRITE_TESTED}
