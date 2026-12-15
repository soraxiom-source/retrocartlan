"""
カートリッジ読み取り装置の共通インターフェース。

レトロフリーク専用の構造にしないため、サーバー本体はこのクラスだけを見る。
新しい装置 (GBA+Pico W、Sanni Cart Reader、自作リーダーなど) はこれを継承して devices/<名前>/ に置き、
devices/registry.py に登録する。
"""

from dataclasses import dataclass, field


class DeviceError(Exception):
    pass


class NotSupported(DeviceError):
    pass


@dataclass
class SlotState:
    """1 つの差し込み口の状態。present=False ならカートリッジ無し。"""
    slot: int
    present: bool
    family: str = ""          # GBA / GB / NES / SNES / MD / PCE (装置から分かる範囲)
    raw_type: int = None      # 装置固有の種別番号 (デバッグ用)


@dataclass
class CartInfo:
    """ヘッダから分かる情報 (ROM 全体を読まずに取れる範囲)"""
    family: str
    platform: str = ""
    title: str = ""
    code: str = ""
    rom_size: int = 0         # ヘッダから推定できるときだけ。0 は不明
    save_desc: str = ""
    save_size: int = 0
    header_ok: bool = None
    detail: str = ""
    extra: dict = field(default_factory=dict)


@dataclass
class Capabilities:
    slots: int = 1
    hotplug_detect: bool = False      # 抜き差しを装置が直接知らせる (False なら定期確認で検出)
    poll_safe: bool = True            # 種別の問い合わせを定期的に送ってよい
    families: tuple = ()
    save_write: tuple = ()            # 書き戻しに対応している系統 (実機確認の有無とは別)
    rtc: tuple = ()


class CartridgeReader:
    """装置ドライバの基底クラス。メソッドはサーバー側でロックを取ってから呼ぶ (同時に呼ばれない)。"""

    name = "base"
    capabilities = Capabilities()

    def open(self):
        """装置を使えるようにする。見つからなければ DeviceError。"""

    def close(self):
        pass

    def connected(self) -> bool:
        raise NotImplementedError

    def device_info(self) -> dict:
        return {"name": self.name}

    def poll(self) -> list:
        """各スロットの SlotState を返す。カートリッジを読まない、軽い問い合わせだけを行う。"""
        raise NotImplementedError

    def probe(self, slot: int, options: dict = None) -> CartInfo:
        """ヘッダを読む。"""
        raise NotImplementedError

    def read_rom(self, slot: int, progress=None, options: dict = None, cancel=None):
        """ROM 全体を読む (2 回読んで一致を確認するのはドライバの責任)。progress(done, total)
        戻り値: (rom: bytes, meta: dict)"""
        raise NotImplementedError

    def read_save(self, slot: int, options: dict = None):
        """セーブを読む (2 回読んで一致を確認する)。戻り値: (data: bytes, desc: str)。セーブが無いソフトは b""。"""
        raise NotImplementedError

    def write_save(self, slot: int, data: bytes, backup_dir, confirm, options: dict = None) -> dict:
        """セーブを書き戻す。ドライバはバックアップ → 書き込み → 読み直し照合まで行い、結果を dict で返す。
        confirm(summary) -> bool が False なら何も書かない。"""
        raise NotSupported("この装置はセーブの書き戻しに対応していません")
