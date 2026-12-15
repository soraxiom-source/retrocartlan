// SPDX-License-Identifier: Apache-2.0
#include "ds_card.h"
#include "dsi_header.h"
#include <nds.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <fat.h>
#include <malloc.h>   // memalign
#include <sys/stat.h>

// Old 3DS text console tends to scroll and "\r overwrite" isn't reliable.
// For stable progress: reserve the last console row as a "status line" and
// never print progress as a new line. Detailed logs still go to SD.

static FILE* g_log = NULL;
static bool  g_sd_ok = false;
static PrintConsole* g_con = NULL;
static bool  g_dump_running = false;
static bool  g_prev_dump_done = false;

// Large stdio buffers reduce FAT/SD overhead drastically.
static char g_log_buf[64 * 1024];

static void ui_init(void)
{
    consoleDemoInit();
    g_con = consoleGetDefault();

    // Ensure a predictable 32x24 console window.
    // We'll reserve the last row (y=23) as a status line.
    consoleSetWindow(g_con, 0, 0, 32, 24);
}

static void fat_init(void)
{
    g_sd_ok = fatInitDefault();
    if (!g_sd_ok) {
        iprintf("fatInitDefault: NG (log disabled)\n");
        return;
    }
}

static void log_vwrite(bool to_screen,
                       const char* fmt,
                       va_list ap)
{
    char buf[512];
    vsnprintf(buf, sizeof(buf), fmt, ap);

    // During dumping, avoid any normal console output. The libnds console scrolls the
    // whole BG map; any newline output during the dump would move our fixed progress rows.
    if (g_dump_running) {
        to_screen = false;
    }

    if (to_screen) {
        iprintf("%s", buf);
    }
    if (g_log) {
        fputs(buf, g_log);
    }
}

static void log_write(bool to_screen,
                      const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vwrite(to_screen, fmt, ap);
    va_end(ap);
}

static void log_init(char* title,
                     char* gamecode)
{
    char logname[12+1+4+4+1];
    snprintf(logname, 22, "%s_%s.txt", title, gamecode);
    logname[21] = 0;
    g_log = fopen(logname, "w");
    if (!g_log) {
        iprintf("log fopen: NG (log disabled)\n");
        return;
    }
    // Buffered log output (avoid per-line flush).
    setvbuf(g_log, g_log_buf, _IOFBF, sizeof(g_log_buf));
}

static void log_done(void)
{
    if (g_log) {
        fflush(g_log);
        fclose(g_log);
        g_log = NULL;
    }
}

static inline uint32_t le32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t header_chip_capacity(const uint8_t header0x200[0x200])
{
    // GBATEK: DS Cartridge Header offset 014h is device capacity;
    // ROM chip size is 128 KiB << device_capacity.
    const uint8_t devcap = header0x200[0x14];
    uint64_t cap = 128ull * 1024ull;
    if (devcap < 32) {
        cap <<= devcap;
    }
    // Clamp to something sane in case header is garbage.
    if (cap < 128ull * 1024ull) {
        cap = 128ull * 1024ull;
    }
    if (cap > 512ull * 1024ull * 1024ull) {
        cap = 512ull * 1024ull * 1024ull;
    }
    return (uint32_t)cap;
}

static unsigned mib10_from_bytes(uint32_t bytes)
{
    // MiB * 10 (one decimal digit), no float.
    return (unsigned)((uint64_t)bytes * 10ull / (1024ull * 1024ull));
}

static int write_pad(FILE* fp, uint32_t bytes, uint8_t fill)
{
    // Big padding buffer reduces FAT overhead.
    static __attribute__((aligned(32))) uint8_t pad[64 * 1024];
    static bool inited = false;
    static uint8_t last_fill = 0;
    if (!inited || last_fill != fill) {
        memset(pad, fill, sizeof(pad));
        inited = true;
        last_fill = fill;
    }

    uint32_t remaining = bytes;
    while (remaining) {
        uint32_t chunk = remaining > (uint32_t)sizeof(pad) ? (uint32_t)sizeof(pad) : remaining;
        if (fwrite(pad, 1, chunk, fp) != chunk) {
            return -1;
        }
        remaining -= chunk;
    }
    return 0;
}

