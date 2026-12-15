#!/bin/bash
# レトロフリークの通信部分 (retrofreak-app の rfdump) を third_party/rfdump にコピーする。
# Raspberry Pi へ持っていくときなど、retrofreak-app が同じ場所に無い環境で使う。
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${1:-$HOME/Desktop/claude/retrofreak-app}"
mkdir -p "$ROOT/third_party/rfdump/rfdump"
cp "$SRC/rfdump/__init__.py" "$SRC/rfdump/core.py" "$SRC/rfdump/nes_mappers.py" "$ROOT/third_party/rfdump/rfdump/"
echo "コピーしました: $ROOT/third_party/rfdump"
