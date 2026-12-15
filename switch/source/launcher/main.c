/*
 * RetroCart LAN ランチャー (Switch 用 NRO)
 *
 * サーバーにつなぎ、挿さっているカートリッジを表示し、A ボタンで
 *   ROM とセーブを受け取る → launch.json を書く → 機種に合った再生用 NRO (rcl_<core>.nro) に切り替える。
 * 再生用 NRO はゲームを終えるとこのランチャーに戻り、ランチャーがセーブ・ステートをサーバーへ送る。
 */
#include <SDL2/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <switch.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "../common/fsutil.h"
#include "../common/launch.h"
#include "../common/rclan.h"
#include "../common/settings.h"
#include "../common/sha256.h"
#include "../common/ui.h"
#include "retrofreak_usb.h"

#define VERSION "0.1.0"
#define LAUNCH_JSON RCLAN_ROOT "/launch.json"

static Server srv;
static Settings set;
static PadState pad;
static SDL_Window *win;
static SDL_Renderer *ren;
static char self_path[256] = RCLAN_APP_DIR "/RetroCartLAN.nro";
static int want_exit;

/* ------------------------------------------------------------ 入力と描画の共通部分 */
static u64 btn_down, btn_held;

static int frame_input(void) {
    if (!appletMainLoop()) {
        want_exit = 1;
        return 0;
    }
    padUpdate(&pad);
    btn_down = padGetButtonsDown(&pad);
    btn_held = padGetButtons(&pad);
    return 1;
}

static void frame_begin(const char *title) {
    SDL_SetRenderDrawColor(ren, C_BG.r, C_BG.g, C_BG.b, 255);
    SDL_RenderClear(ren);
    ui_rect(0, 0, UI_W, 72, C_PANEL);
    ui_text(32, 18, 32, C_TEXT, 0, "RetroCart LAN");
    if (title) ui_text(300, 22, 24, C_SUB, 0, "%s", title);
}

static void frame_end(void) { SDL_RenderPresent(ren); }

/* はい/いいえ などの選択。戻り値は選んだ番号、B は -1 */
static int dialog(const char *title, const char *body, const char **opts, int n, int def) {
    int cur = def;
    while (frame_input() && !want_exit) {
        if (btn_down & HidNpadButton_AnyUp) cur = (cur + n - 1) % n;
        if (btn_down & HidNpadButton_AnyDown) cur = (cur + 1) % n;
        if (btn_down & HidNpadButton_A) return cur;
        if (btn_down & HidNpadButton_B) return -1;
        frame_begin(NULL);
        ui_rect(0, 0, UI_W, UI_H, C_DIM);
        ui_round(190, 110, 900, 500, C_PANEL);
        ui_text(230, 140, 32, C_TEXT, 0, "%s", title);
        ui_text_wrap(230, 200, 820, 24, C_SUB, body);
        for (int i = 0; i < n; i++) {
            int y = 600 - (n - i) * 58;
            ui_round(230, y, 820, 50, i == cur ? C_ACCENT : C_PANEL2);
            ui_text(640, y + 10, 24, i == cur ? C_BG : C_TEXT, 1, "%s", opts[i]);
        }
        ui_footer("A 決定   B もどる");
        frame_end();
    }
    return -1;
}

static void message(const char *title, const char *body) {
    const char *ok[] = {"OK"};
    dialog(title, body, ok, 1, 0);
}

static int confirm(const char *title, const char *body, const char *yes, const char *no) {
    const char *o[] = {no, yes};
    return dialog(title, body, o, 2, 0) == 1;
}

/* ------------------------------------------------------------ サーバーの状態を裏で取り続ける */
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static cJSON *g_slots, *g_status;
static int g_online, g_poll_stop, g_poll_now;
static char g_err[256];

#define COVERS_DIR RCLAN_ROOT "/covers"

static const char *jstr(cJSON *o, const char *k);
static int jbool(cJSON *o, const char *k);

static void cover_path(const char *key, char *out, size_t n) { snprintf(out, n, "%s/%s.png", COVERS_DIR, key); }

/* スロットのゲームの記録 (読み込み済みなら game、前に遊んだことがあれば info.known_game) */
static cJSON *slot_game(cJSON *s) {
    cJSON *g = cJSON_GetObjectItem(s, "game");
    if (cJSON_IsObject(g)) return g;
    cJSON *info = cJSON_GetObjectItem(s, "info");
    g = info ? cJSON_GetObjectItem(info, "known_game") : NULL;
    return cJSON_IsObject(g) ? g : NULL;
}

/* パッケージ画像をサーバーから受け取って SD に置く (まだ無いものだけ) */
static void fetch_cover(const char *key) {
    char p[300], url[200];
    cover_path(key, p, sizeof p);
    if (file_exists(p)) return;
    mkdirs(COVERS_DIR);
    snprintf(url, sizeof url, "/api/v1/games/%s/cover", key);
    ApiError e;
    rclan_download(&srv, url, p, NULL, NULL, NULL, &e);
}

/* ROM を読む前の、ゲームコードから分かった画像 (covers/<cover_id>.png) */
static void fetch_cover_id(const char *id) {
    char p[300], url[200];
    snprintf(p, sizeof p, "%s/%s.png", COVERS_DIR, id);
    if (file_exists(p)) return;
    mkdirs(COVERS_DIR);
    snprintf(url, sizeof url, "/api/v1/covers/%s", id);
    ApiError e;
    rclan_download(&srv, url, p, NULL, NULL, NULL, &e);
}

static void *poll_thread(void *arg) {
    (void)arg;
    while (!g_poll_stop) {
        if (!srv.host[0]) {
            usleep(200000);
            continue;
        }
        cJSON *sl = NULL, *st = NULL;
        ApiError e;
        int ok = rclan_get(&srv, "/api/v1/slots", &sl, &e) == 0 && rclan_get(&srv, "/api/v1/status", &st, &e) == 0;
        pthread_mutex_lock(&mtx);
        if (ok) {
            cJSON_Delete(g_slots);
            cJSON_Delete(g_status);
            g_slots = sl;
            g_status = st;
            g_err[0] = 0;
        } else {
            cJSON_Delete(sl);
            cJSON_Delete(st);
            snprintf(g_err, sizeof g_err, "%s", e.message);
        }
        g_online = ok;
        char keys[4][80], ids[4][24];
        int nk = 0, ni = 0;
        cJSON *it;
        if (ok) cJSON_ArrayForEach(it, g_slots) {
            cJSON *g = slot_game(it);
            if (g && jbool(g, "has_cover") && nk < 4) snprintf(keys[nk++], 80, "%s", jstr(g, "key"));
            cJSON *info = cJSON_GetObjectItem(it, "info");
            cJSON *cat = info ? cJSON_GetObjectItem(info, "catalog") : NULL;
            if (!g && cat && jbool(cat, "has_cover") && ni < 4) snprintf(ids[ni++], 24, "%s", jstr(cat, "cover_id"));
        }
        pthread_mutex_unlock(&mtx);
        for (int i = 0; i < nk; i++) fetch_cover(keys[i]);
        for (int i = 0; i < ni; i++) fetch_cover_id(ids[i]);
        for (int i = 0; i < 20 && !g_poll_stop && !g_poll_now; i++) usleep(100000);
        g_poll_now = 0;
    }
    return NULL;
}

static const char *jstr(cJSON *o, const char *k) {
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}
static double jnum(cJSON *o, const char *k) {
    cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}
static int jbool(cJSON *o, const char *k) { return cJSON_IsTrue(cJSON_GetObjectItem(o, k)); }

/* ------------------------------------------------------------ 接続とペアリング */
enum { CONNECT_CANCEL, CONNECT_SERVER, CONNECT_USB };
static bool usb_mode;
static RfUsbCart usb_cart;
static const char *usb_probe_error = "USB接続を確認しています…";
static pthread_t usb_probe_thread;
static bool usb_probe_running;
static atomic_bool usb_probe_done;
static RfUsbCart usb_probe_cached, usb_probe_result;
static const char *usb_probe_result_error;
static u64 usb_probe_next;
static char usb_known_key[80];
static char usb_known_title[128];
static void usb_refresh(void);
static void rom_list_screen(void);

static int connect_screen(void) {
    Found found[8];
    int n = 0, cur = 0;
    u64 last = 0;
    while (frame_input() && !want_exit) {
        if (armGetSystemTick() - last > armGetSystemTickFreq() * 4) {
            frame_begin("サーバーを探しています…");
            frame_end();
            n = rclan_discover(found, 8, 1200);
            last = armGetSystemTick();
            if (cur >= n) cur = 0;
        }
        if (n && (btn_down & HidNpadButton_AnyDown)) cur = (cur + 1) % n;
        if (n && (btn_down & HidNpadButton_AnyUp)) cur = (cur + n - 1) % n;
        if (n && (btn_down & HidNpadButton_A)) {
            snprintf(srv.host, sizeof srv.host, "%s", found[cur].host);
            srv.port = found[cur].port;
            srv.token[0] = 0;
            return 1;
        }
        if (btn_down & HidNpadButton_X) {
            char ip[64];
            if (ui_keyboard("サーバーの IP アドレス (例 192.168.1.10)", srv.host, 0, ip, sizeof ip)) {
                char *c = strchr(ip, ':');
                if (c) {
                    *c = 0;
                    srv.port = atoi(c + 1);
                } else {
                    srv.port = 39380;
                }
                snprintf(srv.host, sizeof srv.host, "%s", ip);
                srv.token[0] = 0;
                return 1;
            }
        }
        if (btn_down & HidNpadButton_ZR) return CONNECT_USB;
        if (btn_down & HidNpadButton_Plus) return 0;
        frame_begin("サーバーを選ぶ");
        ui_text(64, 110, 24, C_SUB, 0, "同じ Wi-Fi の RetroCart LAN サーバー (Mac / Raspberry Pi) を探しています。");
        if (!n) ui_text(64, 170, 24, C_WARN, 0, "見つかりません。サーバーが起動しているか確認してください。");
        for (int i = 0; i < n; i++) {
            ui_round(64, 160 + i * 70, 1152, 60, i == cur ? C_ACCENT : C_PANEL);
            Color c = i == cur ? C_BG : C_TEXT;
            ui_text(90, 174 + i * 70, 24, c, 0, "%s", found[i].name);
            ui_text(1190, 174 + i * 70, 24, c, 2, "%s:%d", found[i].host, found[i].port);
        }
        ui_footer("A 接続   X IP アドレスを入力   ZR USB取込   + 終了");
        frame_end();
    }
    return 0;
}

static int pair_screen(void) {
    for (;;) {
        cJSON *info = NULL;
        ApiError e;
        HttpResp r;
        if (http_request(srv.host, srv.port, "GET", "/api/v1/info", NULL, NULL, 0, &r, NULL, NULL, NULL, 5000) != 0 ||
            r.status != 200) {
            http_free(&r);
            message("接続できません", "サーバーに接続できませんでした。IP アドレスとサーバーの起動を確認してください。");
            return 0;
        }
        info = cJSON_Parse(r.body);
        http_free(&r);
        int need = info && jbool(info, "auth_required");
        cJSON_Delete(info);
        if (!need) return 1;
        cJSON *t = NULL;
        if (srv.token[0] && rclan_get(&srv, "/api/v1/status", &t, &e) == 0) {
            cJSON_Delete(t);
            return 1;
        }
        char pin[16];
        if (!ui_keyboard("サーバーに表示されている 6 桁のペアリング番号", "", 1, pin, sizeof pin)) return 0;
        if (!srv.name[0]) snprintf(srv.name, sizeof srv.name, "Nintendo Switch");
        if (rclan_pair(&srv, pin, &e) == 0) return 1;
        message("ペアリングできません", e.message);
    }
}

/* ------------------------------------------------------------ ゲーム終了後の同期 */
static int upload_file(const char *path, const char *method, const char *url, const char *headers, cJSON **out,
                       ApiError *e) {
    size_t n;
    void *b = read_file(path, &n);
    if (!b) {
        snprintf(e->message, sizeof e->message, "%s を読めません", path);
        return -1;
    }
    char h[768], sha[65];
    sha256_hex(b, n, sha);
    snprintf(h, sizeof h, "%sX-RCLAN-SHA256: %s\r\n", headers ? headers : "", sha);
    int r = rclan_send(&srv, method, url, h, b, n, out, e);
    free(b);
    return r;
}

