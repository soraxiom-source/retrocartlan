"""
RetroCart LAN サーバーの起動。

  python -m server                         # レトロフリークを使う
  python -m server --device mock --mock-config server/devices/mock/carts.example.json
"""

import argparse
import logging
import signal
import sys

from .auth import Auth
from .config import VERSION, Config
from .devices import registry
from .discovery import DiscoveryResponder, local_ip
from .service import CartService


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python -m server", description="RetroCart LAN カートリッジサーバー")
    ap.add_argument("--data", help="データの置き場所 (既定 ~/.retrocartlan)")
    ap.add_argument("--device", choices=registry.KINDS, help="装置の種類 (既定は設定ファイル、無ければ retrofreak)")
    ap.add_argument("--mock-config", help="モック装置に挿すカートリッジの定義 (JSON)")
    ap.add_argument("--port", type=int)
    ap.add_argument("--host")
    ap.add_argument("--no-auth", action="store_true", help="認証を使わない (テスト用)")
    ap.add_argument("--no-mdns", action="store_true")
    ap.add_argument("--update-catalog", action="store_true", help="11 機種分の名前の一覧を取得し直して終わる")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if a.verbose else logging.INFO, format="%(asctime)s %(levelname)s %(message)s")

    over = {}
    if a.device:
        over["device"] = {"type": a.device, "options": {}}
    if a.port:
        over["http_port"] = a.port
    if a.host:
        over["http_host"] = a.host
    if a.no_auth:
        over["auth"] = {"required": False}
    cfg = Config(a.data, over)

    kind = cfg.get("device", "type")
    opts = dict(cfg.get("device", "options", default={}))
    dev = registry.create(kind, **opts)
    mock = dev if kind == "mock" else None
    if mock and a.mock_config:
        mock.load_config(a.mock_config)

    svc = CartService(cfg, dev)
    if a.update_catalog:
        for r in svc.catalog.update_all(force=True):
            print(f"  {r['system']} ({r['kind']}): {r['count']} 件")
        return 0
    if cfg.get("catalog", default=True):
        svc.catalog.update_all_async()   # 名前の一覧が無いか古ければ、裏でまとめて取得する
    auth = Auth(cfg.data_dir, cfg.get("auth", "required", default=True))
    from .api.app import create_app
    app = create_app(svc, auth, cfg, mock=mock)

    svc.start()
    disc = DiscoveryResponder(cfg["server_name"], cfg["http_port"], cfg["discovery_port"])
    try:
        disc.start(mdns=cfg.get("mdns", default=True) and not a.no_mdns)
    except OSError as e:
        logging.warning("自動検出 (UDP %d) を開始できませんでした: %s", cfg["discovery_port"], e)

    ip = local_ip()
    print(f"\nRetroCart LAN サーバー v{VERSION}  装置: {kind}")
    print(f"  Switch から接続する IP アドレス: {ip}  ポート {cfg['http_port']}")
    if auth.required:
        print(f"  ペアリング番号 (PIN): {auth.pin}   (http://localhost:{cfg['http_port']}/ でも確認できます)")
    print(f"  書き戻し: {'有効' if cfg.get('writeback', 'enabled') else '無効 (初期設定)'}\n")

    import uvicorn
    server = uvicorn.Server(uvicorn.Config(app, host=cfg["http_host"], port=cfg["http_port"], log_level="warning"))

    def shutdown(*_):
        server.should_exit = True
    signal.signal(signal.SIGTERM, shutdown)
    try:
        server.run()
    finally:
        disc.stop()
        svc.stop()   # ROM キャッシュと一時ファイルを消す
        print("一時 ROM を消去して終了しました")
    return 0


if __name__ == "__main__":
    sys.exit(main())
