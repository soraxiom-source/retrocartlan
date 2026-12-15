#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __SWITCH__
#define RCLAN_ROOT "sdmc:/retrocartlan"
#define RCLAN_APP_DIR "sdmc:/switch/retrocartlan"
#else
#define RCLAN_ROOT "sd/retrocartlan"
#define RCLAN_APP_DIR "sd/switch/retrocartlan"
#endif

int mkdirs(const char *path);                      /* 途中のフォルダも作る */
void *read_file(const char *path, size_t *len);     /* malloc。末尾に NUL を足す */
int write_file_atomic(const char *path, const void *data, size_t len); /* 一時ファイル → rename */
int file_exists(const char *path);
int64_t file_size(const char *path);
int copy_file(const char *src, const char *dst);
int remove_tree(const char *path);
int sha256_file(const char *path, char out[65]);
void rclan_log(const char *fmt, ...);
