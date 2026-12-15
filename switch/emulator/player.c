/*
 * RetroCart LAN 再生用 NRO (小さな libretro フロントエンド)
 *
 * libretro コアを 1 つ静的リンクして rcl_<core>.nro を作る (Makefile の player ターゲット)。
 * ランチャーが書いた launch.json を読んでゲームを動かし、終わったら結果を launch.json に書いてランチャーへ戻る。
 *
 * このファイルは RetroCart LAN 独自のコード (MIT)。RetroArch のコードは使っていない。
 */
#include <SDL2/SDL.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <time.h>
#include <unistd.h>

#include "../../third_party/libretro.h"
#include "../source/common/fsutil.h"
#include "../source/common/launch.h"
#include "../source/common/png.h"
#include "../source/common/rclan.h"
#include "../source/common/settings.h"
#include "../source/common/sha256.h"
#include "../source/common/ui.h"

#ifndef RCLAN_CORE_ID
#define RCLAN_CORE_ID "unknown"
#endif
#define LAUNCH_JSON RCLAN_ROOT "/launch.json"
#define STATE_FORMAT "libretro-1"
#define MANUAL_SLOTS 20

/* ------------------------------------------------------------ 全体の状態 */
static Launch L;
static Settings S;
static ButtonMap *MAP;
static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static SDL_AudioDeviceID audio;
static int audio_rate;
#define DEV_RATE 48000 /* Switch の音声出力の周波数 */
static PadState pads[2];

static struct retro_system_info sysinfo;
static struct retro_system_av_info av;
static enum retro_pixel_format pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static uint32_t *fb;          /* 最後のフレーム (XRGB8888) */
static int fb_w, fb_h, fb_cap;
static int frame_dirty;
static void *rom_data;
static size_t rom_size;

static uint64_t frame_count;
static int running = 1, paused;
static int speed = 1;          /* 1 / 2 / 4 / 8。0 はスローモーション (1/2) */
static int rewinding;
static uint64_t play_ms;
static char states_changed[512];
static char toast[160];
static uint64_t toast_until;

/* 通常セーブ */
static uint8_t *sram_last;     /* 最後に SD に書いた内容 */
static size_t sram_size, sram_file_len;

/* ハートビート (カートリッジの抜き差し) */
static Server srv;
static volatile int hb_stop, hb_cart_removed, hb_same_game, hb_online = 1;

static uint64_t now_ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000ULL; }

static void show_toast(const char *s) {
    snprintf(toast, sizeof toast, "%s", s);
    toast_until = now_ms() + 2500;
}

/* ------------------------------------------------------------ コアのオプション (既定値で動かす) */
typedef struct {
    char key[96];
    char value[96];
} Var;
static Var vars[256];
static int nvars, vars_updated;

static void var_set_default(const char *key, const char *value) {
    for (int i = 0; i < nvars; i++)
        if (!strcmp(vars[i].key, key)) return;
    if (nvars >= 256 || !key || !value) return;
    snprintf(vars[nvars].key, sizeof vars[0].key, "%s", key);
    snprintf(vars[nvars].value, sizeof vars[0].value, "%s", value);
    nvars++;
}

/* RetroCart LAN として固定したい値 (どのコアでも存在しなければ無視される) */
static void apply_overrides(void) {
    static const char *ov[][2] = {
        {"mgba_skip_bios", "ON"},
        {"mgba_sgb_borders", "OFF"},
        {"gambatte_gb_bootloader", "disabled"},
        {"fceumm_aspect", "4:3"},
        /* DS: Switch の画面に合わせて 2 画面を横に並べ、タッチ画面で下画面を触れるようにする */
        {"melonds_screen_layout", "Left/Right"},
        {"melonds_touch_mode", "Touch"},
        {"melonds_boot_directly", "enabled"},
        {"melonds_threaded_renderer", "enabled"},
        {"melonds_opengl_renderer", "disabled"},
    };
    for (size_t i = 0; i < sizeof ov / sizeof ov[0]; i++)
        for (int k = 0; k < nvars; k++)
            if (!strcmp(vars[k].key, ov[i][0])) snprintf(vars[k].value, sizeof vars[k].value, "%s", ov[i][1]);
}

static void core_log(enum retro_log_level level, const char *fmt, ...) {
    if (level < RETRO_LOG_WARN) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rclan_log("[core] %s", buf);
}

static bool environment(unsigned cmd, void *data) {
    static char sysdir[300], savedir[300];
    switch (cmd) {
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
        *(bool *)data = true;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
        enum retro_pixel_format f = *(enum retro_pixel_format *)data;
        if (f != RETRO_PIXEL_FORMAT_0RGB1555 && f != RETRO_PIXEL_FORMAT_XRGB8888 && f != RETRO_PIXEL_FORMAT_RGB565)
            return false;
        pixfmt = f;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        snprintf(sysdir, sizeof sysdir, "%s/system", RCLAN_ROOT);
        mkdirs(sysdir);
        *(const char **)data = sysdir;
        return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
        snprintf(savedir, sizeof savedir, "%s/saves/%s", RCLAN_ROOT, L.game_key);
        *(const char **)data = savedir;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = core_log;
        return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        *(unsigned *)data = 2;
        return true;
    case RETRO_ENVIRONMENT_SET_VARIABLES: {
        for (const struct retro_variable *v = data; v && v->key; v++) {
            const char *semi = strstr(v->value, "; ");
            char first[96] = "";
            if (semi) {
                const char *bar = strchr(semi + 2, '|');
                size_t n = bar ? (size_t)(bar - semi - 2) : strlen(semi + 2);
                snprintf(first, sizeof first, "%.*s", (int)(n < 95 ? n : 95), semi + 2);
            }
            var_set_default(v->key, first);
        }
        apply_overrides();
        return true;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS: {
        for (const struct retro_core_option_definition *d = data; d && d->key; d++)
            var_set_default(d->key, d->default_value ? d->default_value : d->values[0].value);
        apply_overrides();
        return true;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
        const struct retro_core_options_intl *in = data;
        for (const struct retro_core_option_definition *d = in->us; d && d->key; d++)
            var_set_default(d->key, d->default_value ? d->default_value : d->values[0].value);
        apply_overrides();
        return true;
    }
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
        const struct retro_core_options_v2 *o =
            cmd == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 ? data : ((const struct retro_core_options_v2_intl *)data)->us;
        for (const struct retro_core_option_v2_definition *d = o ? o->definitions : NULL; d && d->key; d++)
            var_set_default(d->key, d->default_value ? d->default_value : d->values[0].value);
        apply_overrides();
        return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *v = data;
        for (int i = 0; i < nvars; i++)
            if (!strcmp(vars[i].key, v->key)) {
                v->value = vars[i].value;
                return true;
            }
        v->value = NULL;
        return false;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = vars_updated;
        vars_updated = 0;
        return true;
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
        av.geometry = *(const struct retro_game_geometry *)data;
        return true;
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        av = *(const struct retro_system_av_info *)data;
        if (av.timing.sample_rate > 0) audio_rate = (int)(av.timing.sample_rate + 0.5);
        return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
        *(unsigned *)data = RETRO_LANGUAGE_JAPANESE;
        return true;
    case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
        return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
        *(int *)data = 3;
        return true;
    case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
        *(bool *)data = speed > 1;
        return true;
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
    case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
    case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
    case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
    case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
        return true;
    default:
        return false;
    }
}

/* ------------------------------------------------------------ 映像 */
static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch) {
    if (!data) return; /* 前のフレームを使い回す */
    if ((int)(w * h) > fb_cap) {
        free(fb);
        fb_cap = (int)(w * h);
        fb = malloc((size_t)fb_cap * 4);
    }
    if (fb_w != (int)w || fb_h != (int)h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STREAMING, (int)w, (int)h);
        fb_w = (int)w;
        fb_h = (int)h;
    }
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *row = (const uint8_t *)data + y * pitch;
        uint32_t *o = fb + y * w;
        if (pixfmt == RETRO_PIXEL_FORMAT_XRGB8888) {
            memcpy(o, row, w * 4);
        } else if (pixfmt == RETRO_PIXEL_FORMAT_RGB565) {
            const uint16_t *p = (const uint16_t *)row;
            for (unsigned x = 0; x < w; x++) {
                uint16_t c = p[x];
                uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
                o[x] = (r << 19 | (r >> 2) << 16) | (g << 10 | (g >> 4) << 8) | (b << 3 | b >> 2);
            }
        } else {
            const uint16_t *p = (const uint16_t *)row;
            for (unsigned x = 0; x < w; x++) {
                uint16_t c = p[x];
                uint32_t r = (c >> 10) & 31, g = (c >> 5) & 31, b = c & 31;
                o[x] = (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
            }
        }
    }
    frame_dirty = 1;
}