static void sanitize_filename_component(char* dst,
                                        size_t dstsz,
                                        const char* src,
                                        size_t srclen)
{
    if (!dst || dstsz == 0) {
        return;
    }
    size_t out = 0;
    for (size_t i = 0; i < srclen && out + 1 < dstsz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == 0) {
            break;
        }
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            dst[out++] = (char)c;
        } else if (c >= 'a' && c <= 'z') {
            dst[out++] = (char)(c - 'a' + 'A');
        } else {
            // FAT accepts many characters, but keep it simple and portable.
            dst[out++] = '_';
        }
    }
    // Trim trailing underscores.
    while (out > 0 && dst[out - 1] == '_') {
        out--;
    }
    if (out == 0 && dstsz >= 2) {
        dst[0] = 'U';
        dst[1] = 0;
    } else {
        dst[out] = 0;
    }
}

// Create a "full-size" .nds file whose size matches the GBATEK device
// capacity field in the header. Layout follows the public DS cartridge map:
//   - 0x0000..0x0FFF : CMD00 header area
//   - 0x1000..0x3FFF : documented non-readable/zero-filled ROM-image area
//   - 0x4000..0x7FFF : secure area buffer produced by the protocol helper
//   - 0x8000..end    : B7 main-data reads (512B DMA)
static int dump_full_nds_to_sd(uint8_t header0x1000[0x1000],
                               uint32_t chipid,
                               char* fname)
{
    if (!g_sd_ok) {
        log_write(true, "SD not mounted (fatInitDefault failed)\n");
        return -100;
    }

    char gamecode[5];
    uint8_t* header = header0x1000; // alias
    memcpy(gamecode, header + 0x0C, 4);
    gamecode[4] = 0;

    const uint32_t cap = header_chip_capacity(header);
    const uint32_t start = 0x00008000u;

    if (cap <= start) {
        log_write(true, "capacity too small? devcap=0x%02X cap=%lu\n", header[0x14], (unsigned long)cap);
        return -101;
    }

    mkdir("retrocartlan", 0777);
    mkdir("retrocartlan/inbox", 0777);
    char outpath[96], finalpath[96];
    snprintf(outpath, sizeof(outpath), "retrocartlan/inbox/%s.nds.part", fname);
    snprintf(finalpath, sizeof(finalpath), "retrocartlan/inbox/%s.nds", fname);

    unsigned cap_mib10 = mib10_from_bytes(cap);
    log_write(false, "[dump] capacity=%lu bytes (%u.%u MiB)\n",
              (unsigned long)cap, cap_mib10 / 10, cap_mib10 % 10);

    FILE* fp = fopen(outpath, "wb");
    if (!fp) {
        iprintf("fopen: NG\n");
        return -102;
    }

    // Buffered output file (reduce 512B fwrite overhead).
    static char fp_buf[256 * 1024];
    setvbuf(fp, fp_buf, _IOFBF, sizeof(fp_buf));

    // Ensure main-data mode once (B7 will also try if needed)
    uint8_t *secure_area = (uint8_t*)memalign(32, 0x4000);
    if (!secure_area) {
        iprintf("memalign: NG\n");
        return -104;
    }
    memset(secure_area, 0, 0x4000);
    
    int rc = ds_card_enter_main_data_mode((uint32_t *)secure_area, header, chipid);
    if (rc != 0) {
        iprintf("enter main data mode rc=%d\n", rc);
        free(secure_area);
        fclose(fp);
        return rc;
    }

    // After main-data mode is entered, recover NAND header ext area (0x200..0xFFF) via exact helper if needed.
    rc = ds_card_read_header_0x1000_exact(header, chipid, NULL);
    if (rc != 0) {
        iprintf("header exact rc=%d\n", rc);
        free(secure_area);
        fclose(fp);
        return -108;
    }

    // 0x0000..0x0FFF : full header area (exact for NAND if recovered above)
    if (fwrite(header0x1000, 1, 0x1000, fp) != 0x1000) {
        free(secure_area);
        fclose(fp);
        return -103;
    }

    // 0x1000..0x3FFF : not readable area (typically zero-filled in ROM-images)
    if (write_pad(fp, 0x4000u - 0x1000u, 0x00) != 0) {
        free(secure_area);
        fclose(fp);
        return -104;
    }

    if (fwrite(secure_area, 1, 0x4000, fp) != 0x4000) {
        free(secure_area);
        fclose(fp);
        return -104;
    }
    free(secure_area);

    const uint32_t total = cap - start;
    uint32_t done = 0;

    // Chunked write buffer for SD (read 512B blocks into a 128KiB chunk).
    enum { CHUNK_BYTES = 128 * 1024 };
    static __attribute__((aligned(32))) uint8_t chunk[CHUNK_BYTES];
    uint32_t chunk_used = 0;

    // During dumping, suppress normal console output (logs still go to SD).
    g_dump_running = true;

    // Progress output: print only at 12.5% steps so the console never floods.
    const unsigned ui_step_pct10 = 125; // 12.5% in 0.1% units
    unsigned next_ui_pct10 = 0;            // in 0.1% units (0..1000)

    // Show chip capacity in MiB, rounded up (ex: 67108864 -> 64MiB).
    const unsigned cap_mib = (unsigned)((cap + (1024u*1024u - 1u)) / (1024u*1024u));

    iprintf("\n[dump] Progress (12.5%% steps):\n");

    while (done < total) {
        uint32_t addr = start + done;

        rc = ds_card_read_b7_0x200(chunk + chunk_used, addr);
        if (rc != 0) {
            g_dump_running = false;
            iprintf("B7 read failed at 0x%08lX rc=%d\n", (unsigned long)addr, rc);
            fclose(fp);
            return -105;
        }

        chunk_used += 0x200;
        done += 0x200;

        if (chunk_used == CHUNK_BYTES) {
            if (fwrite(chunk, 1, chunk_used, fp) != chunk_used) {
                iprintf("fwrite failed at off=%lu\n", (unsigned long)(done - chunk_used));
                fclose(fp);
                g_dump_running = false;
                return -106;
            }
            chunk_used = 0;
        }

        // Progress: update at 12.5% boundaries.
        unsigned pct10 = (unsigned)((unsigned long long)done * 1000ull / (unsigned long long)total);
        if (pct10 >= next_ui_pct10) {
            // Display progress against the *chip size* (not cap-start).
            unsigned done_mib10 = mib10_from_bytes(start + done);
            iprintf("dump: %u.%u%% %u.%u/%uMiB\n",
                    pct10 / 10, pct10 % 10,
                    done_mib10 / 10, done_mib10 % 10,
                    cap_mib);

            // Next update at +12.5%.
            while (next_ui_pct10 <= pct10) {
                next_ui_pct10 += ui_step_pct10;
            }
            if (next_ui_pct10 > 1000) {
                next_ui_pct10 = 1001;
            }
        }
    }
    // Flush remaining chunk
    if (chunk_used) {
        if (fwrite(chunk, 1, chunk_used, fp) != chunk_used) {
            iprintf("fwrite failed at tail off=%lu\n", (unsigned long)(done - chunk_used));
            fclose(fp);
            g_dump_running = false;
            return -107;
        }
    }

    fclose(fp);

    // .part は3DS側の送信アプリが無視する。完了後だけ原子的に公開する。
    remove(finalpath);
    if (rename(outpath, finalpath) != 0) {
        g_dump_running = false;
        iprintf("rename failed\n");
        return -109;
    }

    g_dump_running = false;

    // Final progress + completion message.
    iprintf("dump complete\n");

    log_write(false, "dump complete: %s (%lu bytes)\n", finalpath, (unsigned long)cap);
    return 0;
}

