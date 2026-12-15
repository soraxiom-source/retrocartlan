/* RetroCart LAN: DS カートリッジのセーブ読み出し (GPL-3.0)
 * SPI の手順は Checkpoint (GPL-3.0, https://github.com/BernardoGiordano/Checkpoint) の spi.cpp による。
 * Checkpoint はセーブ用メモリの容量を調べるためにカートリッジへ 1 バイト書いて戻すが、ここでは
 * melonDS のソフト一覧から容量を決め、読み出しコマンド (READ / RDSR) しか送らない。 */
#include "ds_save.h"

#include <cstring>

#include "ds_save_table.h"

namespace {
enum { SPI_CMD_READ = 3, SPI_CMD_RDSR = 5, SPI_512B_RDLO = 3, SPI_512B_RDHI = 11 };

Result spiWriteRead(void* cmd, u32 cmdSize, void* answer, u32 answerSize) {
    u8 op = pxiDevMakeTransferOption(BAUDRATE_4MHZ, BUSMODE_1BIT);
    u64 wait = pxiDevMakeWaitOperation(WAIT_NONE, DEASSERT_NONE, 0LL);
    u64 hf = 0;
    PXIDEV_SPIBuffer header = {&hf, 0U, op, wait};
    PXIDEV_SPIBuffer c = {cmd, cmdSize, op, wait};
    PXIDEV_SPIBuffer a = {answer, answerSize, op, wait};
    PXIDEV_SPIBuffer d = {NULL, 0U, op, wait};
    PXIDEV_SPIBuffer n = {NULL, 0U, op, wait};
    PXIDEV_SPIBuffer footer = {&hf, 0U, op, wait};
    return PXIDEV_SPIMultiWriteRead(&header, &c, &a, &d, &n, &footer);
}

Result waitReady() {
    u8 cmd = SPI_CMD_RDSR, sr = 0;
    for (int i = 0; i < 1000; i++) {
        Result r = spiWriteRead(&cmd, 1, &sr, 1);
        if (R_FAILED(r)) return r;
        if (!(sr & 1)) return 0;
    }
    return -1;
}

u32 capacity(int type) {
    static const u32 sz[] = {0, 512, 8192, 65536, 131072, 262144, 524288, 1048576};
    return (type >= 1 && type <= 7) ? sz[type] : 0;
}

Result readChunk(int type, u32 pos, u8* out, u32 size) {
    Result r = waitReady();
    if (R_FAILED(r)) return r;
    u8 cmd[4] = {SPI_CMD_READ};
    u32 cmdSize = 4;
    if (type == 1) { /* EEPROM 512B: 上位 256 バイトは別の命令 */
        cmd[0] = pos >= 0x100 ? SPI_512B_RDHI : SPI_512B_RDLO;
        cmd[1] = (u8)pos;
        return spiWriteRead(cmd, 2, out, size);
    }
    if (type == 2 || type == 3) {
        cmdSize = 3;
        cmd[1] = (u8)(pos >> 8);
        cmd[2] = (u8)pos;
    } else {
        cmd[1] = (u8)(pos >> 16);
        cmd[2] = (u8)(pos >> 8);
        cmd[3] = (u8)pos;
    }
    return spiWriteRead(cmd, cmdSize, out, size);
}

int saveType(const u8* header) {
    u32 code;
    memcpy(&code, header + 0x0C, 4);
    for (const auto& e : kDsSaveTypes)
        if (e[0] == code) return (int)e[1];
    return -1;
}

bool readOnce(int type, std::vector<u8>& out) {
    u32 cap = capacity(type);
    out.assign(cap, 0xFF);
    u32 step = type == 1 ? 0x100 : 0x1000;
    for (u32 pos = 0; pos < cap; pos += step)
        if (R_FAILED(readChunk(type, pos, out.data() + pos, step))) return false;
    return true;
}
} // namespace

bool dsCartHeader(u8 header[0x200]) {
    FS_CardType ct;
    bool inserted = false;
    if (R_FAILED(FSUSER_CardSlotIsInserted(&inserted)) || !inserted) return false;
    if (R_FAILED(FSUSER_GetCardType(&ct)) || ct != CARD_TWL) return false;
    u8 buf[0x3B4];
    if (R_FAILED(FSUSER_GetLegacyRomHeader(MEDIATYPE_GAME_CARD, 0LL, buf))) return false;
    memcpy(header, buf, 0x200);
    return true;
}

bool dsReadSave(const u8 header[0x200], std::vector<u8>& out, std::string& error) {
    out.clear();
    if (header[0x0C] == 'I') { error = "Infrared carts are not supported yet"; return false; }
    int type = saveType(header);
    if (type < 0) { error = "Save type unknown for this game"; return false; }
    if (type == 0) return true;
    if (type == 8) { error = "On-cart NAND saves are not supported"; return false; }
    if (R_FAILED(pxiDevInit())) { error = "Could not open the card SPI service"; return false; }
    std::vector<u8> a, b;
    bool ok = false;
    for (int tries = 0; tries < 3 && !ok; tries++) {
        if (!readOnce(type, a) || !readOnce(type, b)) { error = "Could not read the save"; break; }
        if (a == b) { out.swap(a); ok = true; }
    }
    pxiDevExit();
    if (!ok && error.empty()) error = "Save reads did not match (clean the cart contacts)";
    return ok;
}