static SDL_Rect dest_rect(void) {
    int w = fb_w ? fb_w : 240, h = fb_h ? fb_h : 160;
    double ar = av.geometry.aspect_ratio > 0 ? av.geometry.aspect_ratio : (double)w / h;
    if (S.aspect == 1) ar = 4.0 / 3.0;
    if (S.aspect == 2) ar = (double)w / h;
    if (S.aspect == 3) ar = 16.0 / 9.0;
    SDL_Rect r;
    if (S.scale_mode == 2) {
        r = (SDL_Rect){0, 0, UI_W, UI_H};
        return r;
    }
    if (S.scale_mode == 0) {
        int k = UI_H / h;
        if (k < 1) k = 1;
        r.h = h * k;
        r.w = (int)(r.h * ar + 0.5);
        if (S.aspect == 2 || S.aspect == 0) {
            int kw = UI_W / w;
            int kk = k < kw ? k : kw;
            r.h = h * kk;
            r.w = S.aspect == 2 ? w * kk : (int)(r.h * ar + 0.5);
        }
    } else {
        r.h = UI_H;
        r.w = (int)(UI_H * ar + 0.5);
        if (r.w > UI_W) {
            r.w = UI_W;
            r.h = (int)(UI_W / ar + 0.5);
        }
    }
    r.x = (UI_W - r.w) / 2;
    r.y = (UI_H - r.h) / 2;
    return r;
}

static void draw_game(void) {
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    if (!tex || !fb) return;
    /* フレームスキップ: 画面の中身の更新を間引く (表示そのものは毎回行う) */
    if (frame_dirty && (!S.frameskip || paused || frame_count % (S.frameskip + 1) == 0)) {
        SDL_UpdateTexture(tex, NULL, fb, fb_w * 4);
        frame_dirty = 0;
    }
    SDL_SetTextureScaleMode(tex, S.filter == 1 ? SDL_ScaleModeLinear : SDL_ScaleModeNearest);
    SDL_Rect d = dest_rect();
    SDL_RenderCopy(ren, tex, NULL, &d);
    if (S.filter == 2 && fb_w && d.w / fb_w >= 3) { /* 液晶風: 画素の境目に薄い格子 */
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 70);
        for (int x = 0; x <= fb_w; x++) {
            int px = d.x + x * d.w / fb_w;
            SDL_RenderDrawLine(ren, px, d.y, px, d.y + d.h);
        }
        for (int y = 0; y <= fb_h; y++) {
            int py = d.y + y * d.h / fb_h;
            SDL_RenderDrawLine(ren, d.x, py, d.x + d.w, py);
        }
    } else if (S.filter == 3 && fb_h) { /* ブラウン管風: 走査線 */
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 90);
        for (int y = 0; y < fb_h; y++) {
            int py = d.y + y * d.h / fb_h + (d.h / fb_h) / 2 + 1;
            int th = d.h / fb_h / 2;
            SDL_Rect sl = {d.x, py, d.w, th > 0 ? th : 1};
            SDL_RenderFillRect(ren, &sl);
        }
    }
}

/* ------------------------------------------------------------ 音 */
static int16_t abuf[8192 * 2];
static size_t abuf_n;

static void audio_sample(int16_t l, int16_t r) {
    if (abuf_n + 2 <= sizeof abuf / sizeof abuf[0]) {
        abuf[abuf_n++] = l;
        abuf[abuf_n++] = r;
    }
}

static size_t audio_batch(const int16_t *d, size_t frames) {
    size_t n = frames * 2;
    if (abuf_n + n > sizeof abuf / sizeof abuf[0]) n = sizeof abuf / sizeof abuf[0] - abuf_n;
    memcpy(abuf + abuf_n, d, n * sizeof(int16_t));
    abuf_n += n;
    return frames;
}

/* 画面は本体の 60Hz に合わせて進めるので、ゲーム機の本来のフレームレート (GBA 59.73 など) との差で
   音が少しずつ溜まったり足りなくなったりする。溜まり具合に応じて 0.5% 以内で伸び縮みさせて吸収する */
static int16_t aout[16384 * 2];

static void audio_flush(void) {
    size_t in = abuf_n / 2;
    abuf_n = 0;
    if (!audio || !in || speed != 1 || rewinding) return;
    Uint32 queued = SDL_GetQueuedAudioSize(audio) / 4;
    double target = DEV_RATE * 0.08;
    if (queued > DEV_RATE * 0.25) return; /* 溜まりすぎ (一時停止明けなど): 遅れを増やさないよう捨てる */
    double drc = 1.0 + 0.005 * (target - (double)queued) / target;
    if (drc < 0.995) drc = 0.995;
    if (drc > 1.005) drc = 1.005;
    size_t out = (size_t)(in * ((double)DEV_RATE / audio_rate) * drc + 0.5);
    if (out > sizeof aout / sizeof aout[0] / 2) out = sizeof aout / sizeof aout[0] / 2;
    int vol = (S.mute || S.volume <= 0) ? 0 : S.volume;
    double step = (double)in / out;
    for (size_t i = 0; i < out; i++) {
        for (int c = 0; c < 2; c++) {
            double v;
            if (step > 1.0) { /* 間引くときは区間の平均 (高い音の折り返しノイズを抑える) */
                size_t a = (size_t)(i * step), b = (size_t)((i + 1) * step);
                if (b > in) b = in;
                if (b <= a) b = a + 1;
                long sum = 0;
                for (size_t k = a; k < b; k++) sum += abuf[k * 2 + c];
                v = (double)sum / (b - a);
            } else {
                double pos = i * step;
                size_t k = (size_t)pos;
                double f = pos - k;
                size_t k2 = k + 1 < in ? k + 1 : k;
                v = abuf[k * 2 + c] * (1 - f) + abuf[k2 * 2 + c] * f;
            }
            aout[i * 2 + c] = (int16_t)(v * vol / 100);
        }
    }
    SDL_QueueAudio(audio, aout, (Uint32)(out * 4));
}

/* Switch の音声出力は 48kHz。コアの出力 (mGBA は 65536Hz など) を SDL に任せて変換させると、
   実機で低い音しか聞こえない・割れる症状が出た (2026-11-26) ので、48kHz に自分で変換してから渡す */
static void audio_open(void) {
    if (audio) SDL_CloseAudioDevice(audio);
    SDL_AudioSpec want = {0}, have;
    audio_rate = (int)(av.timing.sample_rate + 0.5);
    want.freq = DEV_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (audio) {
        rclan_log("audio: core %d Hz -> device %d Hz (got %d Hz, %d ch, fmt 0x%x)", audio_rate, DEV_RATE, have.freq,
                  have.channels, have.format);
        SDL_PauseAudioDevice(audio, 0);
    }
}

/* ------------------------------------------------------------ 入力 */
static uint32_t held[2], hot_block;

static void input_poll(void) {}

/* Switch のタッチ画面 (携帯モード)。DS の下画面の操作に使う */
static int touch_down, touch_px, touch_py;

static void touch_poll(void) {
    HidTouchScreenState ts = {0};
    touch_down = hidGetTouchScreenStates(&ts, 1) && ts.count > 0;
    if (touch_down) {
        touch_px = (int)ts.touches[0].x;
        touch_py = (int)ts.touches[0].y;
    }
}

static SDL_Rect dest_rect(void);

/* タッチした位置を、ゲーム画面の中の位置 (libretro の -0x7FFF〜0x7FFF) に直す */
static int16_t pointer_state(unsigned id) {
    SDL_Rect d = dest_rect();
    int in = touch_down && touch_px >= d.x && touch_px < d.x + d.w && touch_py >= d.y && touch_py < d.y + d.h;
    if (id == RETRO_DEVICE_ID_POINTER_PRESSED) return in;
    if (id == RETRO_DEVICE_ID_POINTER_COUNT) return in ? 1 : 0;
    if (!in) return 0;
    if (id == RETRO_DEVICE_ID_POINTER_X) return (int16_t)((touch_px - d.x) * 0xFFFE / (d.w > 1 ? d.w - 1 : 1) - 0x7FFF);
    if (id == RETRO_DEVICE_ID_POINTER_Y) return (int16_t)((touch_py - d.y) * 0xFFFE / (d.h > 1 ? d.h - 1 : 1) - 0x7FFF);
    return 0;
}

static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id) {
    (void)index;
    if (port > 1 || hot_block || paused) return 0;
    if (device == RETRO_DEVICE_POINTER) return port == 0 ? pointer_state(id) : 0;
    if (device != RETRO_DEVICE_JOYPAD) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_MASK) {
        int16_t m = 0;
        for (unsigned b = 0; b < RETRO_BUTTONS; b++)
            if (input_state(port, device, 0, b)) m |= (int16_t)(1 << b);
        return m;
    }
    if (id >= RETRO_BUTTONS || !MAP->map[id]) return 0;
    int on = (held[port] & MAP->map[id]) != 0;
    if (on && (MAP->turbo & (1u << id))) on = (frame_count / (S.turbo_rate ? S.turbo_rate : 4)) % 2 == 0;
    return on;
}

static uint32_t read_pad(int i) {
    padUpdate(&pads[i]);
    uint32_t b = (uint32_t)padGetButtons(&pads[i]) & 0xFFFF;
    /* 左スティックも十字キーとして使う */
    HidAnalogStickState st = padGetStickPos(&pads[i], 0);
    if (st.x < -16000) b |= SB_LEFT;
    if (st.x > 16000) b |= SB_RIGHT;
    if (st.y > 16000) b |= SB_UP;
    if (st.y < -16000) b |= SB_DOWN;
    return b;
}