static int upload_state(const char *key, const char *dir, const char *slot, ApiError *e) {
    char p[300], meta_path[300], url[256];
    snprintf(meta_path, sizeof meta_path, "%s/%s.json", dir, slot);
    char *meta = read_file(meta_path, NULL);
    if (!meta) { /* Switch で削除したスロットはサーバーからも消す */
        snprintf(url, sizeof url, "/api/v1/games/%s/states/%s", key, slot);
        rclan_send(&srv, "DELETE", url, NULL, NULL, 0, NULL, e);
        return 0;
    }
    /* ヘッダに入れるので改行を除く */
    for (char *c = meta; *c; c++)
        if (*c == '\r' || *c == '\n') *c = ' ';
    char *h = malloc(strlen(meta) + 32);
    sprintf(h, "X-RCLAN-Meta: %s\r\n", meta);
    free(meta);
    snprintf(p, sizeof p, "%s/%s.state", dir, slot);
    snprintf(url, sizeof url, "/api/v1/games/%s/states/%s", key, slot);
    int r = upload_file(p, "PUT", url, h, NULL, e);
    free(h);
    snprintf(p, sizeof p, "%s/%s.png", dir, slot);
    if (r == 0 && file_exists(p)) {
        snprintf(url, sizeof url, "/api/v1/games/%s/states/%s/screenshot", key, slot);
        upload_file(p, "PUT", url, NULL, NULL, e);
    }
    return r;
}

/* launch.json に finished=1 が付いていれば、前回のゲームの後始末をする。未送信のものは残して次回また試す */
static void sync_after_game(void) {
    Launch l;
    if (launch_read(LAUNCH_JSON, &l) != 0 || !l.finished) return;
    frame_begin("前回のゲームのデータを送っています…");
    ui_text(640, 330, 32, C_TEXT, 1, "%s", l.title);
    ui_text(640, 390, 24, C_SUB, 1, "セーブデータをサーバーに送っています");
    frame_end();
    ApiError e = {0};
    int ok = 1;
    if (l.save_changed && file_exists(l.save_path)) {
        char url[200], h[512];
        snprintf(url, sizeof url, "/api/v1/games/%s/saves", l.game_key);
        snprintf(h, sizeof h, "X-RCLAN-Base: %s\r\nX-RCLAN-Parent: %s\r\n%s%s%s", l.save_base, l.save_parent,
                 l.loaded_state_older ? "X-RCLAN-Loaded-State: " : "", l.loaded_state_older ? l.loaded_state : "",
                 l.loaded_state_older ? "\r\n" : "");
        cJSON *res = NULL;
        if (upload_file(l.save_path, "POST", url, h, &res, &e) != 0) {
            if (e.status == 409 && !strcmp(e.code, "conflict")) {
                if (confirm("セーブの衝突", "別の端末が先に新しいセーブを送っています。このSwitchのセーブも別の世代として残しますか?",
                            "残す", "あとで")) {
                    snprintf(url, sizeof url, "/api/v1/games/%s/saves?force=1", l.game_key);
                    ok = upload_file(l.save_path, "POST", url, h, &res, &e) == 0;
                } else {
                    ok = 0;
                }
            } else {
                ok = 0;
            }
        }
        cJSON_Delete(res);
    }
    if (ok && set.state_storage == 1 && l.states_changed[0]) {
        char list[512];
        snprintf(list, sizeof list, "%s", l.states_changed);
        for (char *t = strtok(list, ","); t && ok; t = strtok(NULL, ",")) ok = upload_state(l.game_key, l.states_dir, t, &e) == 0;
    }
    if (ok) {
        cJSON *b = cJSON_CreateObject();
        char url[100];
        if (l.slot >= 0) {
            cJSON_AddNumberToObject(b, "play_seconds", l.play_seconds);
            snprintf(url, sizeof url, "/api/v1/slots/%d/release", l.slot);
        } else {
            cJSON_AddNumberToObject(b, "seconds", l.play_seconds);
            snprintf(url, sizeof url, "/api/v1/games/%s/playtime", l.game_key);
        }
        rclan_post(&srv, url, b, NULL, &e);
        cJSON_Delete(b);
        if (strstr(l.rom_path, "/tmp/")) remove(l.rom_path); /* ROM 一覧に残すもの (roms/) は消さない */
        remove(LAUNCH_JSON);
        rclan_log("synced %s", l.game_key);
    } else {
        if (strstr(l.rom_path, "/tmp/")) remove(l.rom_path);
        rclan_log("sync pending %s: %s", l.game_key, e.message);
        message("まだ送れていません", "セーブデータは SD カードに残しています。次に起動したときにもう一度送ります。\n\n"
                                      "(サーバーにつながらないか、送信に失敗しました)");
    }
}

/* ------------------------------------------------------------ 起動 */
typedef struct {
    float p;
    const char *what;
} Prog;

static int dl_progress(void *ud, uint64_t done, uint64_t total) {
    Prog *pr = ud;
    pr->p = total ? (float)done / (float)total : 0;
    frame_input();
    frame_begin(NULL);
    ui_text(640, 300, 32, C_TEXT, 1, "%s", pr->what);
    ui_bar(240, 370, 800, 28, pr->p, C_ACCENT);
    ui_text(640, 420, 24, C_SUB, 1, "%llu / %llu KB", (unsigned long long)done / 1024, (unsigned long long)total / 1024);
    frame_end();
    return (btn_down & HidNpadButton_B) ? 1 : 0;
}

static bool usb_dump_progress(const char *phase, uint32_t done, uint32_t total) {
    if (!frame_input() || want_exit || (btn_down & HidNpadButton_B)) return false;
    frame_begin("レトロフリーク USB 直結");
    ui_text(640, 280, 32, C_TEXT, 1, "%s", phase);
    if (total) {
        ui_bar(240, 350, 800, 28, (float)done / total, C_ACCENT);
        ui_text(640, 410, 24, C_SUB, 1, "%u / %u KiB", (unsigned)(done / 1024), (unsigned)(total / 1024));
    }
    ui_footer("B 中止");
    frame_end();
    return true;
}

static int wait_job(const char *job_id, cJSON **result, ApiError *e) {
    char url[96];
    snprintf(url, sizeof url, "/api/v1/jobs/%s", job_id);
    for (;;) {
        cJSON *j = NULL;
        if (rclan_get(&srv, url, &j, e) != 0) return -1;
        const char *state = jstr(j, "state");
        if (strcmp(state, "running")) {
            if (!strcmp(state, "done")) {
                *result = cJSON_DetachItemFromObject(j, "result");
                cJSON_Delete(j);
                return 0;
            }
            cJSON *er = cJSON_GetObjectItem(j, "error");
            snprintf(e->message, sizeof e->message, "%s", er ? jstr(er, "message") : "失敗しました");
            snprintf(e->code, sizeof e->code, "%s", er ? jstr(er, "code") : "");
            cJSON_Delete(j);
            return -1;
        }
        frame_input();
        if (btn_down & HidNpadButton_B) {
            char c[96];
            snprintf(c, sizeof c, "/api/v1/jobs/%s/cancel", job_id);
            rclan_post(&srv, c, NULL, NULL, e);
        }
        frame_begin(NULL);
        ui_text(640, 280, 32, C_TEXT, 1, "カートリッジを読み込んでいます");
        ui_bar(240, 350, 800, 28, (float)jnum(j, "progress"), C_ACCENT);
        ui_text(640, 400, 24, C_SUB, 1, "%s", jstr(j, "message"));
        ui_text(640, 460, 24, C_WARN, 1, "読み込み中はカートリッジを抜かないでください");
        ui_footer("B 中止");
        frame_end();
        cJSON_Delete(j);
        usleep(150000);
    }
}

static int pick_state_slot(const char *dir, char *out) {
    /* SD の states フォルダにある手動スロットを並べる */
    char slots[20][8];
    char labels[20][96];
    int n = 0;
    for (int i = 1; i <= 20 && n < 20; i++) {
        char p[300];
        snprintf(p, sizeof p, "%s/%d.state", dir, i);
        if (!file_exists(p)) continue;
        snprintf(slots[n], 8, "%d", i);
        snprintf(p, sizeof p, "%s/%d.json", dir, i);
        char *m = read_file(p, NULL);
        cJSON *j = m ? cJSON_Parse(m) : NULL;
        free(m);
        snprintf(labels[n], 96, "スロット %d  %s  %s", i, j ? jstr(j, "name") : "", j ? jstr(j, "created") : "");
        cJSON_Delete(j);
        n++;
    }
    if (!n) {
        message("ステートセーブがありません", "このゲームの保存スロットはまだありません。");
        return 0;
    }
    const char *opts[20];
    for (int i = 0; i < n; i++) opts[i] = labels[i];
    int c = dialog("保存スロットから再開", "再開するスロットを選んでください", opts, n > 6 ? 6 : n, 0);
    if (c < 0) return 0;
    snprintf(out, 8, "%s", slots[c]);
    return 1;
}

static void fetch_server_states(const char *key, const char *dir) {
    cJSON *list = NULL;
    ApiError e;
    char url[200];
    snprintf(url, sizeof url, "/api/v1/games/%s/states", key);
    if (rclan_get(&srv, url, &list, &e) != 0) return;
    cJSON *it;
    cJSON_ArrayForEach(it, list) {
        const char *slot = jstr(it, "slot");
        char p[300], local_sha[65] = "";
        snprintf(p, sizeof p, "%s/%s.state", dir, slot);
        if (file_exists(p)) sha256_file(p, local_sha);
        if (!strcmp(local_sha, jstr(it, "sha256"))) continue;
        snprintf(url, sizeof url, "/api/v1/games/%s/states/%s", key, slot);
        if (rclan_download(&srv, url, p, NULL, NULL, NULL, &e) != 0) continue;
        char *meta = cJSON_PrintUnformatted(it);
        snprintf(p, sizeof p, "%s/%s.json", dir, slot);
        write_file_atomic(p, meta, strlen(meta));
        free(meta);
        if (jbool(it, "has_screenshot")) {
            snprintf(url, sizeof url, "/api/v1/games/%s/states/%s/screenshot", key, slot);
            snprintf(p, sizeof p, "%s/%s.png", dir, slot);
            rclan_download(&srv, url, p, NULL, NULL, NULL, &e);
        }
    }
    cJSON_Delete(list);
}

/* ------------------------------------------------------------ Switch に残した ROM (ROM 一覧)
 * sdmc:/retrocartlan/roms/<game_key>/game.<ext> と meta.json。一度カートリッジから受け取ったソフトは、
 * 次からは受け取りを省き、カートリッジが無くても一覧から起動できる。 */
#define ROMS_DIR RCLAN_ROOT "/roms"

typedef struct {
    char key[80], title[128], platform[16], sha[65], path[300], last[40];
    double size;
} LocalRom;

static int local_rom(const char *key, LocalRom *r) {
    char p[300];
    snprintf(p, sizeof p, "%s/%s/meta.json", ROMS_DIR, key);
    char *t = read_file(p, NULL);
    cJSON *j = t ? cJSON_Parse(t) : NULL;
    free(t);
    if (!j) return 0;
    memset(r, 0, sizeof *r);
    snprintf(r->key, sizeof r->key, "%s", key);
    snprintf(r->title, sizeof r->title, "%s", jstr(j, "title"));
    snprintf(r->platform, sizeof r->platform, "%s", jstr(j, "platform"));
    snprintf(r->sha, sizeof r->sha, "%s", jstr(j, "rom_sha256"));
    snprintf(r->path, sizeof r->path, "%s", jstr(j, "path"));
    snprintf(r->last, sizeof r->last, "%s", jstr(j, "last_played"));
    r->size = jnum(j, "size");
    cJSON_Delete(j);
    return file_exists(r->path) && file_size(r->path) == (int64_t)r->size;
}

static int local_rom_save(const char *key, const char *title, const char *platform, const char *sha,
                           const char *path, double size) {
    cJSON *j = cJSON_CreateObject();
    char now[40];
    time_t t = time(NULL);
    strftime(now, sizeof now, "%Y-%m-%d %H:%M", localtime(&t));
    cJSON_AddStringToObject(j, "title", title);
    cJSON_AddStringToObject(j, "platform", platform);
    cJSON_AddStringToObject(j, "rom_sha256", sha);
    cJSON_AddStringToObject(j, "path", path);
    cJSON_AddNumberToObject(j, "size", size);
    cJSON_AddStringToObject(j, "last_played", now);
    char *s = cJSON_Print(j);
    cJSON_Delete(j);
    char p[300];
    snprintf(p, sizeof p, "%s/%s/meta.json", ROMS_DIR, key);
    int result = s ? write_file_atomic(p, s, strlen(s)) : -1;
    free(s);
    return result;
}

/* ------------------------------------------------------------ 手動で置いた ROM (おまけ機能)
 * sdmc:/retrocartlan/import/ に置いたファイルを ROM 一覧に取り込む。自分で吸い出した ROM 向け。
 * カートリッジが無いので、セーブの書き戻しはできない。 */
