# DEVELOPMENT_LOG — 開発記録

## 2026-11-26
### 調べたこと
- RetroDumper (dlTOMlb, MIT): Windows/macOS 用のレトロフリーク吸い出し。CDC 仮想シリアル 115200bps、20 バイトの要求、0x2F で SFC 起動、
  macOS ではシリアルポートが作られないので IOKit で直接バルク転送 → retrofreak-app (libusb 直結) と同じ結論
- RetroFreakDumper (根津王アシター氏): Windows、.NET。ライセンス表記なし
- NXStation (Apache-2.0): Borealis 製の Switch 用フロントエンド。RetroArch のコア NRO を `envSetNextLoad(core, "core \"rom\"")` で起動
- RetroArch platform_switch.c: 起動引数は NRO パスだけ扱い、終了後の戻り先を指定する仕組みは無い → 専用 NRO へ戻れない
- Snes9x と Genesis Plus GX は非商用ライセンス
- レトロフリーク公式: 11 機種 (FC, SFC, SNES, GB, GBC, GBA, MD, GENESIS, PCE, TG16, SGX)、NES は別売コンバーター

### 決めたこと (DESIGN.md)
自作 libretro フロントエンド + コアごとの NRO、rfdump の再利用、カートリッジ セッション、base SHA-256 による古いセーブの上書き防止

### 作ったもの
サーバー一式、ランチャー NRO、再生用 NRO、動作確認用コア、テスト、ドキュメント

### 起きた問題と解決
| 問題 | 解決 |
|---|---|
| `docker pull` が何も出力せず止まる | Docker Desktop の認証ヘルパー (`credsStore: desktop`) が応答しない。空の `DOCKER_CONFIG` で公開イメージを取得 |
| `g++ -x c` で C のファイルが C++ としてコンパイルされた | C は gcc でオブジェクトにし、リンクだけ g++ (C++ のコア用) |
| mGBA に Makefile.libretro が無い | 2026 年に CMake へ移行していた。Switch のツールチェーンで `BUILD_LIBRETRO` / `LIBRETRO_STATIC` |
| 7 コアのリンクで libretro-common の関数 (filestream_*, strlcpy_retro__ など) が未定義 | libnx 向け静的ビルドはフロントエンドが持つ前提。libretro-common を別にビルドしてリンク |
| ファミコンミニのマリオの音が「重低音だけ・割れる」 | Linux のコンテナで mGBA を画面なしで動かし、30 秒の音を録音して FFT で比較。開発版は 200Hz 以下が 55〜66%、0.10.5 は 1〜4kHz が中心。mGBA を 0.10.5 に戻した |
| ファミコンミニの映像・音が乱れる (1 回目) | セーブを 64Kbit EEPROM として読み、ずれた 8KB を渡していた。ゲームコードが F のものは 4Kbit で読む |
| 巻き戻しで落ちる / メモリ不足と出る | libnx は起動時にヒープをまとめて取るので OS の空きメモリ表示は使えない。実際に確保して、予備も取れる大きさにする |
| ジョブ完了イベントで `emit() got multiple values for 'kind'` | イベントの引数名の衝突。`job=` にまとめた |

### 実測値
- テスト用 GBA ROM (256KB) の取得・照合: Mac 上のモックで一瞬 (実機の読み出し速度は retrofreak-app で GBA 32KB ずつ、実測は実機検証で記録する)
- RetroCartLAN.nro 8.4MB (SDL2 + フォント処理を含む)

### 今後
GBA 実機検証、本物のコアのビルド、Raspberry Pi 移植、rfdump の置き換え (公開準備)、パッケージ画像
