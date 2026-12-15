#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <switch.h>

#include "../common/fsutil.h"
#include "../common/sha256.h"
#include "retrofreak_usb.h"

enum { VID = 0xf00d, PID = 0x1337, HEADER = 0x800, CHUNK = 0x8000, BUFFER = 0x1000 };
enum { SFC = 1, MD = 2, FC = 3, GB = 5, GBA = 6, SMS = 7, PCE = 8, GB_BANK = 0x4000 };
enum { GB_PLAIN, GB_MBC1, GB_MBC2, GB_MBC3, GB_MBC5, GB_MBC1M16, GB_MBC1M32 };
static u8 transfer[BUFFER] __attribute__((aligned(BUFFER)));
static u8 pending[BUFFER];
static size_t pending_start, pending_end;

typedef struct {
    UsbHsClientIfSession control, data;
    UsbHsClientEpSession in, out;
    bool in_open, out_open, active;
    u8 control_number, cart_type;
} Reader;

static bool check(const char *step, Result rc) {
    if (R_SUCCEEDED(rc)) return true;
    rclan_log("RetroFreak USB %s failed: 0x%08X", step, (unsigned)rc);
    return false;
}

static u32 le32(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static bool bulk(UsbHsClientEpSession *ep, u32 size, u32 *received) {
    Event *event = usbHsEpGetXferEvent(ep);
    u32 id;
    eventClear(event);
    if (!check("USB submit", usbHsEpPostBufferAsync(ep, transfer, size, 0, &id))) return false;
    if (!check("USB wait (3s max)", eventWait(event, 3000000000ULL))) return false;
    UsbHsXferReport report;
    u32 count = 0;
    if (!check("USB result", usbHsEpGetXferReport(ep, &report, 1, &count))) return false;
    if (count != 1 || report.xferId != id || report.transferredSize > size) {
        puts("Unexpected USB transfer report.");
        return false;
    }
    if (!check("USB transfer", report.res)) return false;
    *received = report.transferredSize;
    return true;
}

static bool read_bytes(Reader *r, void *destination, size_t size) {
    u8 *dst = destination;
    while (size) {
        if (pending_start == pending_end) {
            u32 got;
            if (!bulk(&r->in, sizeof transfer, &got)) return false;
            if (!got) {
                // CDC may end an exact-packet response with a zero-length packet.
                if (!bulk(&r->in, sizeof transfer, &got) || !got) return false;
            }
            memcpy(pending, transfer, got);
            pending_start = 0;
            pending_end = got;
        }
        size_t available = pending_end - pending_start;
        size_t n = size < available ? size : available;
        if (dst) {
            memcpy(dst, pending + pending_start, n);
            dst += n;
        }
        size -= n;
        pending_start += n;
    }
    return true;
}

static bool send_words(Reader *r, const u32 *words, size_t count) {
    u32 n = (u32)(count * 4), sent = 0;
    for (size_t i = 0; i < count; i++) {
        for (size_t j = 0; j < 4; j++) transfer[i * 4 + j] = (u8)(words[i] >> (j * 8));
    }
    if (!bulk(&r->out, n, &sent)) return false;
    if (sent != n) {
        puts("USB command was truncated.");
        return false;
    }
    return true;
}

static bool reply(Reader *r, u32 *length) {
    u8 header[8];
    if (!read_bytes(r, header, sizeof header)) return false;
    u32 status = le32(header);
    *length = le32(header + 4);
    if (status == 0) return true;
    printf("Adapter status: 0x%08X (length %u)\n", (unsigned)status, (unsigned)*length);
    return false;
}

static bool command_empty(Reader *r, bool init) {
    static const u32 start[] = {4, 4, 0, 0}, mode[] = {5, 0, 0};
    u32 length;
    return send_words(r, init ? start : mode, init ? 4 : 3) && reply(r, &length) && length == 0;
}

static bool start_mode(Reader *r, u32 mode) {
    const u32 words[] = {4, 4, 0, mode};
    u32 length;
    if (!send_words(r, words, 4) || !reply(r, &length) || length ||
        !command_empty(r, false)) return false;
    svcSleepThread(200000000);
    return true;
}

static bool sfc_mode(Reader *r, u32 mode) {
    const u32 words[] = {0x2f, 8, 0, 0, mode};
    u32 length;
    return send_words(r, words, 5) && reply(r, &length) && !length;
}

static bool request_type(Reader *r) {
    static const u32 query[] = {6, 0, 4};
    return send_words(r, query, 3);
}

static bool read_type(Reader *r, u8 *type) {
    u32 length;
    u8 payload[4] = {0};
    if (!reply(r, &length)) return false;
    if (length != 0 && length != sizeof payload) {
        printf("Unexpected cart response length: %u\n", (unsigned)length);
        return false;
    }
    if (length && !read_bytes(r, payload, length)) return false;
    *type = payload[0];
    return true;
}

static const char *unsupported_type(u8 first, u8 latest) {
    if (first != latest) return NULL;
    switch (latest) {
    case FC: return "FC／NESのUSB直結読み取りはまだ対応していません。";
    case SMS: return "マークIII／SMSのUSB直結読み取りはまだ対応していません。";
    case PCE: return "PCエンジンのUSB直結読み取りはまだ対応していません。";
    default: return NULL;
    }
}

static UsbHsClientIfSession *control_interface(Reader *r) {
    return usbHsIfIsActive(&r->control) ? &r->control : &r->data;
}

static bool open_reader(Reader *r) {
    const UsbHsInterfaceFilter filter = {
        .Flags = UsbHsInterfaceFilterFlags_idVendor | UsbHsInterfaceFilterFlags_idProduct,
        .idVendor = VID, .idProduct = PID,
    };
    UsbHsInterface interfaces[8];
    s32 count = 0;
    if (!check("USB scan", usbHsQueryAvailableInterfaces(&filter, interfaces, sizeof interfaces, &count))) return false;
    if (!count) {
        s32 seen = 0;
        if (R_SUCCEEDED(usbHsQueryAllInterfaces(&filter, interfaces, sizeof interfaces, &seen)) && seen > 0) {
            puts("RetroFreak detected, but its USB interface is busy.");
        } else {
            puts("RetroFreak f00d:1337 was not detected.");
            puts("Check the OTG adapter, cable, and power.");
        }
        return false;
    }
    printf("RetroFreak detected (%d USB interfaces).\n", (int)count);
    UsbHsInterface *data = NULL, *comm = NULL;
    const size_t capacity = sizeof interfaces / sizeof interfaces[0];
    for (size_t i = 0; i < capacity && i < (size_t)count; i++) {
        UsbHsInterface *it = &interfaces[i];
        const struct usb_interface_descriptor *desc = &it->inf.interface_desc;
        if (desc->bInterfaceClass == 0x0a && !data) data = it;
    }
    if (!data) {
        puts("CDC Data interface is unavailable.");
        return false;
    }
    for (size_t i = 0; i < capacity && i < (size_t)count; i++) {
        UsbHsInterface *it = &interfaces[i];
        if (it->deviceID == data->deviceID && it->busID == data->busID &&
            it->inf.interface_desc.bInterfaceClass == 0x02) {
            comm = it;
            break;
        }
    }
    if (comm) {
        r->control_number = comm->inf.interface_desc.bInterfaceNumber;
        if (!check("Open CDC Control", usbHsAcquireUsbIf(&r->control, comm))) return false;
    }
    if (!check("Open CDC Data", usbHsAcquireUsbIf(&r->data, data))) return false;
    struct usb_endpoint_descriptor in = {0}, out = {0};
    const UsbHsInterfaceInfo *info = &r->data.inf.inf;
    for (size_t i = 0; i < 15; i++) {
        const struct usb_endpoint_descriptor *descs[] = {
            &info->input_endpoint_descs[i], &info->output_endpoint_descs[i],
        };
        for (size_t j = 0; j < 2; j++) {
            const struct usb_endpoint_descriptor *ep = descs[j];
            if (!ep->bLength || (ep->bmAttributes & 3) != 2) continue;
            if (ep->bEndpointAddress & 0x80) in = *ep;
            else out = *ep;
        }
    }
    if (!in.bLength || !out.bLength) {
        puts("CDC bulk endpoints were not found.");
        return false;
    }
    if (!check("Open bulk IN", usbHsIfOpenUsbEp(&r->data, &r->in, 1, BUFFER, &in))) return false;
    r->in_open = true;
    if (!check("Open bulk OUT", usbHsIfOpenUsbEp(&r->data, &r->out, 1, BUFFER, &out))) return false;
    r->out_open = true;

    static const u8 line_coding[] = {0x00, 0xc2, 0x01, 0x00, 0, 0, 8};  // 115200 8N1
    memcpy(transfer, line_coding, sizeof line_coding);
    u32 actual = 0;
    if (R_FAILED(usbHsIfCtrlXfer(control_interface(r), 0x21, 0x20, 0, r->control_number,
                               sizeof line_coding, transfer, &actual))) {
        puts("Set line coding was not accepted. Trying DTR/RTS.");
    }
    r->active = check("Set DTR/RTS", usbHsIfCtrlXfer(control_interface(r), 0x21, 0x22, 3,
                                                    r->control_number, 0, transfer, &actual));
    return r->active;
}

static void close_reader(Reader *r) {
    if (r->out_open) usbHsEpClose(&r->out);
    if (r->in_open) usbHsEpClose(&r->in);
    if (r->active) {
        u32 unused = 0;
        usbHsIfCtrlXfer(control_interface(r), 0x21, 0x22, 0, r->control_number, 0, transfer, &unused);
    }
    if (usbHsIfIsActive(&r->data)) usbHsIfClose(&r->data);
    if (usbHsIfIsActive(&r->control)) usbHsIfClose(&r->control);
}

static bool read_cart(Reader *r, u32 command, u32 address, u8 *data, u32 size) {
    const u32 words[] = {command, 8, size, address, size};
    u8 type = 0;
    u32 length = 0;
    return send_words(r, words, 5) && reply(r, &length) && length == size &&
           request_type(r) && read_bytes(r, data, size) && read_type(r, &type) && type == r->cart_type;
}

static bool read_rom(Reader *r, u32 address, u8 *data, u32 size) {
    return read_cart(r, 0x1f, address, data, size);
}

static bool gba_code(const u8 *header, char code[17]) {
    u8 checksum = 0xe7;
    for (size_t i = 0xa0; i < 0xbd; i++) checksum -= header[i];
    if (checksum != header[0xbd] || header[0xb2] != 0x96) return false;
    for (size_t i = 0; i < 4; i++) {
        u8 c = header[0xac + i];
        if (!(c >= '0' && c <= '9') && !(c >= 'A' && c <= 'Z')) return false;
        code[i] = c;
    }
    code[4] = 0;
    return true;
}

static void ascii_field(char *out, size_t capacity, const u8 *src, size_t n) {
    size_t len = 0;
    while (len < n && len + 1 < capacity && src[len]) {
        out[len] = src[len] >= 0x20 && src[len] <= 0x7e ? (char)src[len] : '?';
        len++;
    }
    while (len && out[len - 1] == ' ') len--;
    out[len] = 0;
}

static u32 be32(const u8 *p) {
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static size_t header_size(const Reader *r) {
    switch (r->cart_type) {
    case GB: return 0x50;
    case MD: return 0x100;
    case SFC: return 48;
    default: return HEADER;
    }
}

static bool read_header(Reader *r, u8 *header) {
    switch (r->cart_type) {
    case GB: return read_cart(r, 0x1b, 0x100, header, 0x50);
    case MD:
        for (u32 n = 0; n < 0x100; n += 16)
            if (!read_cart(r, 13, 0x100 + n, header + n, 16)) return false;
        return true;
    case SFC: return read_cart(r, 7, 0xffb0, header, 48);
    default: return read_rom(r, 0, header, HEADER);
    }
}

static const char *parse_header(RfUsbCart *cart, const u8 *h) {
    if (cart->type == GBA) {
        if (!gba_code(h, cart->code)) return "GBAヘッダーが一致しません。挿し直してください。";
        ascii_field(cart->title, sizeof cart->title, h + 0xa0, 12);
        snprintf(cart->platform, sizeof cart->platform, "GBA");
        snprintf(cart->file_id, sizeof cart->file_id, "%s", cart->code);
        return NULL;
    }
    if (cart->type == GB) {
        static const u8 logo[] = {0xce, 0xed, 0x66, 0x66};
        u8 sum = 0;
        for (size_t i = 0x34; i < 0x4d; i++) sum -= h[i] + 1;
        if (memcmp(h + 4, logo, sizeof logo) || sum != h[0x4d])
            return "GB／GBCヘッダーが一致しません。挿し直してください。";
        const u8 type = h[0x47], size = h[0x48];
        const bool gbc = (h[0x43] & 0x80) != 0;
        snprintf(cart->platform, sizeof cart->platform, "%s", gbc ? "GBC" : "GB");
        ascii_field(cart->title, sizeof cart->title, h + 0x34, gbc ? 11 : 16);
        if (gbc) ascii_field(cart->code, sizeof cart->code, h + 0x3f, 4);
        if (size <= 8) cart->rom_size = 0x8000u << size;
        else if (size >= 0x52 && size <= 0x54) cart->rom_size = (72u + (size - 0x52) * 8u + (size == 0x54 ? 8u : 0u)) * GB_BANK;
        if (type == 0 || type == 8 || type == 9) cart->mapper = GB_PLAIN;
        else if (type >= 1 && type <= 3) cart->mapper = GB_MBC1;
        else if (type == 5 || type == 6) cart->mapper = GB_MBC2;
        else if (type >= 0x0f && type <= 0x13) cart->mapper = GB_MBC3;
        else if (type >= 0x19 && type <= 0x1e) cart->mapper = GB_MBC5;
        else return "このGB／GBCカートリッジのマッパーは未対応です。";
        static const u16 caps[] = {2, 128, 16, 128, 512};
        if (!cart->rom_size || cart->rom_size / GB_BANK > caps[cart->mapper])
            return "このGB／GBCカートリッジのROM容量は未対応です。";
        return NULL;
    }
    if (cart->type == MD) {
        u32 begin = be32(h + 0xa0), end = be32(h + 0xa4);
        if (memcmp(h, "SEGA", 4) || begin != 0 || end < 0x1ff || end >= 0x400000 || !(end & 1))
            return "MDヘッダーまたは通常のROM容量を確認できませんでした。";
        if (!memcmp(h + 0x20, "SONIC & KNUCKLES", 16) ||
            !memcmp(h + 0x20, "SUPER STREET FIGHTER2", 20) ||
            (!memcmp(h + 0x20, "MORTAL KOMBAT", 13) && end >= 0x200000))
            return "このMDカートリッジの特殊マッパーは未対応です。";
        char region[4];
        ascii_field(region, sizeof region, h + 0xf0, 3);
        bool japan = region[0] == 'J' && !strpbrk(region, "UE48");
        snprintf(cart->platform, sizeof cart->platform, "%s", japan || !region[0] ? "MD" : "GENESIS");
        ascii_field(cart->title, sizeof cart->title, h + (japan ? 0x20 : 0x50), 48);
        if (!cart->title[0]) ascii_field(cart->title, sizeof cart->title, h + 0x20, 48);
        ascii_field(cart->code, sizeof cart->code, h + 0x80, 14);
        cart->rom_size = end + 1;
        return NULL;
    }
    u16 sum = h[46] | (h[47] << 8), comp = h[44] | (h[45] << 8);
    if ((u16)(sum ^ comp) != 0xffff || h[39] < 5 || h[39] > 12)
        return "SFCヘッダーが一致しないか、容量に対応していません。";
    cart->rom_size = 1024u << h[39];
    cart->mapper = h[37];
    if (h[38] > 2 || (cart->mapper != 0x20 && cart->mapper != 0x30 &&
                      cart->mapper != 0x21 && cart->mapper != 0x31) ||
        (!(cart->mapper & 1) && cart->rom_size > 0x200000))
        return "このSFCカートリッジの特殊マッパーは未対応です。";
    snprintf(cart->platform, sizeof cart->platform, "%s", h[41] == 0 ? "SFC" : "SNES");
    ascii_field(cart->title, sizeof cart->title, h + 16, 21);
    if (h[42] == 0x33) ascii_field(cart->code, sizeof cart->code, h + 2, 4);
    return NULL;
}

const char *rf_usb_rom_extension(const RfUsbCart *cart) {
    if (cart->type == SFC) return ".sfc";
    if (cart->type == MD) return ".md";
    if (cart->type == GB) return !strcmp(cart->platform, "GBC") ? ".gbc" : ".gb";
    return ".gba";
}

void rf_usb_saved_header_range(const RfUsbCart *cart, uint32_t *offset, uint32_t *length) {
    switch (cart->type) {
    case SFC: *offset = (cart->mapper & 1) ? 0xffb0 : 0x7fb0; *length = 48; break;
    case MD: *offset = 0x100; *length = 0x100; break;
    case GB: *offset = 0x100; *length = 0x50; break;
    default: *offset = 0; *length = HEADER; break;
    }
}

/* Match the existing Mac reader's size probes at power-of-two boundaries. */
static bool rom_boundary(const u8 *block, const u8 *first, u32 address) {
    if (!memcmp(block, first, CHUNK)) return true;
    bool erased = true, open_bus = true;
    for (size_t i = 0; i < CHUNK && erased; i++) erased = block[i] == 0xff;
    for (size_t i = 0; i < 32 && open_bus; i++) {
        u16 word = block[i * 2] | (block[i * 2 + 1] << 8);
        open_bus = word == (u16)(address / 2 + i);
    }
    return erased || open_bus;
}

/* These addresses only control ROM banking. The cartridge RAM remains disabled. */
static bool gb_register(Reader *r, u32 address, u8 value) {
    if (address != 0x2100 && address != 0x3000 && address != 0x4000 && address != 0x6000) return false;
    const u32 words[] = {0x1c, 8, 1, address, 1};
    u32 length, sent;
    if (!send_words(r, words, 5) || !reply(r, &length) || length) return false;
    transfer[0] = value;
    return bulk(&r->out, 1, &sent) && sent == 1 && reply(r, &length) && !length;
}

static bool mbc1_select(Reader *r, u32 high, u32 low, bool fixed) {
    return gb_register(r, 0x2100, low) && gb_register(r, 0x4000, high) &&
           gb_register(r, 0x6000, fixed);
}

static bool gb_bank(Reader *r, u8 mapper, u32 bank, u8 *buffer) {
    u32 address = bank ? GB_BANK : 0;
    switch (mapper) {
    case GB_MBC1:
        if (!mbc1_select(r, bank >> 5, bank & 31, !(bank & 31))) return false;
        if (!(bank & 31)) address = 0;
        break;
    case GB_MBC1M16:
    case GB_MBC1M32: {
        const u32 per = mapper == GB_MBC1M16 ? 16 : 32;
        u32 low = bank % per;
        if (!mbc1_select(r, bank / per, low, !low)) return false;
        address = low ? GB_BANK : 0;
        break;
    }
    case GB_MBC2:
    case GB_MBC3:
        if (!gb_register(r, 0x2100, (u8)bank)) return false;
        break;
    case GB_MBC5:
        if (!gb_register(r, 0x2100, (u8)bank) || !gb_register(r, 0x3000, bank >> 8)) return false;
        break;
    }
    return read_cart(r, 0x1b, address, buffer, GB_BANK);
}

static bool gb_multicart(Reader *r, RfUsbCart *cart, u8 *a, u8 *b) {
    if (!mbc1_select(r, 0, 1, true) || !read_cart(r, 0x1b, GB_BANK, a, GB_BANK) ||
        !mbc1_select(r, 0, 17, true) || !read_cart(r, 0x1b, GB_BANK, b, GB_BANK)) return false;
    if (!memcmp(a, b, GB_BANK)) {
        cart->mapper = GB_MBC1M16;
        return true;
    }
    if (!mbc1_select(r, 1, 0, false) || !read_cart(r, 0x1b, GB_BANK, a, GB_BANK) ||
        !mbc1_select(r, 1, 1, false) || !read_cart(r, 0x1b, GB_BANK, b, GB_BANK)) return false;
    if (!memcmp(a, b, GB_BANK)) cart->mapper = GB_MBC1M32;
    return true;
}

static bool read_rom_block(Reader *r, const RfUsbCart *cart, u32 offset, u8 *buffer, u32 size) {
    if (cart->type == GBA) return read_rom(r, offset, buffer, size);
    if (cart->type == GB) return gb_bank(r, cart->mapper, offset / GB_BANK, buffer);
    if (cart->type == MD) return read_cart(r, 13, offset, buffer, size);
    u32 bank = offset / CHUNK;
    u32 address;
    if (cart->mapper & 1)
        address = bank < 124 ? 0x400000 + offset : 0xfe0000 + (bank - 124) * CHUNK;
    else
        address = 0x8000 + bank * 0x10000;
    return read_cart(r, 7, address, buffer, size);
}

static bool finish_mode(Reader *r) {
    return (r->cart_type != SFC || sfc_mode(r, 0)) && command_empty(r, true) && command_empty(r, false);
}

static bool has_signature(const u8 *data, size_t length, const char *signature) {
    size_t n = strlen(signature);
    for (size_t i = 0; i + n <= length; i++) {
        if (data[i] == (u8)signature[0] && !memcmp(data + i, signature, n)) return true;
    }
    return false;
}

static bool save_sram(Reader *r, RfUsbDump *dump, const char *path, u8 *a, u8 *b) {
    if (!command_empty(r, true) || !command_empty(r, false)) return false;
    svcSleepThread(200000000);
    if (!read_cart(r, 0x20, 0, a, CHUNK) || !read_cart(r, 0x20, 0, b, CHUNK) || memcmp(a, b, CHUNK)) return false;
    char verified[65];
    sha256_hex(a, CHUNK, dump->save_sha256);
    FILE *file = fopen(path, "wb");
    if (!file) return false;
    bool saved = fwrite(a, 1, CHUNK, file) == CHUNK;
    if (fclose(file) != 0) saved = false;
    if (!saved || sha256_file(path, verified) != 0 ||
        strcmp(verified, dump->save_sha256)) {
        unlink(path);
        return false;
    }
    dump->save_size = CHUNK;
    return true;
}

static const char *store_rom(Reader *r, const RfUsbCart *cart, bool include_save, RfUsbDump *dump,
                             u8 *first, u8 *buffer, RfUsbProgress progress) {
    if (mkdirs(RF_USB_DUMPS_DIR) != 0) return "SDカードに出力フォルダを作れませんでした。";
    char staging[180], path[196], save_path[196];
    bool reserved = false;
    for (unsigned i = 0; i < 100; i++) {
        snprintf(dump->folder, sizeof dump->folder, "%s/%s-%llu-%02u", RF_USB_DUMPS_DIR,
                 cart->file_id, (unsigned long long)time(NULL), i);
        snprintf(staging, sizeof staging, "%s.part", dump->folder);
        struct stat st;
        if (stat(dump->folder, &st) == 0) continue;
        if (mkdir(staging, 0777) == 0) {
            reserved = true;
            break;
        }
        if (errno != EEXIST) break;
    }
    if (!reserved) return "SDカードに作業フォルダを作れませんでした。";
    snprintf(path, sizeof path, "%s/%s%s", staging, cart->file_id, rf_usb_rom_extension(cart));
    snprintf(save_path, sizeof save_path, "%s/%s.sav", staging, cart->file_id);
    const char *error = "SDカードにROMを書き込めませんでした。";
    FILE *file = fopen(path, "wb");
    if (!file) goto cleanup;
    Sha256 sha;
    sha256_init(&sha);
    enum { OVERLAP = 8 };
    u8 boundary[OVERLAP * 2] = {0};
    bool sram = false;
    bool transport_failed = false;
    error = NULL;
    const u32 step = cart->type == GB ? GB_BANK : CHUNK;
    include_save = include_save && cart->type == GBA;
    for (u32 offset = 0; offset < cart->rom_size; offset += step) {
        u32 size = cart->rom_size - offset < step ? cart->rom_size - offset : step;
        if (!progress("ROM を取り込んでいます", offset, cart->rom_size)) {
            error = "中止しました。";
            break;
        }
        const u8 *data = first;
        if (offset != 0 || cart->type != GBA) {
            if (!read_rom_block(r, cart, offset, buffer, size)) {
                error = "ROMの読み取りが途中で止まりました。USB接続を確認してください。";
                break;
            }
            data = buffer;
        }
        if (fwrite(data, 1, size, file) != size) {
            error = "SDカードにROMを書き込めませんでした。";
            break;
        }
        sha256_update(&sha, data, size);
        if (include_save && !sram) {
            memcpy(boundary + OVERLAP, data, OVERLAP);
            sram = has_signature(data, CHUNK, "SRAM_V") || has_signature(data, CHUNK, "SRAM_F_V") ||
                   has_signature(boundary, sizeof boundary, "SRAM_V") ||
                   has_signature(boundary, sizeof boundary, "SRAM_F_V");
            memcpy(boundary, data + CHUNK - OVERLAP, OVERLAP);
        }
    }
    if (fclose(file) != 0 && !error) error = "SDカードの保存を完了できませんでした。";
    if (error) goto cleanup;
    if (!progress("保存したROMを検証しています", cart->rom_size, cart->rom_size)) {
        error = "中止しました。";
        goto cleanup;
    }
    u8 digest[32];
    char written[65];
    sha256_final(&sha, digest);
    sha256_to_hex(digest, dump->rom_sha256);
    if (sha256_file(path, written) != 0 || strcmp(written, dump->rom_sha256)) {
        error = "SDカードから読み戻したROMのSHA-256が一致しませんでした。";
        goto cleanup;
    }
    if (cart->type != GBA) {
        sha256_init(&sha);
        for (u32 offset = 0; offset < cart->rom_size; offset += step) {
            u32 size = cart->rom_size - offset < step ? cart->rom_size - offset : step;
            if (!progress("カートリッジをもう一度読んで検証しています", offset, cart->rom_size)) {
                error = "中止しました。";
                goto cleanup;
            }
            if (!read_rom_block(r, cart, offset, buffer, size)) {
                error = "カートリッジの再読み取りに失敗しました。";
                goto cleanup;
            }
            sha256_update(&sha, buffer, size);
        }
        u8 repeat[32];
        sha256_final(&sha, repeat);
        if (memcmp(digest, repeat, sizeof digest)) {
            error = "2回のROM読み取りが一致しませんでした。カートリッジを挿し直してください。";
            goto cleanup;
        }
    }
    if (cart->type == GB && (cart->mapper == GB_MBC1 || cart->mapper == GB_MBC1M16 || cart->mapper == GB_MBC1M32) &&
        !mbc1_select(r, 0, 1, false)) {
        error = "GBのROMバンクを初期状態に戻せませんでした。";
        goto cleanup;
    }
    char current_header[65];
    if (read_header(r, buffer)) sha256_hex(buffer, header_size(r), current_header);
    else current_header[0] = 0;
    if (strcmp(current_header, cart->header_sha256)) {
        error = "読み取り後にカートリッジの一致を確認できませんでした。";
        goto cleanup;
    }
    if (include_save && sram) {
        if (!progress("SRAM セーブを読み取り・照合しています", 0, 0)) {
            error = "中止しました。";
            goto cleanup;
        }
        if (!save_sram(r, dump, save_path, first, buffer)) {
            transport_failed = true;
            dump->save_error = "セーブを読み取れないか、2回の読み取り結果が一致しませんでした。";
        }
    } else if (include_save) {
        dump->save_error = "SRAM／FRAMの署名を確認できなかったため、ROMのみ保存しました。";
    }
    if (!transport_failed && !finish_mode(r))
        rclan_log("RetroFreak USB: adapter mode cleanup failed");
    if (rename(staging, dump->folder) == 0) return NULL;
    error = "ROMフォルダの保存を確定できませんでした。";
cleanup:
    unlink(save_path);
    unlink(path);
    rmdir(staging);
    return error;
}

static const char *read_retro_cart(RfUsbCart *cart, const RfUsbCart *prior, bool include_save,
                            RfUsbDump *dump, RfUsbProgress progress) {
    memset(cart, 0, sizeof *cart);
    if (!progress("レトロフリークを探しています", 0, 0)) return "中止しました。";
    if (!check("USB host init", usbHsInitialize())) return "SwitchのUSBホストを起動できませんでした。";
    pending_start = pending_end = 0;
    Reader reader = {0};
    u8 *blocks = NULL;
    const char *error = "レトロフリークを開けませんでした。USB-C・OTG・ケーブルを確認してください。";
    if (!open_reader(&reader)) goto finished;
    static const u32 ids[] = {1, 0, 4};
    u8 product[4], first_type = 0, type = 0, header[HEADER];
    u32 length = 0;
    error = "アダプターとの通信を開始できませんでした。";
    if (!command_empty(&reader, true) || !send_words(&reader, ids, 3) ||
        !reply(&reader, &length) || length != sizeof product || !read_bytes(&reader, product, sizeof product) ||
        !request_type(&reader) || !read_type(&reader, &first_type) ||
        !request_type(&reader) || !read_type(&reader, &type)) goto finished;
    if (type != GBA && type != GB && type != SFC && type != MD) {
        const char *unsupported = unsupported_type(first_type, type);
        if (unsupported) {
            u8 confirmed = 0;
            svcSleepThread(75000000);
            if (request_type(&reader) && read_type(&reader, &confirmed) && confirmed == type) {
                error = unsupported;
                goto finished;
            }
        }
        cart->waiting_for_cart = true;
        error = "カートリッジを挿してください。";
        goto finished;
    }
    cart->type = reader.cart_type = type;
    if (!start_mode(&reader, type != GBA)) goto finished;
    if (type == SFC && (!sfc_mode(&reader, 1) || !read_cart(&reader, 7, 0xc000, NULL, 0x4000))) {
        /* The SFC handshake needs a 16 KiB discard read. */
        goto finished;
    }
    error = "ヘッダーを確認できませんでした。カートリッジを挿し直してください。";
    if (!read_header(&reader, header)) goto finished;
    error = parse_header(cart, header);
    if (error) goto finish_mode_label;
    sha256_hex(header, header_size(&reader), cart->header_sha256);
    if (type != GBA)
        snprintf(cart->file_id, sizeof cart->file_id, "%s-%.8s", cart->platform, cart->header_sha256);
    if (prior) {
        bool same = prior->type == cart->type && !strcmp(prior->header_sha256, cart->header_sha256);
        if (!dump && same && prior->rom_size) {
            cart->rom_size = prior->rom_size;
            error = NULL;
            goto finish_mode_label;
        }
        if (dump && !same) {
            error = "カートリッジが変わりました。表示の更新後にもう一度操作してください。";
            goto finish_mode_label;
        }
    }
    if (!dump && type != GBA) goto finish_mode_label;
    blocks = malloc(CHUNK * 2);
    if (!blocks) {
        error = "ROM読み取り用のメモリを確保できませんでした。";
        goto finished;
    }
    u8 *first = blocks, *buffer = blocks + CHUNK;
    if (type == GBA) {
        error = "ROM容量を調べられませんでした。";
        if (!read_rom(&reader, 0, first, CHUNK) || memcmp(first, header, sizeof header)) goto finished;
        for (cart->rom_size = 1u << 20; cart->rom_size < (32u << 20); cart->rom_size *= 2) {
            if (!progress("ROM の容量を調べています", 0, 0)) {
                error = "中止しました。";
                goto finished;
            }
            if (!read_rom(&reader, cart->rom_size, buffer, CHUNK)) goto finished;
            if (rom_boundary(buffer, first, cart->rom_size)) break;
        }
    } else if (type == GB && cart->mapper == GB_MBC1 && cart->rom_size == 0x100000 &&
               !gb_multicart(&reader, cart, first, buffer)) {
        error = "GBのカートリッジのバンク配線を確認できませんでした。";
        goto finished;
    }
    if (dump) {
        error = store_rom(&reader, cart, include_save, dump, first, buffer, progress);
        goto finished;
    }
    error = NULL;
finish_mode_label:
    if (!finish_mode(&reader))
        rclan_log("RetroFreak USB: probe mode cleanup failed");
finished:
    free(blocks);
    close_reader(&reader);
    usbHsExit();
    return error;
}

const char *rf_usb_probe(RfUsbCart *cart, const RfUsbCart *cached, RfUsbProgress progress) {
    return read_retro_cart(cart, cached, false, NULL, progress);
}

const char *rf_usb_dump(const RfUsbCart *expected, bool include_save, RfUsbDump *dump, RfUsbProgress progress) {
    memset(dump, 0, sizeof *dump);
    RfUsbCart cart;
    return read_retro_cart(&cart, expected, include_save, dump, progress);
}
