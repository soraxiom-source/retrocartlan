#include "rclan.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "fsutil.h"
#include "sha256.h"

#define TIMEOUT_MS 8000
#define DISCOVERY_PORT 39381

#ifdef __SWITCH__
#include <switch.h>
static uint32_t subnet_broadcast(void) {
    u32 ip = 0, mask = 0, gw = 0, dns1 = 0, dns2 = 0;
    if (R_FAILED(nifmGetCurrentIpConfigInfo(&ip, &mask, &gw, &dns1, &dns2))) return 0;
    return (ip & mask) | ~mask;
}
#else
static uint32_t subnet_broadcast(void) { return 0; }
#endif

int rclan_discover(Found *out, int max, int timeout_ms) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
    struct timeval tv = {0, 200 * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    const char msg[] = "RCLAN_DISCOVER 1";
    uint32_t targets[2] = {htonl(INADDR_BROADCAST), subnet_broadcast()};
    int n = 0;
    for (int round = 0; round * 200 < timeout_ms && n < max; round++) {
        if (round % 3 == 0) {
            for (int t = 0; t < 2; t++) {
                if (!targets[t]) continue;
                struct sockaddr_in to = {0};
                to.sin_family = AF_INET;
                to.sin_port = htons(DISCOVERY_PORT);
                to.sin_addr.s_addr = targets[t];
                sendto(s, msg, sizeof msg - 1, 0, (struct sockaddr *)&to, sizeof to);
            }
        }
        char buf[512];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t k = recvfrom(s, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (k <= 0) continue;
        buf[k] = 0;
        cJSON *j = cJSON_Parse(buf);
        if (!j) continue;
        cJSON *svc = cJSON_GetObjectItem(j, "service");
        if (cJSON_IsString(svc) && !strcmp(svc->valuestring, "retrocartlan")) {
            Found f = {0};
            inet_ntop(AF_INET, &from.sin_addr, f.host, sizeof f.host);
            cJSON *p = cJSON_GetObjectItem(j, "port"), *nm = cJSON_GetObjectItem(j, "name");
            f.port = cJSON_IsNumber(p) ? p->valueint : 39380;
            snprintf(f.name, sizeof f.name, "%s", cJSON_IsString(nm) ? nm->valuestring : "RetroCart LAN");
            int dup = 0;
            for (int i = 0; i < n; i++) dup |= !strcmp(out[i].host, f.host) && out[i].port == f.port;
            if (!dup) out[n++] = f;
        }
        cJSON_Delete(j);
    }
    close(s);
    return n;
}

static void server_path(char *p, size_t n) { snprintf(p, n, "%s/server.json", RCLAN_ROOT); }

int rclan_server_load(Server *s) {
    memset(s, 0, sizeof *s);
    s->port = 39380;
    char p[300];
    server_path(p, sizeof p);
    char *t = read_file(p, NULL);
    if (!t) return -1;
    cJSON *j = cJSON_Parse(t);
    free(t);
    if (!j) return -1;
    cJSON *v;
    if (cJSON_IsString(v = cJSON_GetObjectItem(j, "host"))) snprintf(s->host, sizeof s->host, "%s", v->valuestring);
    if (cJSON_IsNumber(v = cJSON_GetObjectItem(j, "port"))) s->port = v->valueint;
    if (cJSON_IsString(v = cJSON_GetObjectItem(j, "token"))) snprintf(s->token, sizeof s->token, "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItem(j, "client_id")))
        snprintf(s->client_id, sizeof s->client_id, "%s", v->valuestring);
    if (cJSON_IsString(v = cJSON_GetObjectItem(j, "name"))) snprintf(s->name, sizeof s->name, "%s", v->valuestring);
    cJSON_Delete(j);
    return s->host[0] ? 0 : -1;
}

int rclan_server_save(const Server *s) {
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "host", s->host);
    cJSON_AddNumberToObject(j, "port", s->port);
    cJSON_AddStringToObject(j, "token", s->token);
    cJSON_AddStringToObject(j, "client_id", s->client_id);
    cJSON_AddStringToObject(j, "name", s->name);
    char *t = cJSON_Print(j);
    cJSON_Delete(j);
    mkdirs(RCLAN_ROOT);
    char p[300];
    server_path(p, sizeof p);
    int r = write_file_atomic(p, t, strlen(t));
    free(t);
    return r;
}

static void fill_error(ApiError *e, const HttpResp *r, int rc) {
    if (!e) return;
    memset(e, 0, sizeof *e);
    e->status = rc < 0 && r->status <= 0 ? -1 : r->status;
    if (rc < 0 && r->status <= 0) {
        snprintf(e->code, sizeof e->code, "network");
        snprintf(e->message, sizeof e->message, "%s", r->error[0] ? r->error : "通信できません");
        return;
    }
    cJSON *j = r->body ? cJSON_Parse(r->body) : NULL;
    cJSON *c = j ? cJSON_GetObjectItem(j, "error") : NULL, *m = j ? cJSON_GetObjectItem(j, "message") : NULL;
    snprintf(e->code, sizeof e->code, "%s", cJSON_IsString(c) ? c->valuestring : "http");
    if (cJSON_IsString(m))
        snprintf(e->message, sizeof e->message, "%s", m->valuestring);
    else
        snprintf(e->message, sizeof e->message, "サーバーがエラーを返しました (HTTP %d)", r->status);
    cJSON_Delete(j);
}

static void auth_header(const Server *s, char *h, size_t n, const char *extra) {
    snprintf(h, n, "X-RCLAN-Token: %s\r\n%s", s->token, extra ? extra : "");
}

int rclan_send(const Server *s, const char *method, const char *path, const char *headers, const void *data,
               size_t len, cJSON **out, ApiError *e) {
    char h[1024];
    auth_header(s, h, sizeof h, headers);
    HttpResp r;
    int rc = http_request(s->host, s->port, method, path, h, data, len, &r, NULL, NULL, NULL, TIMEOUT_MS);
    if (rc != 0 || r.status < 200 || r.status >= 300) {
        fill_error(e, &r, rc);
        http_free(&r);
        return -1;
    }
    if (out) {
        *out = cJSON_Parse(r.body ? r.body : "null");
        if (!*out) {
            if (e) {
                memset(e, 0, sizeof *e);
                snprintf(e->message, sizeof e->message, "サーバーの応答を読めません");
            }
            http_free(&r);
            return -1;
        }
    }
    http_free(&r);
    return 0;
}

int rclan_get(const Server *s, const char *path, cJSON **out, ApiError *e) {
    return rclan_send(s, "GET", path, NULL, NULL, 0, out, e);
}

int rclan_post(const Server *s, const char *path, const cJSON *body, cJSON **out, ApiError *e) {
    char *t = body ? cJSON_PrintUnformatted(body) : NULL;
    int r = rclan_send(s, "POST", path, "Content-Type: application/json\r\n", t ? t : "{}", t ? strlen(t) : 2, out, e);
    free(t);
    return r;
}

int rclan_download(const Server *s, const char *path, const char *dest, HttpProgress cb, void *ud, char sha_out[65],
                   ApiError *e) {
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.part", dest);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        if (e) {
            memset(e, 0, sizeof *e);
            snprintf(e->message, sizeof e->message, "SD カードに書き込めません: %s", dest);
        }
        return -1;
    }
    char h[256];
    auth_header(s, h, sizeof h, NULL);
    HttpResp r;
    int rc = http_request(s->host, s->port, "GET", path, h, NULL, 0, &r, f, cb, ud, 30000);
    fclose(f);
    if (rc != 0 || r.status != 200) {
        if (r.status > 0 && r.status != 200) { /* エラー本文はファイルに入っているので読み直す */
            size_t n;
            r.body = read_file(tmp, &n);
            r.body_len = r.body ? n : 0;
        }
        fill_error(e, &r, rc);
        http_free(&r);
        remove(tmp);
        return -1;
    }
    char want[80] = "";
    http_header(&r, "X-RCLAN-SHA256", want, sizeof want);
    http_free(&r);
    char got[65];
    if (sha256_file(tmp, got) != 0 || (want[0] && strcasecmp(want, got) != 0)) {
        if (e) {
            memset(e, 0, sizeof *e);
            snprintf(e->code, sizeof e->code, "checksum");
            snprintf(e->message, sizeof e->message, "転送したデータが壊れていました (SHA-256 不一致)");
        }
        remove(tmp);
        return -1;
    }
    if (sha_out) memcpy(sha_out, got, 65);
    remove(dest);
    if (rename(tmp, dest) != 0) {
        if (e) snprintf(e->message, sizeof e->message, "SD カードに保存できません");
        return -1;
    }
    return 0;
}

