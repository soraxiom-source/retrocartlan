# API_SPECIFICATION — HTTP API v1

ベース: `http://<サーバー>:39380/api/v1`。家庭内 LAN (プライベートアドレス) からのみ。
`info` と `pair` 以外は `X-RCLAN-Token: <トークン>` (WebSocket は `?token=`)。
エラーは `{"error": "<識別子>", "message": "<日本語の説明>", "detail": {...}}`。

## 自動検出 (UDP)
ポート 39381 に `RCLAN_DISCOVER 1` を送る (ブロードキャスト可) → `{"service":"retrocartlan","name":…,"port":39380,"version":…,"api":1}`。
mDNS: `_retrocartlan._tcp.local.`

## 認証
| | |
|---|---|
| `GET /info` | サーバー名・バージョン・認証の要否 |
| `POST /pair` `{"pin":"123456","name":"Switch"}` | → `{"client_id","token"}`。PIN は 1 回で無効化、5 回失敗で 1 分停止 |
| `GET /clients` | ペアリング済み端末 |

## 装置とスロット
| | |
|---|---|
| `GET /status` | 装置・全スロット・キャッシュ・書き戻し設定 |
| `GET /platforms` | 対応機種とコア |
| `GET /slots` / `GET /slots/{n}` | `present, family, session, info{title,code,platform,rom_size…}, game{…}, lease` |
| `POST /slots/{n}/reload` | 手動の再読み込み |
| `POST /slots/{n}/prepare` `{"options":{"mapper":"4","quick_key":"GBA-…"}}` | ROM とセーブを読むジョブ → `{"id",…}`。`quick_key` は端末が同じ ROM を持っているとき: ヘッダと記録が一致すれば ROM 全体の読み込みを省く (GBA/GB/SNES/MD のみ。書き戻しの前には全部読んで照合) |
| `GET /jobs/{id}` | `state (running/done/error/cancelled), progress, message, result{game_key, session, platform, rom_sha256, save…}` |
| `POST /jobs/{id}/cancel` | |
| `GET /slots/{n}/rom?session=S` | ROM 本体。`X-RCLAN-SHA256`。セッションが違えば 409 `cart_changed` |
| `POST /slots/{n}/launch` `{"session":S,"core":"mgba"}` | 起動の受け付けと占有。→ `core, rom, save (使う世代), save_base_sha256, save_reason` |
| `POST /slots/{n}/heartbeat` `{"session":S}` | → `present, same_cart, cart_removed, same_game_present` |
| `POST /slots/{n}/release` `{"play_seconds":N}` | 終了。占有解除・ROM キャッシュ削除 |
| `POST /slots/{n}/writeback` | 下記 |

save_reason: `cart` (カートリッジのセーブ) / `continue_client` (前回 Switch のセーブで続き) / `cart_newer` (カートリッジ側が新しいのでそちら) / `none`

## 通常セーブ
| | |
|---|---|
| `GET /games` / `GET /games/{key}` | ゲームの記録 (プレイ時間・最終プレイ・未書き戻しか) |
| `GET /games/{key}/saves` | 世代一覧 (`source: cart/client`, `base_sha256`, `synced_to_cart`, `original`, `loaded_state`) |
| `GET /games/{key}/saves/{id}` | 本体。`X-RCLAN-SHA256` |
| `POST /games/{key}/saves` | 本文 = セーブ。`X-RCLAN-Base`, `X-RCLAN-Parent`, `X-RCLAN-SHA256`, (任意) `X-RCLAN-Loaded-State`。親より新しい世代が別端末から来ていれば 409 `conflict` (`?force=1` で別世代として保存) |
| `POST /games/{key}/saves/{id}/restore` | 過去の世代を次の起動に使う (カートリッジには書かない) |
| `POST /games/{key}/launch` | ROM 一覧からの起動 (カートリッジ無し)。使うセーブを返す |
| `POST /games/register` `{"platform","rom_sha256","rom_size","title"}` | 手動で置いた ROM をゲームとして登録 (おまけ) |
| `POST /games/{key}/playtime` `{"seconds":N}` | |

## 3DS LLリーダー
| | |
|---|---|
| `PUT /readers/rom` | ROM本体をストリーム受信。`X-RCLAN-Platform: NDS/3DS`, `X-RCLAN-Title`, 任意の`X-RCLAN-SHA256`。受信上限8 GiB（設定可） |
| `GET /games/{key}/rom` | リーダーから受信済みのROM。サーバー再起動後も利用できる |
| `POST /games/{key}/launch-host` | MacのAzaharまたはmelonDSで受信済みROMを起動 |

### 書き戻し `POST /slots/{n}/writeback`
`{"game_key","save_id","confirm":false,"first_time_ok","untested_ok","state_origin_ok","stale_ok"}`
1. `confirm:false` で安全確認だけ (dry run) → `{"dry_run":true,"changed":バイト数}`
2. 確認が必要なら 409 と識別子: `confirm_first_time` / `confirm_untested` / `confirm_state_origin` / `stale`。利用者に説明して、対応するフラグを付けて送り直す
3. 拒否 (403): `writeback_disabled` / `untested_platform` / `unsupported`。409: `need_reverify` (ROM の照合ができていない), `size_mismatch`, `no_cart`
4. `confirm:true` → 書き込み → `{"written","verified","changed","backup"}`

## ステートセーブ
| | |
|---|---|
| `GET /games/{key}/states?rom_sha256=&core=&core_version=&state_format=` | 一覧 (`compatible` 付き) |
| `GET/PUT/DELETE /games/{key}/states/{slot}` | slot = `auto` / `quick` / `1`〜`99`。PUT はヘッダ `X-RCLAN-Meta` に JSON (docs/SAVESTATE_SPECIFICATION.md) |
| `PATCH /games/{key}/states/{slot}` `{"name"}` | 名前の変更 |
| `GET/PUT /games/{key}/states/{slot}/screenshot` | PNG |

## イベント `WS /events?token=`
`hello, device, cart_inserted, cart_removed, cart_changed, cart_info, progress, job, launch, release, writeback_start, writeback_end`

## モック装置のときだけ
`POST /mock/slots/{n}/insert` (カートリッジ定義)、`/mock/slots/{n}/remove`、`/mock/faults` `{"faults":["rom_unstable","save_unstable","write_verify","io"]}`、`/mock/attached`
