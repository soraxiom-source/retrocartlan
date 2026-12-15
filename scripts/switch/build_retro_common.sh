#!/bin/bash
# libnx 向けの libretro コアは「フロントエンド (RetroArch) が libretro-common を持っている」前提で作られるので、
# RetroCart LAN の再生用 NRO 用に libretro-common の必要な部分を静的ライブラリにする → switch/cores/libretro_common.a
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/third_party/cores-src/libretro-common"
[ -d "$SRC/.git" ] || git clone --depth 1 https://github.com/libretro/libretro-common.git "$SRC"
export DOCKER_CONFIG="${DOCKER_CONFIG:-$ROOT/.docker-public}"
mkdir -p "$DOCKER_CONFIG"; [ -f "$DOCKER_CONFIG/config.json" ] || echo '{"auths":{}}' > "$DOCKER_CONFIG/config.json"
FILES="compat/compat_strl.c compat/compat_posix_string.c compat/compat_strcasestr.c compat/fopen_utf8.c
encodings/encoding_utf.c encodings/encoding_crc32.c encodings/encoding_deflate.c
file/file_path.c file/file_path_io.c file/retro_dirent.c lists/string_list.c lists/dir_list.c
streams/file_stream.c streams/file_stream_transforms.c streams/memory_stream.c streams/trans_stream.c
streams/trans_stream_pipe.c streams/trans_stream_zlib.c string/stdstring.c vfs/vfs_implementation.c
time/rtime.c memmap/memalign.c hash/lrc_hash.c"
docker run --rm -v "$SRC":/lc -v "$ROOT/switch/cores":/out -w /lc devkitpro/devkita64 bash -c "
  set -e; rm -rf /tmp/o; mkdir -p /tmp/o
  for f in $(echo $FILES); do
    [ -f \$f ] || { echo \"skip \$f\"; continue; }
    /opt/devkitpro/devkitA64/bin/aarch64-none-elf-gcc -O2 -ffunction-sections -fdata-sections \
      -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE -D__SWITCH__ -DSWITCH -DHAVE_LIBNX -DHAVE_ZLIB \
      -Iinclude -I/opt/devkitpro/libnx/include -I/opt/devkitpro/portlibs/switch/include \
      -c \$f -o /tmp/o/\$(echo \$f | tr / _ | sed 's/\.c\$/.o/') || echo \"FAILED \$f\"
  done
  rm -f /out/libretro_common.a
  /opt/devkitpro/devkitA64/bin/aarch64-none-elf-ar rcs /out/libretro_common.a /tmp/o/*.o
  echo built \$(ls /tmp/o | wc -l) objects"
git -C "$SRC" log -1 --format="libretro-common %H %cs" >> "$ROOT/switch/cores/VERSIONS.txt"