void output_chipid_to_log(unsigned long chipid)
{
    log_write(false, "chipid=%08lX (", chipid);
    uint8_t flag1 = (chipid >> 24) & 0xFF;
    if ((flag1 & 0x08) == 0x08) {
        log_write(false, "NAND, ");
    }
    else {
        log_write(false, "ROM, ");
    }
    if ((flag1 & 0x10) == 0x10) {
        log_write(false, "3DS, ");
    }
    if ((flag1 & 0x20) == 0x20) {
        log_write(false, "support B5/D6 command, ");
    }
    if ((flag1 & 0x40) == 0x40) {
        log_write(false, "DSi, ");
    }
    if ((flag1 & 0x80) == 0x80) {
        log_write(false, "protocol variant=1: Cmd→Delay→Cmd, SecureArea=0x200×8, ");
    }

    uint8_t flag2 = (chipid >> 16) & 0xFF;
    if ((flag2 & 0x01) == 0x01) {
        log_write(false, "Infrared, ");
    }
    if ((flag2 & 0xFE) != 0) {
        log_write(false, "Unknown flag: %0x02X, ", flag2 & 0xFE);
    }

    uint8_t size = (chipid >> 8) & 0xFF;
    if (0x00 <= size && size <= 0x7F) {
        log_write(false, "%d MB, ", size + 1);
    }
    else if (0xF0 <= size && size <= 0xFF) {
        log_write(false, "%d MB, ", (0x100 - size) * 256);
    }

    switch (chipid & 0xFF) {
    case 0x80:
        log_write(false, "SanDisk)\n");
        break;
    case 0xAE:
        log_write(false, "Noname)\n");
        break;
    case 0xC2:
        log_write(false, "Macronix)\n");
        break;
    case 0xEC:
        log_write(false, "Samsung)\n");
        break;
    default:
        log_write(false, "Unknown)\n");
        break;
    }
}

