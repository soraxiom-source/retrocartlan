#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../third_party/cjson/cJSON.h"
#include "../../../third_party/libretro.h"
#include "fsutil.h"

static const char *FAMILIES[FAMILY_COUNT] = {"GBA", "GB", "NES", "SNES", "MD", "PCE", "NDS"};

int family_index(const char *f) {
    for (int i = 0; i < FAMILY_COUNT; i++)
        if (f && !strcmp(f, FAMILIES[i])) return i;
    return 0;
}

const char *family_name(int i) { return (i >= 0 && i < FAMILY_COUNT) ? FAMILIES[i] : "GBA"; }

void settings_default_map(int family, ButtonMap *m) {
    memset(m, 0, sizeof *m);
    m->map[RETRO_DEVICE_ID_JOYPAD_UP] = SB_UP;
    m->map[RETRO_DEVICE_ID_JOYPAD_DOWN] = SB_DOWN;
    m->map[RETRO_DEVICE_ID_JOYPAD_LEFT] = SB_LEFT;
    m->map[RETRO_DEVICE_ID_JOYPAD_RIGHT] = SB_RIGHT;
    m->map[RETRO_DEVICE_ID_JOYPAD_START] = SB_PLUS;
    m->map[RETRO_DEVICE_ID_JOYPAD_SELECT] = SB_MINUS;
    /* 本体のボタン位置に合わせる (Switch の A は右、B は下) */
    m->map[RETRO_DEVICE_ID_JOYPAD_A] = SB_A;
    m->map[RETRO_DEVICE_ID_JOYPAD_B] = SB_B;
    switch (family) {
    case 0: /* GBA: L / R はそのまま。ZL / ZR は空けておく (ゲーム内メニュー用) */
        m->map[RETRO_DEVICE_ID_JOYPAD_L] = SB_L;
        m->map[RETRO_DEVICE_ID_JOYPAD_R] = SB_R;
        break;
    case 3: /* SNES: X / Y / L / R も同じ位置 */
    case 6: /* DS も同じ。下画面はタッチ画面で触る */
        m->map[RETRO_DEVICE_ID_JOYPAD_X] = SB_X;
        m->map[RETRO_DEVICE_ID_JOYPAD_Y] = SB_Y;
        m->map[RETRO_DEVICE_ID_JOYPAD_L] = SB_L;
        m->map[RETRO_DEVICE_ID_JOYPAD_R] = SB_R;
        break;
    case 4: /* MD: libretro の B=A ボタン, A=B, Y=C ... Genesis Plus GX の割り当てに合わせ Y→A, B→B, A→C */
        m->map[RETRO_DEVICE_ID_JOYPAD_Y] = SB_Y;
        m->map[RETRO_DEVICE_ID_JOYPAD_B] = SB_B;
        m->map[RETRO_DEVICE_ID_JOYPAD_A] = SB_A;
        m->map[RETRO_DEVICE_ID_JOYPAD_X] = SB_X;
        m->map[RETRO_DEVICE_ID_JOYPAD_L] = SB_L;
        m->map[RETRO_DEVICE_ID_JOYPAD_R] = SB_R;
        m->map[RETRO_DEVICE_ID_JOYPAD_SELECT] = SB_MINUS; /* 6 ボタンパッドの MODE */
        break;
    default:
        break;
    }
}

void settings_defaults(Settings *s) {
    memset(s, 0, sizeof *s);
    s->state_storage = 0;
    s->autosave_minutes = 5;
    s->autosave_on_menu = 1;
    s->resume_mode = 0;
    s->rewind_enabled = 1;
    s->rewind_seconds = 20;
    s->rewind_mem_mb = 64;
    s->ff_speed = 4;
    s->quickload_confirm = 1;
    s->hotkey = SB_ZL | SB_ZR;
    s->hk_save = SB_X;
    s->hk_load = SB_Y;
    s->hk_rewind = SB_L;
    s->hk_ff = SB_R;
    s->scale_mode = 1;
    s->aspect = 0;
    s->filter = 0;
    s->volume = 80;
    s->turbo_rate = 4;
    for (int i = 0; i < FAMILY_COUNT; i++) settings_default_map(i, &s->maps[i]);
}

