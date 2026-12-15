# THIRD_PARTY_NOTICES

RetroCart LAN 自身のコードは MIT ライセンスです。以下は利用・同梱・リンクする第三者のものです。

## リポジトリに同梱しているもの
| 名前 | 場所 | ライセンス | 出典 |
|---|---|---|---|
| cJSON 1.7.18 | third_party/cjson/ | MIT (Copyright (c) 2009-2017 Dave Gamble and cJSON contributors) | https://github.com/DaveGamble/cJSON |
| libretro.h (RetroArch v1.19.1) | third_party/libretro.h | MIT (libretro API ヘッダのみ。Copyright (C) 2010-2023 The RetroArch team) | https://github.com/libretro/RetroArch |
| braindump | third_party/braindump-upstream/ | GPL-3.0 | https://github.com/neobrain/braindump |
| NdsImageCreator | third_party/nds-reader-upstream/ | Apache-2.0 | https://github.com/saramibreak/NdsImageCreator |

## ビルド時にリンクするもの (Switch)
| 名前 | ライセンス | 備考 |
|---|---|---|
| libnx | ISC | devkitPro。任天堂の公式 SDK ではない |
| SDL2 / SDL2_ttf | zlib | devkitPro portlibs |
| FreeType | FreeType License (BSD 系) | SDL2_ttf が使用 |
| HarfBuzz | MIT | SDL2_ttf が使用 |
| zlib / libpng / bzip2 | zlib / libpng / BSD 系 | |

フォントは Switch 本体の共有フォントを実行時に読み込むため、同梱していません。

| libretro-common (必要な部分のみ) | MIT | 再生用 NRO にリンク。https://github.com/libretro/libretro-common |

## 再生用 NRO に静的リンクする libretro コア (ソースは同梱せず、ビルド時に取得)
| コア | 出力 | ライセンス | 商用利用 |
|---|---|---|---|
| mGBA (libretro/mgba) | rcl_mgba.nro | MPL-2.0 | 可 |
| Gambatte (libretro/gambatte-libretro) | rcl_gambatte.nro | GPL-2.0 | 可 (GPL の条件で) |
| FCEUmm (libretro/libretro-fceumm) | rcl_fceumm.nro | GPL-2.0 | 可 (GPL の条件で) |
| Nestopia UE (libretro/nestopia) | rcl_nestopia.nro | GPL-2.0 | 可 (GPL の条件で) |
| Snes9x (libretro/snes9x) | rcl_snes9x.nro | Snes9x License | **不可** (非商用のみ) |
| Genesis Plus GX (libretro/Genesis-Plus-GX) | rcl_gpgx.nro | 独自 (再配布物の販売・商用利用は不可) | **不可** |
| Beetle PCE Fast (libretro/beetle-pce-fast-libretro) | rcl_pce_fast.nro | GPL-2.0 | 可 (GPL の条件で) |
| Beetle SuperGrafx (libretro/beetle-supergrafx-libretro) | rcl_supergrafx.nro | GPL-2.0 | 可 (GPL の条件で) |

- GPL のコアをリンクした NRO を配る場合は、そのコアと RetroCart LAN のフロントエンド (MIT、GPL と両立) のソースを提供すること。
- Snes9x と Genesis Plus GX を組み込んだ NRO は **販売・有料配布・商用製品への同梱をしない**こと。技術記事の有料販売は、記事に NRO を含めなければ記事自体は問題になりにくいが、NRO を有料記事の特典にしてはいけない。
- RetroArch 本体 (GPL-3.0) のコードは使っていない。

## 実行時に取得するデータ (同梱しない)
| データ | 取得元 | 備考 |
|---|---|---|
| ソフトの正式名 (No-Intro DAT) | https://github.com/libretro/libretro-database (metadat/no-intro) | サーバーの data_dir/catalog/ に保存。DAT は No-Intro の成果物 |
| 日本語名など (localName) | https://github.com/unexpectedpanda/retool-clonelists-metadata (metadata、BSD-3-Clause) | No-Intro のデータベース由来。SFC・MD・PCE はほぼ揃うが、GB・GBC・GBA はごく一部 |
| パッケージ画像 | https://github.com/libretro-thumbnails (Named_Boxarts) | 各ゲーム会社の著作物。個人の表示用にだけ取得し、配布物には含めない。設定 `"catalog": false` で取得しない |

## サーバー (Python)
| 名前 | ライセンス |
|---|---|
| FastAPI | MIT |
| Uvicorn | BSD-3-Clause |
| PyUSB | BSD-3-Clause |
| libusb (libusb-package 同梱) | LGPL-2.1 |
| pyserial | BSD-3-Clause |
| python-zeroconf | LGPL-2.1 |

## レトロフリークの通信手順
- サーバーは retrofreak-app の `rfdump` (同じ作者による自作コード) を使います。`rfdump` の通信手順は、
  RetroFreakDumper v0.9.4.1 (根津王アシター氏作、ライセンス表記なし) の動作を解析して作ったものです。
- `rfdump/nes_mappers.py` は元ツールのマッパー用スクリプトを機械変換したもので、**元ツールの著作物を含む可能性が高い**ため、
  RetroCart LAN のリポジトリには含めていません (公開前の課題は docs/KNOWN_ISSUES.md)。
- 同じ通信を独自に実装した MIT ライセンスのプロジェクト RetroDumper (https://github.com/dlTOMlb/RetroDumper, Copyright (c) 2026 dlTOMlb) があり、
  公開版ではこちらの手順を参考にした実装へ置き換える案を検討中です。

## 商標・非公式であること
任天堂、ニンテンドースイッチ、ゲームボーイ、スーパーファミコン、ファミリーコンピュータは任天堂の商標です。
レトロフリークは株式会社サイバーガジェットの商標です。メガドライブはセガの、PCエンジンは KONAMI の商標です。
RetroCart LAN はこれらの会社とは関係のない非公式プロジェクトです。
