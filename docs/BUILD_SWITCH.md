# BUILD_SWITCH — Switch 用 NRO のビルド

devkitPro の公式 Docker イメージ `devkitpro/devkita64` を使う (devkitA64 15.2.0 / libnx / SDL2 / SDL2_ttf)。

```bash
cd ~/Desktop/claude/RetroCartLAN
scripts/switch/build.sh launcher        # → switch/build/RetroCartLAN.nro
scripts/switch/build.sh testcore        # → switch/build/cores/rcl_testcore.nro (動作確認用の自作コア)
scripts/switch/build_cores.sh           # libretro コア 8 つを取得してビルド → switch/cores/*.a
scripts/switch/build.sh                 # ランチャーと、ビルド済みコアの再生用 NRO をすべて
scripts/switch/build_cores.sh mgba && scripts/switch/build.sh player CORE=mgba   # mGBA だけ
```
- Docker Desktop の認証ヘルパー (`credsStore: desktop`) が止まって `docker pull` が進まないことがあったため、
  スクリプトは公開イメージ用に空の `DOCKER_CONFIG` (`.docker-public/`) を使う
- `build_cores.sh` は GitHub の libretro リポジトリを `third_party/cores-src/` に取得し、各コアの `platform=libnx` で静的ライブラリを作る。
  取得したコミットは `switch/cores/VERSIONS.txt` に残る (ステートの互換性確認に使うコアのバージョンにも関係する)
- mGBA は**安定版 0.10.5** を使う。開発版 (libretro/mgba の 0.11 系) はファミコンミニで音が低音だけになる不具合があった (Mac で同じ ROM を両方の版で鳴らし、音の帯域を比べて確認)。0.10.5 の CMake は libretro を共有ライブラリでしか作らないので、静的ライブラリに書き換えてビルドする
- libnx 向けのコアは libretro-common を含まずにビルドされる (RetroArch 側にある前提) ため、`build_retro_common.sh` で
  libretro-common の必要な部分を `switch/cores/libretro_common.a` にまとめ、再生用 NRO にリンクする
- `scripts/switch/make_sd.sh` で SD カード用の配置 (`dist/sd/`、`dist/RetroCartLAN-sd.zip`) を作る
- 出来上がり: `switch/build/RetroCartLAN.nro` と `switch/build/cores/rcl_*.nro`