/* ------------------------------------------------------------ 通常セーブ (SRAM) */
static void sram_load(void) {
    sram_size = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    uint8_t *mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!sram_size || !mem) return;
    size_t n = 0;
    uint8_t *f = read_file(L.save_path, &n);
    if (f) {
        memcpy(mem, f, n < sram_size ? n : sram_size);
        sram_file_len = n;
        free(f);
    }
    sram_last = malloc(sram_size);
    memcpy(sram_last, mem, sram_size);
    /* 時計 (RTC) はカートリッジから読めないので、SD に別ファイルで持つ */
    char p[300];
    snprintf(p, sizeof p, "%s.rtc", L.save_path);
    size_t rtc_n = retro_get_memory_size(RETRO_MEMORY_RTC);
    uint8_t *rtc = retro_get_memory_data(RETRO_MEMORY_RTC);
    if (rtc && rtc_n && (f = read_file(p, &n))) {
        memcpy(rtc, f, n < rtc_n ? n : rtc_n);
        free(f);
    }
}

/* 中身が変わっていれば SD に書く。元のファイルより大きい分 (エミュレーターの予備領域) は書かない */
static int sram_flush(void) {
    uint8_t *mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    char p[300];
    snprintf(p, sizeof p, "%s.rtc", L.save_path);
    size_t rtc_n = retro_get_memory_size(RETRO_MEMORY_RTC);
    uint8_t *rtc = retro_get_memory_data(RETRO_MEMORY_RTC);
    if (rtc && rtc_n) write_file_atomic(p, rtc, rtc_n);
    if (!mem || !sram_size || !memcmp(mem, sram_last, sram_size)) return 0;
    size_t len = (sram_file_len && sram_file_len <= sram_size) ? sram_file_len : sram_size;
    if (write_file_atomic(L.save_path, mem, len) != 0) {
        show_toast("セーブを SD カードに書けませんでした");
        return -1;
    }
    memcpy(sram_last, mem, sram_size);
    L.save_changed = 1;
    return 1;
}

/* ------------------------------------------------------------ ステートセーブ */
static void iso_time(char *o, size_t n) {
    time_t t = time(NULL);
    strftime(o, n, "%Y-%m-%dT%H:%M:%S", localtime(&t));
}

static void slot_path(char *o, size_t n, const char *slot, const char *ext) {
    snprintf(o, n, "%s/%s%s", L.states_dir, slot, ext);
}

static void mark_changed(const char *slot) {
    char needle[16];
    snprintf(needle, sizeof needle, ",%s,", slot);
    char hay[520];
    snprintf(hay, sizeof hay, ",%s,", states_changed);
    if (strstr(hay, needle)) return;
    size_t l = strlen(states_changed);
    snprintf(states_changed + l, sizeof states_changed - l, "%s%s", l ? "," : "", slot);
}

/* 小さな縮小画像 (メニューの一覧用) と PNG (サーバー用) を保存する */
static void save_thumb(const char *slot) {
    if (!fb) return;
    int tw = fb_w / 2, th = fb_h / 2;
    uint8_t *rgb = malloc((size_t)fb_w * fb_h * 3);
    for (int i = 0; i < fb_w * fb_h; i++) {
        rgb[i * 3] = fb[i] >> 16;
        rgb[i * 3 + 1] = fb[i] >> 8;
        rgb[i * 3 + 2] = fb[i];
    }
    char p[300];
    slot_path(p, sizeof p, slot, ".png");
    png_write_rgb(p, rgb, fb_w, fb_h);
    uint8_t *t = malloc((size_t)tw * th * 3 + 8);
    t[0] = tw >> 8; t[1] = tw; t[2] = th >> 8; t[3] = th;
    for (int y = 0; y < th; y++)
        for (int x = 0; x < tw; x++) memcpy(t + 8 + (y * tw + x) * 3, rgb + ((y * 2) * fb_w + x * 2) * 3, 3);
    slot_path(p, sizeof p, slot, ".thumb");
    write_file_atomic(p, t, (size_t)tw * th * 3 + 8);
    free(t);
    free(rgb);
}

static int state_save(const char *slot, int with_thumb) {
    size_t n = retro_serialize_size();
    if (!n) {
        show_toast("このエミュレーターはステートセーブに対応していません");
        return -1;
    }
    void *buf = malloc(n);
    if (!buf || !retro_serialize(buf, n)) {
        free(buf);
        show_toast("ステートセーブに失敗しました");
        return -1;
    }
    mkdirs(L.states_dir);
    char p[300];
    slot_path(p, sizeof p, slot, ".state");
    int r = write_file_atomic(p, buf, n);
    free(buf);
    if (r != 0) {
        show_toast("SD カードに保存できませんでした");
        return -1;
    }
    /* 名前は前のものを引き継ぐ */
    char old_name[64] = "";
    slot_path(p, sizeof p, slot, ".json");
    char *old = read_file(p, NULL);
    cJSON *oj = old ? cJSON_Parse(old) : NULL;
    if (oj && cJSON_IsString(cJSON_GetObjectItem(oj, "name")))
        snprintf(old_name, sizeof old_name, "%s", cJSON_GetObjectItem(oj, "name")->valuestring);
    cJSON_Delete(oj);
    free(old);
    char created[40], sram_sha[65] = "";
    iso_time(created, sizeof created);
    uint8_t *mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (mem && sram_size) sha256_hex(mem, sram_size, sram_sha);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "slot", slot);
    cJSON_AddStringToObject(j, "name", old_name);
    cJSON_AddStringToObject(j, "rom_sha256", L.rom_sha256);
    cJSON_AddStringToObject(j, "emulator", "RetroCartLAN");
    cJSON_AddStringToObject(j, "core", RCLAN_CORE_ID);
    cJSON_AddStringToObject(j, "core_version", sysinfo.library_version ? sysinfo.library_version : "");
    cJSON_AddStringToObject(j, "state_format", STATE_FORMAT);
    cJSON_AddStringToObject(j, "created", created);
    cJSON_AddNumberToObject(j, "play_seconds", (double)(play_ms / 1000));
    cJSON_AddStringToObject(j, "save_base_sha256", L.save_base);
    cJSON_AddStringToObject(j, "sram_sha256", sram_sha);
    char *t = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    write_file_atomic(p, t, strlen(t));
    free(t);
    if (with_thumb) save_thumb(slot);
    mark_changed(slot);
    return 0;
}

/* ステートのメタデータが今のコアと合うか (違うコアやバージョンのステートは読み込まない) */
static int state_compatible(const char *slot, char *why, size_t whyn) {
    char p[300];
    slot_path(p, sizeof p, slot, ".json");
    char *m = read_file(p, NULL);
    cJSON *j = m ? cJSON_Parse(m) : NULL;
    free(m);
    if (!j) {
        snprintf(why, whyn, "ステートの情報がありません");
        return 0;
    }
    const char *rs = cJSON_GetStringValue(cJSON_GetObjectItem(j, "rom_sha256"));
    const char *co = cJSON_GetStringValue(cJSON_GetObjectItem(j, "core"));
    const char *cv = cJSON_GetStringValue(cJSON_GetObjectItem(j, "core_version"));
    const char *sf = cJSON_GetStringValue(cJSON_GetObjectItem(j, "state_format"));
    int ok = 1;
    if (!rs || strcmp(rs, L.rom_sha256)) ok = 0, snprintf(why, whyn, "別のソフト (ROM) のステートです");
    else if (!co || strcmp(co, RCLAN_CORE_ID)) ok = 0, snprintf(why, whyn, "別のエミュレーター (%s) のステートです", co ? co : "?");
    else if (!cv || strcmp(cv, sysinfo.library_version ? sysinfo.library_version : ""))
        ok = 0, snprintf(why, whyn, "エミュレーターのバージョンが違います (%s / 今 %s)", cv ? cv : "?", sysinfo.library_version);
    else if (!sf || strcmp(sf, STATE_FORMAT)) ok = 0, snprintf(why, whyn, "ステートの形式が違います");
    cJSON_Delete(j);
    return ok;
}

static int state_load(const char *slot) {
    char why[160];
    if (!state_compatible(slot, why, sizeof why)) {
        show_toast(why);
        return -1;
    }
    char p[300];
    slot_path(p, sizeof p, slot, ".state");
    size_t n;
    void *b = read_file(p, &n);
    if (!b) {
        show_toast("ステートセーブがありません");
        return -1;
    }
    sram_flush();
    uint8_t *mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    uint8_t *before = (mem && sram_size) ? malloc(sram_size) : NULL;
    if (before) memcpy(before, mem, sram_size);
    int ok = retro_unserialize(b, n);
    free(b);
    if (!ok) {
        free(before);
        show_toast("ステートロードに失敗しました");
        return -1;
    }
    /* ロードでゲーム内セーブ (SRAM) まで巻き戻ったら記録する。書き戻しのときに確認を出すため */
    if (before && memcmp(before, mem, sram_size)) {
        snprintf(L.loaded_state, sizeof L.loaded_state, "%s", slot);
        L.loaded_state_older = 1;
    }
    free(before);
    return 0;
}

