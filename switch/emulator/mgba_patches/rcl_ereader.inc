/*
 * RetroCart LAN: 仮想 e リーダー (mGBA 0.10.5 の libretro.c の末尾に #include して一緒にビルドする)
 *
 * 通信ケーブルの先に「e リーダーを挿したもう 1 台の GBA (子機)」がいるように見せ、
 * スーパーマリオアドバンス4 などにカード (2112 バイトの .bin) を送る。
 * 手順は 4-e (Mattie Behrens, MIT) の link.c と同じで、1 回の通信ごとに 4-e の send() 1 回に当たる。
 * 作りは mGBA のバトルチップゲート (src/gba/extra/battlechip.c) にならった。
 */
#include <mgba/internal/gba/sio.h>
#include <mgba/internal/gba/io.h>

enum {
	RCL_EREADER_IDLE = 0, RCL_EREADER_WAITING, RCL_EREADER_SENDING, RCL_EREADER_DONE, RCL_EREADER_ERROR
};

enum {
	EREQ_HS1 = 0xFBFB,
	EREQ_DEMO = 0xECEC, EREQ_POWERUP = 0xEDED, EREQ_LEVEL = 0xEEEE,
	EREQ_READY_DEMO = 0xEFEF, EREQ_READY_POWERUP = 0xF0F0, EREQ_READY_LEVEL = 0xFAFA,
	EREQ_GAME_ANIM = 0xF3F3, EREQ_ER_ANIM = 0xF2F2, EREQ_ER_READY = 0xF1F1,
	EREQ_SEND_READY = 0xF9F9, EREQ_RECV_READY = 0xFEFE,
	EREQ_SEND_START = 0xFDFD, EREQ_SEND_END = 0xFCFC,
	EREQ_OK = 0xF5F5, EREQ_ERROR = 0xF4F4,
};

#define RCL_CARD_SIZE 2112
#define RCL_CARD_HEADER 0x72

struct RclEreader {
	struct GBASIODriver d;
	struct mTimingEvent event;
	uint8_t card[RCL_CARD_SIZE];
	uint16_t pending;   /* 次の通信で子機が返す値 (4-e の REG_SIOMLT_SEND) */
	int step;
	int pos;            /* データを送った語数 */
	uint32_t checksum;
	uint16_t request;
	int status;
	int waits;
	uint16_t hs2, hs3;  /* ゲームコード (例 AX4J) の前半・後半。4-e は北米版 (AX4E) 用に 0x5841 / 0x4534 で固定 */
};

static struct RclEreader rclEreader;

/* 1 回の通信が終わったところ。cmd は親 (ゲーム) が送った値 */
static void _rclEreaderStep(struct RclEreader* e, uint16_t cmd) {
	static const int words = (RCL_CARD_SIZE - RCL_CARD_HEADER) / 2;
	switch (e->step) {
	case 0: e->pending = EREQ_HS1; if (cmd == EREQ_HS1) e->step = 1; break;
	case 1: e->pending = e->hs2; if (cmd == e->hs2) e->step = 2; break;
	case 2: e->pending = e->hs3; if (cmd == e->hs3) { e->step = 3; e->status = RCL_EREADER_SENDING; } break;
	case 3: /* ゲームが何のカードを求めているか */
		e->pending = e->hs3;
		if (cmd != e->hs3) {
			e->request = cmd;
			if (cmd != EREQ_DEMO && cmd != EREQ_POWERUP && cmd != EREQ_LEVEL) {
				e->status = RCL_EREADER_ERROR;
				e->step = 99;
			} else {
				e->step = 4;
			}
		}
		break;
	case 4: e->pending = EREQ_GAME_ANIM; if (cmd == EREQ_ER_ANIM) e->step = 5; break;
	case 5: e->pending = EREQ_ER_ANIM; e->step = 6; break;
	case 6: {
		uint16_t want = e->request == EREQ_DEMO ? EREQ_READY_DEMO : e->request == EREQ_POWERUP ? EREQ_READY_POWERUP : EREQ_READY_LEVEL;
		e->pending = EREQ_ER_READY;
		if (cmd == want) e->step = 7;
		break;
	}
	case 7: e->pending = EREQ_SEND_READY; if (cmd == EREQ_RECV_READY) e->step = 8; break;
	case 8: e->pending = EREQ_SEND_START; e->pos = 0; e->checksum = 0; e->step = 9; break;
	case 9: {
		if (e->pos < words) {
			uint16_t w = e->card[RCL_CARD_HEADER + e->pos * 2] | (e->card[RCL_CARD_HEADER + e->pos * 2 + 1] << 8);
			e->pending = w;
			e->checksum += w;
		} else if (e->pos == words) {
			e->pending = e->checksum & 0xFFFF;
		} else if (e->pos == words + 1) {
			e->pending = e->checksum >> 16;
		} else {
			e->pending = EREQ_SEND_END;
			e->step = 10;
			e->waits = 0;
		}
		e->pos++;
		break;
	}
	case 10: /* 受け取った返事を待つ */
		e->pending = EREQ_SEND_END;
		if (cmd == EREQ_OK) { e->status = RCL_EREADER_DONE; e->step = 99; }
		else if (cmd == EREQ_ERROR) { e->status = RCL_EREADER_ERROR; e->step = 99; }
		else if (++e->waits > 20000) { e->status = RCL_EREADER_ERROR; e->step = 99; }
		break;
	default:
		e->pending = 0xFFFF;
		break;
	}
}