void output_header_to_log(TwlCartridgeHeader0x1000* header)
{
    log_write(false, "                       game_title=%.12s\n", header->game_title);
    log_write(false, "                        game_code=%.4s\n", header->game_code);
    log_write(false, "                       maker_code=%.2s\n", header->maker_code);
    log_write(false, "                        unit_code=%02x\n", header->unit_code);
    log_write(false, "           encryption_seed_select=%02x\n", header->encryption_seed_select);
    log_write(false, "                  device_capacity=%02x\n", header->device_capacity);
    log_write(false, "                      rom_version=%02x\n", header->rom_version);
    log_write(false, "                        autostart=%02x\n", header->autostart);
    log_write(false, "                  arm9_rom_offset=%08x\n", header->arm9_rom_offset);
    log_write(false, "               arm9_entry_address=%08x\n", header->arm9_entry_address);
    log_write(false, "                 arm9_ram_address=%08x\n", header->arm9_ram_address);
    log_write(false, "                        arm9_size=%08x\n", header->arm9_size);
    log_write(false, "                  arm7_rom_offset=%08x\n", header->arm7_rom_offset);
    log_write(false, "               arm7_entry_address=%08x\n", header->arm7_entry_address);
    log_write(false, "                 arm7_ram_address=%08x\n", header->arm7_ram_address);
    log_write(false, "                        arm7_size=%08x\n", header->arm7_size);
    log_write(false, "                       fnt_offset=%08x\n", header->fnt_offset);
    log_write(false, "                         fnt_size=%08x\n", header->fnt_size);
    log_write(false, "                       fat_offset=%08x\n", header->fat_offset);
    log_write(false, "                         fat_size=%08x\n", header->fat_size);
    log_write(false, "              arm9_overlay_offset=%08x\n", header->arm9_overlay_offset);
    log_write(false, "                arm9_overlay_size=%08x\n", header->arm9_overlay_size);
    log_write(false, "              arm7_overlay_offset=%08x\n", header->arm7_overlay_offset);
    log_write(false, "                arm7_overlay_size=%08x\n", header->arm7_overlay_size);
    log_write(false, "           romctrl_normal_setting=%08x\n", header->romctrl_normal_setting);
    log_write(false, "             romctrl_key1_setting=%08x\n", header->romctrl_key1_setting);
    log_write(false, "                icon_title_offset=%08x\n", header->icon_title_offset);
    log_write(false, "                secure_area_crc16=%04x\n", header->secure_area_crc16);
    log_write(false, "                secure_area_delay=%04x\n", header->secure_area_delay);
    log_write(false, "               arm9_autoload_hook=%08x\n", header->arm9_autoload_hook);
    log_write(false, "               arm7_autoload_hook=%08x\n", header->arm7_autoload_hook);
    log_write(false, "              secure_area_disable=%02x %02x %02x %02x %02x %02x %02x %02x\n", header->secure_area_disable[0], header->secure_area_disable[1],
                                                                                                    header->secure_area_disable[2], header->secure_area_disable[3],
                                                                                                    header->secure_area_disable[4], header->secure_area_disable[5],
                                                                                                    header->secure_area_disable[6], header->secure_area_disable[7]);
    log_write(false, "total_used_rom_size_excluding_twl=%08x (%lu)\n", header->total_used_rom_size_excluding_twl, header->total_used_rom_size_excluding_twl);
    log_write(false, "                  rom_header_size=%08x\n", header->rom_header_size);
    log_write(false, "            arm9_params_table_off=%08x\n", header->arm9_params_table_off);
    log_write(false, "            arm7_params_table_off=%08x\n", header->dsi_08C_block.arm7_params_table_off);
    log_write(false, "      ntr_rom_region_end_div80000=%04x\n", header->dsi_08C_block.ntr_rom_region_end_div80000);
    log_write(false, "    twl_rom_region_start_div80000=%04x\n", header->dsi_08C_block.twl_rom_region_start_div80000);
    log_write(false, "             nand_end_of_rom_area=%04x\n", header->nand_end_of_rom_area);
    log_write(false, "            nand_start_of_rw_area=%04x\n", header->nand_start_of_rw_area);
    log_write(false, "              nintendo_logo_crc16=%04x\n", header->nintendo_logo_crc16);
    log_write(false, "                     header_crc16=%04x\n", header->header_crc16);
    log_write(false, "                 debug_rom_offset=%08x\n", header->debug_rom_offset);
    log_write(false, "                       debug_size=%08x\n", header->debug_size);
    log_write(false, "                debug_ram_address=%08x\n", header->debug_ram_address);
}

