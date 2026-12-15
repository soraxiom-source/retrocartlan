#!/bin/bash
# ビルドした NRO を SD カードの配置どおりに並べる → dist/sd/ と dist/RetroCartLAN-sd.zip
# 使い方: SD カードのルートに dist/sd/ の中身 (switch フォルダ) をそのままコピーする
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$ROOT/dist/sd/switch/retrocartlan"
rm -rf "$ROOT/dist/sd"
mkdir -p "$OUT/cores"
cp "$ROOT/switch/build/RetroCartLAN.nro" "$OUT/"
for f in "$ROOT"/switch/build/cores/rcl_*.nro; do
  [ "$(basename "$f")" = rcl_testcore.nro ] && continue
  cp "$f" "$OUT/cores/"
done
cp "$ROOT/THIRD_PARTY_NOTICES.md" "$OUT/"
cp "$ROOT/switch/cores/VERSIONS.txt" "$OUT/cores/" 2>/dev/null || true
(cd "$ROOT/dist/sd" && rm -f ../RetroCartLAN-sd.zip && zip -qr ../RetroCartLAN-sd.zip switch)
ls -la "$OUT" "$OUT/cores"
