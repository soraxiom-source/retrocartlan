# MEMORY_VIEWER — メモリビューア

ゲームのメモリをリアルタイムに読み、Mac のブラウザに表示する (設定すれば書き換えもできる)。
自分で持っているゲームを、オフラインで観察・編集するためのもの。オンライン対戦では使わない。

## 構成
```
つなぎ先 (server/memory/adapters)      ゲーム定義 (server/memory/games)     画面
  rclmem     Mac 版 mGBA の Lua      →   pokemon_gen3 (エメラルドなど)   →  /memory
             (将来 Switch の player.c)                                      WebSocket で更新
  sysbotbase Switch のゲーム (CFW)    →   (SV などはこれから)
```
`server/memory/service.py` が 0.25 秒ごとに読み、変化があれば `memory_snapshot` を流す。

## Mac 版 mGBA で試す
1. mGBA 0.10 以降でゲームを起動する
2. 「ツール」→「スクリプト」を開き、`scripts/mgba/rcl_memory.lua` を読み込む (127.0.0.1:39390 で待つ)
3. サーバーを起動し、`http://localhost:39380/memory` を開く。ペアリング番号を入れて「接続」

書き換えたいときは `~/.retrocartlan/settings.json` に次を足して、サーバーを起動し直す。
表の下線のついた数字をクリックすると書き換えられる。セーブする前に、ステートセーブで戻れるようにしておくこと。
```json
{"memory": {"write_enabled": true}}
```

## RCL-MEM プロトコル v1
TCP、1 行 1 命令、ASCII、改行区切り。アドレスはゲーム機のバス上のアドレス。
| 送る | 返る |
|---|---|
| `HELLO` | `OK rclmem 1 <system> <game_code> <title>` |
| `R <addr hex> <len>` | `OK <data hex>` (len は 262144 まで) |
| `W <addr hex> <data hex>` | `OK` |
| 失敗 | `ERR <理由>` |

Switch の `player.c` にも同じ命令を話すスレッドを足せば、サーバー側は何も変えずに RetroCart LAN で動かしているゲームが見られる。

## ポケモン 第 3 世代
- 手持ち: EWRAM を探して、チェックサムが合うポケモンが並ぶ場所を見つける。エメラルドは手持ちの数が 3 バイト前にあるので、それで確かめる
- 戦闘の相手: 手持ちの 600 バイト後 (エメラルド)
- 位置: IWRAM で SaveBlock1/2 へのポインタの組を探す。SaveBlock2 のトレーナー ID が手持ちの親 ID と一致するものを使う
- 表示: ニックネーム、レベル、性格、色違い、個体値・努力値・実数値、技 (番号)、持ち物 (番号)、マップ番号と座標
- 第 3 世代はフィールドにポケモンが見えないので、「近くのポケモン」は戦闘の相手として出る
- ファイアレッド・リーフグリーン・ルビー・サファイアの位置関係は海外版の解析からの推定で、未確認

## まだやっていないこと
- 実機の mGBA での確認 (テストは偽の mGBA で行っている)
- 技・持ち物・マップの名前 (今は番号)
- Switch の `player.c` 側の RCL-MEM 実装
- SV などの Switch ゲームの定義 (sys-botbase のつなぎ先だけある。実機未確認)
