#include "ui.h"

#include <SDL2/SDL_ttf.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#ifdef __SWITCH__
#include <switch.h>
#endif

const Color C_BG = {24, 26, 32, 255}, C_PANEL = {40, 44, 54, 255}, C_PANEL2 = {56, 62, 76, 255},
            C_TEXT = {240, 240, 245, 255}, C_SUB = {160, 166, 180, 255}, C_ACCENT = {0, 190, 220, 255},
            C_OK = {90, 210, 120, 255}, C_WARN = {250, 190, 60, 255}, C_NG = {240, 90, 90, 255},
            C_DIM = {0, 0, 0, 170};

static SDL_Renderer *R;
static const int SIZES[4] = {18, 24, 32, 44};
static TTF_Font *F[4];

/* 文字列のテクスチャを使い回す (毎フレーム作り直さない) */
#define CACHE 192
typedef struct {
    char s[200];
    int size;
    uint32_t color;
    SDL_Texture *t;
    int w, h;
    uint32_t used;
} Entry;
static Entry cache[CACHE];
static uint32_t tick;

SDL_Renderer *ui_renderer(void) { return R; }

int ui_init(SDL_Renderer *r) {
    R = r;
    if (TTF_Init() != 0) return -1;
#ifdef __SWITCH__
    PlFontData font;
    if (R_FAILED(plGetSharedFontByType(&font, PlSharedFontType_Standard))) return -1;
    for (int i = 0; i < 4; i++) F[i] = TTF_OpenFontRW(SDL_RWFromMem(font.address, font.size), 1, SIZES[i]);
#else
    const char *p = getenv("RCLAN_FONT");
    for (int i = 0; i < 4; i++) F[i] = TTF_OpenFont(p ? p : "font.ttf", SIZES[i]);
#endif
    SDL_SetRenderDrawBlendMode(R, SDL_BLENDMODE_BLEND);
    return F[0] ? 0 : -1;
}

void ui_quit(void) {
    for (int i = 0; i < CACHE; i++)
        if (cache[i].t) SDL_DestroyTexture(cache[i].t);
    memset(cache, 0, sizeof cache);
    for (int i = 0; i < 4; i++)
        if (F[i]) TTF_CloseFont(F[i]);
    TTF_Quit();
}

static int fidx(int size) {
    for (int i = 0; i < 4; i++)
        if (size <= SIZES[i]) return i;
    return 3;
}

static Entry *get(const char *s, int size, Color c) {
    uint32_t col = (uint32_t)c.r << 24 | c.g << 16 | c.b << 8 | c.a;
    Entry *victim = &cache[0];
    tick++;
    for (int i = 0; i < CACHE; i++) {
        Entry *e = &cache[i];
        if (e->t && e->size == size && e->color == col && !strcmp(e->s, s)) {
            e->used = tick;
            return e;
        }
        if (e->used < victim->used) victim = e;
    }
    TTF_Font *f = F[fidx(size)];
    if (!f) return NULL;
    SDL_Surface *sf = TTF_RenderUTF8_Blended(f, s, (SDL_Color){c.r, c.g, c.b, c.a});
    if (!sf) return NULL;
    if (victim->t) SDL_DestroyTexture(victim->t);
    victim->t = SDL_CreateTextureFromSurface(R, sf);
    victim->w = sf->w;
    victim->h = sf->h;
    SDL_FreeSurface(sf);
    snprintf(victim->s, sizeof victim->s, "%s", s);
    victim->size = size;
    victim->color = col;
    victim->used = tick;
    return victim;
}

int ui_text(int x, int y, int size, Color c, int align, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (!buf[0]) return 0;
    Entry *e = get(buf, size, c);
    if (!e) return 0;
    SDL_Rect d = {align == 1 ? x - e->w / 2 : align == 2 ? x - e->w : x, y, e->w, e->h};
    SDL_RenderCopy(R, e->t, NULL, &d);
    return e->w;
}

int ui_text_width(int size, const char *s) {
    int w = 0, h = 0;
    TTF_Font *f = F[fidx(size)];
    if (f) TTF_SizeUTF8(f, s, &w, &h);
    return w;
}

int ui_text_wrap(int x, int y, int w, int size, Color c, const char *s) {
    char line[512];
    int y0 = y, lh = size + size / 3;
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t n = 0, best = 0;
        /* UTF-8 の 1 文字ずつ伸ばして、幅に収まる所まで */
        while (s[n] && s + n != nl) {
            size_t k = 1;
            while ((s[n + k] & 0xC0) == 0x80) k++;
            if (n + k >= sizeof line) break;
            memcpy(line, s, n + k);
            line[n + k] = 0;
            if (ui_text_width(size, line) > w && best) break;
            n += k;
            best = n;
        }
        memcpy(line, s, best);
        line[best] = 0;
        ui_text(x, y, size, c, 0, "%s", line);
        y += lh;
        s += best;
        if (s == nl) s++;
        if (!best && *s && s != nl) s++;
    }
    return y - y0;
}