static void _rclEreaderTransferEvent(struct mTiming* timing, void* user, uint32_t cyclesLate) {
	UNUSED(timing);
	struct RclEreader* e = user;
	struct GBASIO* sio = e->d.p;
	uint16_t cmd = sio->p->memory.io[REG_SIOMLT_SEND >> 1];
	sio->p->memory.io[REG_SIOMULTI0 >> 1] = cmd;
	sio->p->memory.io[REG_SIOMULTI1 >> 1] = e->pending;
	sio->p->memory.io[REG_SIOMULTI2 >> 1] = 0xFFFF;
	sio->p->memory.io[REG_SIOMULTI3 >> 1] = 0xFFFF;
	sio->siocnt = GBASIOMultiplayerClearBusy(sio->siocnt);
	sio->siocnt = GBASIOMultiplayerSetId(sio->siocnt, 0);
	sio->p->memory.io[REG_SIOCNT >> 1] = sio->siocnt;
#ifdef RCL_EREADER_TRACE
	{
		static int n = 0;
		if (n++ < 400) fprintf(stderr, "%d: step %d game %04X ereader %04X siocnt %04X\n", n, e->step, cmd, e->pending, sio->siocnt);
	}
#endif
	_rclEreaderStep(e, cmd);
	if (GBASIOMultiplayerIsIrq(sio->siocnt)) {
		GBARaiseIRQ(sio->p, GBA_IRQ_SIO, cyclesLate);
	}
}

static uint16_t _rclEreaderWriteRegister(struct GBASIODriver* driver, uint32_t address, uint16_t value) {
	struct RclEreader* e = (struct RclEreader*) driver;
	if (address == REG_SIOCNT) {
		value &= ~0xC;
		value |= 0x8; /* SI=0 (親), SD=1 (全員の準備ができている) */
		if ((value & 0x80) && e->d.p->mode == SIO_MULTI) {
			mTimingDeschedule(&e->d.p->p->timing, &e->event);
			mTimingSchedule(&e->d.p->p->timing, &e->event,
			                GBASIOCyclesPerTransfer[GBASIOMultiplayerGetBaud(e->d.p->siocnt)][1]);
		}
	}
	return value;
}

/* カードを入れて、仮想 e リーダーを通信ケーブルにつなぐ。card は 2112 バイト */
bool rcl_ereader_insert(const uint8_t* card, size_t size) {
	if (!core || core->platform(core) != mPLATFORM_GBA || size != RCL_CARD_SIZE) {
		return false;
	}
	struct GBA* gba = core->board;
	memset(&rclEreader, 0, sizeof(rclEreader));
	memcpy(rclEreader.card, card, size);
	rclEreader.d.writeRegister = _rclEreaderWriteRegister;
	rclEreader.event.context = &rclEreader;
	rclEreader.event.name = "RetroCart LAN e-Reader";
	rclEreader.event.callback = _rclEreaderTransferEvent;
	rclEreader.event.priority = 0x80;
	rclEreader.pending = 0xFFFF;
	/* あいさつの 2・3 回目はゲームコードそのもの (日本版 AX4J なら 'AX' と '4J') */
	const uint8_t* code = (const uint8_t*) gba->memory.rom + 0xAC;
	rclEreader.hs2 = code[0] | (code[1] << 8);
	rclEreader.hs3 = code[2] | (code[3] << 8);
	rclEreader.status = RCL_EREADER_WAITING;
	GBASIOSetDriver(&gba->sio, &rclEreader.d, SIO_MULTI);
	return true;
}

/* 仮想 e リーダーを外す */
void rcl_ereader_remove(void) {
	if (!core || core->platform(core) != mPLATFORM_GBA) {
		return;
	}
	struct GBA* gba = core->board;
	if (gba->sio.drivers.multiplayer == &rclEreader.d) {
		mTimingDeschedule(&gba->timing, &rclEreader.event);
		GBASIOSetDriver(&gba->sio, NULL, SIO_MULTI);
	}
	rclEreader.status = RCL_EREADER_IDLE;
}

/* 0: なし, 1: ゲームを待っている, 2: 送信中, 3: 完了, 4: 失敗 */
int rcl_ereader_status(void) {
	return rclEreader.status;
}