#define IMPORT_DIR RCLAN_ROOT "/import"

typedef struct {
    const char *ext, *platform, *family, *save_ext, *core, *nro;
} ImportType;

static const ImportType IMPORT_TYPES[] = {
    {".gba", "GBA", "GBA", ".sav", "mgba", "rcl_mgba"},
    {".gb", "GB", "GB", ".sav", "gambatte", "rcl_gambatte"},
    {".gbc", "GBC", "GB", ".sav", "gambatte", "rcl_gambatte"},
    {".nes", "FC", "NES", ".sav", "fceumm", "rcl_fceumm"},
    {".sfc", "SFC", "SNES", ".srm", "snes9x", "rcl_snes9x"},
    {".smc", "SFC", "SNES", ".srm", "snes9x", "rcl_snes9x"},
    {".md", "MD", "MD", ".srm", "genesis_plus_gx", "rcl_gpgx"},
    {".gen", "GENESIS", "MD", ".srm", "genesis_plus_gx", "rcl_gpgx"},
    {".bin", "MD", "MD", ".srm", "genesis_plus_gx", "rcl_gpgx"},
    {".pce", "PCE", "PCE", "", "pce_fast", "rcl_pce_fast"},
    {".sgx", "SGX", "PCE", "", "supergrafx", "rcl_supergrafx"},
};

static const ImportType *import_type(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return NULL;
    for (size_t i = 0; i < sizeof IMPORT_TYPES / sizeof IMPORT_TYPES[0]; i++)
        if (!strcasecmp(dot, IMPORT_TYPES[i].ext)) return &IMPORT_TYPES[i];
    return NULL;
}

static const ImportType *import_type_for_platform(const char *pf) {
    for (size_t i = 0; i < sizeof IMPORT_TYPES / sizeof IMPORT_TYPES[0]; i++)
        if (!strcmp(pf, IMPORT_TYPES[i].platform)) return &IMPORT_TYPES[i];
    return NULL;
}

/* オフラインでも起動できるように、サーバーの launch 応答と同じ形の情報を作る */
static int write_import_launch_info(const char *key, const ImportType *t, const char *sha, const char *ext) {
    cJSON *j = cJSON_CreateObject();
    cJSON *pf = cJSON_AddObjectToObject(j, "platform");
    cJSON_AddStringToObject(pf, "id", t->platform);
    cJSON_AddStringToObject(pf, "family", t->family);
    cJSON_AddStringToObject(pf, "save_ext", t->save_ext);
    cJSON *cores = cJSON_AddArrayToObject(pf, "cores");
    cJSON *c = cJSON_CreateObject();
    cJSON_AddStringToObject(c, "id", t->core);
    cJSON_AddStringToObject(c, "nro", t->nro);
    cJSON_AddItemToArray(cores, c);
    cJSON_AddStringToObject(j, "core", t->core);
    cJSON *rom = cJSON_AddObjectToObject(j, "rom");
    cJSON_AddStringToObject(rom, "sha256", sha);
    cJSON_AddStringToObject(rom, "ext", ext);
    cJSON_AddStringToObject(j, "save", "local");
    cJSON_AddStringToObject(j, "save_base_sha256", "");
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    char p[300];
    snprintf(p, sizeof p, "%s/%s/launch_info.json", ROMS_DIR, key);
    int result = s ? write_file_atomic(p, s, strlen(s)) : -1;
    free(s);
    return result;
}

static void register_on_server(const char *platform, const char *sha, double size, const char *title,
                               const char *crc32) {
    cJSON *b = cJSON_CreateObject();
    if (crc32) cJSON_AddStringToObject(b, "crc32", crc32);
    cJSON_AddStringToObject(b, "platform", platform);
    cJSON_AddStringToObject(b, "rom_sha256", sha);
    cJSON_AddNumberToObject(b, "rom_size", size);
    cJSON_AddStringToObject(b, "title", title);
    ApiError e;
    rclan_post(&srv, "/api/v1/games/register", b, NULL, &e);
    cJSON_Delete(b);
}

static const char *usb_title(const RfUsbCart *cart) {
    return !strcmp(cart->code, "B4BJ") ? "ロックマンエグゼ4 トーナメント ブルームーン" : cart->title;
}

static int copy_usb_rom(const char *source, const char *target, const char *sha) {
    char tmp[328], check[65];
    if (file_exists(target)) return sha256_file(target, check) == 0 && !strcmp(check, sha) ? 0 : -1;
    if (snprintf(tmp, sizeof tmp, "%s.usb-part", target) >= (int)sizeof tmp) return -1;
    FILE *in = fopen(source, "rb");
    if (!in) return -1;
    FILE *out = fopen(tmp, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }
    u8 block[8192];
    bool ok = true;
    size_t len;
    while ((len = fread(block, 1, sizeof block, in)) != 0) {
        if (fwrite(block, 1, len, out) != len) {
            ok = false;
            break;
        }
    }
    if (ferror(in)) ok = false;
    fclose(in);
    if (fclose(out) != 0) ok = false;
    if (ok && sha256_file(tmp, check) == 0 && !strcmp(check, sha) && rename(tmp, target) == 0) return 0;
    unlink(tmp);
    return -1;
}

/* PC 経由と同じ SHA-256 由来のキーとローカル一覧を使う。既存のタイトルとセーブは維持する。 */
static int list_usb_rom(const char *folder, const RfUsbCart *cart, const char *sha, char key[80]) {
    char dir[300], target[320], source[320], marker[320];
    snprintf(key, 80, "%s-%.16s", cart->platform, sha);
    const char *ext = rf_usb_rom_extension(cart);
    snprintf(dir, sizeof dir, "%s/%s", ROMS_DIR, key);
    snprintf(target, sizeof target, "%s/game%s", dir, ext);
    snprintf(source, sizeof source, "%s/%s%s", folder, cart->file_id, ext);
    snprintf(marker, sizeof marker, "%s/.listed", folder);
    LocalRom existing;
    if (local_rom(key, &existing)) {
        if (strcmp(existing.sha, sha)) return -1;
    } else {
        const ImportType *type = import_type_for_platform(cart->platform);
        if (!type || mkdirs(dir) != 0 || copy_usb_rom(source, target, sha) != 0 ||
            write_import_launch_info(key, type, sha, ext) != 0 ||
            local_rom_save(key, usb_title(cart), cart->platform, sha, target, cart->rom_size) != 0) return -1;
    }
    /* An explicit deletion from the shared list must not reimport this backup. */
    if (write_file_atomic(marker, sha, strlen(sha)) != 0)
        rclan_log("USB ROM registration marker could not be saved: %s", folder);
    return 0;
}

static void list_previous_usb_dumps(void) {
    DIR *d = opendir(RF_USB_DUMPS_DIR);
    if (!d) return;
    struct dirent *entry;
    while ((entry = readdir(d))) {
        const char *name = entry->d_name;
        if (strlen(name) < 6 || strlen(name) > 90 || name[4] != '-' || strchr(name, '.')) continue;
        RfUsbCart cart = {0};
        if (strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 4) continue;
        memcpy(cart.code, name, 4);
        snprintf(cart.file_id, sizeof cart.file_id, "%s", cart.code);
        snprintf(cart.platform, sizeof cart.platform, "GBA");
        char folder[160], path[200], marker[200];
        snprintf(folder, sizeof folder, "%s/%s", RF_USB_DUMPS_DIR, name);
        snprintf(path, sizeof path, "%s/%s.gba", folder, cart.code);
        snprintf(marker, sizeof marker, "%s/.listed", folder);
        if (file_exists(marker)) continue;
        int64_t size = file_size(path);
        if (size < (1 << 20) || size > (32 << 20) || (size & (size - 1))) continue;
        FILE *in = fopen(path, "rb");
        if (!in) continue;
        u8 header[0xc0];
        bool valid = fread(header, 1, sizeof header, in) == sizeof header;
        fclose(in);
        if (!valid || header[0xb2] != 0x96 || memcmp(header + 0xac, cart.code, 4)) continue;
        unsigned checksum = 0xe7;
        for (size_t i = 0xa0; i < 0xbd; i++) checksum -= header[i];
        if ((u8)checksum != header[0xbd]) continue;
        for (size_t i = 0; i < 12 && header[0xa0 + i]; i++) {
            u8 ch = header[0xa0 + i];
            cart.title[i] = ch >= 32 && ch <= 126 ? (char)ch : '?';
        }
        cart.rom_size = (uint32_t)size;
        char sha[65], key[80];
        if (sha256_file(path, sha) == 0 && list_usb_rom(folder, &cart, sha, key) != 0)
            rclan_log("USB ROM registration failed: %s", folder);
    }
    closedir(d);
}

static void usb_find_cached_title(void) {
    usb_known_key[0] = 0;
    usb_known_title[0] = 0;
    if (usb_probe_error) return;
    /* Reuse the title and cover already cached for this cartridge header, if available. */
    DIR *d = opendir(ROMS_DIR);
    if (!d) return;
    struct dirent *entry;
    uint32_t offset, length;
    rf_usb_saved_header_range(&usb_cart, &offset, &length);
    while ((entry = readdir(d))) {
        LocalRom rom;
        if (!local_rom(entry->d_name, &rom) || strcmp(rom.platform, usb_cart.platform) ||
            rom.size != usb_cart.rom_size) continue;
        FILE *file = fopen(rom.path, "rb");
        if (!file) continue;
        u8 header[0x800];
        size_t n = fseek(file, offset, SEEK_SET) == 0 ? fread(header, 1, length, file) : 0;
        fclose(file);
        if (n != length) continue;
        char sha[65];
        sha256_hex(header, length, sha);
        if (strcmp(sha, usb_cart.header_sha256)) continue;
        snprintf(usb_known_key, sizeof usb_known_key, "%s", rom.key);
        snprintf(usb_known_title, sizeof usb_known_title, "%s", rom.title);
        break;
    }
    closedir(d);
}

static bool usb_background_progress(const char *phase, uint32_t done, uint32_t total) {
    (void)phase;
    (void)done;
    (void)total;
    return true;
}

static void *usb_probe_worker(void *arg) {
    (void)arg;
    usb_probe_result_error = rf_usb_probe(&usb_probe_result, &usb_probe_cached, usb_background_progress);
    atomic_store(&usb_probe_done, true);
    return NULL;
}

static void usb_refresh(void) {
    if (usb_probe_running) return;
    usb_probe_cached = usb_cart;
    atomic_store(&usb_probe_done, false);
    if (pthread_create(&usb_probe_thread, NULL, usb_probe_worker, NULL) == 0) {
        usb_probe_running = true;
    } else {
        usb_probe_error = "USB接続の確認を開始できませんでした。";
        usb_probe_next = armGetSystemTick() + armGetSystemTickFreq() * 2;
    }
}

static void usb_finish_probe(bool wait) {
    if (!usb_probe_running || (!wait && !atomic_load(&usb_probe_done))) return;
    pthread_join(usb_probe_thread, NULL);
    usb_probe_running = false;
    usb_probe_next = armGetSystemTick() + armGetSystemTickFreq() * 2;
    if (!usb_mode || want_exit) return;
    bool changed = usb_probe_error || usb_probe_result_error ||
                   strcmp(usb_cart.header_sha256, usb_probe_result.header_sha256);
    usb_cart = usb_probe_result;
    usb_probe_error = usb_probe_result_error;
    if (changed) usb_find_cached_title();
}

static void usb_refresh_listed_title(void) {
    LocalRom known;
    if (usb_known_key[0] && local_rom(usb_known_key, &known)) {
        snprintf(usb_known_title, sizeof usb_known_title, "%s", known.title);
    } else {
        usb_known_key[0] = 0;
        usb_known_title[0] = 0;
    }
}

