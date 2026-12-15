#!/bin/bash
# libretro コアを Switch (libnx) 用の静的ライブラリとしてビルドし、switch/cores/ に置く。
# ソースは third_party/cores-src/ に取得する (リポジトリには含めない。ライセンスは THIRD_PARTY_NOTICES.md)。
#   scripts/switch/build_cores.sh            8 コアすべて
#   scripts/switch/build_cores.sh mgba       指定したコアだけ
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/third_party/cores-src"
OUT="$ROOT/switch/cores"
mkdir -p "$SRC" "$OUT"
export DOCKER_CONFIG="${DOCKER_CONFIG:-$ROOT/.docker-public}"
[ -z "$DOCKER_HOST" ] && [ -S "$HOME/.docker/run/docker.sock" ] && export DOCKER_HOST="unix://$HOME/.docker/run/docker.sock"
mkdir -p "$DOCKER_CONFIG"; [ -f "$DOCKER_CONFIG/config.json" ] || echo '{"auths":{}}' > "$DOCKER_CONFIG/config.json"

# 名前 | リポジトリ | ビルドするフォルダ | make の引数 | できるファイル
CORES="
mgba|https://github.com/mgba-emu/mgba.git@0.10.5|.|CMAKE|build-nx/mgba_libretro.a
gambatte|https://github.com/libretro/gambatte-libretro.git|.||gambatte_libretro_libnx.a
fceumm|https://github.com/libretro/libretro-fceumm.git|.|-f Makefile.libretro|fceumm_libretro_libnx.a
nestopia|https://github.com/libretro/nestopia.git|libretro||nestopia_libretro_libnx.a
snes9x|https://github.com/libretro/snes9x.git|libretro||snes9x_libretro_libnx.a
genesis_plus_gx|https://github.com/libretro/Genesis-Plus-GX.git|.|-f Makefile.libretro|genesis_plus_gx_libretro_libnx.a
mednafen_pce_fast|https://github.com/libretro/beetle-pce-fast-libretro.git|.||mednafen_pce_fast_libretro_libnx.a
mednafen_supergrafx|https://github.com/libretro/beetle-supergrafx-libretro.git|.||mednafen_supergrafx_libretro_libnx.a
melonds|https://github.com/libretro/melonDS.git|.|HAVE_OPENGL=0|melonds_libretro_libnx.a
"
want="$*"
echo "$CORES" | while IFS='|' read -r name repo dir args lib; do
  [ -z "$name" ] && continue
  if [ -n "$want" ] && ! echo " $want " | grep -q " $name "; then continue; fi
  d="$SRC/$name"
  branch=""; case "$repo" in *@*) branch="--branch ${repo##*@}"; d="$SRC/$name-${repo##*@}"; repo="${repo%@*}";; esac
  [ -d "$d/.git" ] || git clone --depth 1 $branch "$repo" "$d"
  echo "== $name ($(git -C "$d" rev-parse --short HEAD))"
  if [ "$args" = CMAKE ]; then
    # mGBA は安定版 0.10.5 を使う。開発版 (0.11) はファミコンミニなどで音がおかしい (低音だけになる、2026-11-26 実測)。
    # 0.10.5 の CMake は libretro を共有ライブラリでしか作らないので、静的ライブラリに書き換えてビルドする
    docker run --rm -v "$d":/core -v "$ROOT/switch/emulator/mgba_patches":/patches -w /core devkitpro/devkita64 bash -c "
      sed -i 's/add_library(\${BINARY_NAME}_libretro SHARED/add_library(\${BINARY_NAME}_libretro STATIC/' CMakeLists.txt &&
      cp /patches/rcl_ereader.inc /patches/rcl_chipgate.inc src/platform/libretro/ &&
      (grep -q rcl_ereader.inc src/platform/libretro/libretro.c || echo '#include \"rcl_ereader.inc\"' >> src/platform/libretro/libretro.c) &&
      (grep -q rcl_chipgate.inc src/platform/libretro/libretro.c || echo '#include \"rcl_chipgate.inc\"' >> src/platform/libretro/libretro.c) &&
      cmake -B build-nx -DCMAKE_TOOLCHAIN_FILE=src/platform/switch/CMakeToolchain.txt -DBUILD_LIBRETRO=ON \
        -DLIBRETRO_STATIC=ON -DLIBRETRO_SUFFIX=_libnx -DBUILD_QT=OFF -DBUILD_SDL=OFF -DBUILD_GL=OFF -DBUILD_GLES2=OFF \
        -DBUILD_GLES3=OFF -DUSE_EPOXY=OFF -DUSE_DISCORD_RPC=OFF -DUSE_SQLITE3=OFF -DUSE_LIBZIP=OFF -DUSE_MINIZIP=OFF \
        -DUSE_LZMA=OFF -DUSE_FFMPEG=OFF -DUSE_PNG=OFF -DUSE_ZLIB=OFF -DUSE_ELF=OFF -DUSE_LUA=OFF -DUSE_JSON_C=OFF \
        -DCMAKE_BUILD_TYPE=Release >/core/build.log 2>&1 &&
      cmake --build build-nx --target mgba_libretro -j\$(nproc) >>/core/build.log 2>&1 || (tail -30 /core/build.log; exit 1)"
  else
    docker run --rm -v "$d":/core -w "/core/$dir" devkitpro/devkita64 \
      bash -c "make $args platform=libnx -j\$(nproc) >/core/build.log 2>&1 || (tail -30 /core/build.log; exit 1)"
  fi
  if [ "$args" = CMAKE ]; then cp "$d/$lib" "$OUT/${name}_libretro_libnx.a"; else cp "$d/$dir/$lib" "$OUT/${name}_libretro_libnx.a"; fi
  git -C "$d" log -1 --format="$name %H %cs" >> "$OUT/VERSIONS.txt"
  echo "   -> switch/cores/${name}_libretro_libnx.a"
done

# 静的リンク用の libretro-common (コアが前提にしている共通ライブラリ)
"$(dirname "$0")/build_retro_common.sh"
