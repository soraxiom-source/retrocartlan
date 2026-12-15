"""
将来の装置: GBA 実機 + 通信ケーブル + Pico W (まだ実装していない)。

構想:
  Pico W から GBA にマルチブートで小さな吸い出しプログラムを送り (gba-link / pkvault-link で実績あり)、
  GBA が自分のカートリッジ (ROM / セーブ) を通信ケーブル経由で Pico W に送る。Pico W は Wi-Fi で
  サーバーに転送する。GBA 本体がカートリッジを読むので、レトロフリークが無くても GBA / GB カートリッジに対応できる。

ここでは CartridgeReader を継承した枠だけを用意し、どのメソッドも NotSupported を返す。
実装するときは devices/registry.py の "gbalink" を有効にする。
"""

from ..base import Capabilities, CartridgeReader, NotSupported


class GbaLinkReader(CartridgeReader):
    name = "gbalink"
    capabilities = Capabilities(slots=1, families=("GBA", "GB"))

    def __init__(self, host=None):
        self.host = host

    def connected(self):
        return False

    def device_info(self):
        return {"name": "GBA + Pico W (未実装)", "connected": False}

    def poll(self):
        raise NotSupported("GBA + Pico W はまだ実装していません")

    def probe(self, slot, options=None):
        raise NotSupported("GBA + Pico W はまだ実装していません")
