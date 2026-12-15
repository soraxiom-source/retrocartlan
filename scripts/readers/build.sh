#!/bin/bash
# 3DS LL用の3DS/DSカートリーダーをDockerでビルドする。
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
IMAGE="${DEVKITARM_IMAGE:-devkitpro/devkitarm}"

docker run --rm -v "$ROOT":/src -w /src/third_party/braindump-upstream "$IMAGE" make clean all
docker run --rm -v "$ROOT":/src -w /src/third_party/nds-reader-upstream "$IMAGE" make clean all
mkdir -p "$ROOT/dist/readers"
cp "$ROOT/third_party/braindump-upstream/braindump-upstream.3dsx" "$ROOT/dist/readers/RetroCartLAN-Reader.3dsx"
cp "$ROOT/third_party/nds-reader-upstream/nds-reader-upstream.nds" "$ROOT/dist/readers/RetroCartLAN-DS-Reader.nds"
cp "$ROOT/scripts/readers/server.cfg.example" "$ROOT/dist/readers/server.cfg.example"
ls -lh "$ROOT/dist/readers"
