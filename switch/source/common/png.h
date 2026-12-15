#pragma once
#include <stdint.h>
/* RGB (1 画素 3 バイト) を PNG で保存する。zlib を使う */
int png_write_rgb(const char *path, const uint8_t *rgb, int w, int h);
