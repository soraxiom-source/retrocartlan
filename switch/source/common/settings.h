/* ランチャーと再生用 NRO で共有する設定 (sdmc:/retrocartlan/settings.json) */
#pragma once
#include <stdint.h>

/* Switch のボタン (libnx の HidNpadButton と同じビット) */
enum {
    SB_A = 1 << 0, SB_B = 1 << 1, SB_X = 1 << 2, SB_Y = 1 << 3, SB_LSTICK = 1 << 4, SB_RSTICK = 1 << 5,
    SB_L = 1 << 6, SB_R = 1 << 7, SB_ZL = 1 << 8, SB_ZR = 1 << 9, SB_PLUS = 1 << 10, SB_MINUS = 1 << 11,
    SB_LEFT = 1 << 12, SB_UP = 1 << 13, SB_RIGHT = 1 << 14, SB_DOWN = 1 << 15,
};

#define RETRO_BUTTONS 16 /* RETRO_DEVICE_ID_JOYPAD_B .. R3 */
#define FAMILY_COUNT 7

typedef struct {
    uint32_t map[RETRO_BUTTONS];  /* libretro のボタン番号 → Switch のボタン (ビット)。0 は割り当て無し */
    uint32_t turbo;               /* 連射にする libretro ボタン (ビット) */
} ButtonMap;

typedef struct {
    int state_storage;     /* 0: SD カード, 1: サーバー (Mac / Raspberry Pi) */
    int autosave_minutes;  /* 0 (無効) / 1 / 3 / 5 / 10 */
    int autosave_on_menu;  /* 専用メニューに戻るときに自動保存 */
    int resume_mode;       /* 0: 起動時に聞く, 1: 前回の続きから自動で再開, 2: いつも通常起動 */
    int rewind_enabled;
    int rewind_seconds;    /* 巻き戻せる秒数の目安 */
    int rewind_mem_mb;     /* 巻き戻し用メモリの上限 */
    int ff_speed;          /* 2 / 4 / 8 */
    int quickload_confirm; /* クイックロード前に確認する */
    uint32_t hotkey;       /* ゲーム内メニューのボタン (既定 ZL+ZR) */
    uint32_t hk_save, hk_load, hk_rewind, hk_ff;  /* hotkey と一緒に押すボタン */
    int scale_mode;        /* 0: 整数倍 (ドット等倍), 1: 画面に合わせる, 2: 全画面に引き伸ばす */
    int aspect;            /* 0: コアの指定, 1: 4:3, 2: ピクセル 1:1, 3: 16:9 */
    int filter;            /* 0: なし (くっきり), 1: なめらか, 2: 液晶風, 3: ブラウン管風 */
    int volume;            /* 0〜100 */
    int mute;
    int frameskip;         /* 0〜3 */
    int turbo_rate;        /* 連射の間隔 (フレーム) */
    ButtonMap maps[FAMILY_COUNT]; /* GBA, GB, NES, SNES, MD, PCE, NDS */
} Settings;

int family_index(const char *family); /* "GBA" → 0 ... 不明は 0 */
const char *family_name(int i);
void settings_defaults(Settings *s);
void settings_default_map(int family, ButtonMap *m);
int settings_load(Settings *s);
int settings_save(const Settings *s);