/* ------------------------------------------------------------ 巻き戻し */
static uint8_t *rw_buf;
static size_t rw_state, rw_cap, rw_head, rw_count;
static int rw_interval = 1;

/* コアはステートセーブのたびに作業用メモリを確保する (mGBA は約 400KB を realloc で伸ばす)。
   巻き戻し用にメモリを取りすぎるとそこで確保に失敗して落ちるので、必ず余裕を残す。
   libnx は起動時にヒープをまとめて確保するので、OS の「使用中メモリ」では空きが分からない。
   実際に確保してみて、さらに予備の分も確保できる大きさに決める */
#define MEMORY_RESERVE (64u * 1024 * 1024)

static void rewind_init(void) {
    free(rw_buf);
    rw_buf = NULL;
    rw_count = rw_head = 0;
    if (!S.rewind_enabled) return;
    rw_state = retro_serialize_size();
    if (!rw_state) return;
    size_t budget = (size_t)S.rewind_mem_mb * 1024 * 1024;
    while (budget / rw_state >= 8) {
        void *b = malloc(budget), *spare = b ? malloc(MEMORY_RESERVE) : NULL;
        free(spare);
        if (b && spare) {
            rw_buf = b;
            break;
        }
        free(b);
        budget /= 2;
    }
    rw_cap = rw_buf ? budget / rw_state : 0;
    rclan_log("rewind: %zu MB, state %zu KB, slots %zu", budget >> 20, rw_state >> 10, rw_cap);
    if (!rw_buf) {
        show_toast("メモリが足りないため巻き戻しを使えません (タイトル上書きで起動すると使えます)");
        return;
    }
    double fps = av.timing.fps > 0 ? av.timing.fps : 60;
    rw_interval = (int)(S.rewind_seconds * fps / rw_cap) + 1;
}

static void rewind_push(void) {
    if (!rw_buf || frame_count % rw_interval) return;
    if (retro_serialize(rw_buf + rw_head * rw_state, rw_state)) {
        rw_head = (rw_head + 1) % rw_cap;
        if (rw_count < rw_cap) rw_count++;
    }
}

static int rewind_step(void) {
    if (!rw_buf || rw_count < 2) return 0;
    rw_head = (rw_head + rw_cap - 1) % rw_cap;
    rw_count--;
    size_t prev = (rw_head + rw_cap - 1) % rw_cap;
    retro_unserialize(rw_buf + prev * rw_state, rw_state);
    return 1;
}

/* ------------------------------------------------------------ ハートビート (カートリッジの抜き差しを知る) */
static void *heartbeat_thread(void *arg) {
    (void)arg;
    char url[64];
    snprintf(url, sizeof url, "/api/v1/slots/%d/heartbeat", L.slot);
    while (!hb_stop) {
        cJSON *b = cJSON_CreateObject(), *r = NULL;
        cJSON_AddNumberToObject(b, "session", L.session);
        ApiError e;
        if (rclan_post(&srv, url, b, &r, &e) == 0) {
            hb_online = 1;
            if (cJSON_IsTrue(cJSON_GetObjectItem(r, "cart_removed"))) hb_cart_removed = 1;
            hb_same_game = cJSON_IsTrue(cJSON_GetObjectItem(r, "same_game_present"));
        } else {
            hb_online = 0; /* 通信が切れてもゲームは続ける (データは SD に残る) */
        }
        cJSON_Delete(b);
        cJSON_Delete(r);
        for (int i = 0; i < 40 && !hb_stop; i++) usleep(100000);
    }
    return NULL;
}

/* ------------------------------------------------------------ メニュー (ゲームを止めて表示) */
static u64 m_down;

static int menu_input(void) {
    if (!appletMainLoop()) {
        running = 0;
        return 0;
    }
    padUpdate(&pads[0]);
    m_down = padGetButtonsDown(&pads[0]);
    return 1;
}

static void menu_backdrop(void) {
    draw_game();
    ui_rect(0, 0, UI_W, UI_H, C_DIM);
}

static int menu_choose(const char *title, const char **items, int n, int cur, const char *footer) {
    /* 項目が多いときは 2 列に並べる (14 項目のゲーム内メニューが 1 列だと画面に収まらない) */
    int cols = n > 8 ? 2 : 1, rows = (n + cols - 1) / cols;
    while (menu_input() && running) {
        if (m_down & HidNpadButton_AnyUp) cur = (cur + n - 1) % n;
        if (m_down & HidNpadButton_AnyDown) cur = (cur + 1) % n;
        if (cols == 2 && (m_down & (HidNpadButton_AnyLeft | HidNpadButton_AnyRight)))
            cur = cur < rows ? (cur + rows < n ? cur + rows : cur) : cur - rows;
        if (m_down & HidNpadButton_A) return cur;
        if (m_down & (HidNpadButton_B | HidNpadButton_ZL | HidNpadButton_ZR)) return -1;
        menu_backdrop();
        int colw = 520, w = cols * colw + 40, h = rows * 48 + 96;
        int x0 = (UI_W - w) / 2, y0 = (UI_H - 56 - h) / 2;
        ui_round(x0, y0, w, h, C_PANEL);
        ui_text(UI_W / 2, y0 + 16, 32, C_TEXT, 1, "%s", title);
        for (int i = 0; i < n; i++) {
            int cx = x0 + 20 + (i / rows) * colw, y = y0 + 72 + (i % rows) * 48;
            if (i == cur) ui_round(cx, y - 6, colw - 20, 42, C_ACCENT);
            ui_text(cx + (colw - 20) / 2, y, 24, i == cur ? C_BG : C_TEXT, 1, "%s", items[i]);
        }
        ui_footer(footer ? footer : "A 決定   B もどる");
        SDL_RenderPresent(ren);
    }
    return -1;
}

static int menu_confirm(const char *msg) {
    const char *o[] = {"いいえ", "はい"};
    return menu_choose(msg, o, 2, 0, NULL) == 1;
}

/* 縮小画像を読み込んでテクスチャにする */
static SDL_Texture *load_thumb(const char *slot) {
    char p[300];
    slot_path(p, sizeof p, slot, ".thumb");
    size_t n;
    uint8_t *t = read_file(p, &n);
    if (!t || n < 8) {
        free(t);
        return NULL;
    }
    int w = t[0] << 8 | t[1], h = t[2] << 8 | t[3];
    if ((size_t)w * h * 3 + 8 > n) {
        free(t);
        return NULL;
    }
    SDL_Texture *x = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STATIC, w, h);
    SDL_UpdateTexture(x, NULL, t + 8, w * 3);
    free(t);
    return x;
}

/* 保存スロットの一覧 (4 x 5)。saving=1 なら保存先を選ぶ。選んだスロット番号、取消は 0 */
static int slot_picker(int saving) {
    SDL_Texture *th[MANUAL_SLOTS] = {0};
    char info[MANUAL_SLOTS][80];
    int exists[MANUAL_SLOTS];
    for (int i = 0; i < MANUAL_SLOTS; i++) {
        char s[8], p[300];
        snprintf(s, sizeof s, "%d", i + 1);
        slot_path(p, sizeof p, s, ".state");
        exists[i] = file_exists(p);
        info[i][0] = 0;
        if (exists[i]) {
            th[i] = load_thumb(s);
            slot_path(p, sizeof p, s, ".json");
            char *m = read_file(p, NULL);
            cJSON *j = m ? cJSON_Parse(m) : NULL;
            const char *nm = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "name")) : NULL;
            const char *cr = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "created")) : NULL;
            snprintf(info[i], sizeof info[i], "%s", nm && nm[0] ? nm : cr ? cr + 5 : "");
            if (strlen(info[i]) > 14 && !(nm && nm[0])) info[i][11] = 0; /* "MM-DDTHH:MM" */
            cJSON_Delete(j);
            free(m);
        }
    }
    int cur = 0, result = 0;
    while (menu_input() && running) {
        if (m_down & HidNpadButton_AnyRight) cur = (cur + 1) % MANUAL_SLOTS;
        if (m_down & HidNpadButton_AnyLeft) cur = (cur + MANUAL_SLOTS - 1) % MANUAL_SLOTS;
        if (m_down & HidNpadButton_AnyDown) cur = (cur + 5) % MANUAL_SLOTS;
        if (m_down & HidNpadButton_AnyUp) cur = (cur + MANUAL_SLOTS - 5) % MANUAL_SLOTS;
        if (m_down & HidNpadButton_B) break;
        char s[8];
        snprintf(s, sizeof s, "%d", cur + 1);
        if (m_down & HidNpadButton_A) {
            if (saving && exists[cur] && !menu_confirm("上書きしますか?")) continue;
            if (!saving && !exists[cur]) continue;
            result = cur + 1;
            break;
        }
        if (exists[cur] && (m_down & HidNpadButton_X)) { /* 削除 */
            if (menu_confirm("このステートセーブを削除しますか?")) {
                const char *ext[] = {".state", ".json", ".png", ".thumb"};
                for (int k = 0; k < 4; k++) {
                    char p[300];
                    slot_path(p, sizeof p, s, ext[k]);
                    remove(p);
                }
                exists[cur] = 0;
                if (th[cur]) SDL_DestroyTexture(th[cur]);
                th[cur] = NULL;
                mark_changed(s); /* サーバー側も消すため (ランチャーが送るときに無ければ削除) */
            }
        }
        if (exists[cur] && (m_down & HidNpadButton_Y)) { /* 名前の変更 */
            char nm[48];
            if (ui_keyboard("スロットの名前", info[cur], 0, nm, sizeof nm)) {
                char p[300];
                slot_path(p, sizeof p, s, ".json");
                char *m = read_file(p, NULL);
                cJSON *j = m ? cJSON_Parse(m) : NULL;
                free(m);
                if (j) {
                    cJSON_DeleteItemFromObject(j, "name");
                    cJSON_AddStringToObject(j, "name", nm);
                    char *t = cJSON_PrintUnformatted(j);
                    write_file_atomic(p, t, strlen(t));
                    free(t);
                    cJSON_Delete(j);
                    snprintf(info[cur], sizeof info[cur], "%s", nm);
                    mark_changed(s);
                }
            }
        }
        menu_backdrop();
        ui_text(640, 24, 32, C_TEXT, 1, saving ? "どこでもセーブ (保存先を選ぶ)" : "ステートロード (再開する所を選ぶ)");
        for (int i = 0; i < MANUAL_SLOTS; i++) {
            int x = 60 + (i % 5) * 236, y = 80 + (i / 5) * 146;
            ui_round(x, y, 224, 138, i == cur ? C_ACCENT : C_PANEL);
            SDL_Rect r = {x + 8, y + 8, 208, 94};
            if (th[i]) SDL_RenderCopy(ren, th[i], NULL, &r);
            else ui_rect(r.x, r.y, r.w, r.h, C_PANEL2);
            ui_text(x + 12, y + 106, 18, i == cur ? C_BG : C_TEXT, 0, "%d  %s", i + 1, exists[i] ? info[i] : "(空き)");
        }
        ui_footer(saving ? "A 保存   Y 名前   X 削除   B もどる" : "A ロード   Y 名前   X 削除   B もどる");
        SDL_RenderPresent(ren);
    }
    for (int i = 0; i < MANUAL_SLOTS; i++)
        if (th[i]) SDL_DestroyTexture(th[i]);
    return result;
}

