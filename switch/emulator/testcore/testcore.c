/*
 * RetroCart LAN テスト用 libretro コア (自作。市販ソフトは使わない)
 * 再生用 NRO の動作確認用: 色の帯が動き、押したボタンが光り、A で音が鳴る。
 * START でセーブ (SRAM の回数を 1 増やす)、ステートセーブ・巻き戻しにも対応する。
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "../../../third_party/libretro.h"

#define W 240
#define H 160
static uint16_t fbuf[W * H];
static retro_video_refresh_t video;
static retro_audio_sample_batch_t audio_batch;
static retro_input_poll_t input_poll;
static retro_input_state_t input_state;
static retro_environment_t env;

static struct {
    uint32_t frame;
    int32_t x, y;
    float phase;
} st;
static uint8_t sram[0x2000];

void retro_set_environment(retro_environment_t cb) { env = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state = cb; }
void retro_init(void) {}
void retro_deinit(void) {}
unsigned retro_api_version(void) { return RETRO_API_VERSION; }
void retro_set_controller_port_device(unsigned p, unsigned d) { (void)p; (void)d; }

void retro_get_system_info(struct retro_system_info *i) {
    memset(i, 0, sizeof *i);
    i->library_name = "RCLAN TestCore";
    i->library_version = "1.0";
    i->valid_extensions = "gba|gb|gbc|nes|sfc|md|pce|bin";
    i->need_fullpath = false;
}

void retro_get_system_av_info(struct retro_system_av_info *i) {
    memset(i, 0, sizeof *i);
    i->timing.fps = 60.0;
    i->timing.sample_rate = 32768.0;
    i->geometry.base_width = i->geometry.max_width = W;
    i->geometry.base_height = i->geometry.max_height = H;
    i->geometry.aspect_ratio = 3.0f / 2.0f;
}

void retro_reset(void) { memset(&st, 0, sizeof st); }

static void rect(int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            if (i >= 0 && j >= 0 && i < W && j < H) fbuf[j * W + i] = c;
}

void retro_run(void) {
    input_poll();
    static uint16_t prev;
    uint16_t b = 0;
    for (int i = 0; i < 16; i++)
        if (input_state(0, RETRO_DEVICE_JOYPAD, 0, i)) b |= 1 << i;
    if (b & (1 << RETRO_DEVICE_ID_JOYPAD_LEFT)) st.x--;
    if (b & (1 << RETRO_DEVICE_ID_JOYPAD_RIGHT)) st.x++;
    if (b & (1 << RETRO_DEVICE_ID_JOYPAD_UP)) st.y--;
    if (b & (1 << RETRO_DEVICE_ID_JOYPAD_DOWN)) st.y++;
    if ((b & ~prev) & (1 << RETRO_DEVICE_ID_JOYPAD_START)) sram[0]++; /* ゲーム内セーブの代わり */
    prev = b;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) fbuf[y * W + x] = (uint16_t)((((x + st.frame) / 30) % 8) * 0x0841 * 3);
    for (int i = 0; i < 16; i++) rect(8 + i * 14, 140, 12, 12, (b & (1 << i)) ? 0xFFE0 : 0x4208);
    rect(110 + st.x, 70 + st.y, 20, 20, 0xF800);
    for (int i = 0; i < sram[0] % 32; i++) rect(8 + i * 7, 8, 5, 5, 0x07E0);
    video(fbuf, W, H, W * 2);
    int16_t a[546 * 2];
    int frames = 546;
    for (int i = 0; i < frames; i++) {
        int16_t v = (b & (1 << RETRO_DEVICE_ID_JOYPAD_A)) ? (int16_t)(sinf(st.phase) * 6000) : 0;
        st.phase += 2 * 3.14159f * 440 / 32768;
        if (st.phase > 6.2832f) st.phase -= 6.2832f;
        a[i * 2] = a[i * 2 + 1] = v;
    }
    audio_batch(a, frames);
    st.frame++;
}

bool retro_load_game(const struct retro_game_info *g) {
    enum retro_pixel_format f = RETRO_PIXEL_FORMAT_RGB565;
    env(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &f);
    (void)g;
    return true;
}
bool retro_load_game_special(unsigned t, const struct retro_game_info *g, size_t n) { (void)t; (void)g; (void)n; return false; }
void retro_unload_game(void) {}
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
size_t retro_serialize_size(void) { return sizeof st + sizeof sram; }
bool retro_serialize(void *d, size_t n) {
    if (n < retro_serialize_size()) return false;
    memcpy(d, &st, sizeof st);
    memcpy((uint8_t *)d + sizeof st, sram, sizeof sram);
    return true;
}
bool retro_unserialize(const void *d, size_t n) {
    if (n < retro_serialize_size()) return false;
    memcpy(&st, d, sizeof st);
    memcpy(sram, (const uint8_t *)d + sizeof st, sizeof sram);
    return true;
}
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned i, bool e, const char *c) { (void)i; (void)e; (void)c; }
void *retro_get_memory_data(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? sram : NULL; }
size_t retro_get_memory_size(unsigned id) { return id == RETRO_MEMORY_SAVE_RAM ? sizeof sram : 0; }
