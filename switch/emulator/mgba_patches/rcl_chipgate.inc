/*
 * RetroCart LAN: バトルチップゲート (mGBA 0.10.5 の libretro.c の末尾に #include して一緒にビルドする)
 *
 * ロックマンエグゼ 4 / 4.5 (バトルチップゲート)、5 (プログレスチップゲート)、6 (ビーストリンクゲート) の
 * 通信ケーブルの先にゲートをつなぎ、Mac から送られたチップを挿す。
 * ゲートの通信は mGBA 本体の src/gba/extra/battlechip.c をそのまま使う (Qt 版の「BattleChip Gate」と同じ)。
 * 挿し直しも Qt 版と同じく、いったん抜いて (チップ番号 0) 10 フレーム後に挿す。
 */
#include <mgba/internal/gba/sio.h>
/* libretro ビルドは ENABLE_EXTRA がオフで battlechip.c が入らないので、ここで一緒にコンパイルする */
#include "../../gba/extra/battlechip.c"

static struct GBASIOBattlechipGate rclGate;
static int rclGateCountdown = -1;
static uint16_t rclGateNext;

static bool _rclGateAttached(struct GBA* gba) {
	return gba->sio.drivers.multiplayer == &rclGate.d;
}

/* flavor: 4 = バトルチップゲート, 5 = プログレスチップゲート, 6 = ビーストリンクゲート, 7 = 同 (北米版)。chip 0 は抜くだけ */
bool rcl_chipgate_insert(int flavor, uint16_t chip) {
	if (!core || core->platform(core) != mPLATFORM_GBA || flavor < GBA_FLAVOR_BATTLECHIP_GATE || flavor > GBA_FLAVOR_BEAST_LINK_GATE_US) {
		return false;
	}
	struct GBA* gba = core->board;
	if (!_rclGateAttached(gba)) {   /* 初めて、または e リーダーに付け替えられた後 */
		GBASIOBattlechipGateCreate(&rclGate);
		GBASIOSetDriver(&gba->sio, &rclGate.d, SIO_MULTI);
		GBASIOSetDriver(&gba->sio, &rclGate.d, SIO_NORMAL_32);
	}
	rclGate.flavor = flavor;
	rclGate.chipId = 0;
	rclGateNext = chip;
	rclGateCountdown = chip ? 10 : -1;
	return true;
}

/* 1 フレームごとに呼ぶ (挿し直しの待ち時間) */
void rcl_chipgate_frame(void) {
	if (rclGateCountdown > 0 && --rclGateCountdown == 0) {
		rclGate.chipId = rclGateNext;
		rclGateCountdown = -1;
	}
}

/* ゲートを外す */
void rcl_chipgate_remove(void) {
	if (!core || core->platform(core) != mPLATFORM_GBA) {
		return;
	}
	struct GBA* gba = core->board;
	if (gba->sio.drivers.multiplayer == &rclGate.d) {
		GBASIOSetDriver(&gba->sio, NULL, SIO_MULTI);
	}
	if (gba->sio.drivers.normal == &rclGate.d) {
		GBASIOSetDriver(&gba->sio, NULL, SIO_NORMAL_32);
	}
	rclGate.chipId = 0;
	rclGateCountdown = -1;
}

/* いま挿しているチップ番号 (0 = なし、-1 = ゲートをつないでいない) */
int rcl_chipgate_chip(void) {
	if (!core || core->platform(core) != mPLATFORM_GBA || !_rclGateAttached(core->board)) {
		return -1;
	}
	return rclGateCountdown > 0 ? 0 : rclGate.chipId;
}
