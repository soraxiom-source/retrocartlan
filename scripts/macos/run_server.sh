#!/bin/bash
# Mac でサーバーを起動する。レトロフリークのアダプターを USB でつないでおく。
#   scripts/macos/run_server.sh            レトロフリークを使う
#   scripts/macos/run_server.sh --device mock --mock-config server/devices/mock/carts.example.json
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"
exec .venv/bin/python -m server "$@"
