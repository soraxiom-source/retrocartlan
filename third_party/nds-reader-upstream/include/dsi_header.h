// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

#ifndef PACKED
  #if defined(__GNUC__)
    #define PACKED __attribute__((packed))
  #else
    #define PACKED
    #pragma pack(push, 1)
  #endif
#endif

// GBATEK "DSi Cartridge Header" 000h..FFFh (0x1000 bytes)
// https://problemkaputt.de/gbatek-ds-cartridge-header.htm
// https://problemkaputt.de/gbatek-dsi-cartridge-header.htm
typedef struct PACKED TwlCartridgeHeader0x1000
{
	// ---- 000h..15Fh: (mostly) old NDS header entries ----
	char     game_title[12];                        // 000h
	char     game_code[4];                          // 00Ch
	char     maker_code[2];                         // 010h
	uint8_t  unit_code;                             // 012h (DSi: 02/03)
	uint8_t  encryption_seed_select;                // 013h
	uint8_t  device_capacity;                       // 014h
	uint8_t  reserved_015[7];                       // 015h..01Bh

	union {                                         // 01Ch
		uint8_t reserved_01C;                       // NDS: reserved
		uint8_t dsi_flags_01C;                      // DSi: flags (modcrypt etc)
	};

	union {                                         // 01Dh
		uint8_t nds_region_01D;                     // NDS: region
		uint8_t dsi_permit_jump_01D;                // DSi: permit jump
	};

	uint8_t  rom_version;                           // 01Eh
	uint8_t  autostart;                             // 01Fh

	uint32_t arm9_rom_offset;                       // 020h
	uint32_t arm9_entry_address;                    // 024h
	uint32_t arm9_ram_address;                      // 028h
	uint32_t arm9_size;                             // 02Ch
	uint32_t arm7_rom_offset;                       // 030h
	uint32_t arm7_entry_address;                    // 034h
	uint32_t arm7_ram_address;                      // 038h
	uint32_t arm7_size;                             // 03Ch

	uint32_t fnt_offset;                            // 040h
	uint32_t fnt_size;                              // 044h
	uint32_t fat_offset;                            // 048h
	uint32_t fat_size;                              // 04Ch
	uint32_t arm9_overlay_offset;                   // 050h
	uint32_t arm9_overlay_size;                     // 054h
	uint32_t arm7_overlay_offset;                   // 058h
	uint32_t arm7_overlay_size;                     // 05Ch

	uint32_t romctrl_normal_setting;                // 060h
	uint32_t romctrl_key1_setting;                  // 064h
	uint32_t icon_title_offset;                     // 068h

	uint16_t secure_area_crc16;                     // 06Ch
	uint16_t secure_area_delay;                     // 06Eh

	uint32_t arm9_autoload_hook;                    // 070h
	uint32_t arm7_autoload_hook;                    // 074h
	uint8_t  secure_area_disable[8];                // 078h..07Fh

	uint32_t total_used_rom_size_excluding_twl;     // 080h (DSi: excludes DSi area)
	uint32_t rom_header_size;                       // 084h (usually 0x4000)

	union {                                         // 088h
		uint32_t unknown_088;                       // NDS: unknown
		uint32_t arm9_params_table_off;             // DSi: ARM9 params table offset (??)
	};

	union {                                         // 08Ch..093h & 090h..093h special meaning on DSi
		uint8_t  reserved_08C_093[8];               // generic view
		struct {
			uint32_t arm7_params_table_off;         // 08Ch (??)
			uint16_t ntr_rom_region_end_div80000;   // 090h
			uint16_t twl_rom_region_start_div80000; // 092h
		} dsi_08C_block;
	};

	uint16_t nand_end_of_rom_area;                  // 094h (DSi differs in units per GBATEK)
	uint16_t nand_start_of_rw_area;                 // 096h
	uint8_t  reserved_098[0x18];                    // 098h..0AFh
	uint8_t  reserved_0B0[0x10];                    // 0B0h..0BFh

	uint8_t  nintendo_logo[0x9C];                   // 0C0h..15Bh
	uint16_t nintendo_logo_crc16;                   // 15Ch
	uint16_t header_crc16;                          // 15Eh

	// ---- 160h..17Fh: debug/reserved (still part of the "first 180h bytes") ----
	uint32_t debug_rom_offset;                      // 160h
	uint32_t debug_size;                            // 164h
	uint32_t debug_ram_address;                     // 168h
	uint32_t reserved_16C;                          // 16Ch
	uint8_t  reserved_170_17F[0x10];                // 170h..17Fh

	// ---- 180h..1FFh; Reserved (NDS) ----
	// ---- 180h..1AFh: MBK/WRAM settings ----
	uint8_t  mbk1_5_wram_slots[20];                 // 180h size=20 (decimal) => 0x14 bytes
	uint8_t  mbk6_8_arm9[12];                       // 194h size=12 (dec) => 0x0C
	uint8_t  mbk6_8_arm7[12];                       // 1A0h
	uint8_t  mbk9_wram_wp[3];                       // 1ACh
	uint8_t  wramcnt_1AF;                           // 1AFh

	// ---- 1B0h..23Fh: region/access/ARM9i/ARM7i/digests/etc ----
	uint32_t region_flags;                          // 1B0h
	uint32_t access_control;                        // 1B4h (AES key select etc)
	uint32_t arm7_scfg_ext7;                        // 1B8h
	uint8_t  reserved_1BC[3];                       // 1BCh..1BEh
	uint8_t  flags_1BF;                             // 1BFh

	uint32_t arm9i_rom_offset;                      // 1C0h
	uint32_t reserved_1C4;                          // 1C4h
	uint32_t arm9i_ram_address;                     // 1C8h
	uint32_t arm9i_size;                            // 1CCh

	uint32_t arm7i_rom_offset;                      // 1D0h
	uint32_t sdmmc_devlist_arm7_addr;               // 1D4h
	uint32_t arm7i_ram_address;                     // 1D8h
	uint32_t arm7i_size;                            // 1DCh

	uint32_t digest_ntr_offset;                     // 1E0h
	uint32_t digest_ntr_length;                     // 1E4h
	uint32_t digest_twl_offset;                     // 1E8h
	uint32_t digest_twl_length;                     // 1ECh

	uint32_t digest_sector_table_off;               // 1F0h
	uint32_t digest_sector_table_len;               // 1F4h
	uint32_t digest_block_table_off;                // 1F8h
	uint32_t digest_block_table_len;                // 1FCh

	uint32_t digest_sector_size;                    // 200h
	uint32_t digest_block_sectorcount;              // 204h
	uint32_t icon_title_size;                       // 208h

	uint8_t  shared2_0000_size_unit;                // 20Ch
	uint8_t  shared2_0001_size_unit;                // 20Dh
	uint8_t  eula_version_20E;                      // 20Eh
	uint8_t  use_ratings_20F;                       // 20Fh

	uint32_t total_used_rom_size_including_twl;     // 210h
	uint8_t  shared2_0002_size_unit;                // 214h
	uint8_t  shared2_0003_size_unit;                // 215h
	uint8_t  shared2_0004_size_unit;                // 216h
	uint8_t  shared2_0005_size_unit;                // 217h

	uint32_t arm9i_params_table_off;                // 218h
	uint32_t arm7i_params_table_off;                // 21Ch

	uint32_t modcrypt1_offset;                      // 220h
	uint32_t modcrypt1_size;                        // 224h
	uint32_t modcrypt2_offset;                      // 228h
	uint32_t modcrypt2_size;                        // 22Ch

	uint32_t title_id_emagcode;                     // 230h (gamecode reversed)
	uint8_t  title_id_filetype;                     // 234h
	uint8_t  title_id_zero_235;                     // 235h
	uint8_t  title_id_three_236;                    // 236h
	uint8_t  title_id_zero_237;                     // 237h
	uint32_t public_sav_size_bytes;                 // 238h
	uint32_t private_sav_size_bytes;                // 23Ch

	uint8_t  reserved_240_2EF[176];                 // 240h size=176 (dec) => 0xB0 bytes

	// ---- 2F0h..2FFh: ratings ----
	uint8_t  age_ratings[0x10];                     // 2F0h..2FFh

	// ---- 300h..3B3h: SHA1-HMAC blocks (each 20 bytes) ----
	uint8_t  hmac_arm9_secure[20];                  // 300h
	uint8_t  hmac_arm7[20];                         // 314h
	uint8_t  hmac_digest_master[20];                // 328h
	uint8_t  hmac_icon_title[20];                   // 33Ch
	uint8_t  hmac_arm9i[20];                        // 350h
	uint8_t  hmac_arm7i[20];                        // 364h
	uint8_t  reserved_378[20];                      // 378h
	uint8_t  reserved_38C[20];                      // 38Ch
	uint8_t  hmac_arm9_no_secure[20];               // 3A0h

	uint8_t  reserved_3B4_DFF[2636];                // 3B4h size=2636 (dec) => ends at E00h

	// ---- E00h..F7Fh: reserved unchecked region ----
	uint8_t  reserved_E00_F7F[0x180];               // E00h size=180h

	// ---- F80h..FFFh: RSA signature ----
	uint8_t  rsa_signature[0x80];                   // F80h size=80h
} TwlCartridgeHeader0x1000;

_Static_assert(sizeof(TwlCartridgeHeader0x1000) == 0x1000, "TWL header must be 0x1000 bytes");

#ifndef PACKED
  #if !defined(__GNUC__)
    #pragma pack(pop)
  #endif
#endif