int rclan_pair(Server *s, const char *pin, ApiError *e) {
    cJSON *b = cJSON_CreateObject();
    cJSON_AddStringToObject(b, "pin", pin);
    cJSON_AddStringToObject(b, "name", s->name[0] ? s->name : "Nintendo Switch");
    char *t = cJSON_PrintUnformatted(b);
    cJSON_Delete(b);
    HttpResp r;
    int rc = http_request(s->host, s->port, "POST", "/api/v1/pair", "Content-Type: application/json\r\n", t,
                          strlen(t), &r, NULL, NULL, NULL, TIMEOUT_MS);
    free(t);
    if (rc != 0 || r.status != 200) {
        fill_error(e, &r, rc);
        http_free(&r);
        return -1;
    }
    cJSON *j = cJSON_Parse(r.body);
    http_free(&r);
    cJSON *tok = j ? cJSON_GetObjectItem(j, "token") : NULL, *cid = j ? cJSON_GetObjectItem(j, "client_id") : NULL;
    if (!cJSON_IsString(tok)) {
        cJSON_Delete(j);
        if (e) snprintf(e->message, sizeof e->message, "ペアリングの応答が不正です");
        return -1;
    }
    snprintf(s->token, sizeof s->token, "%s", tok->valuestring);
    snprintf(s->client_id, sizeof s->client_id, "%s", cJSON_IsString(cid) ? cid->valuestring : "");
    cJSON_Delete(j);
    return rclan_server_save(s);
}