static void do_quicksave(void) {
    if (state_save("quick", 1) == 0) show_toast("クイックセーブしました");
}

static void do_quickload(int ask) {
    char p[300];
    slot_path(p, sizeof p, "quick", ".state");
    if (!file_exists(p)) {
        show_toast("クイックセーブがありません");
        return;
    }
    if (ask && S.quickload_confirm && !menu_confirm("クイックロードしますか? (今の進行は失われます)")) return;
    if (state_load("quick") == 0) show_toast("クイックロードしました");
}

static void screenshot(void) {
    if (!fb) return;
    char dir[300], p[400], ts[40];
    snprintf(dir, sizeof dir, "%s/screenshots", RCLAN_ROOT);
    mkdirs(dir);
    time_t t = time(NULL);
    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", localtime(&t));
    snprintf(p, sizeof p, "%s/%s-%s.png", dir, L.platform, ts);
    uint8_t *rgb = malloc((size_t)fb_w * fb_h * 3);
    for (int i = 0; i < fb_w * fb_h; i++) {
        rgb[i * 3] = fb[i] >> 16;
        rgb[i * 3 + 1] = fb[i] >> 8;
        rgb[i * 3 + 2] = fb[i];
    }
    show_toast(png_write_rgb(p, rgb, fb_w, fb_h) == 0 ? "スクリーンショットを保存しました" : "保存できませんでした");
    free(rgb);
}

static void sync_save_now(void) {
    sram_flush();
    if (!L.save_changed || !file_exists(L.save_path)) {
        show_toast("セーブは変わっていません");
        return;
    }
    size_t n;
    void *b = read_file(L.save_path, &n);
    char sha[65], h[512], url[200];
    sha256_hex(b, n, sha);
    snprintf(h, sizeof h, "X-RCLAN-Base: %s\r\nX-RCLAN-Parent: %s\r\nX-RCLAN-SHA256: %s\r\n%s%s%s", L.save_base,
             L.save_parent, sha, L.loaded_state_older ? "X-RCLAN-Loaded-State: " : "",
             L.loaded_state_older ? L.loaded_state : "", L.loaded_state_older ? "\r\n" : "");
    snprintf(url, sizeof url, "/api/v1/games/%s/saves", L.game_key);
    cJSON *r = NULL;
    ApiError e;
    if (rclan_send(&srv, "POST", url, h, b, n, &r, &e) == 0) {
        /* 次に送るときはこの世代を親にする (同時更新の検出のため) */
        snprintf(L.save_parent, sizeof L.save_parent, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(r, "id")));
        snprintf(L.save_sha256, sizeof L.save_sha256, "%s", sha);
        L.save_changed = 0;
        show_toast("セーブをサーバーに送りました");
    } else {
        show_toast(e.message);
    }
    cJSON_Delete(r);
    free(b);
}

static void settings_menu(int screen) {
    int cur = 0;
    for (;;) {
        char a[64], b[64], c[64], d[64];
        static const char *scale_n[] = {"整数倍 (ドット等倍)", "画面に合わせる", "全画面"};
        static const char *aspect_n[] = {"本来の比率", "4:3", "ピクセル 1:1", "16:9"};
        static const char *filter_n[] = {"なし", "なめらか", "液晶風", "ブラウン管風"};
        const char *items[4];
        if (screen && !strcmp(RCLAN_CORE_ID, "melonds")) {
            /* DS は 2 画面の並べ方を選べるようにする (サイズ・比率は自動) */
            static const char *lay_v[] = {"Left/Right", "Top/Bottom", "Hybrid Bottom", "Bottom Only"};
            static const char *lay_n[] = {"横に並べる", "縦に並べる", "下画面を大きく", "下画面だけ"};
            int li = 0;
            for (int k = 0; k < nvars; k++)
                if (!strcmp(vars[k].key, "melonds_screen_layout"))
                    for (int m = 0; m < 4; m++)
                        if (!strcmp(vars[k].value, lay_v[m])) li = m;
            const char *it[] = {lay_n[li], "もどる"};
            char t[64];
            snprintf(t, sizeof t, "2 画面の並べ方: %s", lay_n[li]);
            it[0] = t;
            cur = menu_choose("画面設定 (DS)", it, 2, 0, "A 切り替え   B もどる");
            if (cur != 0) break;
            for (int k = 0; k < nvars; k++)
                if (!strcmp(vars[k].key, "melonds_screen_layout"))
                    snprintf(vars[k].value, sizeof vars[k].value, "%s", lay_v[(li + 1) % 4]);
            vars_updated = 1;
            continue;
        }
        if (screen) {
            snprintf(a, sizeof a, "画面サイズ: %s", scale_n[S.scale_mode % 3]);
            snprintf(b, sizeof b, "アスペクト比: %s", aspect_n[S.aspect % 4]);
            snprintf(c, sizeof c, "フィルター: %s", filter_n[S.filter % 4]);
            snprintf(d, sizeof d, "フレームスキップ: %d", S.frameskip);
        } else {
            snprintf(a, sizeof a, "音量: %d", S.volume);
            snprintf(b, sizeof b, "ミュート: %s", S.mute ? "オン" : "オフ");
            snprintf(c, sizeof c, "巻き戻し: %s", S.rewind_enabled ? "オン" : "オフ");
            snprintf(d, sizeof d, "早送りの速さ: %d 倍", S.ff_speed);
        }
        items[0] = a; items[1] = b; items[2] = c; items[3] = d;
        cur = menu_choose(screen ? "画面設定" : "音・巻き戻しの設定", items, 4, cur, "A 変更   B もどる");
        if (cur < 0) break;
        if (screen) {
            if (cur == 0) S.scale_mode = (S.scale_mode + 1) % 3;
            if (cur == 1) S.aspect = (S.aspect + 1) % 4;
            if (cur == 2) S.filter = (S.filter + 1) % 4;
            if (cur == 3) S.frameskip = (S.frameskip + 1) % 4;
        } else {
            if (cur == 0) S.volume = S.volume >= 100 ? 0 : S.volume + 10;
            if (cur == 1) S.mute = !S.mute;
            if (cur == 2) {
                S.rewind_enabled = !S.rewind_enabled;
                rewind_init();
            }
            if (cur == 3) S.ff_speed = S.ff_speed == 2 ? 4 : S.ff_speed == 4 ? 8 : 2;
        }
        settings_save(&S);
    }
}

static void controller_menu(void) {
    const char *items[3];
    char a[96];
    snprintf(a, sizeof a, "連射の速さ: %d フレームごと", S.turbo_rate);
    items[0] = a;
    items[1] = "ボタン配置の変更はランチャーの設定で";
    items[2] = "もどる";
    for (;;) {
        int c = menu_choose("コントローラー設定", items, 3, 0, NULL);
        if (c != 0) break;
        S.turbo_rate = S.turbo_rate >= 8 ? 2 : S.turbo_rate + 2;
        snprintf(a, sizeof a, "連射の速さ: %d フレームごと", S.turbo_rate);
        settings_save(&S);
    }
}

