/* SDL2 + 本体の共有フォント (日本語) で文字と四角を描く。ランチャーと再生用 NRO で共通。 */
#pragma once
#include <SDL2/SDL.h>
#include <stdint.h>

#define UI_W 1280
#define UI_H 720

typedef struct { uint8_t r, g, b, a; } Color;

extern const Color C_BG, C_PANEL, C_PANEL2, C_TEXT, C_SUB, C_ACCENT, C_OK, C_WARN, C_NG, C_DIM;

int ui_init(SDL_Renderer *r);
void ui_quit(void);
SDL_Renderer *ui_renderer(void);
/* size は 18 / 24 / 32 / 44 のどれか。align: 0 左, 1 中央, 2 右。戻り値は描いた幅 */
int ui_text(int x, int y, int size, Color c, int align, const char *fmt, ...);
int ui_text_width(int size, const char *s);
/* 幅 w で折り返して描く。戻り値は使った高さ */
int ui_text_wrap(int x, int y, int w, int size, Color c, const char *s);
void ui_rect(int x, int y, int w, int h, Color c);
void ui_round(int x, int y, int w, int h, Color c);
void ui_bar(int x, int y, int w, int h, float progress, Color fg);
/* 下の帯にボタンの説明を出す。例: "A 起動  X 再読み込み" */
void ui_footer(const char *s);
/* ソフトウェアキーボード。成功で 1 */
int ui_keyboard(const char *guide, const char *initial, int numeric, char *out, size_t outsz);
/* PNG / JPEG を枠 (x, y, w, h) に縦横比を保って描く。読めなければ 0 を返す (テクスチャは使い回す) */
int ui_image(const char *path, int x, int y, int w, int h);
void ui_image_forget(const char *path);