static void usb_extract(bool include_save) {
    char selected_header[65];
    snprintf(selected_header, sizeof selected_header, "%s", usb_cart.header_sha256);
    usb_finish_probe(true);
    if (usb_probe_error || strcmp(selected_header, usb_cart.header_sha256)) {
        message("USB ROM 取込", "カートリッジの表示が変わりました。確認してもう一度操作してください。");
        return;
    }
    RfUsbDump dump;
    const char *error = rf_usb_dump(&usb_cart, include_save, &dump, usb_dump_progress);
    usb_probe_next = armGetSystemTick();
    if (want_exit) return;
    if (error) {
        message("USB ROM 取込", error);
        return;
    }
    bool listed = list_usb_rom(dump.folder, &usb_cart, dump.rom_sha256, usb_known_key) == 0;
    if (!listed) usb_known_key[0] = 0;
    usb_refresh_listed_title();
    const char *ext = rf_usb_rom_extension(&usb_cart);
    rclan_log("RetroFreak USB ROM saved: %s/%s%s (%u bytes) SHA-256 %s",
              dump.folder, usb_cart.file_id, ext, (unsigned)usb_cart.rom_size, dump.rom_sha256);
    if (dump.save_size)
        rclan_log("RetroFreak USB save saved: %s/%s.sav (%u bytes) SHA-256 %s",
                  dump.folder, usb_cart.file_id, (unsigned)dump.save_size, dump.save_sha256);
    char details[640];
    int used = snprintf(details, sizeof details, "%s%s  (%u KiB)\n%s/\n%s\n\nROM SHA-256\n%.32s\n%s",
                        usb_cart.file_id, ext, (unsigned)(usb_cart.rom_size / 1024), dump.folder,
                        listed ? "R の ROM 一覧に登録しました。" : "ROM 一覧への登録に失敗しました。出力ファイルは残っています。",
                        dump.rom_sha256, dump.rom_sha256 + 32);
    if (dump.save_size)
        snprintf(details + used, sizeof details - (size_t)used, "\n\n%s.sav  (%u KiB)\nセーブ SHA-256\n%.32s\n%s",
                 usb_cart.file_id, (unsigned)(dump.save_size / 1024), dump.save_sha256, dump.save_sha256 + 32);
    else if (dump.save_error)
        snprintf(details + used, sizeof details - (size_t)used, "\n\n%s", dump.save_error);
    message(dump.save_size ? "ROM とセーブを保存しました" : "ROM を保存しました", details);
}

static int import_one(const char *name) {
    const ImportType *t = import_type(name);
    if (!t) return 0;
    char src[400];
    snprintf(src, sizeof src, "%s/%s", IMPORT_DIR, name);
    frame_begin("ROM を取り込んでいます");
    ui_text(640, 340, 24, C_TEXT, 1, "%s", name);
    frame_end();
    size_t n;
    uint8_t *b = read_file(src, &n);
    if (!b || n < 0x200) { /* 小さすぎるものは ROM ではないとみなす */
        free(b);
        return 0;
    }
    uint8_t *rom = b;
    if (!strcmp(t->family, "SNES") && n % 1024 == 512) { /* コピー機のヘッダ (512 バイト) を除く */
        rom += 512;
        n -= 512;
    }
    const char *platform = t->platform;
    if (!strcmp(t->family, "GB") && n > 0x150) platform = (rom[0x143] & 0x80) ? "GBC" : "GB";
    char sha[65], key[80], title[128], crc[12];
    sha256_hex(rom, n, sha);
    snprintf(crc, sizeof crc, "%08lX", (unsigned long)crc32(0, rom, (uInt)n));
    snprintf(key, sizeof key, "%s-%.16s", platform, sha);
    /* タイトル: GBA / GB はヘッダから、ほかはファイル名から */
    if (!strcmp(t->family, "GBA") && n > 0xAC) snprintf(title, sizeof title, "%.12s", rom + 0xA0);
    else if (!strcmp(t->family, "GB") && n > 0x143) snprintf(title, sizeof title, "%.15s", rom + 0x134);
    else {
        snprintf(title, sizeof title, "%s", name);
        char *dot = strrchr(title, '.');
        if (dot) *dot = 0;
    }
    for (char *c = title; *c; c++)
        if ((unsigned char)*c < 0x20) *c = 0;
    char dir[300], dst[400];
    snprintf(dir, sizeof dir, "%s/%s", ROMS_DIR, key);
    mkdirs(dir);
    snprintf(dst, sizeof dst, "%s/game%s", dir, t->ext);
    int ok = write_file_atomic(dst, rom, n) == 0;
    free(b);
    if (!ok) return 0;
    remove(src);
    const ImportType *pt = import_type_for_platform(platform);
    local_rom_save(key, title, platform, sha, dst, (double)n);
    write_import_launch_info(key, pt ? pt : t, sha, t->ext);
    register_on_server(platform, sha, (double)n, title, crc);
    rclan_log("imported %s as %s", name, key);
    return 1;
}

static int import_scan(void) {
    mkdirs(IMPORT_DIR);
    DIR *d = opendir(IMPORT_DIR);
    if (!d) return 0;
    char names[64][256];
    int n = 0, done = 0;
    struct dirent *de;
    while ((de = readdir(d)) && n < 64)
        if (de->d_name[0] != '.' && import_type(de->d_name)) snprintf(names[n++], 256, "%s", de->d_name);
    closedir(d);
    for (int i = 0; i < n; i++) done += import_one(names[i]);
    return done;
}

/* 起動の共通部分。ln はサーバーの launch の応答 (slot_no < 0 は ROM 一覧からの起動) */
static void run_game(int slot_no, int session, const char *key, const char *title, cJSON *ln) {
    ApiError e = {0};
    char url[200];
    cJSON *pf = cJSON_GetObjectItem(ln, "platform"), *rom = cJSON_GetObjectItem(ln, "rom"),
          *save = cJSON_GetObjectItem(ln, "save");
    const char *core = jstr(ln, "core");
    char nro[300];
    const char *nro_name = "";
    int external = 0;
    cJSON *c;
    cJSON_ArrayForEach(c, cJSON_GetObjectItem(pf, "cores")) if (!strcmp(jstr(c, "id"), core)) {
        nro_name = jstr(c, "nro");
        external = jbool(c, "external");
    }
    if (external) {
        snprintf(url, sizeof url, "/api/v1/games/%s/launch-host", key);
        cJSON *started = NULL;
        if (rclan_post(&srv, url, NULL, &started, &e) != 0) {
            message("Macで起動できません", e.message);
        } else {
            char body[256];
            snprintf(body, sizeof body, "Macの%sで起動しました。", jstr(started, "emulator"));
            message("ゲームを起動しました", body);
        }
        cJSON_Delete(started);
        return;
    }
    snprintf(nro, sizeof nro, "%s/cores/%s.nro", RCLAN_APP_DIR, nro_name);
    if (!file_exists(nro)) {
        char msg[512];
        snprintf(msg, sizeof msg, "%s が SD カードにありません。\n%s を入れてください。", nro_name, nro);
        message("エミュレーターがありません", msg);
        return;
    }

    /* 起動方法を選ぶ */
    Launch l;
    memset(&l, 0, sizeof l);
    snprintf(l.states_dir, sizeof l.states_dir, "%s/states/%s", RCLAN_ROOT, key);
    mkdirs(l.states_dir);
    if (set.state_storage == 1) fetch_server_states(key, l.states_dir);
    char auto_path[300];
    snprintf(auto_path, sizeof auto_path, "%s/auto.state", l.states_dir);
    int has_auto = file_exists(auto_path);
    l.start_mode = 0;
    if (set.resume_mode == 1 && has_auto) l.start_mode = 1;
    if (set.resume_mode == 0) {
        const char *o[] = {"通常起動", "前回の続きから再開", "保存スロットから再開"};
        int ch = dialog(title, has_auto ? "どこから始めますか?" : "どこから始めますか? (前回の続きのデータはありません)", o, 3, has_auto ? 1 : 0);
        if (ch < 0) return;
        if (ch == 1 && !has_auto) ch = 0;
        if (ch == 2 && !pick_state_slot(l.states_dir, l.start_slot)) return;
        l.start_mode = ch;
    }

    snprintf(l.launcher, sizeof l.launcher, "%s", self_path);
    snprintf(l.core, sizeof l.core, "%s", core);
    snprintf(l.platform, sizeof l.platform, "%s", jstr(pf, "id"));
    snprintf(l.family, sizeof l.family, "%s", jstr(pf, "family"));
    snprintf(l.title, sizeof l.title, "%s", title);
    snprintf(l.game_key, sizeof l.game_key, "%s", key);
    snprintf(l.server_host, sizeof l.server_host, "%s", srv.host);
    l.server_port = srv.port;
    snprintf(l.token, sizeof l.token, "%s", srv.token);
    l.slot = slot_no;
    l.session = session;

    /* ROM: Switch に同じもの (SHA-256 が一致) があればそれを使い、無ければ受け取って残す */
    LocalRom lr;
    const char *want = jstr(rom, "sha256");
    if (local_rom(key, &lr) && !strcmp(lr.sha, want)) {
        snprintf(l.rom_path, sizeof l.rom_path, "%s", lr.path);
        snprintf(l.rom_sha256, sizeof l.rom_sha256, "%s", lr.sha);
    } else if (slot_no >= 0 || (slot_no == -2 && jbool(rom, "cached_on_server"))) {
        char dir[300];
        snprintf(dir, sizeof dir, "%s/%s", ROMS_DIR, key);
        mkdirs(dir);
        snprintf(l.rom_path, sizeof l.rom_path, "%s/game%s", dir, jstr(rom, "ext"));
        if (slot_no >= 0) snprintf(url, sizeof url, "/api/v1/slots/%d/rom?session=%d", slot_no, session);
        else snprintf(url, sizeof url, "/api/v1/games/%s/rom", key);
        Prog pr = {0, "ゲームを受け取っています (次からは省略します)"};
        if (rclan_download(&srv, url, l.rom_path, dl_progress, &pr, l.rom_sha256, &e) != 0) {
            message("受け取れませんでした", e.message);
            return;
        }
    } else {
        message("ROM がありません", "この Switch にはこのゲームの ROM がありません。カートリッジを挿して起動してください。");
        return;
    }
    local_rom_save(key, title, l.platform, l.rom_sha256, l.rom_path, (double)file_size(l.rom_path));
    if (cJSON_IsObject(save)) { /* オフラインで一覧から起動するときのために、機種とコアの情報を残す */
        char p[300];
        snprintf(p, sizeof p, "%s/%s/launch_info.json", ROMS_DIR, key);
        char *info = cJSON_PrintUnformatted(ln);
        write_file_atomic(p, info, strlen(info));
        free(info);
    }

    char save_dir[300];
    snprintf(save_dir, sizeof save_dir, "%s/saves/%s", RCLAN_ROOT, key);
    mkdirs(save_dir);
    const char *save_ext = jstr(pf, "save_ext");
    snprintf(l.save_path, sizeof l.save_path, "%s/game%s", save_dir, save_ext[0] ? save_ext : ".sav");
    snprintf(l.save_base, sizeof l.save_base, "%s", jstr(ln, "save_base_sha256"));
    if (cJSON_IsObject(save)) {
        snprintf(l.save_parent, sizeof l.save_parent, "%s", jstr(save, "id"));
        snprintf(url, sizeof url, "/api/v1/games/%s/saves/%s", key, l.save_parent);
        Prog pr = {0, "セーブデータを受け取っています"};
        if (rclan_download(&srv, url, l.save_path, dl_progress, &pr, l.save_sha256, &e) != 0) {
            message("セーブを受け取れませんでした", e.message);
            return;
        }
    } else if (cJSON_IsString(save)) {
        /* サーバーにつながらない (ROM 一覧からのオフライン起動): SD のセーブで遊ぶ */
        if (file_exists(l.save_path)) sha256_file(l.save_path, l.save_sha256);
    } else {
        remove(l.save_path);
    }
    if (!strcmp(jstr(ln, "save_reason"), "cart_newer"))
        message("カートリッジのセーブを使います", "前回 Switch で遊んだ後に、カートリッジのセーブが新しくなっています "
                                                 "(ゲーム機本体で遊んだなど)。カートリッジのセーブで起動します。\n"
                                                 "Switch で遊んだセーブはサーバーに残っています。");

    if (launch_write(LAUNCH_JSON, &l) != 0) {
        message("起動できません", "SD カードに launch.json を書けませんでした。");
        return;
    }
    char args[700];
    snprintf(args, sizeof args, "\"%s\" \"%s\"", nro, LAUNCH_JSON);
    rclan_log("launch %s %s core=%s slot=%d", l.platform, key, core, slot_no);
    envSetNextLoad(nro, args);
    want_exit = 1;
}

static int pending_sync_blocks(void) {
    /* 前回のセーブを送れていないまま新しく起動すると、SD のセーブを上書きしてしまうので先に送る */
    Launch prev;
    if (launch_read(LAUNCH_JSON, &prev) == 0 && prev.finished) {
        sync_after_game();
        if (file_exists(LAUNCH_JSON)) return 1;
    }
    return 0;
}

