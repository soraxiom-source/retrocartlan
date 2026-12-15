# SUPPORTED_PLATFORMS — 対応状況

レトロフリーク公式の対応 11 機種 (https://www.cybergadget.co.jp/retrofreak/ 「1台で11機種に対応」、2026-11-26 確認)。
NES は別売の NES カートリッジコンバーター、マークIII / SG-1000 / ゲームギアはギアコンバーターが必要 (今回の対象外。rfdump は SMS/GG の読み出し手順を持つ)。

凡例: ✅ 実機で確認済み / 🧪 模擬データ・モックで確認 / ⬜ 未確認 / ― 対象外

| 機種 | 系統 | USB 読み出し (rfdump) | 書き戻し (rfdump) | Switch コア | RetroCart LAN 全経路 |
|---|---|---|---|---|---|
| ゲームボーイアドバンス | GBA | ✅ (吸い出しアプリで) | ✅ Flash 1M / 🧪 SRAM・EEPROM | mGBA | ⬜ (最初の実機検証対象) |
| ゲームボーイ | GB | ✅ | ✅ MBC1・MBC3 | Gambatte / mGBA | ⬜ |
| ゲームボーイカラー | GB | ✅ | ✅ MBC3 | Gambatte / mGBA | ⬜ |
| ファミリーコンピュータ | NES | 🧪 (マッパー番号の指定が必要) | 🧪 25 マッパー | FCEUmm / Nestopia | ⬜ |
| スーパーファミコン | SNES | 🧪 | 🧪 | Snes9x | ⬜ |
| SNES | SNES | 🧪 (SFC と共通) | 🧪 | Snes9x | ⬜ |
| メガドライブ | MD | 🧪 | 🧪 | Genesis Plus GX | ⬜ |
| GENESIS | MD | 🧪 (MD と共通) | 🧪 | Genesis Plus GX | ⬜ |
| PCエンジン | PCE | 🧪 | ― (セーブ用メモリ無し) | Beetle PCE Fast | ⬜ |
| TurboGrafx-16 | PCE | 🧪 (ビット順を自動補正) | ― | Beetle PCE Fast | ⬜ |
| PCエンジン スーパーグラフィックス | PCE | 🧪 (HuCARD として) | ― | Beetle SuperGrafx | ⬜ |
| ニンテンドーDS | NDS | 🧪 (3DS LL用DS Reader) | ― | melonDS（未同梱） | ⬜ |
| ニンテンドー3DS | 3DS | 🧪 (3DS LL用Reader) | ― | MacのAzahar | ⬜ |

- 書き戻しの初期設定: GBA・GB・GBC だけ許可対象 (`write_verified`)。他は `allow_untested` を有効にし、さらに確認画面を通したときだけ
- 判定: GB/GBC は CGB フラグ、SFC/SNES はヘッダの国コード、MD/GENESIS は地域文字列、TG16 はビット順、SGX は `server/cartridges/sgx_titles.json` (ROM の SHA-256 → タイトル) か起動時の手動指定
- Switch コアの提供状況: いずれも libretro に libnx (Switch) 向けビルドがあり、RetroArch for Switch で使われているもの。RetroCart LAN 用に 8 つともビルド・リンク済み (2026-11-26、コミットは switch/cores/VERSIONS.txt)。Switch 上での起動は未確認
- 「RetroCart LAN 全経路」はレトロフリーク → サーバー → Switch で起動 → セーブ → 書き戻し まで。すべて未確認
