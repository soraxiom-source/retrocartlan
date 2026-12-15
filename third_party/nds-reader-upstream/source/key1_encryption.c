// SPDX-License-Identifier: Apache-2.0
#include "key1_encryption.h"

typedef uint8_t  u8;

/*
  keybuf layout (bytes):
    0x000..0x047 : P-array (18 words)
    0x048..0x447 : S0 (256 words)
    0x448..0x847 : S1 (256 words)
    0x848..0xC47 : S2 (256 words)
    0xC48..0x1047: S3 (256 words)
  total: 0x1048 bytes = 1042 u32 words
  GBATEK DS Encryption by Gamecode/Idcode (KEY1)
  https://problemkaputt.de/gbatek-ds-encryption-by-gamecode-idcode-key1.htm
*/
static u32 keybuf[0x1048 / 4];
static u32 keycode[3];

static inline u32 bswap_32bit(u32 x)
{
    // GBATEK KEY1 pseudocode performs byte-swapped keycode mixing when
    // applying the idcode-derived keycode to the Blowfish-style key buffer.
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap32(x);
#else
    return ((x & 0x000000FFu) << 24) |
           ((x & 0x0000FF00u) <<  8) |
           ((x & 0x00FF0000u) >>  8) |
           ((x & 0xFF000000u) >> 24);
#endif
}

static inline u32 F(u32 z)
{
    // GBATEK KEY1 F-function: four 256-entry S-boxes at byte offsets
    // 048h,448h,848h,C48h. The pseudocode uses byte offsets; convert to u32 indices.
    const u32 a = (z >> 24) & 0xFF;
    const u32 b = (z >> 16) & 0xFF;
    const u32 c = (z >>  8) & 0xFF;
    const u32 d = (z >>  0) & 0xFF;

    u32 x = keybuf[(0x048 / 4) + a];
    x = keybuf[(0x448 / 4) + b] + x;
    x = keybuf[(0x848 / 4) + c] ^ x;
    x = keybuf[(0xC48 / 4) + d] + x;
    return x;
}

// GBATEK: DS Encryption by Gamecode/Idcode (KEY1), encrypt 64-bit block.
// Match the pseudocode convention: ptr[0]=Y (lower/first 32-bit), ptr[1]=X (upper/second 32-bit).
void key1_encrypt_block64(u32 *ptr /* u32[2] */) {
    u32 Y = ptr[0];
    u32 X = ptr[1];

    for (u32 I = 0; I <= 0x0F; I++) {
        const u32 Z = keybuf[I] ^ X;
        X = Y ^ F(Z);
        Y = Z;
    }

    ptr[0] = X ^ keybuf[0x40 / 4]; // [keybuf+40h]
    ptr[1] = Y ^ keybuf[0x44 / 4]; // [keybuf+44h]
}

// GBATEK: KEY1 decrypt 64-bit block, reverse P-array order from encrypt.
void key1_decrypt_block64(u32 *ptr /* u32[2] */)
{
    u32 Y = ptr[0];
    u32 X = ptr[1];

    for (u32 I = 0x11; I >= 0x02; I--) {   // 0x11 .. 0x02
        const u32 Z = keybuf[I] ^ X;
        X = Y ^ F(Z);
        Y = Z;
        if (I == 0x02) {
            break; // Avoid u32 underflow.
        }
    }

    ptr[0] = X ^ keybuf[0x04 / 4]; // [keybuf+4h]
    ptr[1] = Y ^ keybuf[0x00 / 4]; // [keybuf+0h]
}

// GBATEK: KEY1 "apply keycode" stage. The modulo argument is 8 or 12
// bytes depending on the public KEY1 variant; keep the pseudocode's byte-offset modulo semantics.
void key1_apply_keycode(u32 modulo_bytes)
{
    // In the pseudocode, (I MOD modulo) is in byte offsets, so we handle it in bytes here too.
    const u32 modulo_words = (modulo_bytes / 4u); // e.g., 8->2, 12->3 (expected)
    if (modulo_words == 0) {
        return;
    }

    // key1_encrypt_block64(keycode+4) means byte+4, i.e. &keycode[1].
    key1_encrypt_block64(&keycode[1]); // keycode[1], keycode[2]
    key1_encrypt_block64(&keycode[0]); // keycode[0], keycode[1]

    u32 scratch[2] = {0, 0}; // 64bit S = 0

    // FOR I=0 TO 44h STEP 4  (P-array 18 words)
    for (u32 I = 0; I <= 0x44; I += 4) {
        const u32 idx_word = (I / 4u);
        const u32 kc_word  = idx_word % modulo_words;
        keybuf[idx_word] ^= bswap_32bit(keycode[kc_word]);
    }

    // FOR I=0 TO 1040h STEP 8
    for (u32 I = 0; I <= 0x1040; I += 8) {
        key1_encrypt_block64(scratch); // encrypt S by keybuf
        const u32 out = I / 4u; // word index
        keybuf[out + 0] = scratch[1]; // [keybuf+I+0]=[scratch+4]
        keybuf[out + 1] = scratch[0]; // [keybuf+I+4]=[scratch+0]
    }
}

int key1_init_keycode(u32 idcode,
                      u32 level,
                      u32 modulo_bytes,
                      KeyType key)
{
    // GBATEK: KEY1 uses key tables from the ARM7 boot ROM key buffer area.
    // The user supplies local BIOS dump files; this routine only loads the
    // documented table offsets and applies GBATEK's idcode/keycode procedure.
    long lOfs = 0;
    FILE *fp = NULL;
    if (key == KEY_NDS) {
        lOfs = 0x30;
        fp = fopen("[BIOS] Nintendo DS ARM7 Boot ROM (World).bin", "rb");
    }
    else if (key == KEY_DSI) {
        lOfs = 0xC6D0;
        fp = fopen("[BIOS] Nintendo DSi ARM7 Boot ROM (World).bin", "rb");
    }
    if (!fp) {
        return -1;
    }

    fseek(fp, lOfs, SEEK_SET);
    size_t n = fread(keybuf, 1, sizeof(keybuf), fp);
    fclose(fp);

    if (n != sizeof(keybuf)) {
        return -2;
    }

    keycode[0] = idcode;
    keycode[1] = idcode / 2u;
    keycode[2] = idcode * 2u;

    // GBATEK: KEY1 levels apply the idcode-derived keycode one, two, or
    // three times with the documented swap between level 2 and level 3.
    if (level >= 1) {
        key1_apply_keycode(modulo_bytes);
    }
    if (level >= 2) {
        key1_apply_keycode(modulo_bytes);
    }

    keycode[1] = keycode[1] * 2u;
    keycode[2] = keycode[2] / 2u;

    if (level >= 3) {
        key1_apply_keycode(modulo_bytes);
    }

    return 0;
}