void ui_rect(int x, int y, int w, int h, Color c) {
    SDL_SetRenderDrawColor(R, c.r, c.g, c.b, c.a);
    SDL_Rect r = {x, y, w, h};
    SDL_RenderFillRect(R, &r);
}

void ui_round(int x, int y, int w, int h, Color c) {
    /* 角を 1 段だけ落とした四角 (十分それらしく見える) */
    ui_rect(x + 4, y, w - 8, h, c);
    ui_rect(x, y + 4, w, h - 8, c);
    ui_rect(x + 2, y + 1, w - 4, h - 2, c);
    ui_rect(x + 1, y + 2, w - 2, h - 4, c);
}

void ui_bar(int x, int y, int w, int h, float p, Color fg) {
    if (p < 0) p = 0;
    if (p > 1) p = 1;
    ui_round(x, y, w, h, C_PANEL2);
    if (p > 0) ui_round(x, y, (int)(w * p) < 8 ? 8 : (int)(w * p), h, fg);
}

void ui_footer(const char *s) {
    ui_rect(0, UI_H - 56, UI_W, 56, C_PANEL);
    ui_text(UI_W - 32, UI_H - 44, 24, C_SUB, 2, "%s", s);
}

int ui_keyboard(const char *guide, const char *initial, int numeric, char *out, size_t outsz) {
#ifdef __SWITCH__
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return 0;
    if (numeric) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetType(&kbd, SwkbdType_NumPad);
    } else {
        swkbdConfigMakePresetDefault(&kbd);
    }
    swkbdConfigSetGuideText(&kbd, guide);
    if (initial) swkbdConfigSetInitialText(&kbd, initial);
    swkbdConfigSetStringLenMax(&kbd, outsz - 1);
    Result rc = swkbdShow(&kbd, out, outsz);
    swkbdClose(&kbd);
    return R_SUCCEEDED(rc) && out[0];
#else
    (void)guide; (void)numeric;
    snprintf(out, outsz, "%s", initial ? initial : "");
    return out[0] != 0;
#endif
}

/* ------------------------------------------------------------ 画像 (パッケージ画像など) */
#include <SDL2/SDL_image.h>

#define IMG_CACHE 16
static struct {
    char path[300];
    SDL_Texture *t;
    int w, h, failed;
    uint32_t used;
} imgs[IMG_CACHE];

void ui_image_forget(const char *path) {
    for (int i = 0; i < IMG_CACHE; i++)
        if (imgs[i].path[0] && !strcmp(imgs[i].path, path)) {
            if (imgs[i].t) SDL_DestroyTexture(imgs[i].t);
            memset(&imgs[i], 0, sizeof imgs[i]);
        }
}

int ui_image(const char *path, int x, int y, int w, int h) {
    int slot = -1, victim = 0;
    tick++;
    for (int i = 0; i < IMG_CACHE; i++) {
        if (imgs[i].path[0] && !strcmp(imgs[i].path, path)) {
            slot = i;
            break;
        }
        if (imgs[i].used < imgs[victim].used) victim = i;
    }
    if (slot < 0) {
        slot = victim;
        if (imgs[slot].t) SDL_DestroyTexture(imgs[slot].t);
        memset(&imgs[slot], 0, sizeof imgs[slot]);
        snprintf(imgs[slot].path, sizeof imgs[slot].path, "%s", path);
        SDL_Surface *s = IMG_Load(path);
        if (s) {
            imgs[slot].t = SDL_CreateTextureFromSurface(R, s);
            imgs[slot].w = s->w;
            imgs[slot].h = s->h;
            SDL_FreeSurface(s);
        }
        imgs[slot].failed = imgs[slot].t == NULL;
    }
    imgs[slot].used = tick;
    if (imgs[slot].failed || !imgs[slot].h) return 0;
    double k = (double)w / imgs[slot].w < (double)h / imgs[slot].h ? (double)w / imgs[slot].w : (double)h / imgs[slot].h;
    SDL_Rect d = {0, 0, (int)(imgs[slot].w * k), (int)(imgs[slot].h * k)};
    d.x = x + (w - d.w) / 2;
    d.y = y + (h - d.h) / 2;
    SDL_RenderCopy(R, imgs[slot].t, NULL, &d);
    return 1;
}