static int speed_menu(void) {
    const char *items[] = {"スローモーション (1/2)", "通常の速さ", "2 倍速", "4 倍速", "8 倍速"};
    int cur = speed == 0 ? 0 : speed == 1 ? 1 : speed == 2 ? 2 : speed == 4 ? 3 : 4;
    int c = menu_choose("倍速設定", items, 5, cur, NULL);
    if (c >= 0) speed = c == 0 ? 0 : c == 1 ? 1 : c == 2 ? 2 : c == 3 ? 4 : 8;
    return c;
}

static void exit_game(void);

/* ------------------------------------------------------------ 仮想 e リーダー (GBA / mGBA のときだけ)
 * mGBA に足した通信ケーブルの相手 (mgba_patches/rcl_ereader.inc)。ほかのコアには無いので weak で参照する */
extern bool rcl_ereader_insert(const uint8_t *card, size_t size) __attribute__((weak));
extern int rcl_ereader_status(void) __attribute__((weak));
extern void rcl_ereader_remove(void) __attribute__((weak));
static int ereader_last;

static void ecard_menu(void) {
    cJSON *list = NULL;
    ApiError e = {0};
    if (rclan_get(&srv, "/api/v1/ecards", &list, &e) != 0) {
        show_toast(e.message[0] ? e.message : "サーバーにつながりません");
        return;
    }
    int n = cJSON_GetArraySize(list), cur = 0;
    if (!n) {
        cJSON_Delete(list);
        show_toast("Mac に e カード (.bin) がありません");
        return;
    }
    while (menu_input() && running) {
        if (m_down & HidNpadButton_B) break;
        if (m_down & HidNpadButton_AnyDown) cur = (cur + 1) % n;
        if (m_down & HidNpadButton_AnyUp) cur = (cur + n - 1) % n;
        if (m_down & HidNpadButton_R) cur = cur + 10 < n ? cur + 10 : n - 1;
        if (m_down & HidNpadButton_L) cur = cur > 10 ? cur - 10 : 0;
        if (m_down & HidNpadButton_A) {
            cJSON *it = cJSON_GetArrayItem(list, cur);
            char url[200], path[300];
            snprintf(url, sizeof url, "/api/v1/ecards/%s", cJSON_GetStringValue(cJSON_GetObjectItem(it, "id")));
            snprintf(path, sizeof path, "%s/tmp/ecard.bin", RCLAN_ROOT);
            mkdirs(RCLAN_ROOT "/tmp");
            size_t sz = 0;
            uint8_t *card = NULL;
            if (rclan_download(&srv, url, path, NULL, NULL, NULL, &e) == 0) card = read_file(path, &sz);
            if (card && rcl_ereader_insert(card, sz)) {
                ereader_last = 1;
                show_toast("e リーダーにカードを入れました。ゲームでカードの読み込みを始めてください");
            } else {
                show_toast("カードを入れられませんでした");
            }
            free(card);
            break;
        }
        menu_backdrop();
        ui_round(240, 60, 800, 600, C_PANEL);
        ui_text(640, 76, 32, C_TEXT, 1, "e カードを読ませる (%d 枚)", n);
        int first = cur > 9 ? cur - 9 : 0;
        for (int i = first; i < n && i < first + 10; i++) {
            cJSON *it = cJSON_GetArrayItem(list, i);
            int y = 130 + (i - first) * 50;
            if (i == cur) ui_round(260, y - 4, 760, 44, C_ACCENT);
            Color tc = i == cur ? C_BG : C_TEXT;
            ui_text(280, y + 4, 24, tc, 0, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(it, "name")));
            ui_text(1000, y + 8, 18, i == cur ? C_BG : C_SUB, 2, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(it, "folder")));
        }
        ui_footer("A 読ませる   L/R 10 枚ずつ   B もどる");
        SDL_RenderPresent(ren);
    }
    cJSON_Delete(list);
}

/* 送り終わったか、失敗したかを画面に出して、e リーダーを外す */
static void ereader_watch(void) {
    if (!rcl_ereader_status || !ereader_last) return;
    int st = rcl_ereader_status();
    if (st == ereader_last) return;
    if (st == 2) show_toast("e リーダー: 通信中…");
    if (st == 3) show_toast("e リーダー: カードを送りました");
    if (st == 4) show_toast("e リーダー: 送れませんでした (もう一度試してください)");
    ereader_last = st;
    if (st == 3 || st == 4) {
        rcl_ereader_remove();
        ereader_last = 0;
    }
}

/* ------------------------------------------------------------ Mac から送られてくるもの (バトルチップ・e カード)
 * Mac の画面 (amiibo ライブラリ →「Switch の GBA へ送る」) で選んだものを、サーバーの /api/v1/push で受け取る。
 * 受け取りは裏のスレッド、ゲームへの反映は表のループ (push_apply) で行う */
extern bool rcl_chipgate_insert(int flavor, uint16_t chip) __attribute__((weak));
extern void rcl_chipgate_frame(void) __attribute__((weak));
extern void rcl_chipgate_remove(void) __attribute__((weak));
static volatile int push_stop;
static pthread_mutex_t push_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int ready;          /* 1 = 表のループで反映する */
    char kind[16];      /* "chip" / "ecard" */
    int flavor, chip;
    char name[96];
    uint8_t *card;      /* e カード (2112 バイト) */
    size_t card_size;
} push_in;

static void *push_thread(void *arg) {
    (void)arg;
    double last = -1; /* 起動前に送られていたものは使わない */
    while (!push_stop) {
        cJSON *r = NULL;
        ApiError e;
        if (rclan_get(&srv, "/api/v1/push", &r, &e) == 0) {
            double seq = cJSON_GetNumberValue(cJSON_GetObjectItem(r, "seq"));
            if (last < 0) {
                last = seq;
            } else if (seq != last) {
                last = seq;
                const char *kind = cJSON_GetStringValue(cJSON_GetObjectItem(r, "kind"));
                const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(r, "name"));
                uint8_t *card = NULL;
                size_t sz = 0;
                if (kind && !strcmp(kind, "ecard")) {
                    const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(r, "ecard"));
                    char url[200], path[300];
                    snprintf(url, sizeof url, "/api/v1/ecards/%s", id ? id : "");
                    snprintf(path, sizeof path, "%s/tmp/push_ecard.bin", RCLAN_ROOT);
                    mkdirs(RCLAN_ROOT "/tmp");
                    if (rclan_download(&srv, url, path, NULL, NULL, NULL, &e) == 0) card = read_file(path, &sz);
                }
                pthread_mutex_lock(&push_lock);
                free(push_in.card);
                memset(&push_in, 0, sizeof push_in);
                snprintf(push_in.kind, sizeof push_in.kind, "%s", kind ? kind : "");
                snprintf(push_in.name, sizeof push_in.name, "%s", name ? name : "");
                push_in.flavor = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(r, "flavor"));
                push_in.chip = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(r, "chip"));
                push_in.card = card;
                push_in.card_size = sz;
                push_in.ready = 1;
                pthread_mutex_unlock(&push_lock);
            }
        }
        cJSON_Delete(r);
        for (int i = 0; i < 5 && !push_stop; i++) usleep(100000);
    }
    return NULL;
}

static void push_apply(void) {
    if (!push_in.ready) return;
    pthread_mutex_lock(&push_lock);
    char msg[160];
    msg[0] = 0;
    if (!strcmp(push_in.kind, "chip")) {
        if (rcl_chipgate_insert && rcl_chipgate_insert(push_in.flavor, (uint16_t)push_in.chip)) {
            if (push_in.chip) snprintf(msg, sizeof msg, "チップを挿しました: %s", push_in.name);
            else snprintf(msg, sizeof msg, "チップを抜きました");
        } else {
            snprintf(msg, sizeof msg, "このゲームではチップゲートを使えません");
        }
    } else if (!strcmp(push_in.kind, "ecard")) {
        if (push_in.card && rcl_ereader_insert && rcl_ereader_insert(push_in.card, push_in.card_size)) {
            ereader_last = 1;
            snprintf(msg, sizeof msg, "e カードを入れました: %s (ゲームで読み込みを始めてください)", push_in.name);
        } else {
            snprintf(msg, sizeof msg, "e カードを入れられませんでした");
        }
    }
    free(push_in.card);
    push_in.card = NULL;
    push_in.ready = 0;
    pthread_mutex_unlock(&push_lock);
    if (msg[0]) show_toast(msg);
}

typedef struct {
    uint16_t number;
    uint8_t category;
    const char *name;
} ChipEntry;

#include "chip_catalog.inc"

typedef struct {
    int flavor;
    const ChipEntry *entries;
    size_t count;
} ChipCatalog;

#define COUNT_OF(a) (sizeof(a) / sizeof((a)[0]))
static const ChipCatalog chip_catalogs[] = {
    {4, chips_exe4, COUNT_OF(chips_exe4)},
    {5, chips_exe5, COUNT_OF(chips_exe5)},
    {6, chips_exe6, COUNT_OF(chips_exe6)},
    {7, chips_exe6, COUNT_OF(chips_exe6)},
};

