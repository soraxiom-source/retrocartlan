#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int connect_to(const char *host, int port, int timeout_ms, char *err, size_t errsz) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        struct hostent *he = gethostbyname(host);
        if (!he || !he->h_addr_list[0]) {
            snprintf(err, errsz, "サーバー名を解決できません: %s", host);
            return -1;
        }
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        snprintf(err, errsz, "socket: %d", errno);
        return -1;
    }
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) != 0) {
        snprintf(err, errsz, "サーバーに接続できません (%s:%d, errno %d)", host, port, errno);
        close(s);
        return -1;
    }
    return s;
}

static int send_all(int s, const void *p, size_t n) {
    const char *c = p;
    while (n) {
        ssize_t k = send(s, c, n > 65536 ? 65536 : n, 0);
        if (k <= 0) return -1;
        c += k;
        n -= (size_t)k;
    }
    return 0;
}

int http_header(const HttpResp *r, const char *name, char *out, size_t outsz) {
    size_t nl = strlen(name);
    const char *p = r->headers;
    while (*p) {
        const char *e = strstr(p, "\r\n");
        if (!e) e = p + strlen(p);
        if ((size_t)(e - p) > nl && strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (*v == ' ') v++;
            size_t len = (size_t)(e - v) < outsz - 1 ? (size_t)(e - v) : outsz - 1;
            memcpy(out, v, len);
            out[len] = 0;
            return 1;
        }
        p = *e ? e + 2 : e;
    }
    return 0;
}

void http_free(HttpResp *r) {
    free(r->body);
    r->body = NULL;
    r->body_len = 0;
}

int http_request(const char *host, int port, const char *method, const char *path, const char *extra_headers,
                 const void *body, size_t body_len, HttpResp *resp, FILE *sink, HttpProgress cb, void *ud,
                 int timeout_ms) {
    memset(resp, 0, sizeof *resp);
    resp->status = -1;
    int s = connect_to(host, port, timeout_ms, resp->error, sizeof resp->error);
    if (s < 0) return -1;

    char head[2048];
    int hl = snprintf(head, sizeof head,
                      "%s %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: RetroCartLAN-Switch\r\nConnection: close\r\n"
                      "Content-Length: %zu\r\n%s\r\n",
                      method, path, host, port, body_len, extra_headers ? extra_headers : "");
    if (hl >= (int)sizeof head || send_all(s, head, (size_t)hl) || (body_len && send_all(s, body, body_len))) {
        snprintf(resp->error, sizeof resp->error, "送信に失敗しました");
        close(s);
        return -1;
    }

    /* ヘッダを読む */
    char buf[16384];
    size_t have = 0;
    char *hend = NULL;
    while (!hend) {
        if (have >= sizeof buf - 1) break;
        ssize_t k = recv(s, buf + have, sizeof buf - 1 - have, 0);
        if (k <= 0) break;
        have += (size_t)k;
        buf[have] = 0;
        hend = strstr(buf, "\r\n\r\n");
    }
    if (!hend) {
        snprintf(resp->error, sizeof resp->error, "応答が不正です (タイムアウト)");
        close(s);
        return -1;
    }
    *hend = 0;
    if (sscanf(buf, "HTTP/%*s %d", &resp->status) != 1) resp->status = -1;
    const char *hstart = strstr(buf, "\r\n");
    snprintf(resp->headers, sizeof resp->headers, "%s\r\n", hstart ? hstart + 2 : "");
    char cl[32];
    int64_t total = http_header(resp, "Content-Length", cl, sizeof cl) ? atoll(cl) : -1;

    size_t off = (size_t)(hend + 4 - buf);
    size_t cap = total >= 0 ? (size_t)total + 1 : 65536;
    if (!sink) {
        resp->body = malloc(cap);
        if (!resp->body) {
            snprintf(resp->error, sizeof resp->error, "メモリが足りません");
            close(s);
            return -1;
        }
    }
    uint64_t done = 0;
    int rc = 0;
#define TAKE(ptr, n)                                                                       \
    do {                                                                                   \
        if (sink) {                                                                        \
            if (fwrite((ptr), 1, (n), sink) != (n)) { rc = -2; }                           \
        } else {                                                                           \
            if (resp->body_len + (n) + 1 > cap) {                                          \
                while (resp->body_len + (n) + 1 > cap) cap *= 2;                           \
                char *nb = realloc(resp->body, cap);                                       \
                if (!nb) { rc = -2; break; }                                               \
                resp->body = nb;                                                           \
            }                                                                              \
            memcpy(resp->body + resp->body_len, (ptr), (n));                               \
            resp->body_len += (n);                                                         \
        }                                                                                  \
        done += (n);                                                                       \
    } while (0)
    if (have > off) TAKE(buf + off, have - off);
    while (rc == 0 && (total < 0 || (int64_t)done < total)) {
        if (cb && cb(ud, done, total < 0 ? 0 : (uint64_t)total)) {
            rc = -3;
            break;
        }
        ssize_t k = recv(s, buf, sizeof buf, 0);
        if (k < 0) { rc = -1; break; }
        if (k == 0) break;
        TAKE(buf, (size_t)k);
    }
#undef TAKE
    close(s);
    if (cb && rc == 0) cb(ud, done, total < 0 ? done : (uint64_t)total);
    if (resp->body) resp->body[resp->body_len] = 0;
    if (rc == 0 && total >= 0 && (int64_t)done != total) rc = -1;
    if (rc) {
        snprintf(resp->error, sizeof resp->error,
                 rc == -3 ? "中止しました" : rc == -2 ? "保存先に書き込めません" : "受信が途中で途切れました");
        return rc;
    }
    return 0;
}
