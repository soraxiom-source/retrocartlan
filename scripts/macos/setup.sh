#!/bin/bash
# Mac でサーバーを動かす準備 (Python の仮想環境と依存ライブラリ)
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
[ -d .venv ] || python3 -m venv .venv
.venv/bin/pip install -q --upgrade pip
.venv/bin/pip install -q -r requirements-dev.txt
echo "準備ができました。scripts/macos/run_server.sh で起動します。"
