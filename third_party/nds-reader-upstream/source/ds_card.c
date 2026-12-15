// SPDX-License-Identifier: Apache-2.0
#include "ds_card.h"
#include "dsi_header.h"
#include "key1_encryption.h"

#include <nds.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// --------------------
// Low-level notes
// --------------------
// - Public specification basis: GBATEK "DS Cartridge I/O Ports",
//   "DS Cartridge Protocol", "DS Cartridge Header", and the GBATEK KEY1/KEY2
//   chapters. The comments below name the GBATEK section that explains each
//   protocol step or magic constant.
// - On TWL (DSi/3DS in DS-mode), Slot-1 may be unpowered/disabled; enableSlot1() can be required.
// - DMA source is the gamecard data port (0x04100010) and must be a fixed address.
// - CMD00 / 0x90 are used in the unencrypted phase (boot/identify). B7 ReadData is used in KEY2-encrypted main-data mode.

// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-i-o-ports.htm
#define BIT_U(n) (1u << (n))

// AUXSPICNT bits we use (GBATEK naming. It's same as CARD_XX of the libnds/include/nds/card.h)
#define AUXSPICNT_SLOT_ENABLE   BIT_U(15) // same as CARD_ENABLE

// ROMCTRL bits we use (GBATEK naming. It's same as CARD_XX of the libnds/include/nds/card.h)
#define ROMCTRL_KEY1_GAP1_MASK  0x1FFFu       // gap1 bits0-12
#define ROMCTRL_KEY2_DATA       BIT_U(13)     // same as CARD_SEC_DAT. KEY2 decrypt/encrypt data
#define ROMCTRL_SE_UNKNOWN      BIT_U(14)     // same as CARD_SEC_EN. same as bit13?
#define ROMCTRL_KEY2_APPLY_SEED BIT_U(15)     // same as CARD_SEC_SEED. Apply KEY2 seed (write-only pulse)
#define ROMCTRL_KEY1_GAP2_MASK  (0x3Fu << 16) // gap2 bits16-21
#define ROMCTRL_KEY2_CMD        BIT_U(22)     // same as CARD_SEC_CMD. KEY2 encrypt command
#define ROMCTRL_DATA_WORD_READY BIT_U(23)     // same as CARD_DATA_READY. Read-only
#define ROMCTRL_BLKSZ_MASK      (0x07u << 24) // bits24-26
#define ROMCTRL_TRANSFER_CLK    BIT_U(27)     // same as CARD_CLK_SLOW. 1=4.2MHz, 0=6.7MHz
#define ROMCTRL_KEY1_GAP_CLKS   BIT_U(28)     // same as CARD_SEC_LARGE. Output Dummy CLK Pulses
#define ROMCTRL_RELEASE_RESET   BIT_U(29)     // same as CARD_nRESET. Release RESET, cannot be cleared once set
#define ROMCTRL_WRITE           BIT_U(30)     // same as CARD_WR. for FLASH/NAND carts
#define ROMCTRL_BLK_START       BIT_U(31)     // same as CARD_ACTIVATE. start transfer for write
#define ROMCTRL_BLK_BUSY        BIT_U(31)     // same as CARD_BUSY. stay busy for read

// GBATEK: DS Cartridge Header offsets 060h/064h contain ROMCTRL settings used
// for normal transfers and KEY1 commands. These defaults are only a conservative
// startup baseline; after CMD00 header read they are replaced by the header values.
static uint32_t g_romctrl_normal = 0x00586000; // fallback normal ROMCTRL timing
static uint32_t g_romctrl_key1   = 0x001808F8; // fallback KEY1 ROMCTRL timing

// GBATEK: KEY2 random seed registers live at 040001B0h..040001BFh.
// Keep these names tied to the public register layout rather than libnds' numeric aliases.
#define REG32(addr) (*(volatile uint32_t*)(addr))
#define REG16(addr) (*(volatile uint16_t*)(addr))

#define REG_CARD_SEED0_LO REG32(0x040001B0)
#define REG_CARD_SEED0_HI REG32(0x040001B4)
#define REG_CARD_SEED1_LO REG16(0x040001B8)
#define REG_CARD_SEED1_HI REG16(0x040001BA)

static bool g_main_data_mode = false;

// --------------------
// DMA helpers (ARM9 cache + small bounce buffer)
// --------------------
// Many libnds/newlib combinations work best if small DMA transfers use a 32B-aligned
// buffer in main RAM (avoid stack/DTCM). We'll bounce <= 512B.
static __attribute__((aligned(32))) uint32_t s_bounce[128];

static inline void cache_flush_aligned(void *p,
                                       size_t bytes)
{
#ifdef ARM9
    uintptr_t start = (uintptr_t)p & ~((uintptr_t)31);
    uintptr_t end   = ((uintptr_t)p + bytes + 31) & ~((uintptr_t)31);
    DC_FlushRange((void*)start, (size_t)(end - start));
#else
    (void)p; (void)bytes;
#endif
}

static inline void cache_invalidate_aligned(void *p,
                                            size_t bytes)
{
#ifdef ARM9
    uintptr_t start = (uintptr_t)p & ~((uintptr_t)31);
    uintptr_t end   = ((uintptr_t)p + bytes + 31) & ~((uintptr_t)31);
    DC_InvalidateRange((void*)start, (size_t)(end - start));
#else
    (void)p; (void)bytes;
#endif
}

static inline bool marker_unchanged_u32(const void *p)
{
    // Local DMA sanity marker: not a cartridge protocol value. If this remains,
    // the DMA destination was not written by REG_CARD_DATA_RD.
    return (*(const uint32_t*)p) == 0xA5A5A5A5u;
}

