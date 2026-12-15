"""
サーバーの設定。data_dir/settings.json があればそれで上書きする。

data_dir の既定:
  macOS / Linux とも ~/.retrocartlan (環境変数 RCLAN_DATA で変更。Raspberry Pi では /var/lib/retrocartlan を想定)
"""

import copy
import json
import os
from pathlib import Path

VERSION = "0.1.0"
API_VERSION = 1

DEFAULTS = {
    "server_name": "RetroCart LAN",
    "http_host": "0.0.0.0",
    "http_port": 39380,
    "discovery_port": 39381,
    "device": {"type": "retrofreak", "options": {}},
    "poll_interval": 2.0,            # カートリッジの抜き差しを確かめる間隔 (秒)
    "lease_timeout": 90.0,           # この秒数ハートビートが無ければ、プレイ中の端末の占有を解く
    "auth": {"required": True},
    "lan_only": True,                # 家庭内 LAN (プライベートアドレス) 以外からの接続を拒否する
    "cache": {
        "ram_limit_mb": 48,          # これを超える ROM は一時ファイルに置く (Pi Zero 2 W の RAM 512MB を考慮)
        "drop_after_game": True,     # ゲーム終了後に ROM キャッシュを消す
    },
    "reader": {"max_rom_bytes": 8 * 1024 * 1024 * 1024},
    "host_launch": {"azahar": "", "melonds": ""},
    "writeback": {
        "enabled": False,            # 初期状態ではカートリッジへの書き戻しを無効にする
        "allow_untested": False,     # 実機で書き戻しを確認していない機種への書き込みを許可する
    },
    "saves": {"keep_generations": 30},
    # 仮想 e リーダーで送れるカード (2112 バイトの .bin) を置いたフォルダ。サブフォルダも見る
    "ecards": {"dirs": [str(Path.home() / "Desktop/RetroFreak-Dumps")]},
    "mdns": True,
}


def _merge(a, b):
    for k, v in b.items():
        if isinstance(v, dict) and isinstance(a.get(k), dict):
            _merge(a[k], v)
        else:
            a[k] = v
    return a


class Config:
    def __init__(self, data_dir=None, overrides=None):
        self.data_dir = Path(data_dir or os.environ.get("RCLAN_DATA") or Path.home() / ".retrocartlan")
        self.data_dir.mkdir(parents=True, exist_ok=True)
        self.values = copy.deepcopy(DEFAULTS)
        f = self.data_dir / "settings.json"
        if f.exists():
            _merge(self.values, json.loads(f.read_text(encoding="utf-8")))
        if overrides:
            _merge(self.values, overrides)

    def __getitem__(self, k):
        return self.values[k]

    def get(self, *path, default=None):
        v = self.values
        for p in path:
            if not isinstance(v, dict) or p not in v:
                return default
            v = v[p]
        return v

    def save(self):
        (self.data_dir / "settings.json").write_text(json.dumps(self.values, ensure_ascii=False, indent=2), encoding="utf-8")

    @property
    def tmp_dir(self):
        # Raspberry Pi では RCLAN_TMP=/run/retrocartlan (RAM 上) にして SD カードに ROM を書かない
        d = Path(os.environ["RCLAN_TMP"]) if os.environ.get("RCLAN_TMP") else self.data_dir / "tmp"
        d.mkdir(exist_ok=True)
        return d

    @property
    def games_dir(self):
        d = self.data_dir / "games"
        d.mkdir(exist_ok=True)
        return d
