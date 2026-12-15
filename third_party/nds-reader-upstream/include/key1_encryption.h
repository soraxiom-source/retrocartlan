// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdio.h>
#include <stdint.h>
#include <string.h>

typedef uint32_t u32;

typedef enum {
    KEY_NDS = 0,
    KEY_DSI = 1,
} KeyType;

void key1_encrypt_block64(u32 *ptr);
void key1_decrypt_block64(u32 *ptr);
int key1_init_keycode(u32 idcode,
	                  u32 level,
	                  u32 modulo_bytes,
	                  KeyType key);