/* カートリッジから読み込む。quick_key があれば ROM 全体の読み込みを省く */
static int prepare_slot(int slot_no, cJSON *slot, const char *quick_key, cJSON **res, ApiError *e) {
    cJSON *opts = cJSON_CreateObject(), *body = cJSON_CreateObject();
    if (!strcmp(jstr(slot, "family"), "NES")) {
        static char mapper[8] = "0";
        if (!ui_keyboard("ファミコンのマッパー番号 (例: スーパーマリオ=0、ドラクエIII=1)", mapper, 1, mapper, sizeof mapper)) {
            cJSON_Delete(opts);
            cJSON_Delete(body);
            snprintf(e->message, sizeof e->message, "取り消しました");
            return -1;
        }
        cJSON_AddStringToObject(opts, "mapper", mapper);
    }
    if (quick_key) cJSON_AddStringToObject(opts, "quick_key", quick_key);
    cJSON_AddItemToObject(body, "options", opts);
    char url[200];
    snprintf(url, sizeof url, "/api/v1/slots/%d/prepare", slot_no);
    cJSON *job = NULL;
    int rc = rclan_post(&srv, url, body, &job, e);
    cJSON_Delete(body);
    if (rc == 0) rc = wait_job(jstr(job, "id"), res, e);
    cJSON_Delete(job);
    return rc;
}

static void start_game(int slot_no, cJSON *slot) {
    ApiError e = {0};
    if (pending_sync_blocks()) return;
    if (!jbool(slot, "present")) {
        message("カートリッジがありません", "レトロフリークのアダプターに実物のカートリッジを挿してください。\n"
                                             "Switch に残した ROM は R の「ROM 一覧」から起動できます。");
        return;
    }
    /* 前に遊んだことがあり、Switch に同じ ROM が残っていれば読み込みを省く */
    cJSON *info = cJSON_GetObjectItem(slot, "info");
    cJSON *known = info ? cJSON_GetObjectItem(info, "known_game") : NULL;
    LocalRom lr;
    const char *quick = (known && local_rom(jstr(known, "key"), &lr) && !strcmp(lr.sha, jstr(known, "rom_sha256")))
                            ? jstr(known, "key") : NULL;
    cJSON *res = NULL;
    if (prepare_slot(slot_no, slot, quick, &res, &e) != 0) {
        message("読み込めませんでした", e.message);
        return;
    }
    int session = (int)jnum(res, "session");
    char key[80], title[128];
    snprintf(key, sizeof key, "%s", jstr(res, "game_key"));
    cJSON *gs = cJSON_GetObjectItem(res, "game");
    snprintf(title, sizeof title, "%s", gs && jstr(gs, "title_display")[0] ? jstr(gs, "title_display") : jstr(res, "title"));
    cJSON_Delete(res);
    fetch_cover(key);

    cJSON *b = cJSON_CreateObject();
    cJSON_AddNumberToObject(b, "session", session);
    char url[100];
    snprintf(url, sizeof url, "/api/v1/slots/%d/launch", slot_no);
    cJSON *ln = NULL;
    int rc = rclan_post(&srv, url, b, &ln, &e);
    cJSON_Delete(b);
    if (rc != 0) {
        message("起動できません", e.message);
        return;
    }
    run_game(slot_no, session, key, title, ln);
    cJSON_Delete(ln);
}

static void start_from_list(LocalRom *r) {
    ApiError e = {0};
    if (pending_sync_blocks()) return;
    char url[200];
    snprintf(url, sizeof url, "/api/v1/games/%s/launch", r->key);
    cJSON *ln = NULL;
    int rc = rclan_post(&srv, url, NULL, &ln, &e);
    if (rc != 0 && !strcmp(e.code, "unknown_game")) { /* 手動で置いた ROM をまだ登録していなかった */
        register_on_server(r->platform, r->sha, r->size, r->title, NULL);
        rc = rclan_post(&srv, url, NULL, &ln, &e);
    }
    if (rc != 0) {
        if (strcmp(e.code, "network")) {
            message("起動できません", e.message);
            return;
        }
        /* サーバーにつながらない: SD に残っているセーブで遊ぶ (終了後、つながったときに送る) */
        if (!confirm("サーバーにつながりません", "Switch に残っているセーブで遊びますか? セーブは次につながったときにサーバーへ送ります。",
                     "遊ぶ", "やめる"))
            return;
        char p[300];
        snprintf(p, sizeof p, "%s/%s/launch_info.json", ROMS_DIR, r->key);
        char *t = read_file(p, NULL);
        ln = t ? cJSON_Parse(t) : NULL;
        free(t);
        if (!ln) {
            message("起動できません", "このゲームの起動情報がありません。一度サーバーにつないで起動してください。");
            return;
        }
        cJSON_ReplaceItemInObject(ln, "save", cJSON_CreateString("local"));
    }
    run_game(-1, 0, r->key, r->title, ln);
    cJSON_Delete(ln);
}

/* サーバーの記録 (正式なタイトル・画像) で ROM 一覧の表示を新しくする */
static void refresh_titles(void) {
    if (!srv.host[0]) return;
    cJSON *games = NULL;
    ApiError e;
    if (rclan_get(&srv, "/api/v1/games", &games, &e) != 0) return;
    cJSON *g;
    cJSON_ArrayForEach(g, games) {
        LocalRom r;
        const char *key = jstr(g, "key"), *t = jstr(g, "title_display");
        if (!local_rom(key, &r)) continue;
        if (t[0] && strcmp(t, r.title)) {
            char p[300];
            snprintf(p, sizeof p, "%s/%s/meta.json", ROMS_DIR, key);
            char *txt = read_file(p, NULL);
            cJSON *m = txt ? cJSON_Parse(txt) : NULL;
            free(txt);
            if (m) {
                cJSON_DeleteItemFromObject(m, "title");
                cJSON_AddStringToObject(m, "title", t);
                char *out = cJSON_Print(m);
                write_file_atomic(p, out, strlen(out));
                free(out);
                cJSON_Delete(m);
            }
        }
        if (jbool(g, "has_cover")) fetch_cover(key);
    }
    cJSON_Delete(games);
}

typedef enum { ROM_ALL, ROM_PLATFORM, ROM_SERIES, ROM_VIEW_COUNT } RomView;

static bool title_contains(const char *title, const char *name) {
    size_t len = strlen(name);
    for (const char *p = title; *p; p++)
        if (!strncasecmp(p, name, len)) return true;
    return false;
}

static const char *rom_series(const char *title) {
    static const struct { const char *label; const char *patterns[8]; } series[] = {
        {"ロックマンエグゼ", {"rock_exe", "rockman exe", "battle network", "ロックマンエグゼ", "ロックマン エグゼ"}},
        {"ロックマン", {"mega man", "megaman", "rockman", "ロックマン"}},
        {"ポケットモンスター", {"pokemon", "pokémon", "POKÉMON", "ポケモン", "ポケットモンスター"}},
        {"マリオ", {"mario", "マリオ", "warioland", "wario", "ワリオ"}},
        {"ゼルダの伝説", {"zelda", "ゼルダ"}},
        {"星のカービィ", {"kirby", "カービィ"}},
        {"ドラゴンクエスト", {"dragon quest", "dragon warrior", "dragonquest", "ドラゴンクエスト", "ドラクエ"}},
        {"ファイナルファンタジー", {"final fantasy", "ファイナルファンタジー"}},
        {"ファイアーエムブレム", {"fire emblem", "ファイアーエムブレム"}},
        {"メトロイド", {"metroid", "メトロイド"}},
        {"ドンキーコング", {"donkey kong", "donkeykong", "ドンキーコング"}},
        {"ソニック", {"sonic", "ソニック"}},
        {"悪魔城ドラキュラ", {"castlevania", "悪魔城", "キャッスルヴァニア"}},
        {"ボンバーマン", {"bomberman", "ボンバーマン"}},
    };
    for (size_t i = 0; i < sizeof series / sizeof series[0]; i++)
        for (size_t j = 0; j < sizeof series[i].patterns / sizeof series[i].patterns[0] && series[i].patterns[j]; j++)
            if (title_contains(title, series[i].patterns[j])) return series[i].label;
    return "その他";
}

static const char *rom_group(RomView mode, const LocalRom *rom) {
    return mode == ROM_PLATFORM ? rom->platform : rom_series(rom->title);
}

static int compare_titles(const void *a, const void *b) {
    const LocalRom *left = a, *right = b;
    int d = strcasecmp(left->title, right->title);
    return d ? d : strcmp(left->key, right->key);
}

static int compare_platforms(const void *a, const void *b) {
    const LocalRom *left = a, *right = b;
    int d = strcmp(left->platform, right->platform);
    return d ? d : compare_titles(a, b);
}

static int compare_series(const void *a, const void *b) {
    const LocalRom *left = a, *right = b;
    const char *l = rom_series(left->title), *r = rom_series(right->title);
    int other = (!strcmp(l, "その他")) - (!strcmp(r, "その他"));
    int d = other ? other : strcmp(l, r);
    return d ? d : compare_titles(a, b);
}

typedef struct { size_t first, count; } RomGroup;

static bool read_rom_list(LocalRom **out, size_t *count, double *total) {
    *out = NULL;
    *count = 0;
    *total = 0;
    DIR *d = opendir(ROMS_DIR);
    if (!d) return errno == ENOENT;
    size_t capacity = 0;
    struct dirent *entry;
    while ((entry = readdir(d))) {
        if (entry->d_name[0] == '.') continue;
        LocalRom rom;
        if (!local_rom(entry->d_name, &rom)) continue;
        if (*count == capacity) {
            capacity = capacity ? capacity * 2 : 64;
            LocalRom *grown = realloc(*out, capacity * sizeof *grown);
            if (!grown) {
                closedir(d);
                free(*out);
                *out = NULL;
                return false;
            }
            *out = grown;
        }
        (*out)[(*count)++] = rom;
        *total += rom.size;
    }
    closedir(d);
    return true;
}

