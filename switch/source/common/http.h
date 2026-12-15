/* 最小限の HTTP/1.1 クライアント (Connection: close)。Switch (libnx の BSD ソケット) と Mac で共通。 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
    int status;          /* HTTP ステータス。通信エラーは負の値 */
    char headers[4096];  /* 受信したヘッダ (状態行を除く) */
    char *body;          /* sink が NULL のとき本文 (NUL 終端付き)。http_free で解放 */
    size_t body_len;
    char error[128];
} HttpResp;

/* 進捗。0 以外を返すと中止する */
typedef int (*HttpProgress)(void *ud, uint64_t done, uint64_t total);

int http_request(const char *host, int port, const char *method, const char *path, const char *extra_headers,
                 const void *body, size_t body_len, HttpResp *resp, FILE *sink, HttpProgress cb, void *ud,
                 int timeout_ms);
/* ヘッダの値を取り出す (大文字小文字は区別しない)。見つかれば 1 */
int http_header(const HttpResp *r, const char *name, char *out, size_t outsz);
void http_free(HttpResp *r);