#define GETI(name)                                                     \
    do {                                                               \
        cJSON *v = cJSON_GetObjectItem(j, #name);                      \
        if (cJSON_IsNumber(v)) s->name = v->valueint;                  \
    } while (0)
#define GETU(name)                                                     \
    do {                                                               \
        cJSON *v = cJSON_GetObjectItem(j, #name);                      \
        if (cJSON_IsNumber(v)) s->name = (uint32_t)v->valuedouble;     \
    } while (0)

int settings_load(Settings *s) {
    settings_defaults(s);
    char path[300];
    snprintf(path, sizeof path, "%s/settings.json", RCLAN_ROOT);
    char *txt = read_file(path, NULL);
    if (!txt) return -1;
    cJSON *j = cJSON_Parse(txt);
    free(txt);
    if (!j) return -1;
    GETI(state_storage); GETI(autosave_minutes); GETI(autosave_on_menu); GETI(resume_mode);
    GETI(rewind_enabled); GETI(rewind_seconds); GETI(rewind_mem_mb); GETI(ff_speed); GETI(quickload_confirm);
    GETU(hotkey); GETU(hk_save); GETU(hk_load); GETU(hk_rewind); GETU(hk_ff);
    GETI(scale_mode); GETI(aspect); GETI(filter); GETI(volume); GETI(mute); GETI(frameskip); GETI(turbo_rate);
    cJSON *maps = cJSON_GetObjectItem(j, "maps");
    for (int f = 0; f < FAMILY_COUNT && maps; f++) {
        cJSON *m = cJSON_GetObjectItem(maps, FAMILIES[f]);
        if (!m) continue;
        cJSON *arr = cJSON_GetObjectItem(m, "map");
        for (int b = 0; b < RETRO_BUTTONS && cJSON_IsArray(arr); b++) {
            cJSON *v = cJSON_GetArrayItem(arr, b);
            if (cJSON_IsNumber(v)) s->maps[f].map[b] = (uint32_t)v->valuedouble;
        }
        cJSON *t = cJSON_GetObjectItem(m, "turbo");
        if (cJSON_IsNumber(t)) s->maps[f].turbo = (uint32_t)t->valuedouble;
    }
    cJSON_Delete(j);
    if (s->ff_speed != 2 && s->ff_speed != 4 && s->ff_speed != 8) s->ff_speed = 4;
    if (s->volume < 0 || s->volume > 100) s->volume = 80;
    if (!s->hotkey) s->hotkey = SB_ZL | SB_ZR;
    return 0;
}

#define PUT(name) cJSON_AddNumberToObject(j, #name, (double)s->name)

int settings_save(const Settings *s) {
    cJSON *j = cJSON_CreateObject();
    PUT(state_storage); PUT(autosave_minutes); PUT(autosave_on_menu); PUT(resume_mode);
    PUT(rewind_enabled); PUT(rewind_seconds); PUT(rewind_mem_mb); PUT(ff_speed); PUT(quickload_confirm);
    PUT(hotkey); PUT(hk_save); PUT(hk_load); PUT(hk_rewind); PUT(hk_ff);
    PUT(scale_mode); PUT(aspect); PUT(filter); PUT(volume); PUT(mute); PUT(frameskip); PUT(turbo_rate);
    cJSON *maps = cJSON_AddObjectToObject(j, "maps");
    for (int f = 0; f < FAMILY_COUNT; f++) {
        cJSON *m = cJSON_AddObjectToObject(maps, FAMILIES[f]);
        cJSON *arr = cJSON_AddArrayToObject(m, "map");
        for (int b = 0; b < RETRO_BUTTONS; b++) cJSON_AddItemToArray(arr, cJSON_CreateNumber(s->maps[f].map[b]));
        cJSON_AddNumberToObject(m, "turbo", s->maps[f].turbo);
    }
    char *txt = cJSON_Print(j);
    cJSON_Delete(j);
    mkdirs(RCLAN_ROOT);
    char path[300];
    snprintf(path, sizeof path, "%s/settings.json", RCLAN_ROOT);
    int r = write_file_atomic(path, txt, strlen(txt));
    free(txt);
    return r;
}
