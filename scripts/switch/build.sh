#!/bin/bash
# Switch 用 NRO を Docker (devkitpro/devkita64) でビルドする。
#   scripts/switch/build.sh             ランチャーと、cores/ にあるコアの再生用 NRO をすべて
#   scripts/switch/build.sh launcher    ランチャーだけ
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
# Docker Desktopの現在のcontext/socketをそのまま使う。DOCKER_CONFIGを差し替えると
# desktop-linux contextが見えなくなり /var/run/docker.sock へ誤接続する。
docker run --rm -v "$ROOT":/src -w /src/switch devkitpro/devkita64 make "${@:-all}"
ls -la "$ROOT/switch/build/"*.nro "$ROOT/switch/build/cores/" 2>/dev/null || true
