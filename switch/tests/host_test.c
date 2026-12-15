/* Mac 上で Switch 用の通信部品を試す (サーバーを --device mock --no-auth で動かしておく)。
   make -C switch/tests && ./switch/tests/host_test 127.0.0.1 39390 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../source/common/fsutil.h"
#include "../source/common/rclan.h"
#include "../source/common/sha256.h"
#include "../source/common/settings.h"

#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            fprintf(stderr, "NG %s:%d %s (%s)\n", __FILE__, __LINE__, #c, e.message); \
            return 1;                                               \
        }                                                           \
    } while (0)

static int prog(void *ud, uint64_t d, uint64_t t) {
    (void)ud;
    (void)d;
    (void)t;
    return 0;
}

int main(int argc, char **argv) {
    ApiError e = {0};
    char hex[65];
    sha256_hex("abc", 3, hex);
    CHECK(!strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    char *big = malloc(1000000);
    memset(big, 'a', 1000000);
    sha256_hex(big, 1000000, hex);
    CHECK(!strcmp(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    free(big);

    Settings st;
    mkdirs(RCLAN_ROOT);
    settings_defaults(&st);
    st.ff_speed = 8;
    CHECK(settings_save(&st) == 0);
    Settings st2;
    CHECK(settings_load(&st2) == 0 && st2.ff_speed == 8 && st2.maps[0].map[10] == SB_L);

    Server s = {0};
    snprintf(s.host, sizeof s.host, "%s", argc > 1 ? argv[1] : "127.0.0.1");
    s.port = argc > 2 ? atoi(argv[2]) : 39390;
    Found f[4];
    int n = rclan_discover(f, 4, 1500);
    printf("discover: %d\n", n);
    for (int i = 0; i < n; i++) printf("  %s:%d %s\n", f[i].host, f[i].port, f[i].name);

    cJSON *j = NULL;
    CHECK(rclan_get(&s, "/api/v1/slots/0", &j, &e) == 0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(j, "present")));
    cJSON_Delete(j);
    CHECK(rclan_post(&s, "/api/v1/slots/0/prepare", NULL, &j, &e) == 0);
    char path[128];
    snprintf(path, sizeof path, "/api/v1/jobs/%s", cJSON_GetObjectItem(j, "id")->valuestring);
    cJSON_Delete(j);
    for (;;) {
        CHECK(rclan_get(&s, path, &j, &e) == 0);
        const char *state = cJSON_GetObjectItem(j, "state")->valuestring;
        if (strcmp(state, "running")) break;
        cJSON_Delete(j);
        usleep(50000);
    }
    CHECK(!strcmp(cJSON_GetObjectItem(j, "state")->valuestring, "done"));
    cJSON *res = cJSON_GetObjectItem(j, "result");
    int session = cJSON_GetObjectItem(res, "session")->valueint;
    char key[80];
    snprintf(key, sizeof key, "%s", cJSON_GetObjectItem(res, "game_key")->valuestring);
    cJSON_Delete(j);

    snprintf(path, sizeof path, "/api/v1/slots/0/rom?session=%d", session);
    mkdirs(RCLAN_ROOT "/tmp");
    CHECK(rclan_download(&s, path, RCLAN_ROOT "/tmp/game.gba", prog, NULL, hex, &e) == 0);
    printf("rom sha256 %s size %lld\n", hex, (long long)file_size(RCLAN_ROOT "/tmp/game.gba"));

    snprintf(path, sizeof path, "/api/v1/slots/0/rom?session=%d", session + 5);
    CHECK(rclan_download(&s, path, RCLAN_ROOT "/tmp/bad.gba", prog, NULL, hex, &e) != 0);
    printf("stale session -> %d %s (%s)\n", e.status, e.code, e.message);
    CHECK(e.status == 409 && !strcmp(e.code, "cart_changed"));

    cJSON *b = cJSON_CreateObject();
    cJSON_AddNumberToObject(b, "session", session);
    CHECK(rclan_post(&s, "/api/v1/slots/0/launch", b, &j, &e) == 0);
    cJSON_Delete(b);
    cJSON *save = cJSON_GetObjectItem(j, "save");
    char base[80], parent[64];
    snprintf(base, sizeof base, "%s", cJSON_GetObjectItem(j, "save_base_sha256")->valuestring);
    snprintf(parent, sizeof parent, "%s", cJSON_GetObjectItem(save, "id")->valuestring);
    cJSON_Delete(j);

    static unsigned char sav[0x8000];
    memset(sav, 0x5A, sizeof sav);
    char h[512];
    sha256_hex(sav, sizeof sav, hex);
    snprintf(h, sizeof h, "X-RCLAN-Base: %s\r\nX-RCLAN-Parent: %s\r\nX-RCLAN-SHA256: %s\r\n", base, parent, hex);
    snprintf(path, sizeof path, "/api/v1/games/%s/saves", key);
    CHECK(rclan_send(&s, "POST", path, h, sav, sizeof sav, &j, &e) == 0);
    CHECK(!strcmp(cJSON_GetObjectItem(j, "source")->valuestring, "client"));
    cJSON_Delete(j);
    b = cJSON_CreateObject();
    cJSON_AddNumberToObject(b, "play_seconds", 42);
    CHECK(rclan_post(&s, "/api/v1/slots/0/release", b, NULL, &e) == 0);
    cJSON_Delete(b);
    printf("OK\n");
    return 0;
}
