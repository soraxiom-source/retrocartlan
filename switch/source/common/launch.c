#include "launch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../third_party/cjson/cJSON.h"
#include "fsutil.h"

#define S(f) cJSON_AddStringToObject(j, #f, l->f)
#define I(f) cJSON_AddNumberToObject(j, #f, l->f)

int launch_write(const char *path, const Launch *l) {
    cJSON *j = cJSON_CreateObject();
    S(launcher); S(core); S(platform); S(family); S(title); S(game_key); S(rom_path); S(rom_sha256);
    S(save_path); S(save_sha256); S(save_base); S(save_parent); S(states_dir); S(server_host); I(server_port);
    S(token); I(slot); I(session); I(start_mode); S(start_slot); I(finished); I(save_changed);
    S(save_result_sha256); S(loaded_state); I(loaded_state_older); I(play_seconds); I(cart_removed); S(states_changed);
    char *t = cJSON_Print(j);
    cJSON_Delete(j);
    int r = write_file_atomic(path, t, strlen(t));
    free(t);
    return r;
}

#undef S
#undef I
#define S(f)                                                                          \
    do {                                                                              \
        cJSON *v = cJSON_GetObjectItem(j, #f);                                        \
        if (cJSON_IsString(v)) snprintf(l->f, sizeof l->f, "%s", v->valuestring);     \
    } while (0)
#define I(f)                                                                          \
    do {                                                                              \
        cJSON *v = cJSON_GetObjectItem(j, #f);                                        \
        if (cJSON_IsNumber(v)) l->f = v->valueint;                                    \
    } while (0)

int launch_read(const char *path, Launch *l) {
    memset(l, 0, sizeof *l);
    char *t = read_file(path, NULL);
    if (!t) return -1;
    cJSON *j = cJSON_Parse(t);
    free(t);
    if (!j) return -1;
    S(launcher); S(core); S(platform); S(family); S(title); S(game_key); S(rom_path); S(rom_sha256);
    S(save_path); S(save_sha256); S(save_base); S(save_parent); S(states_dir); S(server_host); I(server_port);
    S(token); I(slot); I(session); I(start_mode); S(start_slot); I(finished); I(save_changed);
    S(save_result_sha256); S(loaded_state); I(loaded_state_older); I(play_seconds); I(cart_removed); S(states_changed);
    cJSON_Delete(j);
    return 0;
}
