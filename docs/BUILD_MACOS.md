# BUILD_MACOS — Mac でサーバーを動かす

確認環境: macOS (Apple Silicon M2)、Python 3.9 (Xcode 付属)。

```bash
cd ~/Desktop/claude/RetroCartLAN
scripts/macos/setup.sh          # .venv を作って依存ライブラリを入れる
scripts/macos/run_server.sh     # レトロフリークで起動
```
- レトロフリークの通信部分は `~/Desktop/claude/retrofreak-app` の rfdump を使う (別の場所なら `RFDUMP_PATH=…` か `scripts/fetch_rfdump.sh`)
- libusb は libusb-package に入っているものを使うので、Homebrew は不要
- データの場所: `~/.retrocartlan/` (セーブ・ステート・設定 `settings.json`・ペアリング済み端末 `clients.json`)
- 初回は macOS のファイアウォールが「受け付けますか」と聞くので許可する (ポート 39380/TCP、39381/UDP)

## モック装置で試す (実機なし)
```bash
scripts/macos/run_server.sh --device mock --mock-config server/devices/mock/carts.example.json
```
`carts.example.json` の `file` に公開 Homebrew ROM のパスを書くと、Switch で実際に遊べる。

## テスト
```bash
.venv/bin/python -m pytest server/tests -q          # サーバー
make -C switch/tests && (cd /tmp && ~/Desktop/claude/RetroCartLAN/switch/tests/host_test 127.0.0.1 39390)
# ↑ Switch の通信部品を Mac で。先に --device mock --no-auth --port 39390 でサーバーを起動しておく
```

## 書き戻しを有効にする
`~/.retrocartlan/settings.json`:
```json
{"writeback": {"enabled": true, "allow_untested": false}}
```
