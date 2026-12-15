#!/bin/bash
# Raspberry Pi OS (Bookworm 以降, 64bit 推奨) に RetroCart LAN サーバーを入れる。
# 実行: sudo scripts/raspberrypi/install.sh
# ※ Raspberry Pi Zero 2 W の実機ではまだ試していません (Mac での確認後に実施予定)。
set -e
[ "$(id -u)" = 0 ] || { echo "sudo で実行してください"; exit 1; }
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
apt-get update
apt-get install -y python3-venv python3-pip libusb-1.0-0
id retrocartlan >/dev/null 2>&1 || useradd --system --home /var/lib/retrocartlan --create-home retrocartlan
mkdir -p /opt/retrocartlan /var/lib/retrocartlan
rsync -a --delete --exclude .venv --exclude switch/build --exclude third_party/cores-src "$ROOT"/ /opt/retrocartlan/
[ -d /opt/retrocartlan/third_party/rfdump ] || echo "※ third_party/rfdump がありません。Mac で scripts/fetch_rfdump.sh を実行してからコピーしてください。"
python3 -m venv /opt/retrocartlan/.venv
/opt/retrocartlan/.venv/bin/pip install -q -r /opt/retrocartlan/requirements.txt
install -m 644 "$ROOT/scripts/raspberrypi/99-retrocartlan.rules" /etc/udev/rules.d/
udevadm control --reload-rules && udevadm trigger
install -m 644 "$ROOT/scripts/raspberrypi/retrocartlan.service" /etc/systemd/system/
chown -R retrocartlan:retrocartlan /var/lib/retrocartlan
systemctl daemon-reload
systemctl enable --now retrocartlan
echo "起動しました。ペアリング番号: journalctl -u retrocartlan | grep PIN"