static void rom_list_screen(void) {
    static RomView mode = ROM_ALL;
    static const char *view_names[] = {"すべて", "機種別", "シリーズ別"};
    char active_group[64] = "";
    size_t cur = 0;
    frame_begin("ROM 一覧");
    ui_text(640, 340, 24, C_SUB, 1, "読み込んでいます…");
    frame_end();
    int got = import_scan();
    list_previous_usb_dumps();
    refresh_titles();
    if (got) {
        char msg[128];
        snprintf(msg, sizeof msg, "import フォルダから %d 本の ROM を取り込みました。", got);
        message("ROM を取り込みました", msg);
    }
    for (;;) {
        LocalRom *roms;
        size_t n;
        double total = 0;
        if (!read_rom_list(&roms, &n, &total)) {
            message("ROM 一覧を開けません", "SDカードの読み取りまたはメモリの確保に失敗しました。");
            return;
        }
        if (n > 1) qsort(roms, n, sizeof *roms, mode == ROM_ALL ? compare_titles :
                         mode == ROM_PLATFORM ? compare_platforms : compare_series);
        RomGroup *groups = NULL;
        size_t group_count = 0, start = 0, count = n;
        if (mode != ROM_ALL && n) {
            groups = malloc(n * sizeof *groups);
            if (!groups) {
                free(roms);
                message("ROM 一覧を開けません", "一覧のグループを表示するためのメモリがありません。");
                return;
            }
            for (size_t i = 0; i < n; i++) {
                const char *label = rom_group(mode, &roms[i]);
                if (!i || strcmp(label, rom_group(mode, &roms[i - 1])))
                    groups[group_count++] = (RomGroup){i, 0};
                groups[group_count - 1].count++;
            }
            bool found = false;
            for (size_t i = 0; active_group[0] && i < group_count; i++) {
                if (!strcmp(active_group, rom_group(mode, &roms[groups[i].first]))) {
                    start = groups[i].first;
                    count = groups[i].count;
                    found = true;
                    break;
                }
            }
            if (!found) active_group[0] = 0;
        }
        bool show_groups = mode != ROM_ALL && !active_group[0];
        if (show_groups) count = group_count;
        if (cur >= count) cur = count ? count - 1 : 0;
        int changed = 0;
        while (!changed && frame_input() && !want_exit) {
            if (btn_down & HidNpadButton_L) {
                mode = (mode + 1) % ROM_VIEW_COUNT;
                active_group[0] = 0;
                cur = 0;
                changed = 1;
                continue;
            }
            if (btn_down & (HidNpadButton_B | HidNpadButton_R)) {
                if (active_group[0] && (btn_down & HidNpadButton_B)) {
                    active_group[0] = 0;
                    cur = 0;
                    changed = 1;
                    continue;
                }
                free(groups);
                free(roms);
                return;
            }
            if (count && (btn_down & HidNpadButton_AnyDown)) cur = (cur + 1) % count;
            if (count && (btn_down & HidNpadButton_AnyUp)) cur = (cur + count - 1) % count;
            if (count && (btn_down & HidNpadButton_A)) {
                if (show_groups) {
                    snprintf(active_group, sizeof active_group, "%s", rom_group(mode, &roms[groups[cur].first]));
                    cur = 0;
                } else {
                    start_from_list(&roms[start + cur]);
                }
                changed = 1;
                continue;
            }
            LocalRom *selected = count && !show_groups ? &roms[start + cur] : NULL;
            if (selected && (btn_down & HidNpadButton_Y)) { /* 表示するタイトルを変える (空にすると正式名に戻る) */
                char t[96] = "";
                if (ui_keyboard("表示するタイトル (スペース 1 つにすると正式な名前に戻ります)", selected->title, 0, t, sizeof t)) {
                    if (!strcmp(t, " ") || !strcmp(t, "　")) t[0] = 0;
                    cJSON *b = cJSON_CreateObject();
                    cJSON_AddStringToObject(b, "title", t);
                    char *body = cJSON_PrintUnformatted(b);
                    cJSON_Delete(b);
                    char url[200];
                    snprintf(url, sizeof url, "/api/v1/games/%s", selected->key);
                    ApiError e;
                    if (rclan_send(&srv, "PATCH", url, "Content-Type: application/json\r\n", body, strlen(body), NULL, &e) == 0)
                        refresh_titles();
                    else
                        message("変えられませんでした", e.message);
                    free(body);
                }
                changed = 1;
            }
            if (selected && (btn_down & HidNpadButton_X)) {
                char msg[256];
                snprintf(msg, sizeof msg, "「%s」の ROM を Switch から削除しますか? セーブとステートセーブは消しません。", selected->title);
                if (confirm("ROM を削除", msg, "削除する", "やめる")) {
                    char p[300];
                    snprintf(p, sizeof p, "%s/%s", ROMS_DIR, selected->key);
                    remove_tree(p);
                }
                changed = 1;
            }
            frame_begin("ROM 一覧");
            if (active_group[0]) ui_text(64, 90, 24, C_SUB, 0, "%s  /  %s  ·  %u 本", view_names[mode], active_group, (unsigned)count);
            else ui_text(64, 90, 24, C_SUB, 0, "%s  ·  %u 本  合計 %.1f MB", view_names[mode], (unsigned)n, total / 1024 / 1024);
            if (!n) ui_text(640, 330, 24, C_SUB, 1, "まだありません。カートリッジから一度起動すると、ここに残ります。");
            if (!n) ui_text(640, 380, 24, C_SUB, 1, "自分で吸い出した ROM を SD の retrocartlan/import/ に置くと取り込みます。");
            size_t first = cur > 8 ? cur - 8 : 0;
            for (size_t i = first; i < count && i < first + 9; i++) {
                int y = 136 + (int)(i - first) * 56;
                ui_round(64, y, 840, 50, i == cur ? C_ACCENT : C_PANEL);
                Color tc = i == cur ? C_BG : C_TEXT;
                if (show_groups) {
                    ui_text(84, y + 10, 24, tc, 0, "%s", rom_group(mode, &roms[groups[i].first]));
                    ui_text(884, y + 12, 18, tc, 2, "%u 本", (unsigned)groups[i].count);
                } else {
                    const LocalRom *item = &roms[start + i];
                    ui_text(84, y + 12, 18, tc, 0, "%s", item->platform);
                    ui_text(170, y + 10, ui_text_width(24, item->title) > 600 ? 18 : 24, tc, 0, "%s", item->title);
                    ui_text(884, y + 12, 18, tc, 2, "%.1f MB", item->size / 1024 / 1024);
                }
            }
            if (selected) {
                char cp[300];
                cover_path(selected->key, cp, sizeof cp);
                ui_round(928, 136, 288, 400, C_PANEL);
                if (!file_exists(cp) || !ui_image(cp, 936, 144, 272, 384))
                    ui_text(1072, 320, 32, C_ACCENT, 1, "%s", selected->platform);
                ui_text(1072, 548, 18, C_SUB, 1, "最終プレイ %s", selected->last);
            }
            ui_footer(show_groups ? "A グループを開く   L 表示切替   B もどる" :
                      "A 起動   L 表示切替   Y タイトル変更   X 削除   B もどる");
            frame_end();
        }
        free(groups);
        free(roms);
        if (want_exit) return;
    }
}

/* ------------------------------------------------------------ DS・3DS (3DS LL から届いたゲーム)
 * 3DS LL のリーダーで読んだカートリッジは Mac に届く。ここから選ぶだけで、DS は Switch で、3DS は Mac の Azahar で始まる。 */
static void reader_help(void) {
    message("DS・3DS のカートリッジを読むには",
            "1. 3DS LL で「RetroCart LAN Reader」を起動する\n"
            "2. DS のカートリッジ: TWiLight Menu++ の DS Reader で読む → Reader が自動で Mac に送る\n"
            "   3DS のカートリッジ: 挿したまま Reader を起動すると、そのまま読んで送る\n"
            "3. 届いたゲームがこの画面に出る。A で遊ぶ (DS は Switch、3DS は Mac の Azahar)\n\n"
            "くわしくは Mac で http://localhost:39380/reader を開いてください。");
}

static void reader_rom_screen(void) {
    int cur = 0;
    u64 last = 0;
    cJSON *games = NULL, *rows[64];
    int n = 0;
    while (frame_input() && !want_exit) {
        /* 3 秒ごとに一覧を取り直す (3DS LL から届いたらすぐ出るように) */
        if (!games || armGetSystemTick() - last > armGetSystemTickFreq() * 3) {
            ApiError e = {0};
            cJSON *ng = NULL;
            if (rclan_get(&srv, "/api/v1/games", &ng, &e) == 0) {
                cJSON_Delete(games);
                games = ng;
                n = 0;
                cJSON *g;
                cJSON_ArrayForEach(g, games) {
                    if (jbool(g, "rom_available") && n < 64) {
                        rows[n++] = g;
                        if (jbool(g, "has_cover")) fetch_cover(jstr(g, "key"));
                    }
                }
                if (cur >= n) cur = n ? n - 1 : 0;
            } else if (!games) {
                message("一覧を取得できません", e.message);
                return;
            }
            last = armGetSystemTick();
        }
        if (btn_down & (HidNpadButton_B | HidNpadButton_L)) break;
        if (btn_down & HidNpadButton_Y) reader_help();
        if (n && (btn_down & HidNpadButton_X)) {
            char msg[256];
            snprintf(msg, sizeof msg, "「%s」の ROM を Mac から削除しますか? セーブとステートセーブは残ります。"
                     "もう一度遊ぶときは 3DS LL で読み込み直してください。", jstr(rows[cur], "title_display"));
            if (confirm("ROM を削除", msg, "削除する", "やめる")) {
                char url[200];
                ApiError e = {0};
                snprintf(url, sizeof url, "/api/v1/games/%s/rom", jstr(rows[cur], "key"));
                if (rclan_send(&srv, "DELETE", url, NULL, NULL, 0, NULL, &e) != 0) message("削除できません", e.message);
                last = 0;
            }
        }
        if (n && (btn_down & HidNpadButton_AnyDown)) cur = (cur + 1) % n;
        if (n && (btn_down & HidNpadButton_AnyUp)) cur = (cur + n - 1) % n;
        if (n && (btn_down & HidNpadButton_A)) {
            cJSON *g = rows[cur];
            char url[200];
            snprintf(url, sizeof url, "/api/v1/games/%s/launch", jstr(g, "key"));
            cJSON *ln = NULL;
            ApiError e = {0};
            if (rclan_post(&srv, url, NULL, &ln, &e) != 0) message("起動できません", e.message);
            else run_game(-2, 0, jstr(g, "key"), jstr(g, "title_display"), ln);
            cJSON_Delete(ln);
            if (want_exit) break;
            last = 0;
        }
        frame_begin("DS・3DS (3DS LL から届いたゲーム)");
        if (!n) {
            ui_text(640, 250, 32, C_TEXT, 1, "まだ届いたゲームはありません");
            ui_text_wrap(260, 320, 760, 24, C_SUB,
                         "3DS LL で「RetroCart LAN Reader」を起動して、カートリッジを読んでください。\n"
                         "届くと自動でここに出ます。");
        }
        int first = cur > 7 ? cur - 7 : 0;
        for (int i = first; i < n && i < first + 9; i++) {
            int y = 96 + (i - first) * 60;
            int is3ds = !strcmp(jstr(rows[i], "platform"), "3DS");
            ui_round(64, y, 840, 52, i == cur ? C_ACCENT : C_PANEL);
            Color tc = i == cur ? C_BG : C_TEXT;
            ui_round(76, y + 8, 64, 36, is3ds ? C_WARN : C_OK);
            ui_text(108, y + 12, 24, C_BG, 1, "%s", is3ds ? "3DS" : "DS");
            const char *t = jstr(rows[i], "title_display");
            ui_text(156, y + 12, ui_text_width(24, t) > 600 ? 18 : 24, tc, 0, "%s", t);
            ui_text(884, y + 14, 18, tc, 2, "%s", is3ds ? "Mac で遊ぶ" : "Switch で遊ぶ");
        }
        if (n) {
            char cp[300];
            cover_path(jstr(rows[cur], "key"), cp, sizeof cp);
            ui_round(928, 96, 288, 400, C_PANEL);
            if (!file_exists(cp) || !ui_image(cp, 936, 104, 272, 384))
                ui_text(1072, 280, 32, C_ACCENT, 1, "%s", jstr(rows[cur], "platform"));
        }
        ui_footer("A 遊ぶ   X 削除   Y 読み込み方   B もどる");
        frame_end();
    }
    cJSON_Delete(games);
}

/* ------------------------------------------------------------ セーブ管理と書き戻し */
static int writeback_once(int slot_no, const char *key, const char *save_id, cJSON *flags, ApiError *e, cJSON **out) {
    cJSON *b = cJSON_Duplicate(flags, 1);
    cJSON_AddStringToObject(b, "game_key", key);
    cJSON_AddStringToObject(b, "save_id", save_id);
    char url[64];
    snprintf(url, sizeof url, "/api/v1/slots/%d/writeback", slot_no);
    int r = rclan_post(&srv, url, b, out, e);
    cJSON_Delete(b);
    return r;
}

static void writeback_flow(int slot_no, const char *key, const char *save_id) {
    cJSON *flags = cJSON_CreateObject();
    ApiError e;
    for (int step = 0; step < 8; step++) {
        cJSON *res = NULL;
        if (writeback_once(slot_no, key, save_id, flags, &e, &res) == 0) {
            if (jbool(res, "dry_run")) {
                char msg[512];
                snprintf(msg, sizeof msg,
                         "%d バイトが書き換わります。書き込みの前に今のカートリッジのセーブをバックアップします。\n\n"
                         "書き込み中は、カートリッジと USB ケーブルを絶対に抜かないでください。%s",
                         (int)jnum(res, "changed"), jbool(res, "untested") ? "\n(この機種の書き戻しは実機で未確認です)" : "");
                cJSON_Delete(res);
                if (!confirm("カートリッジに書き込みます", msg, "書き込む", "やめる")) break;
                cJSON_AddTrueToObject(flags, "confirm");
                frame_begin(NULL);
                ui_text(640, 300, 32, C_WARN, 1, "書き込んでいます");
                ui_text(640, 370, 24, C_TEXT, 1, "カートリッジと USB ケーブルを抜かないでください");
                frame_end();
                continue;
            }
            int ok = jbool(res, "verified");
            char msg[512];
            snprintf(msg, sizeof msg, ok ? "書き込みが終わり、読み直して一致を確認しました。\n元のセーブはサーバーにバックアップしています。"
                                         : "書き込んだ内容を確認できませんでした。サーバーのバックアップを確認してください。");
            message(ok ? "書き戻しました" : "確認できませんでした", msg);
            cJSON_Delete(res);
            break;
        }
        const char *flag = NULL, *yes = "続ける";
        if (!strcmp(e.code, "confirm_first_time")) flag = "first_time_ok";
        else if (!strcmp(e.code, "confirm_untested")) flag = "untested_ok";
        else if (!strcmp(e.code, "confirm_state_origin")) flag = "state_origin_ok";
        else if (!strcmp(e.code, "stale")) flag = "stale_ok", yes = "それでも上書きする";
        if (!strcmp(e.code, "need_reverify")) {
            /* ROM を読まずに起動した場合など: カートリッジの ROM を読んで SHA-256 を照合してから書き戻す */
            if (!confirm("カートリッジを確認します", "書き戻す前に、挿さっているカートリッジの ROM を全部読んで、"
                                                    "このゲームと同じものか照合します (少し時間がかかります)。", "照合する", "やめる"))
                break;
            cJSON *slot = NULL, *res = NULL;
            char url[64];
            snprintf(url, sizeof url, "/api/v1/slots/%d", slot_no);
            if (rclan_get(&srv, url, &slot, &e) != 0 || prepare_slot(slot_no, slot, NULL, &res, &e) != 0) {
                cJSON_Delete(slot);
                message("照合できませんでした", e.message);
                break;
            }
            int same = !strcmp(jstr(res, "game_key"), key);
            cJSON_Delete(slot);
            cJSON_Delete(res);
            if (!same) {
                message("別のカートリッジです", "挿さっているカートリッジは、このセーブのゲームと違います。書き込みは行っていません。");
                break;
            }
            continue;
        }
        if (!flag) {
            message("書き戻せません", e.message);
            break;
        }
        if (!confirm("確認", e.message, yes, "やめる")) break;
        cJSON_AddTrueToObject(flags, flag);
    }
    cJSON_Delete(flags);
}

