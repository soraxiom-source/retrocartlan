# ARCHITECTURE — 構成

## サーバー (server/)
```
api/app.py         HTTP / WebSocket (FastAPI)。認証、LAN 限定、エラーを JSON に
service.py         中心部分: 定期確認・セッション・ジョブ・占有 (lease)・書き戻しの安全確認
devices/base.py    装置の共通インターフェース CartridgeReader (poll / probe / read_rom / read_save / write_save)
devices/retrofreak レトロフリーク (rfdump を呼ぶ)
devices/mock       モック (合成 ROM / Homebrew ROM、抜き差しや故障を API で起こせる)
devices/gbalink    GBA + 通信ケーブル + Pico W (枠だけ。将来)
platforms/         対応機種とコアの定義 (系統 family で海外版を共通化)
cartridges/        ROM ヘッダからの機種・タイトル判定 (GB/GBC、SFC/SNES、MD/GENESIS、PCE/TG16/SGX)
cache/             ROM の RAM キャッシュ (大きいものだけ 0600 の一時ファイル)
saves/             通常セーブの世代管理 (原本は消さない、原子的な書き込み)
savestates/        ステートセーブ (メタデータ付き)
discovery.py       UDP ブロードキャスト応答 + mDNS
auth.py            PIN ペアリングとトークン
```
スレッド: 定期確認 1 本 (装置を使用中なら飛ばす)、ジョブごとに 1 本。装置の呼び出しは `dev_lock` で 1 つずつ。

## Switch (switch/)
```
source/launcher/main.c   ランチャー: 接続 → 一覧 → 起動 → (戻ってきたら) 同期。設定・セーブ管理・書き戻し
emulator/player.c        再生用: libretro フロントエンド (映像・音・入力・メニュー・ステート・巻き戻し・ハートビート)
emulator/testcore/       動作確認用の自作コア
source/common/           http / rclan (API) / sha256 / fsutil / settings / launch / ui / png
```
SD カードの配置:
```
sdmc:/switch/retrocartlan/RetroCartLAN.nro
sdmc:/switch/retrocartlan/cores/rcl_mgba.nro …
sdmc:/retrocartlan/settings.json server.json launch.json log.txt
sdmc:/retrocartlan/tmp/game.gba            一時 ROM (ゲーム終了後に消す)
sdmc:/retrocartlan/saves/<game_key>/       通常セーブ (未送信分もここに残る)
sdmc:/retrocartlan/states/<game_key>/      ステートセーブ (<slot>.state/.json/.png/.thumb)
sdmc:/retrocartlan/screenshots/
```

## 3DS LLリーダー

`third_party/nds-reader-upstream/`のDSモードクライアントがDSカートをSD上の受け渡しディレクトリへ読む。`third_party/braindump-upstream/`の3DSクライアントは、それをMacへ送信するか、対象の3DSタイトルをCXIにして送信する。詳細は`docs/DS_3DS_READER.md`。

## 拡張
- 新しい装置: `CartridgeReader` を継承し `devices/registry.py` に登録 (Sanni Cart Reader、N64 Pico、DS/3DS 実機など)
- 新しいクライアント (3DS / PC / スマホ): HTTP API と UDP 検出だけで作れる。Switch 固有の取り決めは launch.json だけ
- Raspberry Pi: OS 依存は `config.tmp_dir` (RCLAN_TMP) と USB のアクセス権 (udev) だけ。Mac 専用の機能は使っていない
