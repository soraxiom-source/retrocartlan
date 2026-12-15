# SAVESTATE_SPECIFICATION — ステートセーブ (どこでもセーブ)

## スロット
| 名前 | 用途 |
|---|---|
| `1`〜`20` | 手動 (ゲーム内メニュー「どこでもセーブ」)。名前を付けられる。サーバーは `1`〜`99` を受け付ける |
| `quick` | ZL+ZR+X のクイックセーブ |
| `auto` | 自動保存 (ゲーム終了時、HOME で離れるとき、一定時間ごと (1/3/5/10 分/無効)、カートリッジ抜去時)。手動スロットとは別 |

## ファイル (Switch: `sdmc:/retrocartlan/states/<game_key>/`、サーバー: `games/<game_key>/states/`)
- `<slot>.state` … `retro_serialize()` の出力そのまま
- `<slot>.json` … メタデータ
- `<slot>.png` … 保存時のスクリーンショット (原寸)
- `<slot>.thumb` … メニュー用の縮小画像 (Switch のみ。先頭 4 バイト幅・高さ + RGB)

## メタデータ
```json
{"slot":"3","name":"ボス前","rom_sha256":"…","emulator":"RetroCartLAN","core":"mgba","core_version":"0.10.3",
 "state_format":"libretro-1","created":"2026-11-26T15:00:00","play_seconds":3600,
 "save_base_sha256":"…","sram_sha256":"…"}
```
必須: `rom_sha256, emulator, core, core_version, state_format` (サーバーは欠けていれば 400)。

## 互換性
`rom_sha256`・`core`・`core_version`・`state_format` がすべて一致するものだけ読み込む。違えば理由を表示して読み込まない。

## 通常セーブとの関係
- ステートはカートリッジに**書かない** (API も別)
- ステートの中にはゲーム内セーブ (SRAM) も入っているコアが多い。ロードの前後で SRAM が変わったら
  `loaded_state` を記録し、そのあと送ったセーブに印を付ける → 書き戻し時に `confirm_state_origin` で確認
- 新しい通常セーブがカートリッジにあるのに古いステートを読んだ場合も、上の印と `stale` 確認の 2 段で上書きを防ぐ

## 保存先
設定「ステートセーブの保存先」: SD カード (既定) / サーバー。サーバーの場合、起動前にサーバーから SD へ取得し、終了後に変更したスロットを送る。