void print_usage(void)
{
    iprintf("START=exit\n"
            "    A=dump .nds\n");
}

int main(void)
{
    ui_init();
    fat_init();
    print_usage();

    while (1) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_START) {
            break;
        }
        else if (keysDown() & KEY_A) {
            // If a previous dump was completed, clear the screen so a newly inserted
            // cartridge starts with a clean display.
            if (g_prev_dump_done) {
                consoleClear();
                print_usage();
                g_prev_dump_done = false;
            }

            // When dumping multiple cartridges, Slot-1 can stay in KEY2/main-data mode.
            // Reset the bus so header/chipid reads always start from a clean state.
            ds_card_reset_bus();
            for (int i = 0; i < 30; i++) {
                swiWaitForVBlank();
            }

            uint32_t chipid = 0;
            int rc_chip = -1;

            ALIGN(32) uint8_t header[0x1000];
            int rc_header = -1;

            // After swapping cartridges, Slot-1 may need a short settle time.
            // Retry a few times with a bus reset to make consecutive dumps reliable.
            for (int attempt = 0; attempt < 3; attempt++) {
                memset(header, 0, sizeof(header));
                rc_chip = ds_card_read_chip_id(&chipid);
                if (rc_chip == 0) {
                    rc_header = ds_card_read_header_0x1000(header);
                } else {
                    // Fall back to basic header read when Chip ID is unavailable.
                    rc_header = ds_card_read_header_0x1000(header);
                }
                if (rc_header == 0) {
                    break;
                }

                iprintf("header read failed (rc=%d), retry...\n", rc_header);
                ds_card_reset_bus();
                for (int i = 0; i < 30; i++) {
                    swiWaitForVBlank();
                }
            }

            if (rc_header != 0) {
                iprintf("header read failed (rc=%d)\n", rc_header);
                iprintf("reinsert cart and press A\n");
                g_prev_dump_done = true;
                continue;
            }


            char title_raw[13];
            memcpy(title_raw, header + 0x00, 12);
            title_raw[12] = 0;

            char gamecode_raw[5];
            memcpy(gamecode_raw, header + 0x0C, 4);
            gamecode_raw[4] = 0;

            // Use sanitized ASCII components for filenames (avoid FAT-unfriendly bytes if header is odd).
            char title[13];
            char gamecode[5];
            sanitize_filename_component(title, sizeof(title), title_raw, 12);
            sanitize_filename_component(gamecode, sizeof(gamecode), gamecode_raw, 4);

            const uint32_t cap = header_chip_capacity(header);
            // GBATEK: offset 080h is total used ROM size; show it for diagnostics,
            // but write the output at chip-capacity size for full dump compatibility.
            const uint32_t used = le32(header + 0x80);

            // Screen: minimal summary
            iprintf("    title: %.12s\n", title_raw);
            iprintf(" gamecode: %.4s\n", gamecode_raw);
            iprintf("   chipid: %08lX (%s)\n", (unsigned long)chipid, (rc_chip == 0) ? "OK" : "NG");
            iprintf(" capacity: %lu (%lu MiB)\n", (unsigned long)cap, (unsigned long)((cap + (1024u*1024u-1)) / (1024u*1024u)));
            iprintf("used(hdr): %lu\n", (unsigned long)used);

            // File log: more details
            log_init(title, gamecode);
            output_chipid_to_log((unsigned long)chipid);
            output_header_to_log((TwlCartridgeHeader0x1000*)header);

            // Dump full-size file
            char fname[12+1+4+1];
            snprintf(fname, sizeof(fname), "%s_%s", title, gamecode);
            fname[sizeof(fname)-1] = 0;

            iprintf("writing: %s.nds\n", fname);

            int rc = dump_full_nds_to_sd(header, chipid, fname);
            if (g_log) {
                log_done();
                iprintf("log: %s.txt\n", fname);
            }
            if (rc != 0) {
                iprintf("dump failed (rc=%d)\n", rc);
            }
            // Reset the bus to make the next cartridge insertion more reliable.
            ds_card_reset_bus();
            g_prev_dump_done = true;
        }
    }
    return 0;
}