static void saves_screen(int slot_no, cJSON *slot) {
    const char *key = jstr(slot, "game_key");
    if (!key[0]) {
        message("セーブ管理", "先にカートリッジを読み込んでください (A で起動するか、一度起動してから開いてください)。");
        return;
    }
    int cur = 0;
    while (frame_input() && !want_exit) {
        cJSON *gens = NULL;
        ApiError e;
        char url[200];
        snprintf(url, sizeof url, "/api/v1/games/%s/saves", key);
        if (rclan_get(&srv, url, &gens, &e) != 0) {
            message("セーブ管理", e.message);
            return;
        }
        int n = cJSON_GetArraySize(gens);
        for (;;) {
            if (!frame_input() || want_exit) break;
            if (btn_down & HidNpadButton_B) {
                cJSON_Delete(gens);
                return;
            }
            if (n && (btn_down & HidNpadButton_AnyDown)) cur = (cur + 1) % n;
            if (n && (btn_down & HidNpadButton_AnyUp)) cur = (cur + n - 1) % n;
            cJSON *g = cJSON_GetArrayItem(gens, n - 1 - cur);
            if (g && (btn_down & HidNpadButton_A)) {
                writeback_flow(slot_no, key, jstr(g, "id"));
                break;
            }
            if (g && (btn_down & HidNpadButton_Y)) {
                if (confirm("復元", "このセーブを、次に起動するときのセーブにします (カートリッジには書きません)。", "復元する", "やめる")) {
                    snprintf(url, sizeof url, "/api/v1/games/%s/saves/%s/restore", key, jstr(g, "id"));
                    if (rclan_post(&srv, url, NULL, NULL, &e) != 0) message("復元できません", e.message);
                    break;
                }
            }
            frame_begin("セーブ管理 (通常セーブ)");
            ui_text(64, 90, 24, C_SUB, 0, "新しい順。カートリッジへの書き戻しは、安全確認のあとで行います。");
            int first = cur > 7 ? cur - 7 : 0;
            for (int i = first; i < n && i < first + 8; i++) {
                cJSON *x = cJSON_GetArrayItem(gens, n - 1 - i);
                int y = 140 + (i - first) * 62;
                ui_round(64, y, 1152, 54, i == cur ? C_ACCENT : C_PANEL);
                Color tc = i == cur ? C_BG : C_TEXT;
                const char *src = jstr(x, "source");
                ui_text(84, y + 12, 24, tc, 0, "%s", jstr(x, "created"));
                ui_text(420, y + 12, 24, tc, 0, "%s", !strcmp(src, "cart") ? "カートリッジから" : !strcmp(src, "client") ? "Switch でプレイ" : "復元");
                ui_text(720, y + 12, 24, tc, 0, "%s", jstr(x, "note"));
                ui_text(1196, y + 12, 24, jbool(x, "synced_to_cart") ? (i == cur ? C_BG : C_OK) : C_WARN, 2, "%s",
                        jbool(x, "synced_to_cart") ? "カートリッジと同じ" : "未書き戻し");
            }
            ui_footer("A カートリッジに書き戻す   Y 次の起動に使う   B もどる");
            frame_end();
        }
        cJSON_Delete(gens);
    }
}

/* ------------------------------------------------------------ 設定 */
typedef struct {
    const char *label;
    int *value;
    const int *choices;
    const char *const *names;
    int n;
} Opt;

static const char *RETRO_NAMES[RETRO_BUTTONS] = {"B", "Y", "SELECT", "START", "上", "下", "左", "右",
                                                 "A", "X", "L", "R", "L2", "R2", "L3", "R3"};
static const char *sw_button_name(uint32_t b) {
    static const char *n[16] = {"A", "B", "X", "Y", "Lスティック押込", "Rスティック押込", "L", "R",
                                "ZL", "ZR", "+", "-", "十字左", "十字上", "十字右", "十字下"};
    for (int i = 0; i < 16; i++)
        if (b == (1u << i)) return n[i];
    return b ? "複数" : "なし";
}

static void buttons_screen(void) {
    int fam = 0, cur = 0;
    while (frame_input() && !want_exit) {
        ButtonMap *m = &set.maps[fam];
        if (btn_down & HidNpadButton_B) return;
        if (btn_down & HidNpadButton_L) fam = (fam + FAMILY_COUNT - 1) % FAMILY_COUNT;
        if (btn_down & HidNpadButton_R) fam = (fam + 1) % FAMILY_COUNT;
        if (btn_down & HidNpadButton_AnyDown) cur = (cur + 1) % 12;
        if (btn_down & HidNpadButton_AnyUp) cur = (cur + 11) % 12;
        if (btn_down & HidNpadButton_Y) m->turbo ^= 1u << cur;
        if (btn_down & HidNpadButton_X) settings_default_map(fam, m);
        if (btn_down & HidNpadButton_A) {
            /* 次に押した 1 つのボタンを割り当てる */
            u64 t0 = armGetSystemTick();
            while (frame_input() && !want_exit) {
                frame_begin("ボタン設定");
                ui_text(640, 330, 32, C_TEXT, 1, "%s に割り当てるボタンを押してください", RETRO_NAMES[cur]);
                ui_text(640, 400, 24, C_SUB, 1, "(5 秒押さなければ「なし」にします)");
                frame_end();
                if (btn_down & 0xFFFF) {
                    m->map[cur] = (uint32_t)(btn_down & 0xFFFF & -(btn_down & 0xFFFF));
                    break;
                }
                if (armGetSystemTick() - t0 > armGetSystemTickFreq() * 5) {
                    m->map[cur] = 0;
                    break;
                }
            }
            settings_save(&set);
        }
        frame_begin("ボタン設定");
        ui_text(64, 90, 32, C_ACCENT, 0, "◀ L   %s   R ▶", family_name(fam));
        for (int i = 0; i < 12; i++) {
            int y = 140 + i * 42;
            ui_round(64, y, 700, 38, i == cur ? C_ACCENT : C_PANEL);
            Color tc = i == cur ? C_BG : C_TEXT;
            ui_text(84, y + 6, 24, tc, 0, "%s", RETRO_NAMES[i]);
            ui_text(420, y + 6, 24, tc, 0, "%s", sw_button_name(m->map[i]));
            if (m->turbo & (1u << i)) ui_text(744, y + 6, 24, i == cur ? C_BG : C_WARN, 2, "連射");
        }
        ui_text_wrap(800, 140, 420, 24, C_SUB,
                     "ゲーム機のボタン (左) に、Switch のボタン (右) を割り当てます。\n\n"
                     "ZL と ZR はゲーム内メニュー用に空けておくのがおすすめです。");
        ui_footer("A 割り当て   Y 連射   X 初期値に戻す   B もどる");
        frame_end();
    }
}

static void settings_screen(void) {
    static const int onoff[] = {0, 1};
    static const char *const onoff_n[] = {"しない", "する"};
    static const int storage[] = {0, 1};
    static const char *const storage_n[] = {"Switch の SD カード", "サーバー (Mac / Raspberry Pi)"};
    static const int autosave[] = {0, 1, 3, 5, 10};
    static const char *const autosave_n[] = {"無効", "1 分", "3 分", "5 分", "10 分"};
    static const int resume[] = {0, 1, 2};
    static const char *const resume_n[] = {"起動時に選ぶ", "前回の続きから自動で", "いつも最初から"};
    static const int secs[] = {10, 20, 30, 60};
    static const char *const secs_n[] = {"10 秒", "20 秒", "30 秒", "60 秒"};
    static const int mem[] = {32, 64, 128};
    static const char *const mem_n[] = {"32 MB", "64 MB", "128 MB"};
    static const int ff[] = {2, 4, 8};
    static const char *const ff_n[] = {"2 倍", "4 倍", "8 倍"};
    static const int scale[] = {0, 1, 2};
    static const char *const scale_n[] = {"整数倍 (ドット等倍)", "画面に合わせる", "全画面"};
    static const int aspect[] = {0, 1, 2, 3};
    static const char *const aspect_n[] = {"本来の比率", "4:3", "ピクセル 1:1", "16:9"};
    static const int filter[] = {0, 1, 2, 3};
    static const char *const filter_n[] = {"なし (くっきり)", "なめらか", "液晶風", "ブラウン管風"};
    static const int vol[] = {0, 20, 40, 60, 80, 100};
    static const char *const vol_n[] = {"0", "20", "40", "60", "80", "100"};
    static const int fs[] = {0, 1, 2, 3};
    static const char *const fs_n[] = {"0", "1", "2", "3"};
    Opt opts[] = {
        {"ステートセーブの保存先", &set.state_storage, storage, storage_n, 2},
        {"自動ステートセーブの間隔", &set.autosave_minutes, autosave, autosave_n, 5},
        {"メニューに戻るときに自動保存", &set.autosave_on_menu, onoff, onoff_n, 2},
        {"起動のしかた", &set.resume_mode, resume, resume_n, 3},
        {"巻き戻し", &set.rewind_enabled, onoff, onoff_n, 2},
        {"巻き戻せる時間", &set.rewind_seconds, secs, secs_n, 4},
        {"巻き戻しのメモリ上限", &set.rewind_mem_mb, mem, mem_n, 3},
        {"早送りの速さ", &set.ff_speed, ff, ff_n, 3},
        {"クイックロード前に確認", &set.quickload_confirm, onoff, onoff_n, 2},
        {"画面サイズ", &set.scale_mode, scale, scale_n, 3},
        {"アスペクト比", &set.aspect, aspect, aspect_n, 4},
        {"画面フィルター", &set.filter, filter, filter_n, 4},
        {"音量", &set.volume, vol, vol_n, 6},
        {"フレームスキップ", &set.frameskip, fs, fs_n, 4},
    };
    int n = sizeof opts / sizeof opts[0], cur = 0;
    while (frame_input() && !want_exit) {
        if (btn_down & HidNpadButton_B) break;
        if (btn_down & HidNpadButton_AnyDown) cur = (cur + 1) % (n + 1);
        if (btn_down & HidNpadButton_AnyUp) cur = (cur + n) % (n + 1);
        if (cur == n && (btn_down & HidNpadButton_A)) buttons_screen();
        if (cur < n && (btn_down & (HidNpadButton_AnyLeft | HidNpadButton_AnyRight | HidNpadButton_A))) {
            Opt *o = &opts[cur];
            int k = 0;
            for (int i = 0; i < o->n; i++)
                if (o->choices[i] == *o->value) k = i;
            k = (btn_down & HidNpadButton_AnyLeft) ? (k + o->n - 1) % o->n : (k + 1) % o->n;
            *o->value = o->choices[k];
            settings_save(&set);
        }
        frame_begin("設定");
        int first = cur > 10 ? cur - 10 : 0;
        for (int i = first; i <= n && i < first + 11; i++) {
            int y = 96 + (i - first) * 50;
            ui_round(64, y, 1152, 44, i == cur ? C_ACCENT : C_PANEL);
            Color tc = i == cur ? C_BG : C_TEXT;
            if (i == n) {
                ui_text(84, y + 8, 24, tc, 0, "ボタン配置・連射 (ゲーム機ごと) …");
                continue;
            }
            const char *vn = "?";
            for (int k = 0; k < opts[i].n; k++)
                if (opts[i].choices[k] == *opts[i].value) vn = opts[i].names[k];
            ui_text(84, y + 8, 24, tc, 0, "%s", opts[i].label);
            ui_text(1196, y + 8, 24, tc, 2, "◀ %s ▶", vn);
        }
        ui_footer("左右 変更   B もどる   ゲーム中は ZL+ZR でメニュー");
        frame_end();
    }
}

