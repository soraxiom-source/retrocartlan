// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <nds.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Call once before accessing the card bus from ARM9.
void ds_card_init_arm9(void);

// Reset Slot-1 bus state for a newly inserted cartridge.
// Safe to call multiple times (recommended before reading header/chipid after swapping carts).
void ds_card_reset_bus(void);

// Low-level: DMA read with an arbitrary 8-byte command and ROMCTRL flags (words are 32-bit).
// NOTE: romctrl_flags should include block size / gaps / clock, etc. Start (bit31) is set by the function.
int ds_card_read_dma_words(int dma_ch,
                           void *dst,
                           size_t words,
                           const uint8_t cmd8[8],
                           uint32_t romctrl_flags);

// (For debugging) PIO read. Normally called from ds_card_read_header_0x200 / ds_card_read_chip_id.
int ds_card_read_pio_words(uint32_t *dst,
                           size_t words,
                           const uint8_t cmd8[8],
                           uint32_t romctrl_flags);

// Read Chip ID (0x90) (4 bytes). out_id can be a normal u32.
int ds_card_read_chip_id(uint32_t *out_id);

// Read 0x200 (=512) bytes from the header start via CMD00 + DMA.
int ds_card_read_header_0x200(void *dst512);

// Read 0x1000 (=4096) bytes of the header region (0x0000..0x0FFF) via CMD00.
// According to GBATEK, the cartridge header is typically repeated every 0x1000 bytes,
// and depending on the cartridge type, a single 0x1000 read may work or 8x0x200 may be required.
int ds_card_read_header_0x1000(void *dst4096);

// Read an "exact" 0x1000-byte header region.
// For NAND carts, if CMD00 only returns a valid 0x200 header and FF-fills 0x200..0xFFF,
// this function enters main-data mode, selects NAND ROM access mode (8B), and re-reads
// 0x200..0xFFF via B7 in 0x200-byte chunks.
// secure_scratch_0x4000 is required only when the NAND recovery path is taken and main-data mode
// has not been entered yet (pass NULL if already in main-data mode).
// NOTE: On the NAND recovery path, the card is left in main-data mode.
int ds_card_read_header_0x1000_exact(void *dst4096,
                                 uint32_t chipid,
                                 uint32_t secure_scratch_0x4000[0x1000]);

// Enter main-data mode so that KEY2 commands (B7) can be used.
// On success, ds_card_read_b7_0x200() should be able to read (at least) from 0x8000 and up.
int ds_card_enter_main_data_mode(uint32_t secure[0x1000],
                                 const uint8_t header[0x1000],
                                 uint32_t chipid);

// Read 0x200 (=512) bytes via B7 (usually after entering main-data mode).
// NOTE (GBATEK): B7 normally accesses only 0x8000 and up; 0x0000..0x7FFF mirrors to 0x8000+(addr&0x1FF).
int ds_card_read_b7_0x200(void *dst512,
	                      uint32_t rom_addr);

// Read Chip ID (0xB8) (4 bytes). out_id can be a normal u32.
int ds_card_read_b8_chip_id(uint32_t *out_id);

#ifdef __cplusplus
}
#endif