static bool chipgate_use(int flavor, uint16_t number, const char *name) {
    if (!rcl_chipgate_insert(flavor, number)) {
        show_toast("チップゲートを接続できませんでした");
        return false;
    }
    ereader_last = 0;
    char message[160];
    if (number) snprintf(message, sizeof message, "チップを挿しました: No.%u %s", (unsigned)number, name);
    else snprintf(message, sizeof message, "チップゲートを接続しました (チップなし)");
    show_toast(message);
    return true;
}

static bool chipgate_pick(const ChipCatalog *catalog, int category, const char *title) {
    const ChipEntry *matches[COUNT_OF(chips_exe6)];
    int count = 0;
    for (size_t i = 0; i < catalog->count; i++) {
        const ChipEntry *entry = &catalog->entries[i];
        if (entry->category == category) matches[count++] = entry;
    }
    if (count == 0) return false;
    enum { ROWS = 10 };
    int cur = 0;
    while (menu_input() && running) {
        if (m_down & (HidNpadButton_B | HidNpadButton_ZL | HidNpadButton_ZR)) return false;
        if (m_down & HidNpadButton_AnyDown) cur = (cur + 1) % count;
        if (m_down & HidNpadButton_AnyUp) cur = (cur + count - 1) % count;
        if (m_down & HidNpadButton_R) cur = cur + ROWS < count ? cur + ROWS : count - 1;
        if (m_down & HidNpadButton_L) cur = cur > ROWS ? cur - ROWS : 0;
        if (m_down & HidNpadButton_A) {
            return chipgate_use(catalog->flavor, matches[cur]->number, matches[cur]->name);
        }
        menu_backdrop();
        ui_round(240, 60, 800, 580, C_PANEL);
        ui_text(640, 76, 32, C_TEXT, 1, "%s (%d/%d)", title, cur + 1, count);
        int first = (cur / ROWS) * ROWS;
        for (int i = first; i < count && i < first + ROWS; i++) {
            int y = 130 + (i - first) * 48;
            if (i == cur) ui_round(260, y - 4, 760, 42, C_ACCENT);
            ui_text(280, y, 24, i == cur ? C_BG : C_TEXT, 0, "No.%u   %s",
                    (unsigned)matches[i]->number, matches[i]->name);
        }
        ui_footer("A 挿す   L/R 10 枚ずつ   B もどる");
        SDL_RenderPresent(ren);
    }
    return false;
}

static bool chipgate_menu(void) {
    static const char *gate_labels[] = {"エグゼ4 / 4.5", "エグゼ5", "エグゼ6", "エグゼ6 (北米版)"};
    static int gate_choice;
    int gate = menu_choose("バトルチップゲート", gate_labels, COUNT_OF(gate_labels), gate_choice, NULL);
    if (gate < 0) return false;
    gate_choice = gate;
    const ChipCatalog *catalog = &chip_catalogs[gate];
    const char *items[COUNT_OF(chip_categories) + 2];
    int category_ids[COUNT_OF(chip_categories)];
    bool available[COUNT_OF(chip_categories)] = {0};
    for (size_t i = 0; i < catalog->count; i++) available[catalog->entries[i].category] = true;
    int count = 0;
    for (size_t i = 0; i < COUNT_OF(chip_categories); i++) {
        if (!available[i]) continue;
        items[count] = chip_categories[i];
        category_ids[count++] = i;
    }
    items[count] = "チップを抜く / ゲートを接続";
    items[count + 1] = "ゲートを外す";
    int extra = rcl_chipgate_remove ? 2 : 1;
    int choice = 0;
    while ((choice = menu_choose(gate_labels[gate], items, count + extra, choice, NULL)) >= 0) {
        if (choice == count) return chipgate_use(catalog->flavor, 0, NULL);
        if (choice == count + 1) {
            rcl_chipgate_remove();
            show_toast("チップゲートを外しました");
            return true;
        }
        if (chipgate_pick(catalog, category_ids[choice], items[choice])) return true;
    }
    return false;
}

/* ZL+ZR で開くゲーム内メニュー */
static void overlay_menu(void) {
    if (audio) SDL_PauseAudioDevice(audio, 1);
    paused = 1;
    const char *items[] = {"ゲームに戻る", "どこでもセーブ", "ステートロード", "クイックセーブ", "クイックロード",
                                  "巻き戻し (オン/オフ)", "倍速設定", "画面設定", "音量設定", "コントローラー設定",
                                  "スクリーンショット", "通常セーブ同期", "ゲームリセット", "ゲーム終了",
                                  NULL, NULL};
    int count = 14;
    int ecard_item = -1, chip_item = -1;
    if (rcl_ereader_insert) {
        ecard_item = count;
        items[count++] = "e カードを読ませる (e リーダー)";
    }
    if (rcl_chipgate_insert && !strcmp(L.platform, "GBA")) {
        chip_item = count;
        items[count++] = "バトルチップを選ぶ";
    }
    int cur = 0;
    for (;;) {
        cur = menu_choose(L.title, items, count, cur, "A 決定   B / ZL+ZR ゲームに戻る");
        if (cur <= 0) break;
        if (cur == ecard_item) {
            ecard_menu();
            break;
        }
        if (cur == chip_item) {
            if (chipgate_menu()) break;
            continue;
        }
        int back = 0;
        switch (cur) {
        case 1: {
            int s = slot_picker(1);
            if (s) {
                char sl[8];
                snprintf(sl, sizeof sl, "%d", s);
                if (state_save(sl, 1) == 0) show_toast("どこでもセーブしました");
                back = 1;
            }
            break;
        }
        case 2: {
            int s = slot_picker(0);
            if (s) {
                char sl[8];
                snprintf(sl, sizeof sl, "%d", s);
                if (state_load(sl) == 0) show_toast("ステートロードしました");
                back = 1;
            }
            break;
        }
        case 3: do_quicksave(); back = 1; break;
        case 4: do_quickload(1); back = 1; break;
        case 5:
            S.rewind_enabled = !S.rewind_enabled;
            rewind_init();
            settings_save(&S);
            show_toast(S.rewind_enabled ? (rw_buf ? "巻き戻し: オン (ZL+ZR+L を押し続ける)" : "このエミュレーターは巻き戻しに対応していません")
                                        : "巻き戻し: オフ");
            back = 1;
            break;
        case 6: if (speed_menu() >= 0) back = 1; break;
        case 7: settings_menu(1); break;
        case 8: settings_menu(0); break;
        case 9: controller_menu(); break;
        case 10: back = 1; draw_game(); screenshot(); break;
        case 11: sync_save_now(); back = 1; break;
        case 12:
            if (menu_confirm("ゲームをリセットしますか?")) {
                sram_flush();
                retro_reset();
                back = 1;
            }
            break;
        case 13:
            if (menu_confirm("ゲームを終了して、RetroCart LAN に戻りますか?")) {
                running = 0;
                back = 1;
            }
            break;
        }
        if (back) break;
    }
    paused = 0;
    if (audio) {
        SDL_ClearQueuedAudio(audio);
        SDL_PauseAudioDevice(audio, 0);
    }
}

/* ------------------------------------------------------------ 自動保存とカートリッジ抜去 */
static void autosave(const char *why) {
    sram_flush();
    if (retro_serialize_size() && state_save("auto", 1) == 0) rclan_log("autosave (%s)", why);
}

static void cart_removed_screen(void) {
    autosave("cart removed");
    if (audio) SDL_PauseAudioDevice(audio, 1);
    while (menu_input() && running) {
        if (hb_same_game) {
            hb_cart_removed = 0;
            show_toast("カートリッジが挿し直されました。続きから遊べます");
            break;
        }
        if (m_down & HidNpadButton_A) {
            running = 0;
            break;
        }
        menu_backdrop();
        ui_round(240, 200, 800, 320, C_PANEL);
        ui_text(640, 230, 32, C_WARN, 1, "カートリッジが抜かれました");
        ui_text_wrap(280, 300, 720, 24, C_TEXT,
                     "ゲームを一時停止し、セーブデータとその時点の状態を SD カードに保存しました。\n"
                     "同じカートリッジを挿し直すと、そのまま続けられます。");
        ui_footer("A ゲームを終了する");
        SDL_RenderPresent(ren);
    }
    if (audio) {
        SDL_ClearQueuedAudio(audio);
        SDL_PauseAudioDevice(audio, 0);
    }
}

static void on_applet(AppletHookType hook, void *param) {
    (void)param;
    /* HOME ボタンやスリープでゲームから離れるとき、セーブと状態を残す */
    if (hook == AppletHookType_OnFocusState && appletGetFocusState() != AppletFocusState_InFocus) {
        if (audio) SDL_PauseAudioDevice(audio, 1);
        if (S.autosave_minutes || S.autosave_on_menu) autosave("focus lost");
        else sram_flush();
    } else if (hook == AppletHookType_OnFocusState && audio) {
        SDL_ClearQueuedAudio(audio);
        SDL_PauseAudioDevice(audio, 0);
    }
}