static inline uint32_t read_le32(const void* p) {
    const uint8_t* b = (const uint8_t*)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static inline bool is_ascii_alnum_upper(uint8_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool nds_header_seems_valid(const uint8_t* h) {
    // GBATEK: DS Cartridge Header offset 00Ch..00Fh is the four-character gamecode.
    // Use it only as a sanity check, not as a substitute for CRC validation.
    for (int i = 0; i < 4; i++) {
        if (!is_ascii_alnum_upper(h[0x0C + i])) {
            return false;
        }
    }
    // GBATEK: ARM9/ARM7 ROM offsets are at header offsets 020h and 030h.
    // Retail ROMs normally have non-zero offsets; this catches open-bus/zero data.
    const uint32_t arm9_off = (uint32_t)h[0x20] | ((uint32_t)h[0x21] << 8) | ((uint32_t)h[0x22] << 16) | ((uint32_t)h[0x23] << 24);
    const uint32_t arm7_off = (uint32_t)h[0x30] | ((uint32_t)h[0x31] << 8) | ((uint32_t)h[0x32] << 16) | ((uint32_t)h[0x33] << 24);
    if (arm9_off == 0 || arm7_off == 0) {
        return false;
    }
    return true;
}

static inline bool chipid_is_nand(uint32_t chipid)
{
    // GBATEK: Chip ID flag byte identifies NAND-type carts; bit3 of the fourth
    // chip-id byte corresponds to bit27 in the little-endian u32 representation.
    return (chipid & BIT_U(27)) != 0;
}

static bool header_ext_is_all_ff(const uint8_t* h)
{
    for (size_t i = 0x200; i < 0x1000; i++) {
        if (h[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

static uint32_t romctrl_build(uint32_t base,
                              int block_code,
                              bool key2_cmd,
                              bool key2_data,
                              bool apply_seed)
{
    // GBATEK: ROMCTRL bitfields 13/15/22/24..26 select KEY2 data,
    // apply-seed, KEY2 command, and block size. This helper only assembles
    // those documented fields on top of the timing bits from the header.
    uint32_t v = base;

    // Ensure we don't carry over these bits accidentally.
    v &= ~(ROMCTRL_KEY2_CMD | ROMCTRL_KEY2_DATA | ROMCTRL_KEY2_APPLY_SEED | ROMCTRL_BLKSZ_MASK | ROMCTRL_BLK_START | ROMCTRL_WRITE);

    // Provide a safe default for high bits if header only gives lower timings.
    // (In our previous working flags we used RELEASE_RESET + 4.2MHz clock.)
    v |= ROMCTRL_RELEASE_RESET | ROMCTRL_TRANSFER_CLK;

    v |= (uint32_t)CARD_BLK_SIZE(block_code);
    if (key2_cmd) {
        v |= ROMCTRL_KEY2_CMD;
    }
    if (key2_data) {
        v |= ROMCTRL_KEY2_DATA | ROMCTRL_SE_UNKNOWN;
    }
    if (apply_seed) {
        v |= ROMCTRL_KEY2_APPLY_SEED;
    }

    return v;
}

static int ds_card_nand_select_rom_mode(void);

static bool card_wait_not_busy_timeout(uint32_t loops)
{
    // Bit31 is busy/start. When it clears, transfer is done.
    while (loops--) {
        if ((REG_ROMCTRL & ROMCTRL_BLK_BUSY) == 0) {
            return true;
        }
    }
    return false;
}

void ds_card_init_arm9(void)
{
    static bool s_inited = false;
    if (s_inited) {
        return;
    }
    s_inited = true;

    // TWL/3DS: Slot-1 can be powered off by default for homebrew.
    // enableSlot1() is the libnds public API for powering/enabling Slot-1;
    // subsequent AUXSPICNT/ROMCTRL writes follow the GBATEK I/O register layout.
    enableSlot1();

    // Give the slot a moment to actually come up (some cards are picky).
    for (int i = 0; i < 20; i++) {
        swiWaitForVBlank();
    }

    // Ensure ARM9 owns Slot-1 bus.
    REG_EXMEMCNT &= (uint16_t)~BIT_U(11);

    // Force "ROM mode" and enable slot-1 bus.
    // Bit15=1 (enable), Bit13=0 (ROM mode). We overwrite to avoid leftover bits.
    REG_AUXSPICNT = AUXSPICNT_SLOT_ENABLE;

    // Reset ROMCTRL state and release /RESET with a known timing baseline.
    REG_ROMCTRL = 0;
    swiDelay(1);
    REG_ROMCTRL = (g_romctrl_key1 & (ROMCTRL_KEY1_GAP1_MASK | ROMCTRL_KEY1_GAP2_MASK))
                | ROMCTRL_RELEASE_RESET
                | ROMCTRL_TRANSFER_CLK;

    swiDelay(20000);
}

void ds_card_reset_bus(void)
{
    // Ensure base init was performed.
    ds_card_init_arm9();

    // Re-assert Slot-1 power and reset the bus state.
    // This is important when swapping cartridges between dumps.
    enableSlot1();
    for (int i = 0; i < 2; i++) {
        swiWaitForVBlank();
    }

    // Ensure ARM9 owns Slot-1 bus.
    REG_EXMEMCNT &= (uint16_t)~BIT_U(11);

    // Force "ROM mode" and enable slot-1 bus.
    REG_AUXSPICNT = AUXSPICNT_SLOT_ENABLE;

    // Clear KEY2 seed registers (avoid carrying over state across carts).
    REG_CARD_SEED0_LO = 0;
    REG_CARD_SEED0_HI = 0;
    REG_CARD_SEED1_LO = 0;
    REG_CARD_SEED1_HI = 0;

    // Reset ROMCTRL state and release /RESET with a known timing baseline.
    REG_ROMCTRL = 0;
    swiDelay(1);
    REG_ROMCTRL = (g_romctrl_key1 & (ROMCTRL_KEY1_GAP1_MASK | ROMCTRL_KEY1_GAP2_MASK))
                | ROMCTRL_RELEASE_RESET
                | ROMCTRL_TRANSFER_CLK;

    // Forget previous KEY2/main-data state.
    g_main_data_mode = false;

    swiDelay(20000);
}

int ds_card_read_dma_words(int dma_ch,
                           void *dst,
                           size_t words,
                           const uint8_t cmd8[8],
                           uint32_t romctrl_flags)
{
    if (!dst || !cmd8 || words == 0) {
        return -1;
    }
    if (dma_ch < 0 || dma_ch > 3) {
        return -1;
    }
    if (words > 0xFFFF) {
        return -1;
    }

    const size_t bytes = words * 4;

    void *dma_dst = dst;
    bool use_bounce = false;

    // Bounce <= 512B into a 32B-aligned main-RAM buffer.
    if (bytes <= sizeof(s_bounce)) {
        dma_dst = s_bounce;
        use_bounce = true;
    }
    else {
        if (((uintptr_t)dst & 3) != 0) {
            return -1;
        }
    }

    ds_card_init_arm9();

    // Local diagnostic marker before GBATEK-style gamecard DMA: source is
    // REG_CARD_DATA_RD (04100010h), fixed source, destination increment.
    // If the marker survives, the DMA engine did not write data into the buffer.
    memset(dma_dst, 0xA5, bytes);
    cache_flush_aligned(dma_dst, bytes);
    cache_invalidate_aligned(dma_dst, bytes);

    // Stop / configure DMA (count = words).
    DMA_CR(dma_ch) = 0;
    DMA_SRC(dma_ch)  = (uint32_t)&REG_CARD_DATA_RD;
    DMA_DEST(dma_ch) = (uint32_t)dma_dst;
    DMA_CR(dma_ch)   = DMA_ENABLE | DMA_START_CARD | DMA_32_BIT | DMA_SRC_FIX | DMA_DST_INC | (uint16_t)words;

    // GBATEK: gamecard commands are 8 bytes and the command register is mapped
    // as 040001A8h..040001AFh. cmd8[] is stored in logical low-to-high order
    // used by this project, so write it reversed into the memory-mapped bytes.
    for (int i = 0; i < 8; i++) {
        REG_CARD_COMMAND[7 - i] = cmd8[i];
    }

    // GBATEK: ROMCTRL bit31 starts the transfer and remains busy until the block
    // completes. The block size was already encoded into romctrl_flags.
    REG_ROMCTRL = romctrl_flags | ROMCTRL_BLK_START;

    // Wait BUSY to assert (avoid false positives)
    uint32_t t = 1u << 22;
    while (t--) {
        if (REG_ROMCTRL & ROMCTRL_BLK_BUSY) {
            break;
        }
    }
    if ((REG_ROMCTRL & ROMCTRL_BLK_BUSY) == 0) {
        DMA_CR(dma_ch) = 0;
        return -2;
    }

    // Wait for DMA to finish (or BUSY drop)
    uint32_t loops = 1u << 26;
    while (loops--) {
        if (!dmaBusy(dma_ch)) {
            break;
        }
        if ((REG_ROMCTRL & ROMCTRL_BLK_BUSY) == 0) {
            break;
        }
    }

    // Stop DMA no matter what (safe)
    DMA_CR(dma_ch) = 0;

    // Ensure BUSY cleared
    uint32_t tt = 1u << 24;
    while (tt-- && (REG_ROMCTRL & ROMCTRL_BLK_BUSY)) {
        /* spin */
    }

    cache_invalidate_aligned(dma_dst, bytes);

    if (marker_unchanged_u32(dma_dst)) {
        return -3;
    }

    if (use_bounce) {
        memcpy(dst, dma_dst, bytes);
    }
    return 0;
}

int ds_card_read_pio_words(uint32_t *dst,
                           size_t words,
                           const uint8_t cmd8[8],
                           uint32_t romctrl_flags)
{
    if (!dst || !cmd8 || words == 0) {
        return -1;
    }

    for (int i = 0; i < 8; i++) {
        REG_CARD_COMMAND[7 - i] = cmd8[i];
    }
    DC_FlushRange((void*)cmd8, 8);

    REG_ROMCTRL = romctrl_flags | ROMCTRL_BLK_BUSY;

    // Read words from data port
    for (size_t i = 0; i < words; i++) {
        // Wait data ready
        for (uint32_t t = 1u << 24; t; t--) {
            if (REG_ROMCTRL & ROMCTRL_DATA_WORD_READY) {
                break;
            }
        }
        if (!(REG_ROMCTRL & ROMCTRL_DATA_WORD_READY)) {
            return -2;
        }
        dst[i] = REG_CARD_DATA_RD;
    }

    if (!card_wait_not_busy_timeout(1u << 26)) {
        return -3;
    }
    return 0;
}

// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
int ds_card_read_chip_id(uint32_t *out_id)
{
    if (!out_id) {
        return -1;
    }

    ALIGN(4) uint8_t cmd[8] = { 0,0,0,0,0,0,0, CARD_CMD_HEADER_CHIPID };
    uint32_t tmp = 0;

    // GBATEK: DS Cartridge Protocol "1st Get ROM Chip ID" command 90h.
    // It is sent in the unencrypted/raw phase and returns one 32-bit chip-id word.
    uint32_t flags = romctrl_build(g_romctrl_normal ? g_romctrl_normal : g_romctrl_key1,
                                  7, false, false, false);

    int rc = ds_card_read_dma_words(1, &tmp, 1, cmd, flags);
    if (rc != 0 || tmp == 0x00000000u || tmp == 0xFFFFFFFFu) {
        rc = ds_card_read_pio_words(&tmp, 1, cmd, flags);
    }

    *out_id = tmp;

    if (tmp == 0x00000000u || tmp == 0xFFFFFFFFu) {
        return -2;
    }
    return rc;
}

// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
int ds_card_read_header_0x200(void *dst512)
{
    if (!dst512) {
        return -1;
    }

    uint8_t cmd[8] = { 0,0,0,0,0,0,0, CARD_CMD_HEADER_READ };

    // GBATEK: CMD00 "Get Header" returns 200h bytes with block code 1
    // (0x100 << 1 = 0x200), unless the cart supports the 1000h header form.
    uint32_t flags = romctrl_build(g_romctrl_key1, 1, false, false, false);

    int rc = ds_card_read_dma_words(1, dst512, 128, cmd, flags);
    if (rc != 0 || !nds_header_seems_valid((const uint8_t*)dst512)) {
        rc = ds_card_read_pio_words((uint32_t*)dst512, 128, cmd, flags);
    }

    if (rc != 0) {
        return rc;
    }

    const uint8_t* h = (const uint8_t*)dst512;
    if (!nds_header_seems_valid(h)) {
        return -2;
    }

    uint32_t normal = read_le32(h + 0x60);
    uint32_t key1   = read_le32(h + 0x64);
    if (normal) {
        g_romctrl_normal = normal;
    }
    if (key1) {
        g_romctrl_key1 = key1;
    }

    return 0;
}

int ds_card_read_header_0x1000(void *dst4096)
{
    if (!dst4096) {
        return -1;
    }

    // GBATEK: DS/DSi header is readable from 0000000h..0000FFFh.
    // Some carts allow one 1000h CMD00 read; others require eight 200h reads
    // at 0,200h,...,E00h. Try the single-read path first, then fall back.

    // 1) Try single 0x1000 read from address 0.
    uint8_t cmd[8] = { 0,0,0,0,0,0,0, CARD_CMD_HEADER_READ };
    // 0x1000 bytes => 1024 words => block code 4 (0x100<<4 = 0x1000)
    uint32_t flags = romctrl_build(g_romctrl_key1, 4, false, false, false);

    int rc = ds_card_read_dma_words(1, dst4096, 0x1000/4, cmd, flags);
    if (rc == 0 && nds_header_seems_valid((const uint8_t*)dst4096)) {
        // Update timing regs based on the first 0x200 as usual.
        const uint8_t* h = (const uint8_t*)dst4096;
        uint32_t normal = read_le32(h + 0x60);
        uint32_t key1   = read_le32(h + 0x64);
        if (normal) {
            g_romctrl_normal = normal;
        }
        if (key1) {
            g_romctrl_key1   = key1;
        }
        return 0;
    }
    // PIO fallback for single 0x1000 read (rarely needed)
    if (rc != 0) {
        rc = ds_card_read_pio_words((uint32_t*)dst4096, 0x1000/4, cmd, flags);
        if (rc == 0 && nds_header_seems_valid((const uint8_t*)dst4096)) {
            const uint8_t* h = (const uint8_t*)dst4096;
            uint32_t normal = read_le32(h + 0x60);
            uint32_t key1   = read_le32(h + 0x64);
            if (normal) {
                g_romctrl_normal = normal;
            }
            if (key1) {
                g_romctrl_key1 = key1;
            }
            return 0;
        }
    }

    // GBATEK: fallback to eight separate 0x200 reads using the
    // '00aaaaaaaa000000h' header-snippet form.
    // Note: On NDS carts, this may still return the same 0x200 header; on DSi carts it yields
    // the full 0x1000 header at 0,200,...,E00.
    uint8_t* out = (uint8_t*)dst4096;
    memset(out, 0, 0x1000);

    for (uint32_t off = 0; off < 0x1000; off += 0x200) {
        uint8_t cmd[8] = { 0 };
        cmd[7] = CARD_CMD_HEADER_READ;
        // GBATEK command notation stores the 32-bit address MSB first.
        cmd[6] = (uint8_t)(off >> 24);
        cmd[5] = (uint8_t)(off >> 16);
        cmd[4] = (uint8_t)(off >> 8);
        cmd[3] = (uint8_t)(off >> 0);
        cmd[2] = 0;
        cmd[1] = 0;
        cmd[0] = 0;

        uint32_t flags = romctrl_build(g_romctrl_key1, 1, false, false, false);
        int rc = ds_card_read_dma_words(1, out + off, 0x200/4, cmd, flags);
        if (rc != 0) {
            rc = ds_card_read_pio_words((uint32_t*)(out + off), 0x200/4, cmd, flags);
        }
        if (rc != 0) {
            return -10 - (int)(off / 0x200);
        }
    }

    if (!nds_header_seems_valid(out)) {
        return -2;
    }

    // Update timing regs based on the first 0x200.
    const uint8_t* h = out;
    uint32_t normal = read_le32(h + 0x60);
    uint32_t key1   = read_le32(h + 0x64);
    if (normal) {
        g_romctrl_normal = normal;
    }
    if (key1) {
        g_romctrl_key1 = key1;
    }
    return 0;
}

int ds_card_read_header_0x1000_exact(void *dst4096,
                                     uint32_t chipid,
                                     uint32_t secure_scratch_0x4000[0x1000])
{
    if (!dst4096) {
        return -1;
    }

    uint8_t *out = (uint8_t*)dst4096;
    int rc;

    // If already in main-data mode, CMD00/CARD_CMD_HEADER_READ may not be usable.
    // In that case, use the caller-provided buffer as the base header and only perform
    // the NAND recovery path (8B + B7) when needed.
    if (!g_main_data_mode) {
        rc = ds_card_read_header_0x1000(dst4096);
        if (rc != 0) {
            return rc;
        }
    }
    else if (!nds_header_seems_valid(out)) {
        return -2;
    }

    // Non-NAND carts are already handled by ds_card_read_header_0x1000().
    if (!chipid_is_nand(chipid)) {
        return 0;
    }

    // If the extended header area is not FF-filled, keep what CMD00 returned.
    if (!header_ext_is_all_ff(out)) {
        return 0;
    }

    // NAND recovery path needs a 0x4000-byte scratch buffer only if we still need to enter main-data mode.
    if (!g_main_data_mode && !secure_scratch_0x4000) {
        return -30;
    }

    bool entered_here = false;
    if (!g_main_data_mode) {
        memset(secure_scratch_0x4000, 0, 0x4000);
        rc = ds_card_enter_main_data_mode(secure_scratch_0x4000, out, chipid);
        if (rc != 0) {
            return -31;
        }
        entered_here = true;
    }

    // If we entered main-data mode inside this helper, explicitly select NAND ROM access mode (8B).
    // When the caller already has an active B7 dump session, re-sending 8B here can disturb the
    // ongoing KEY2 stream/state on some carts; in that case, keep the current mode and just B7-read.
    if (entered_here) {
        rc = ds_card_nand_select_rom_mode();
        if (rc != 0) {
            return -32;
        }
    }

    for (uint32_t off = 0x200; off < 0x1000; off += 0x200) {
        rc = ds_card_read_b7_0x200(out + off, off);
        if (rc != 0) {
            return -40 - (int)(off / 0x200);
        }
    }

    return 0;
}

// Send a command only (no data phase), wait BUSY clear.
static int ds_card_send_cmd_only(const uint8_t cmd8[8],
                                 uint32_t romctrl_flags)
{
    // GBATEK: several KEY1/KEY2 protocol commands have no data phase.
    // Encode block size 0 and only wait for ROMCTRL busy to clear.
    for (int i = 0; i < 8; i++) {
        REG_CARD_COMMAND[7 - i] = cmd8[i];
    }
    DC_FlushRange((void*)cmd8, 8);

    // block size 0 (no data)
    romctrl_flags &= ~ROMCTRL_BLKSZ_MASK;

    REG_ROMCTRL = romctrl_flags | ROMCTRL_BLK_BUSY;
    if (!card_wait_not_busy_timeout(1u << 26)) {
        return -1;
    }
    return 0;
}

// Wait for the "Secure Area Delay" specified in the cartridge header (0x6E).
// GBATEK defines the delay unit as ~131kHz (Timer /256). The recommended timer reload formula is:
//   reload = 0x10000 - ((delay & 0x3FFF) + 2)
// See: https://problemkaputt.de/gbatek-ds-cartridge-header.htm
static void ds_card_wait_secure_area_delay(uint16_t secure_area_delay)
{
    // Temporarily disable IRQ handling to avoid needing a timer ISR.
    const uint16_t old_ime = REG_IME;
    REG_IME = 0;

    // Clear pending timer0 flag (only used if TIMER_IRQ_REQ is set).
    REG_IF = IRQ_TIMER0;

    const uint16_t ticks = (uint16_t)((secure_area_delay & 0x3FFFu) + 2u);
    const uint16_t reload = (uint16_t)(0u - ticks); // == 0x10000 - ticks

    TIMER_CR(0) = 0;
    TIMER_DATA(0) = reload;
    TIMER_CR(0) = TIMER_DIV_256 | TIMER_ENABLE | TIMER_IRQ_REQ;

    // Wait for overflow (timer IRQ flag set).
    while ((REG_IF & IRQ_TIMER0) == 0) {
        // spin
    }

    // Stop timer and clear state.
    TIMER_CR(0) = 0;
    TIMER_DATA(0) = 0;
    REG_IF = IRQ_TIMER0;

    REG_IME = old_ime;
}

static int card_blk_code_from_bytes(size_t bytes)
{
    // GBATEK: ROMCTRL block code 1..6 maps to 0x200..0x4000 bytes,
    // and code 7 is the special 4-byte transfer used by chip-id commands.
    if (bytes == 0) {
        return 0; // none
    }
    if (bytes == 4) {
        return 7; // special 4 bytes
    }

    // Check for 0x100<<n (n=1..6).
    for (int n = 1; n <= 6; n++) {
        if (bytes == ((size_t)0x100u << n)) {
            return n;
        }
    }
    return -1; // Unsupported size (caller bug)
}

// For ChipID.bit31=1 carts ("normal_chip" variant):
//   (1) Send Cmd(len=0) -> (2) wait Secure Area Delay -> (3) resend for the actual transfer (len=0 or read).
// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-header.htm
static int send_key1_cmd_variant(bool normal_chip,
                                 uint16_t secure_area_delay,
                                 const uint8_t cmd8[8],
                                 uint32_t romctrl_base_flags, // May include ACTIVATE/nRESET/CLK + SEC_* bits, etc. (except BLK_SIZE)
                                 void *dst_or_null,
                                 size_t bytes_to_read         // 0 = command only, >0 = read transfer
){
    int rc;

    // First send: command only with len=0 (only for normal_chip variant).
    if (normal_chip) {
        uint32_t romctrl_cmd0 = (romctrl_base_flags & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE(0);
        rc = ds_card_send_cmd_only(cmd8, romctrl_cmd0);
        if (rc != 0) {
            return rc;
        }
        ds_card_wait_secure_area_delay(secure_area_delay);
    }

    // Second send: command only (no data).
    if (dst_or_null == NULL || bytes_to_read == 0) {
        uint32_t romctrl_cmd0 = (romctrl_base_flags & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE(0);
        return ds_card_send_cmd_only(cmd8, romctrl_cmd0);
    }

    // Second send: read transfer (BLK_SIZE is required).
    int blk = card_blk_code_from_bytes(bytes_to_read);
    if (blk < 0) {
        return -100; // Bad size (adjust error code to your convention if needed)
    }

    if ((bytes_to_read & 3) != 0) {
        return -101; // Not 32-bit aligned (cannot read in words)
    }

    size_t words = bytes_to_read / 4;
    uint32_t romctrl_read = (romctrl_base_flags & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE((uint32_t)blk);

    rc = ds_card_read_dma_words(1, dst_or_null, words, cmd8, romctrl_read);
    if (rc != 0) {
        rc = ds_card_read_pio_words((uint32_t*)dst_or_null, words, cmd8, romctrl_read);
    }
    return rc;
}

// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
static void build_cmd_3c3d(uint8_t out[8],
                           uint16_t iii,
                           uint16_t jjj,
                           uint32_t kkkkk,
                           uint8_t rnd8,
                           uint8_t unit_code)
{
    // GBATEK: command 3Ch activates KEY1 encryption on NTR carts; 3Dh is
    // the DSi/TWL variant. The iii/jjj/kkkkk/random fields are the public
    // GBATEK protocol fields; k is passed forward to later encrypted commands.
    if (unit_code == 0x00) {
        out[7] = CARD_CMD_ACTIVATE_BF;
    }
    else if (unit_code == 0x02 || unit_code == 0x03) {
        out[7] = 0x3D;
    }
    out[6] = (uint8_t)(iii >> 4);
    out[5] = (uint8_t)((iii << 4) | (jjj >> 8));
    out[4] = (uint8_t)jjj;
    out[3] = (uint8_t)(kkkkk >> 16);
    out[2] = (uint8_t)(kkkkk >> 8);
    out[1] = (uint8_t)kkkkk;
    out[0] = rnd8; // just random 8 bits
}

// GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
static void build_cmd_nibble(uint8_t out[8],
                             uint8_t top,
                             uint16_t a16,
                             uint16_t b12,
                             uint16_t c12,
                             uint32_t *k20_io)
{
    // GBATEK: commands 4...,1...,2...,A... are KEY1-encrypted 64-bit
    // command blocks. The fields are top nibble + 16-bit l/blk + 12-bit
    // parameters + 20-bit k counter. k increments once per encrypted command.
    const uint32_t k20 = (*k20_io) & 0xFFFFFu;

    out[7] = (uint8_t)(top | (a16 >> 12));
    out[6] = (uint8_t)(a16 >> 4);
    out[5] = (uint8_t)((a16 << 4) | (b12 >> 8));
    out[4] = (uint8_t)b12;
    out[3] = (uint8_t)(c12 >> 4);
    out[2] = (uint8_t)((c12 << 4) | (k20 >> 16));
    out[1] = (uint8_t)(k20 >> 8);
    out[0] = (uint8_t)k20;

    key1_encrypt_block64((uint32_t*)out);

    *k20_io = (k20 + 1u) & 0xFFFFFu;
}

typedef struct {
    uint32_t s;
} ds_prng32_t;

// Mix the seed a bit (SplitMix-like finalizer).
static inline uint32_t prng_mix32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

static inline void prng_init(ds_prng32_t* p,
                             uint32_t seed)
{
    // GBATEK marks these protocol fields as random values (with reuse and
    // increment constraints). This PRNG is only a local generator for those
    // documented random fields; it is not copied from any dumper implementation.
    uint32_t s = prng_mix32(seed);
    if (s == 0) {
        s = 0x6d2b79f5U; // xorshift32 must not use 0 as state
    }
    p->s = s;
}

static inline uint32_t prng_next_u32(ds_prng32_t* p)
{
    // xorshift32
    uint32_t x = p->s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    p->s = x;
    return x;
}

static inline uint16_t prng_bits12(ds_prng32_t* p)
{
    return (uint16_t)(prng_next_u32(p) & 0x0FFFu);
}

static inline uint32_t prng_bits20(ds_prng32_t* p)
{
    return (uint32_t)(prng_next_u32(p) & 0xFFFFFu);
}

static inline uint8_t prng_u8(ds_prng32_t* p)
{
    return (uint8_t)(prng_next_u32(p) & 0xFFu);
}

static int ds_card_nand_select_rom_mode(void)
{
    // GBATEK: NAND carts use 8B00000000000000h (Len=0) to select ROM access
    // mode while already in main-data/KEY2 mode.
    // This command is used in main-data (KEY2) mode.
    ALIGN(4) uint8_t cmd[8] = { 0,0,0,0,0,0,0, 0x8B };
    uint32_t flags = romctrl_build(g_romctrl_normal ? g_romctrl_normal : g_romctrl_key1,
                                  0, true, false, false);
    return ds_card_send_cmd_only(cmd, flags);
}

int ds_card_read_b8_chip_id(uint32_t *out_id)
{
    if (!out_id) {
        return -1;
    }

    ALIGN(4) uint8_t cmd[8] = { 0,0,0,0,0,0,0, CARD_CMD_DATA_CHIPID };
    uint32_t tmp = 0;

    // GBATEK: 3rd Chip ID command B8h is used in KEY2/main-data mode.
    // With ROMCTRL KEY2 data enabled, the returned word should decode to Chip ID.
    uint32_t flags = romctrl_build(g_romctrl_normal ? g_romctrl_normal : g_romctrl_key1,
                                  7, true, true, false);

    int rc = ds_card_read_dma_words(1, &tmp, 1, cmd, flags);
    if (rc != 0 || tmp == 0x00000000u || tmp == 0xFFFFFFFFu) {
        rc = ds_card_read_pio_words(&tmp, 1, cmd, flags);
    }

    *out_id = tmp;

    if (tmp == 0x00000000u || tmp == 0xFFFFFFFFu) {
        return -2;
    }
    return rc;
}

int ds_card_enter_main_data_mode(uint32_t secure[0x4000/4],
                                 const uint8_t header[0x1000],
                                 uint32_t chipid)
{
    bool normal_chip = (chipid & BIT_U(31)) != 0;

    TwlCartridgeHeader0x1000 twlHeader;
    memcpy(&twlHeader, header, 0x1000);

    // GBATEK: iii/jjj/llll/mmm/nnn/kkkkk fields in the KEY1 transition
    // commands are random protocol fields; identical fields are reused where
    // GBATEK requires reuse, and k is incremented by build_cmd_nibble().
    ds_prng32_t prng;
    uint32_t seed =
        (uint32_t)REG_VCOUNT ^
        ((uint32_t)REG_KEYINPUT << 16) ^
        chipid ^
        read_le32(header + 0x0C); // Mix in part of idcode (optional).
    prng_init(&prng, seed);

    uint16_t i = prng_bits12(&prng);
    uint16_t j = prng_bits12(&prng);
    uint16_t l = (uint16_t)prng_next_u32(&prng); // 16-bit
    uint16_t m = prng_bits12(&prng);
    uint16_t n = prng_bits12(&prng);
    uint8_t  rnd8 = prng_u8(&prng);              // trailing 8 bits for 3C/3D
    uint32_t k = prng_bits20(&prng);             // 20-bit

    // 1) 3C/3D: Activate KEY1 encryption mode (RAW command).
    // GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
    uint8_t cmd3c3d[8];
    build_cmd_3c3d(cmd3c3d, i, j, k, rnd8, twlHeader.unit_code);

    uint32_t f_key1_cmd = romctrl_build(g_romctrl_key1, 0, false, false, false);
    int rc = ds_card_send_cmd_only(cmd3c3d, f_key1_cmd);
    if (rc != 0) {
        return -11;
    }

    // Local settle delay after the raw 3C/3D transition command.
    // This is a timing guard around the GBATEK protocol transition, not a
    // value imported from another implementation.
    swiDelay(20000);
    uint32_t idcode = 0;
    memcpy(&idcode, header + 0x0C, 4);
    
    // GBATEK: https://problemkaputt.de/gbatek-ds-encryption-by-gamecode-idcode-key1.htm
    if (twlHeader.unit_code == 0x00) {
        rc = key1_init_keycode(idcode, 1, 8, KEY_NDS);
    }
    else if (twlHeader.unit_code == 0x02 || twlHeader.unit_code == 0x03) {
        rc = key1_init_keycode(idcode, 1, 8, KEY_DSI);
    }
    if (rc != 0) {
        return -12;
    }

    key1_decrypt_block64((uint32_t*)&twlHeader.secure_area_disable);

    if (twlHeader.unit_code == 0x00) {
        rc = key1_init_keycode(idcode, 2, 8, KEY_NDS);
    }
    else if (twlHeader.unit_code == 0x02 || twlHeader.unit_code == 0x03) {
        rc = key1_init_keycode(idcode, 2, 8, KEY_DSI);
    }
    if (rc != 0) {
        return -12;
    }

    f_key1_cmd = ROMCTRL_BLK_START | ROMCTRL_RELEASE_RESET | 
                 (twlHeader.romctrl_normal_setting & (ROMCTRL_WRITE | ROMCTRL_TRANSFER_CLK)) |
                 ((twlHeader.romctrl_key1_setting & (ROMCTRL_TRANSFER_CLK | CARD_DELAY1(0x1FFF))) +
                 ((twlHeader.romctrl_key1_setting & CARD_DELAY2(0x3F)) >> 16));
    if (!normal_chip) {
        f_key1_cmd |= ROMCTRL_KEY1_GAP_CLKS;
    }
    // 2) 4... Activate KEY2 encryption mode (KEY1 encrypted command)
    // GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
    ALIGN(4) uint8_t cmd4[8];
    build_cmd_nibble(cmd4, CARD_CMD_ACTIVATE_SEC, l, m, n, &k);
    rc = send_key1_cmd_variant(normal_chip, twlHeader.secure_area_delay,
                               cmd4, f_key1_cmd, NULL, 0);
    if (rc != 0) {
        return -13;
    }

    swiDelay(20000);
    // GBATEK: after the KEY1-encrypted 4... command, write KEY2 seed
    // registers. The eight seed-byte constants are the table documented in
    // "DS Encryption by Random Seed (KEY2)" and indexed by header[013h].
    uint8_t seed_array[] = { 0xE8, 0x4D, 0x5A, 0xB1, 0x17, 0x8F, 0x99, 0xD5 };
    REG_ROMCTRL = 0;
    // GBATEK KEY2 seed layout: seed0 combines mmm/nnn random fields, the
    // documented constant bits, and the seed-byte selected by header[013h].
    REG_CARD_SEED0_LO = (m << 27) | (n << 15) | 0x6000 | seed_array[twlHeader.encryption_seed_select & 0x07];
    REG_CARD_SEED0_HI = 0x879B9B05;
    REG_CARD_SEED1_LO = (m >> 5);
    REG_CARD_SEED1_HI = 0x5C;
    REG_ROMCTRL = romctrl_build(0, 0, false, true, true);

    // GBATEK: 1... command is "2nd Get ROM Chip ID / Get KEY2 Stream".
    // The returned chip id is used here only as a protocol sanity check.
    ALIGN(4) uint8_t cmd1[8];
    build_cmd_nibble(cmd1, CARD_CMD_SECURE_CHIPID, l, i, j, &k);
    uint32_t id = 0;

    // 4 bytes => block code 7 (4 bytes)
    f_key1_cmd = romctrl_build(f_key1_cmd, 7, false, true, false);
    rc = send_key1_cmd_variant(normal_chip, twlHeader.secure_area_delay,
                               cmd1, f_key1_cmd, &id, 4);
    if (rc != 0) {
        return -14;
    }
    if (id == 0x00000000u || id == 0xFFFFFFFFu || id != chipid) {
        return -14;
    }

    swiDelay(20000);
    // GBATEK: 2... command reads secure-area blocks after the KEY1/KEY2
    // transition. The normal-chip and non-normal-chip transfer sizes below
    // follow the public protocol timing/length distinction.
    ALIGN(4) uint8_t cmd2[8];

    // Base flags for KEY2-data transfers (commands are still KEY1-encrypted; data is KEY2).
    uint32_t f_key2_cmd =
        (twlHeader.romctrl_key1_setting & (ROMCTRL_TRANSFER_CLK | CARD_DELAY1(0x1FFF) | CARD_DELAY2(0x3F))) |
        ROMCTRL_RELEASE_RESET | ROMCTRL_SE_UNKNOWN | ROMCTRL_KEY2_DATA;

    uint32_t secure_offset = 0;

    for (int blk = 4; blk < 8; blk++) {
        // GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-protocol.htm
        build_cmd_nibble(cmd2, CARD_CMD_SECURE_READ, (uint16_t)blk, i, j, &k);

        if (normal_chip) {
            // GBATEK: send command with 0-byte transfer, then wait Secure Area Delay,
            // then send the same command eight times with 0x200-byte transfer length. (Total 0x1000 per blk)
            uint32_t flags_cmd0 = (f_key2_cmd & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE(0);
            rc = ds_card_send_cmd_only(cmd2, flags_cmd0);
            if (rc != 0) {
                return -14;
            }
            ds_card_wait_secure_area_delay(twlHeader.secure_area_delay);

            uint32_t flags_200 = (f_key2_cmd & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE(1);
            for (int cnt = 0; cnt < 8; cnt++) {
                rc = ds_card_read_dma_words(1, secure + secure_offset, 0x200 / 4, cmd2, flags_200);
                if (rc != 0) {
                    rc = ds_card_read_pio_words(secure + secure_offset, 0x200 / 4, cmd2, flags_200);
                }
                if (rc != 0) {
                    return -14;
                }
                secure_offset += 0x200 / sizeof(uint32_t);
            }
        } else {
            // Non-normal chip: read 0x1000 in one go (BLK_SIZE=4) and enable "large/extra clocks".
            uint32_t flags_1000 = (f_key2_cmd & ~ROMCTRL_BLKSZ_MASK) | CARD_BLK_SIZE(4) | ROMCTRL_KEY1_GAP_CLKS;
            rc = ds_card_read_dma_words(1, secure + secure_offset, 0x1000 / 4, cmd2, flags_1000);
            if (rc != 0) {
                rc = ds_card_read_pio_words(secure + secure_offset, 0x1000 / 4, cmd2, flags_1000);
            }
            if (rc != 0) {
                return -14;
            }
            secure_offset += 0x1000 / sizeof(uint32_t);
        }
    }
    // GBATEK: https://problemkaputt.de/gbatek-ds-encryption-by-gamecode-idcode-key1.htm
    key1_decrypt_block64(secure + 0);

    // GBATEK: A... is the KEY1-encrypted "Enter Main Data Mode" command.
    // After this, B7/B8 use the KEY2 main-data protocol.
    ALIGN(4) uint8_t cmda[8];
    build_cmd_nibble(cmda, CARD_CMD_DATA_MODE, l, i, j, &k);
    rc = send_key1_cmd_variant(normal_chip, twlHeader.secure_area_delay,
                               cmda, f_key1_cmd, NULL, 0);
    if (rc != 0) {
        return -15;
    }

    swiDelay(20000);
    // Decrypt first 0x800 bytes of secure area (KEY1 / level=3).
    // GBATEK: https://problemkaputt.de/gbatek-ds-encryption-by-gamecode-idcode-key1.htm
    if (twlHeader.unit_code == 0x00) {
        rc = key1_init_keycode(idcode, 3, 8, KEY_NDS);
    }
    else if (twlHeader.unit_code == 0x02 || twlHeader.unit_code == 0x03) {
        rc = key1_init_keycode(idcode, 3, 8, KEY_DSI);
    }
    else {
        rc = -1;
    }
    if (rc != 0) {
        return -16;
    }

    // GBATEK: Secure area is 4000h bytes; the first 800h bytes use KEY1.
    // Decrypt only that initial KEY1-protected portion here.
    for (int idx = 0; idx < 0x200; idx += 2) {
        key1_decrypt_block64(secure + idx);
    }

    // NOTE: Avoid printing here. Console output during dumping can make the UI scroll.
    // GBATEK: https://problemkaputt.de/gbatek-ds-cartridge-secure-area.htm
    if (secure[0] == 0x72636E65 /*'encr'*/ && secure[1] == 0x6A624F79 /*'yObj'*/) {
        secure[0] = 0xE7FFDEFF;
        secure[1] = 0xE7FFDEFF;
    }

    // GBATEK: B8 is the 3rd Chip ID command in main-data mode. Use it as a
    // post-transition sanity check before allowing B7 reads.
    uint32_t chipid3 = 0;
    rc = ds_card_read_b8_chip_id(&chipid3);
    if (rc != 0 || chipid != chipid3) {
        return -16;
    }

    g_main_data_mode = true;
    return 0;
}

int ds_card_read_b7_0x200(void *dst512, uint32_t rom_addr)
{
    if (!dst512) {
        return -1;
    }

    // GBATEK: B7 aaaaaaaa 000000h is KEY2-encrypted ReadData.
    // The address is 32-bit, MSB first in command notation. Typical carts
    // mirror 0000h..7FFFh to 8000h+(addr&1FFh), so normal streaming starts at 8000h.
    ALIGN(4) uint8_t cmd[8];
    cmd[7] = CARD_CMD_DATA_READ;
    cmd[6] = (uint8_t)(rom_addr >> 24);
    cmd[5] = (uint8_t)(rom_addr >> 16);
    cmd[4] = (uint8_t)(rom_addr >> 8);
    cmd[3] = (uint8_t)(rom_addr >> 0);
    cmd[2] = 0;
    cmd[1] = 0;
    cmd[0] = 0;

    // 512 bytes => 128 words => block code 1
    // For B7 we enable KEY2 for cmd+data, and also pulse APPLY_SEED once (safe even if already applied).
    uint32_t flags = romctrl_build(g_romctrl_normal ? g_romctrl_normal : g_romctrl_key1,
                                  1, true, true, false);

    int rc = ds_card_read_dma_words(1, dst512, 128, cmd, flags);
    if (rc != 0) {
        rc = ds_card_read_pio_words((uint32_t*)dst512, 128, cmd, flags);
    }
    return rc;
}
