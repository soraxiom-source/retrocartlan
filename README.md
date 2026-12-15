# RetroCart LAN

レトロフリークのカートリッジアダプターに**実物のカートリッジ**を挿すと、家の Wi-Fi 経由で Nintendo Switch からそのゲームを起動して遊べるシステムです。
Switch に「ネットワークでつながった外付けカートリッジスロット」を足すことを目指しています。ROM を集めたり保存したりするツールではありません。

> 任天堂・サイバーガジェットとは関係のない**非公式プロジェクト**です。自分で持っている、適法に使えるカートリッジだけで使ってください。
> 市販ソフトの ROM・BIOS・暗号鍵は同梱しません。CFW の導入機能や、技術的保護手段を回避する機能はありません。

```
実物のカートリッジ → レトロフリークのアダプター → USB → Mac (将来は Raspberry Pi Zero 2 W)
                                                      ↓ Wi-Fi (家庭内 LAN のみ)
                                               Nintendo Switch (CFW 導入済み) でエミュレーション
```

## いまの状態 (2026-11-27)
| 部分 | 状態 |
|---|---|
| サーバー (Mac) | 実装済み。モック装置と USB 模擬装置でテスト 43 件が通過。**レトロフリーク実機ではまだ動かしていない** |
| Switch ランチャー `RetroCartLAN.nro` | ビルド済み。通信部分は Mac 上でサーバーと通して確認。**Switch 実機ではまだ動かしていない** |
| Switch 再生用 `rcl_<core>.nro` | 8 コア (mGBA / Gambatte / FCEUmm / Nestopia / Snes9x / Genesis Plus GX / Beetle PCE Fast / Beetle SuperGrafx) をビルド済み。**Switch 実機ではまだ動かしていない** |
| GBA 実機検証 | これから (docs/TEST_REPORT.md の手順) |
| 3DS LLリーダー | DS用`.nds`と3DS用`.3dsx`をビルド済み。Mac受信とSwitch導線はテスト済み。**3DS LL実機では未検証** |

機種ごとの状態は [docs/SUPPORTED_PLATFORMS.md](docs/SUPPORTED_PLATFORMS.md)。実機で確かめていないものを「動作確認済み」とは書いていません。

## 使い方の流れ
1. Mac でサーバーを起動 (`scripts/macos/setup.sh` → `scripts/macos/run_server.sh`)。ペアリング番号 (6 桁) が表示される
2. `scripts/switch/make_sd.sh` で作った `dist/sd/switch` を SD カードのルートにコピー ([docs/INSTALL_GUIDE.md](docs/INSTALL_GUIDE.md))
3. hbmenu から RetroCart LAN を起動 → サーバーを選び、ペアリング番号を入力
4. カートリッジを挿すとタイトルが出る → **A で起動**
5. ゲーム中は **ZL+ZR** でメニュー (どこでもセーブ・ロード・巻き戻し・倍速・画面設定・終了 など)
   - ZL+ZR+X: クイックセーブ / ZL+ZR+Y: クイックロード / ZL+ZR+L (押し続ける): 巻き戻し / ZL+ZR+R: 早送り
6. 終了すると RetroCart LAN に戻り、セーブがサーバーに送られる。ROM は Switch に残り、次からは読み込みを省く (R で ROM 一覧)
   - おまけ: 自分で吸い出した ROM を SD の `retrocartlan/import/` に置くと ROM 一覧に取り込める
7. カートリッジへの書き戻しは、初期状態では**無効**。サーバーで有効にしたうえで、Switch の「セーブ管理」から確認しながら行う

## フォルダ
| 場所 | 内容 |
|---|---|
| `server/` | カートリッジサーバー (Python 3 + FastAPI)。`devices/` に装置ドライバ (retrofreak / mock / gbalink) |
| `switch/source/launcher/` | ランチャー NRO |
| `switch/emulator/` | 再生用 NRO (自作 libretro フロントエンド) と確認用コア |
| `switch/source/common/` | Switch とテスト用 Mac で共通の部品 (HTTP、SHA-256、設定、UI) |
| `protocol/` | サーバーとクライアントの取り決め (自動検出、launch.json) |
| `scripts/` | macOS / Raspberry Pi / Switch 用のスクリプト |
| `docs/` | 設計・仕様・手順・テスト結果・技術記事の下書き |

## ドキュメント
[DESIGN](docs/DESIGN.md) / [ARCHITECTURE](docs/ARCHITECTURE.md) / [USB_PROTOCOL](docs/USB_PROTOCOL.md) / [API_SPECIFICATION](docs/API_SPECIFICATION.md) /
[SUPPORTED_PLATFORMS](docs/SUPPORTED_PLATFORMS.md) / [SAVE_FORMATS](docs/SAVE_FORMATS.md) / [SAVESTATE_SPECIFICATION](docs/SAVESTATE_SPECIFICATION.md) /
[BUILD_MACOS](docs/BUILD_MACOS.md) / [BUILD_SWITCH](docs/BUILD_SWITCH.md) / [BUILD_RASPBERRYPI](docs/BUILD_RASPBERRYPI.md) /
[INSTALL_GUIDE](docs/INSTALL_GUIDE.md) / [USER_GUIDE](docs/USER_GUIDE.md) / [TEST_REPORT](docs/TEST_REPORT.md) / [KNOWN_ISSUES](docs/KNOWN_ISSUES.md) /
[DEVELOPMENT_LOG](docs/DEVELOPMENT_LOG.md) / [TECHNICAL_ARTICLE](docs/TECHNICAL_ARTICLE.md) / [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES.md)

3DS LLをDS/3DSカートリーダーにする手順は [DS_3DS_READER](docs/DS_3DS_READER.md)。

## ライセンス
RetroCart LAN のコードは MIT。再生用 NRO にはコアのライセンスがかかり、Snes9x と Genesis Plus GX は**非商用のみ**です ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md))。