/* ------------------------------------------------------------ 終了 */
static void exit_game(void) {
    sram_flush();
    autosave("exit");
    hb_stop = 1;
    L.finished = 1;
    L.play_seconds = (int)(play_ms / 1000);
    L.cart_removed = hb_cart_removed;
    /* コアが自分でセーブファイルを書く場合 (melonDS など) は、ファイルの中身が変わったかで判断する */
    if (!L.save_changed && file_exists(L.save_path)) {
        char now_sha[65] = "";
        sha256_file(L.save_path, now_sha);
        if (strcmp(now_sha, L.save_sha256)) L.save_changed = 1;
    }
    if (L.save_changed && file_exists(L.save_path)) sha256_file(L.save_path, L.save_result_sha256);
    snprintf(L.states_changed, sizeof L.states_changed, "%s", states_changed);
    launch_write(LAUNCH_JSON, &L);
    char args[300];
    snprintf(args, sizeof args, "\"%s\"", L.launcher);
    envSetNextLoad(L.launcher, args);
}

/* ------------------------------------------------------------ メイン */
static void fatal(const char *msg) {
    rclan_log("fatal: %s", msg);
    while (menu_input()) {
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        ui_text(640, 300, 32, C_NG, 1, "起動できませんでした");
        ui_text_wrap(200, 370, 880, 24, C_TEXT, msg);
        ui_footer("A RetroCart LAN に戻る");
        SDL_RenderPresent(ren);
        if (m_down & HidNpadButton_A) break;
    }
    if (L.launcher[0]) envSetNextLoad(L.launcher, L.launcher);
}

int main(int argc, char **argv) {
    const char *launch_path = argc > 1 ? argv[1] : LAUNCH_JSON;
    socketInitializeDefault();
    plInitialize(PlServiceType_User);
    padConfigureInput(2, HidNpadStyleSet_NpadStandard);
    padInitialize(&pads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
    padInitialize(&pads[1], HidNpadIdType_No2);
    hidInitializeTouchScreen();
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    win = SDL_CreateWindow("RetroCart LAN", 0, 0, UI_W, UI_H, 0);
    /* 画面の書き換えを本体の表示 (60Hz) に合わせる。これでゲームの速さも決まる */
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    ui_init(ren);
    settings_load(&S);

    if (launch_read(launch_path, &L) != 0 || L.finished) {
        fatal("launch.json がありません。RetroCart LAN から起動してください。");
        goto out;
    }
    MAP = &S.maps[family_index(L.family)];
    snprintf(srv.host, sizeof srv.host, "%s", L.server_host);
    srv.port = L.server_port;
    snprintf(srv.token, sizeof srv.token, "%s", L.token);

    /* ROM の確認 (受け取った後に SD 上で壊れていないか) */
    char sha[65];
    if (sha256_file(L.rom_path, sha) != 0 || strcmp(sha, L.rom_sha256)) {
        fatal("ゲームのデータが壊れています。もう一度起動してください。");
        goto out;
    }

    retro_set_environment(environment);
    retro_set_video_refresh(video_refresh);
    retro_set_audio_sample(audio_sample);
    retro_set_audio_sample_batch(audio_batch);
    retro_set_input_poll(input_poll);
    retro_set_input_state(input_state);
    retro_init();
    retro_get_system_info(&sysinfo);
    struct retro_game_info gi = {L.rom_path, NULL, 0, NULL};
    /* DS の ROM は数百 MB あるので、メモリに読み込まずにファイルのまま渡す (melonDS はパスから読める) */
    if (!sysinfo.need_fullpath && strcmp(RCLAN_CORE_ID, "melonds")) {
        rom_data = read_file(L.rom_path, &rom_size);
        gi.data = rom_data;
        gi.size = rom_size;
    }
    if (!retro_load_game(&gi)) {
        retro_deinit();
        fatal("エミュレーターがゲームを読み込めませんでした。");
        goto out;
    }
    retro_get_system_av_info(&av);
    for (unsigned p = 0; p < 2; p++) retro_set_controller_port_device(p, RETRO_DEVICE_JOYPAD);
    sram_load();
    audio_open();
    rewind_init();
    rclan_log("start %s core=%s %s", L.platform, RCLAN_CORE_ID, sysinfo.library_version);

    /* 起動のしかた */
    if (L.start_mode == 1 && state_load("auto") == 0) show_toast("前回の続きから再開しました");
    if (L.start_mode == 2 && L.start_slot[0] && state_load(L.start_slot) == 0) show_toast("保存スロットから再開しました");

    AppletHookCookie cookie;
    appletHook(&cookie, on_applet, NULL);
    pthread_t hb;
    int hb_started = L.slot >= 0; /* ROM 一覧からの起動 (カートリッジ無し) では抜き差しを見ない */
    if (hb_started) pthread_create(&hb, NULL, heartbeat_thread, NULL);
    pthread_t push;
    int push_started = (rcl_chipgate_insert || rcl_ereader_insert) && pthread_create(&push, NULL, push_thread, NULL) == 0;

    uint64_t last_sram = now_ms(), last_auto = now_ms(), last_tick = now_ms();
    uint32_t prev_hot = 0, hot_used = 0;
    double frame_ms = 1000.0 / (av.timing.fps > 0 ? av.timing.fps : 60.0);
    uint64_t next_frame = now_ms();
    int slow_toggle = 0;

    while (running && appletMainLoop()) {
        held[0] = read_pad(0);
        touch_poll();
        held[1] = read_pad(1);
        uint32_t b = held[0];

        /* ---- ショートカット (既定は ZL+ZR を押しながら) */
        int hot = (b & S.hotkey) == S.hotkey;
        uint32_t pressed = b & ~prev_hot;
        if (hot) {
            hot_block = 1;
            if (pressed & S.hk_save) { do_quicksave(); hot_used = 1; }
            if (pressed & S.hk_load) { do_quickload(1); hot_used = 1; }
            if (pressed & S.hk_ff) { speed = speed > 1 ? 1 : S.ff_speed; hot_used = 1; show_toast(speed > 1 ? "早送り" : "通常の速さ"); }
            rewinding = (b & S.hk_rewind) && rw_buf;
            if (rewinding) hot_used = 1;
        } else {
            if (hot_block && !hot_used && (prev_hot & S.hotkey) == S.hotkey) overlay_menu();
            hot_block = 0;
            hot_used = 0;
            rewinding = 0;
        }
        prev_hot = b;

        if (hb_cart_removed) cart_removed_screen();
        ereader_watch();
        push_apply();
        if (!running) break;

        /* ---- 1 回の表示で何フレーム進めるか */
        int frames = speed >= 2 ? speed : 1;
        if (speed == 0) {
            slow_toggle ^= 1;
            frames = slow_toggle;
        }
        if (rewinding) {
            rewind_step();
            retro_run();
            abuf_n = 0;
        } else {
            for (int i = 0; i < frames; i++) {
                retro_run();
                if (rcl_chipgate_frame) rcl_chipgate_frame();
                frame_count++;
                rewind_push();
                if (i < frames - 1) abuf_n = 0; /* 早送り中は音を捨てる */
            }
            audio_flush();
        }

        uint64_t t = now_ms();
        if (!paused) play_ms += t - last_tick;
        last_tick = t;
        if (t - last_sram > 5000) { /* 通常セーブはこまめに SD へ */
            sram_flush();
            last_sram = t;
        }
        if (S.autosave_minutes && t - last_auto > (uint64_t)S.autosave_minutes * 60000) {
            autosave("interval");
            last_auto = t;
        }

        {
            draw_game();
            if (toast_until > t) {
                int w = ui_text_width(24, toast) + 40;
                ui_round(UI_W - w - 24, 24, w, 44, C_DIM);
                ui_text(UI_W - 44, 32, 24, C_TEXT, 2, "%s", toast);
            }
            if (rewinding) ui_text(40, 32, 24, C_WARN, 0, "◀◀ 巻き戻し中");
            if (speed > 1) ui_text(40, 32, 24, C_ACCENT, 0, "▶▶ x%d", speed);
            if (!hb_online && (frame_count / 120) % 2) ui_text(40, UI_H - 50, 18, C_WARN, 0, "サーバー未接続 (セーブは SD に保存しています)");
            SDL_RenderPresent(ren);
        }

        /* ---- 速さ: SDL_RenderPresent が表示の切り替わり (60Hz) まで待つので、1 周 = 1 表示フレーム。
           万一待たない環境 (表示の同期が効かない) では時計で 1 フレーム分待つ */
        uint64_t n = now_ms();
        if (n - next_frame < (uint64_t)(frame_ms * 0.6)) SDL_Delay((Uint32)(frame_ms - (double)(n - next_frame)));
        next_frame = now_ms();
    }
    exit_game();
    hb_stop = 1;
    push_stop = 1;
    if (hb_started) pthread_join(hb, NULL);
    if (push_started) pthread_join(push, NULL);
    appletUnhook(&cookie);
    retro_unload_game();
    retro_deinit();
out:
    free(rom_data);
    if (audio) SDL_CloseAudioDevice(audio);
    ui_quit();
    SDL_Quit();
    plExit();
    socketExit();
    return 0;
}
