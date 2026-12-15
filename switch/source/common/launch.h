/* ランチャー → 再生用 NRO (launch.json)、再生用 NRO → ランチャー (result.json) の受け渡し */
#pragma once
#include <stdint.h>

typedef struct {
    /* ランチャーが書く */
    char launcher[256];     /* 終わったら戻る NRO */
    char core[32];
    char platform[16];
    char family[16];
    char title[128];
    char game_key[80];
    char rom_path[256];
    char rom_sha256[65];
    char save_path[256];    /* 通常セーブ (元のゲーム機と同じ形式) */
    char save_sha256[65];   /* 起動時のセーブの SHA-256 (変更の検出用) */
    char save_base[65];     /* カートリッジ上のセーブの SHA-256 (サーバーへの送信時に使う) */
    char save_parent[64];   /* 起動に使ったセーブの世代 ID */
    char states_dir[256];
    char server_host[64];
    int server_port;
    char token[96];
    int slot;
    int session;
    int start_mode;         /* 0: 通常起動, 1: 前回の続き (auto), 2: スロット指定 */
    char start_slot[8];
    /* 再生用 NRO が書く */
    int finished;
    int save_changed;
    char save_result_sha256[65];
    char loaded_state[8];   /* 起動中にロードしたステート (古いセーブで上書きしない目印) */
    int loaded_state_older; /* そのステートが今のセーブより前に作られたもの */
    int play_seconds;
    int cart_removed;
    char states_changed[512]; /* 変更したステートのスロット (カンマ区切り) */
} Launch;

int launch_write(const char *path, const Launch *l);
int launch_read(const char *path, Launch *l);
