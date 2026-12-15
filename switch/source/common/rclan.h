/* RetroCart LAN サーバーとのやりとり (protocol/ と docs/API_SPECIFICATION.md を参照) */
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "../../../third_party/cjson/cJSON.h"
#include "http.h"

typedef struct {
    char host[64];
    int port;
    char token[96];
    char client_id[32];
    char name[64];
} Server;

typedef struct {
    char host[64];
    int port;
    char name[64];
} Found;

typedef struct {
    int status;           /* HTTP ステータス (通信エラーは負) */
    char code[48];        /* サーバーの error 識別子 (例: writeback_disabled) */
    char message[256];    /* 利用者向けの文 */
} ApiError;

int rclan_discover(Found *out, int max, int timeout_ms);
int rclan_server_load(Server *s);
int rclan_server_save(const Server *s);

/* JSON を返す API。成功で 0、*out は cJSON_Delete で解放 */
int rclan_get(const Server *s, const char *path, cJSON **out, ApiError *e);
int rclan_post(const Server *s, const char *path, const cJSON *body, cJSON **out, ApiError *e);
int rclan_send(const Server *s, const char *method, const char *path, const char *headers, const void *data,
               size_t len, cJSON **out, ApiError *e);
/* ファイルに保存し、X-RCLAN-SHA256 と照合する。sha_out に実際の値 */
int rclan_download(const Server *s, const char *path, const char *dest, HttpProgress cb, void *ud, char sha_out[65],
                   ApiError *e);
int rclan_pair(Server *s, const char *pin, ApiError *e);
