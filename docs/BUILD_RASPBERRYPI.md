# BUILD_RASPBERRYPI — Raspberry Pi Zero 2 W への移植

**未実施** (Mac での動作確認の後に行う)。準備済みのもの:

| 項目 | ファイル |
|---|---|
| インストール | `sudo scripts/raspberrypi/install.sh` (/opt/retrocartlan、専用ユーザー retrocartlan) |
| USB のアクセス権 | `scripts/raspberrypi/99-retrocartlan.rules` (f00d:1337 を retrocartlan グループに) |
| 自動起動 | `scripts/raspberrypi/retrocartlan.service` (systemd、MemoryMax=300M) |
| 一時 ROM | `RCLAN_TMP=/run/retrocartlan` (RAM 上。SD カードに ROM を書かない) |
| データ | `RCLAN_DATA=/var/lib/retrocartlan` |

手順 (予定):
1. Raspberry Pi OS Lite 64bit を書き込み、Wi-Fi を設定
2. Mac で `scripts/fetch_rfdump.sh` → RetroCartLAN フォルダごと Pi にコピー
3. `sudo scripts/raspberrypi/install.sh`
4. ペアリング番号: `journalctl -u retrocartlan | grep PIN`
5. レトロフリークのアダプターを USB (OTG ケーブル) でつなぐ。Linux では `/dev/ttyACM0` (pyserial) で通信する見込み

メモリ: ROM は `cache.ram_limit_mb` (既定 48MB) までは RAM、それより大きいもの (存在しない) は /run の一時ファイル。
GBA 最大 32MB でも Pi Zero 2 W (512MB) で収まる見込み。実測は移植時に TEST_REPORT へ。