/* ------------------------------------------------------------ メイン画面 */
static void fmt_size(char *o, size_t n, double b) {
    if (b >= 1024 * 1024) snprintf(o, n, "%.1f MB", b / 1024 / 1024);
    else if (b > 0) snprintf(o, n, "%.0f KB", b / 1024);
    else snprintf(o, n, "-");
}

static void draw_cartridge(const char *title, const char *platform, const char *family,
                           const char *code, double size, const char *cover) {
    ui_round(96, 232, 300, 384, C_PANEL2);
    if (!cover[0] || !file_exists(cover) || !ui_image(cover, 104, 240, 284, 368)) {
        ui_text(246, 380, 44, C_ACCENT, 1, "%s", platform);
        if (strcmp(platform, family)) ui_text(246, 440, 24, C_SUB, 1, "%s", family);
    }
    ui_text(430, 236, ui_text_width(44, title) > 780 ? 32 : 44, C_TEXT, 0, "%s",
            title[0] ? title : "(タイトルなし)");
    char capacity[32];
    fmt_size(capacity, sizeof capacity, size);
    ui_text(430, 312, 24, C_SUB, 0, "ゲームコード  %s      ROM 容量  %s", code, capacity);
}

static void draw_usb_main(void) {
    ui_text(1248, 22, 24, C_ACCENT, 2, "接続方法  USB直結");
    ui_text(64, 90, 24, usb_cart.waiting_for_cart ? C_SUB : usb_probe_error ? C_WARN : C_OK,
            0, "レトロフリーク: %s", usb_cart.waiting_for_cart ? "カートリッジ待ち" :
            usb_probe_error ? "読み取り待ち" : "接続中");
    ui_round(64, 140, 184, 44, C_ACCENT);
    ui_text(156, 148, 24, C_BG, 1, "スロット 1 %s", usb_probe_error ? "○" : "●");
    ui_round(64, 200, 1152, 448, C_PANEL);
    if (usb_probe_error) {
        ui_text_wrap(102, 267, 1060, 26, usb_cart.waiting_for_cart ? C_SUB : C_WARN, usb_probe_error);
        ui_footer("X 再読み込み   R ROM一覧   ZR PC経由   - サーバー変更");
        return;
    }
    bool listed = usb_known_key[0] != 0;
    char cover[300] = "";
    if (listed) cover_path(usb_known_key, cover, sizeof cover);
    bool gba = !strcmp(usb_cart.platform, "GBA");
    draw_cartridge(listed && usb_known_title[0] ? usb_known_title : usb_title(&usb_cart), usb_cart.platform,
                   usb_cart.platform, usb_cart.code[0] ? usb_cart.code : "-", usb_cart.rom_size, cover);
    ui_text(430, 356, 24, C_SUB, 0, "%s", !gba ? "USB直結ではROM保存に対応" :
            !strcmp(usb_cart.code, "B4BJ") ? "セーブ方式  SRAM (32 KiB)" : "セーブ方式  ROM の読み取り時に判定");
    ui_text(430, 400, 24, C_SUB, 0, "保存先  retrocartlan/usb-dumps");
    if (listed) ui_text(430, 444, 24, C_SUB, 0, "ROM一覧に同じゲームがあります");
    ui_footer(gba ? "A ROM・セーブ保存   Y ROMのみ   X 更新   R ROM一覧   ZR PC経由" :
              "A ROM保存   X 更新   R ROM一覧   ZR PC経由");
}

static void draw_main(int cur) {
    frame_begin(NULL);
    if (usb_mode) {
        draw_usb_main();
        frame_end();
        return;
    }
    pthread_mutex_lock(&mtx);
    int online = g_online;
    cJSON *dev = g_status ? cJSON_GetObjectItem(g_status, "device") : NULL;
    ui_text(1248, 22, 24, online ? C_OK : C_NG, 2, "%s %s:%d", online ? "● 接続中" : "● 未接続", srv.host, srv.port);
    ui_text(64, 90, 24, dev && jbool(dev, "connected") ? C_OK : C_WARN, 0, "レトロフリーク: %s",
            !dev ? "-" : jbool(dev, "connected") ? "接続中" : "未接続 (USB を確認)");
    if (!online) ui_text(64, 130, 24, C_NG, 0, "%s", g_err);
    int n = g_slots ? cJSON_GetArraySize(g_slots) : 0;
    for (int i = 0; i < n; i++) {
        cJSON *s = cJSON_GetArrayItem(g_slots, i);
        int x = 64 + i * 200;
        ui_round(x, 140, 184, 44, i == cur ? C_ACCENT : C_PANEL);
        ui_text(x + 92, 148, 24, i == cur ? C_BG : C_TEXT, 1, "スロット %d %s", i + 1, jbool(s, "present") ? "●" : "○");
    }
    cJSON *s = cJSON_GetArrayItem(g_slots, cur);
    ui_round(64, 200, 1152, 448, C_PANEL);
    if (!s || !jbool(s, "present")) {
        ui_text(640, 380, 32, C_SUB, 1, "カートリッジを挿してください");
        ui_text(640, 440, 24, C_SUB, 1, "実物のカートリッジが挿さっているときだけ起動できます");
    } else {
        cJSON *info = cJSON_GetObjectItem(s, "info");
        cJSON *game = slot_game(s);
        char cp[300] = "";
        cJSON *cat = info ? cJSON_GetObjectItem(info, "catalog") : NULL;
        if (game) cover_path(jstr(game, "key"), cp, sizeof cp);
        else if (cat) snprintf(cp, sizeof cp, "%s/%s.png", COVERS_DIR, jstr(cat, "cover_id"));
        const char *title = game && jstr(game, "title_display")[0] ? jstr(game, "title_display")
                            : cat && jstr(cat, "title_display")[0] ? jstr(cat, "title_display")
                            : info ? jstr(info, "title") : "";
        draw_cartridge(title, info ? jstr(info, "platform") : jstr(s, "family"), jstr(s, "family"),
                       info ? jstr(info, "code") : "-", info ? jnum(info, "rom_size") : 0, cp);
        if (!info) ui_text_wrap(430, 340, 760, 24, C_WARN, jstr(s, "info_error"));
        int y = info ? 356 : 410;
        if (game) {
            int secs = (int)jnum(game, "play_seconds");
            ui_text(430, y, 24, C_SUB, 0, "セーブデータ  %s      ステートセーブ  %d 個%s", jbool(game, "has_save") ? "あり" : "なし",
                    (int)jnum(game, "states"), jbool(game, "has_auto_state") ? " + 前回の続き" : "");
            y += 44;
            ui_text(430, y, 24, C_SUB, 0, "最終プレイ  %s", jstr(game, "last_played")[0] ? jstr(game, "last_played") : "-");
            y += 44;
            ui_text(430, y, 24, C_SUB, 0, "プレイ時間  %d 時間 %02d 分", secs / 3600, secs / 60 % 60);
            y += 44;
            ui_text(430, y, 24, jbool(game, "unsynced") ? C_WARN : C_OK, 0, "セーブ同期  %s",
                    jbool(game, "unsynced") ? "Switch のセーブがカートリッジにまだ書き戻されていません" : "カートリッジと同じ");
        } else {
            ui_text(430, y, 24, C_SUB, 0, "初めて遊ぶカートリッジです");
        }
        cJSON *lease = cJSON_GetObjectItem(s, "lease");
        if (cJSON_IsObject(lease)) ui_text(430, 580, 24, C_WARN, 0, "%s が使用中", jstr(lease, "name"));
    }
    /* 3DS LL から新しく届いたゲームのお知らせ (起動してから届いたものだけ) */
    cJSON *rcv = g_status ? cJSON_GetObjectItem(g_status, "received") : NULL;
    cJSON *lt = rcv ? cJSON_GetObjectItem(rcv, "latest") : NULL;
    static double seen = -1;
    double tm = lt ? jnum(lt, "time") : 0;
    if (seen < 0 && g_status) seen = tm;
    if (lt && tm > seen) {
        ui_round(400, 656 - 52, 816, 44, C_OK);
        ui_text(808, 656 - 44, 24, C_BG, 1, "3DS LL から「%s」が届きました (L で開く)", jstr(lt, "title"));
    }
    if (btn_down & HidNpadButton_L) seen = tm;
    pthread_mutex_unlock(&mtx);
    ui_footer("A 起動   L DS・3DS   R ROM一覧   ZR USB取込   X 更新   Y セーブ   + 設定   - 接続");
    frame_end();
}

static void main_screen(void) {
    int cur = 0;
    while (!want_exit && frame_input()) {
        const u64 pressed = btn_down;
        usb_finish_probe(false);
        if (pressed & HidNpadButton_ZR) {
            usb_mode = !usb_mode;
            if (usb_mode) usb_refresh();
            if (!want_exit) draw_main(cur);
            continue;
        }
        if (pressed & HidNpadButton_Minus) {
            int selected = connect_screen();
            if (selected == CONNECT_SERVER && pair_screen()) {
                rclan_server_save(&srv);
                g_poll_now = 1;
                usb_mode = false;
            } else if (selected == CONNECT_USB) {
                usb_mode = true;
                usb_refresh();
            }
            continue;
        }
        if (usb_mode) {
            if (pressed & HidNpadButton_X) usb_refresh();
            else if (pressed & HidNpadButton_R) {
                rom_list_screen();
                usb_refresh_listed_title();
            }
            else if (!usb_probe_error && (pressed & (HidNpadButton_A | HidNpadButton_Y)))
                usb_extract((pressed & HidNpadButton_A) != 0);
            if (!want_exit && !usb_probe_running && armGetSystemTick() >= usb_probe_next)
                usb_refresh();
            if (!want_exit) draw_main(cur);
            continue;
        }
        pthread_mutex_lock(&mtx);
        int n = g_slots ? cJSON_GetArraySize(g_slots) : 0;
        cJSON *slot = n ? cJSON_Duplicate(cJSON_GetArrayItem(g_slots, cur < n ? cur : 0), 1) : NULL;
        pthread_mutex_unlock(&mtx);
        if (n && (btn_down & HidNpadButton_AnyRight)) cur = (cur + 1) % n;
        if (n && (btn_down & HidNpadButton_AnyLeft)) cur = (cur + n - 1) % n;
        if (slot && (btn_down & HidNpadButton_A)) start_game(cur, slot);
        if (btn_down & HidNpadButton_X) {
            ApiError e;
            char url[64];
            snprintf(url, sizeof url, "/api/v1/slots/%d/reload", cur);
            rclan_post(&srv, url, NULL, NULL, &e);
            g_poll_now = 1;
        }
        if (slot && (btn_down & HidNpadButton_Y)) saves_screen(cur, slot);
        if (btn_down & HidNpadButton_Plus) settings_screen();
        if (btn_down & HidNpadButton_L) reader_rom_screen();
        if (btn_down & HidNpadButton_R) rom_list_screen();
        cJSON_Delete(slot);
        if (!want_exit) draw_main(cur);
    }
}

int main(int argc, char **argv) {
    if (argc > 0 && argv[0] && strstr(argv[0], ".nro")) snprintf(self_path, sizeof self_path, "%s", argv[0]);
    socketInitializeDefault();
    nifmInitialize(NifmServiceType_User);
    plInitialize(PlServiceType_User);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    mkdirs(RCLAN_ROOT);

    SDL_Init(SDL_INIT_VIDEO);
    win = SDL_CreateWindow("RetroCart LAN", 0, 0, UI_W, UI_H, 0);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren || ui_init(ren) != 0) {
        rclan_log("SDL init failed: %s", SDL_GetError());
        return 1;
    }
    settings_load(&set);
    settings_save(&set);
    AppletType at = appletGetAppletType();
    if (at != AppletType_Application && at != AppletType_SystemApplication)
        message("アルバムから起動しています", "この起動方法では使えるメモリが少ないため、巻き戻しが使えないことがあります。\n"
                                              "おすすめは、何かのゲームを起動するときに R を押し続けて hbmenu を開く方法 (タイトル上書き) です。");

    int have = rclan_server_load(&srv) == 0;
    if (!have || !pair_screen()) {
        int selected = connect_screen();
        if (selected == CONNECT_USB) {
            usb_mode = true;
            usb_refresh();
        } else if (selected != CONNECT_SERVER || !pair_screen()) {
            goto out;
        }
    }
    if (!usb_mode) {
        rclan_server_save(&srv);
        sync_after_game();
    }

    pthread_t th;
    bool polling = pthread_create(&th, NULL, poll_thread, NULL) == 0;
    main_screen();
    usb_finish_probe(true);
    g_poll_stop = 1;
    if (polling) pthread_join(th, NULL);
out:
    ui_quit();
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    plExit();
    nifmExit();
    socketExit();
    return 0;
}
