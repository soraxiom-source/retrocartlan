"""
ゲームのメモリを読み取って表示・編集する機能 (メモリビューア)。

3 層に分けている:
  adapters/  つなぎ先。どれも「アドレスを指定して N バイト読む・書く」にそろえる
             rclmem     … RCL-MEM プロトコル (Mac 版 mGBA の Lua スクリプト、将来は Switch の player.c)
             sysbotbase … Switch のゲーム (CFW + sys-botbase)
  games/     ゲームごとの定義。生のメモリを「ポケモン 1 匹分」などの表示用データに直す
  service.py 定期的に読み、変化を WebSocket で流す。書き換えは設定で有効にしたときだけ

プロトコルは docs/MEMORY_VIEWER.md。
"""
