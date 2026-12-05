#include "ui.h"
#include "logo_ndrt.h"
#include "icons12.h"
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <stdio.h>
#include <string.h>

#define SCR_W 480
#define SCR_H 272
#define BUF_W 512
#define WAVE_BARS 66

/* Tight, uniform surface grid (Excelerate flat dark radii) */
#define PAD_X       14
#define GAP          6
#define TOP_Y       34
#define LEFT_W     186
#define CONN_H      88
#define CURS_Y     (TOP_Y + CONN_H + GAP)
#define CURS_H     112
#define RIGHT_X    (PAD_X + LEFT_W + GAP)
#define RIGHT_W    (SCR_W - PAD_X - RIGHT_X)
#define RIGHT_H    (CONN_H + GAP + CURS_H)

#define RGBA(r, g, b, a) \
    ((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24))

/* Pure black canvas + flat borderless cards */
#define COL_BG        RGBA(0, 0, 0, 255)
#define COL_CARD      RGBA(19, 19, 20, 255)
#define COL_CHIP      RGBA(30, 30, 33, 255)
#define COL_WELL      RGBA(11, 11, 12, 255)
#define COL_WHITE     RGBA(250, 250, 250, 255)
#define COL_TEXT      RGBA(228, 228, 231, 255)
#define COL_MUTED     RGBA(144, 144, 152, 255)
#define COL_DIM       RGBA(92, 92, 100, 255)
#define COL_LIME      RGBA(187, 255, 0, 255)
#define COL_AMBER     RGBA(251, 191, 36, 255)
#define COL_RED       RGBA(248, 113, 113, 255)

/* Exact 1:1 Superwhisper overlay palette */
#define SW_BORDER     RGBA(58, 58, 62, 255)
#define SW_BG         RGBA(22, 22, 23, 255)
#define SW_FOOTER_BG  RGBA(13, 13, 14, 255)
#define SW_KEY_BG     RGBA(50, 50, 54, 255)
#define SW_DOT        RGBA(112, 112, 118, 255)
#define SW_ICON       RGBA(146, 146, 152, 255)
#define SW_LABEL      RGBA(130, 130, 136, 255)
#define SW_GLYPH      RGBA(88, 88, 92, 255)

/* Status config map (dot + Nucleo 12px outline icon + label) */
typedef enum {
    STATUS_OFFLINE = 0,
    STATUS_SYNCING,
    STATUS_LAN,
    STATUS_TUNNEL,
    STATUS_COUNT
} StatusKey;

typedef struct {
    const char *label;
    uint32_t dot_col;
    uint32_t icon_col;
    uint32_t tag_col;
    const uint8_t *icon;
} StatusEntry;

static const StatusEntry STATUS_CONFIG[STATUS_COUNT] = {
    [STATUS_OFFLINE] = { "OFFLINE", COL_RED,   COL_MUTED, COL_MUTED, ICON_OFFLINE },
    [STATUS_SYNCING] = { "SYNCING", COL_AMBER, COL_AMBER, COL_MUTED, ICON_LOADER  },
    [STATUS_LAN]     = { "LAN",     COL_LIME,  COL_TEXT,  COL_TEXT,  ICON_WIFI    },
    [STATUS_TUNNEL]  = { "TUNNEL",  COL_LIME,  COL_TEXT,  COL_TEXT,  ICON_CLOUD   },
};

static uint32_t backbuf[SCR_H][BUF_W] __attribute__((aligned(64)));
static uint32_t *vram_cpu[2];
static void *vram_disp[2];
static int current_buf = 0;

/* Fast interruptible ease-out state & scrolling waveform for Superwhisper overlay */
static float sw_raw = 0.0f;
static int sw_entering = 0;
static float wave_target[WAVE_BARS];
static float wave_cur[WAVE_BARS];
static float wave_env[WAVE_BARS];
static int wave_ready = 0;
static int wave_scroll_tick = 0;
static float held_mic_level = 0.0f;

/* Crisp 5x7 ASCII font (32..126) */
static const uint8_t font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5f,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7f,0x14,0x7f,0x14}, {0x24,0x2a,0x7f,0x2a,0x12}, {0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00}, {0x00,0x1c,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1c,0x00}, {0x14,0x08,0x3e,0x08,0x14}, {0x08,0x08,0x3e,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02}, {0x3e,0x51,0x49,0x45,0x3e}, {0x00,0x42,0x7f,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4b,0x31}, {0x18,0x14,0x12,0x7f,0x10},
    {0x27,0x45,0x45,0x45,0x39}, {0x3c,0x4a,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1e}, {0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00}, {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06}, {0x32,0x49,0x79,0x41,0x3e},
    {0x7e,0x11,0x11,0x11,0x7e}, {0x7f,0x49,0x49,0x49,0x36}, {0x3e,0x41,0x41,0x41,0x22},
    {0x7f,0x41,0x41,0x22,0x1c}, {0x7f,0x49,0x49,0x49,0x41}, {0x7f,0x09,0x09,0x09,0x01},
    {0x3e,0x41,0x49,0x49,0x7a}, {0x7f,0x08,0x08,0x08,0x7f}, {0x00,0x41,0x7f,0x41,0x00},
    {0x20,0x40,0x41,0x3f,0x01}, {0x7f,0x08,0x14,0x22,0x41}, {0x7f,0x40,0x40,0x40,0x40},
    {0x7f,0x02,0x0c,0x02,0x7f}, {0x7f,0x04,0x08,0x10,0x7f}, {0x3e,0x41,0x41,0x41,0x3e},
    {0x7f,0x09,0x09,0x09,0x06}, {0x3e,0x41,0x51,0x21,0x5e}, {0x7f,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7f,0x01,0x01}, {0x3f,0x40,0x40,0x40,0x3f},
    {0x1f,0x20,0x40,0x20,0x1f}, {0x3f,0x40,0x38,0x40,0x3f}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7f,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7f,0x00}, {0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40}, {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78},
    {0x7f,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20}, {0x38,0x44,0x44,0x48,0x7f},
    {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7e,0x09,0x01,0x02}, {0x0c,0x52,0x52,0x52,0x3e},
    {0x7f,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7d,0x40,0x00}, {0x20,0x40,0x44,0x3d,0x00},
    {0x7f,0x10,0x28,0x44,0x00}, {0x00,0x41,0x7f,0x40,0x00}, {0x7c,0x04,0x18,0x04,0x78},
    {0x7c,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38}, {0x7c,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7c}, {0x7c,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3f,0x44,0x40,0x20}, {0x3c,0x40,0x40,0x20,0x7c}, {0x1c,0x20,0x40,0x20,0x1c},
    {0x3c,0x40,0x30,0x40,0x3c}, {0x44,0x28,0x10,0x28,0x44}, {0x0c,0x50,0x50,0x50,0x3c},
    {0x44,0x64,0x54,0x4c,0x44}, {0x00,0x08,0x36,0x41,0x00}, {0x00,0x00,0x7f,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00}, {0x10,0x08,0x08,0x10,0x08},
};

static inline void put_px(int x, int y, uint32_t col)
{
    if ((unsigned)x < SCR_W && (unsigned)y < SCR_H)
        backbuf[y][x] = col;
}

static inline void blend_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H || a == 0)
        return;
    if (a == 255) {
        backbuf[y][x] = RGBA(r, g, b, 255);
        return;
    }
    uint32_t dst = backbuf[y][x];
    uint32_t dr = dst & 0xff;
    uint32_t dg = (dst >> 8) & 0xff;
    uint32_t db = (dst >> 16) & 0xff;
    uint32_t inv = 255u - a;
    backbuf[y][x] = RGBA((r * a + dr * inv) / 255u,
                         (g * a + dg * inv) / 255u,
                         (b * a + db * inv) / 255u, 255);
}

static inline void blend_col(int x, int y, uint32_t col, uint8_t alpha)
{
    blend_px(x, y, (uint8_t)(col & 0xff), (uint8_t)((col >> 8) & 0xff),
             (uint8_t)((col >> 16) & 0xff), alpha);
}

static void fill_rect(int x, int y, int w, int h, uint32_t col)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCR_W) w = SCR_W - x;
    if (y + h > SCR_H) h = SCR_H - y;
    for (int row = y; row < y + h; ++row) {
        uint32_t *line = &backbuf[row][x];
        for (int i = 0; i < w; ++i)
            line[i] = col;
    }
}

/* Pure integer rounded rectangle (zero libm, smooth corners) */
static void fill_round_rect(int x, int y, int w, int h, int r, uint32_t col, uint8_t alpha)
{
    if (w <= 0 || h <= 0 || alpha == 0)
        return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    uint8_t cr = (uint8_t)(col & 0xff);
    uint8_t cg = (uint8_t)((col >> 8) & 0xff);
    uint8_t cb = (uint8_t)((col >> 16) & 0xff);
    int r2 = r * r;

    for (int py = 0; py < h; ++py) {
        int dy = 0;
        if (py < r) dy = r - py - 1;
        else if (py >= h - r) dy = py - (h - r);

        int inset = 0;
        if (dy > 0) {
            int rem = r2 - dy * dy;
            int dx = r;
            while (dx > 0 && dx * dx > rem)
                dx--;
            inset = r - dx;
        }
        int sx = x + inset;
        int ex = x + w - inset;
        int sy = y + py;
        if (sy < 0 || sy >= SCR_H) continue;
        if (sx < 0) sx = 0;
        if (ex > SCR_W) ex = SCR_W;
        if (alpha == 255) {
            uint32_t *line = &backbuf[sy][sx];
            for (int px = sx; px < ex; ++px)
                *line++ = col;
        } else {
            for (int px = sx; px < ex; ++px)
                blend_px(px, sy, cr, cg, cb, alpha);
        }
    }
}

static void draw_circle_filled(int cx, int cy, int r, uint32_t col)
{
    for (int dy = -r; dy <= r; ++dy) {
        for (int dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy * dy <= r * r)
                put_px(cx + dx, cy + dy, col);
        }
    }
}

static void draw_icon12(int x, int y, const uint8_t *mask, uint32_t col, uint8_t alpha)
{
    if (!mask || alpha == 0)
        return;
    uint8_t cr = (uint8_t)(col & 0xff);
    uint8_t cg = (uint8_t)((col >> 8) & 0xff);
    uint8_t cb = (uint8_t)((col >> 16) & 0xff);
    for (int row = 0; row < ICON12_SIZE; ++row) {
        const uint8_t *src = &mask[row * ICON12_SIZE];
        for (int ci = 0; ci < ICON12_SIZE; ++ci) {
            uint8_t m = src[ci];
            if (!m) continue;
            uint8_t a = (alpha == 255) ? m : (uint8_t)((m * alpha) / 255u);
            if (a)
                blend_px(x + ci, y + row, cr, cg, cb, a);
        }
    }
}

static void draw_text_alpha(int x, int y, const char *text, int max_chars, uint32_t col, uint8_t alpha)
{
    int cx = x;
    for (int i = 0; text[i] && i < max_chars; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < 32 || c > 126) c = '?';
        const uint8_t *glyph = font5x7[c - 32];
        for (int ci = 0; ci < 5; ++ci) {
            uint8_t bits = glyph[ci];
            for (int row = 0; row < 7; ++row) {
                if (bits & (1u << row)) {
                    if (alpha == 255)
                        put_px(cx + ci, y + row, col);
                    else
                        blend_col(cx + ci, y + row, col, alpha);
                }
            }
        }
        cx += 6;
    }
}

static void draw_text(int x, int y, const char *text, uint32_t col)
{
    draw_text_alpha(x, y, text, 128, col, 255);
}

static void draw_text_len(int x, int y, const char *text, int max_chars, uint32_t col)
{
    draw_text_alpha(x, y, text, max_chars, col, 255);
}

static int text_width(const char *text)
{
    int len = (int)strlen(text);
    return len > 0 ? len * 6 - 1 : 0;
}

static void format_truncated(char *out, size_t out_size, const char *src, int max_chars)
{
    if (!src || !src[0]) {
        snprintf(out, out_size, "---");
        return;
    }
    int len = (int)strlen(src);
    if (len <= max_chars) {
        snprintf(out, out_size, "%s", src);
    } else if (max_chars > 3) {
        snprintf(out, out_size, "%.*s...", max_chars - 3, src);
    } else {
        snprintf(out, out_size, "%.*s", max_chars, src);
    }
}

static void draw_logo(int x, int y)
{
    for (int row = 0; row < NDRT_LOGO_H; ++row) {
        for (int col = 0; col < NDRT_LOGO_W; ++col) {
            uint8_t a = ndrt_logo_alpha[row * NDRT_LOGO_W + col];
            if (a)
                blend_px(x + col, y + row, 255, 255, 255, a);
        }
    }
}

static void draw_keycap(int x, int y, int w, int h, int radius, const char *label,
                        uint32_t bg, uint32_t fg, uint8_t alpha)
{
    fill_round_rect(x, y, w, h, radius, bg, alpha);
    int tw = text_width(label);
    draw_text_alpha(x + (w - tw) / 2, y + (h - 7) / 2, label, 16, fg, alpha);
}

static void draw_icon_keycap(int x, int y, int w, int h, int radius, const uint8_t *icon,
                             uint32_t bg, uint32_t fg, uint8_t alpha)
{
    fill_round_rect(x, y, w, h, radius, bg, alpha);
    draw_icon12(x + (w - ICON12_SIZE) / 2, y + (h - ICON12_SIZE) / 2, icon, fg, alpha);
}

static void draw_control_row(int x, int y, const char *prefix, const char *text_key,
                             const uint8_t *icon, const char *desc, int active, int accent_mode)
{
    uint32_t cap_bg = active ? (accent_mode ? COL_LIME : COL_WHITE) : COL_CHIP;
    uint32_t cap_fg = active ? COL_BG : (accent_mode ? COL_LIME : COL_TEXT);
    uint32_t desc_fg = active ? (accent_mode ? COL_LIME : COL_WHITE) : COL_MUTED;
    int cap_w = 48, cap_h = 17;

    if (icon && prefix && prefix[0]) {
        /* Prefix (e.g. "L+", "R+") + 12px outline icon optically centered */
        fill_round_rect(x, y, cap_w, cap_h, 4, cap_bg, 255);
        int pw = text_width(prefix);
        int total = pw + 3 + ICON12_SIZE;
        int sx = x + (cap_w - total) / 2;
        draw_text_alpha(sx, y + 5, prefix, 4, cap_fg, 255);
        draw_icon12(sx + pw + 3, y + (cap_h - ICON12_SIZE) / 2, icon, cap_fg, 255);
    } else if (icon) {
        draw_icon_keycap(x, y, cap_w, cap_h, 4, icon, cap_bg, cap_fg, 255);
    } else {
        draw_keycap(x, y, cap_w, cap_h, 4, text_key, cap_bg, cap_fg, 255);
    }
    draw_text_len(x + 58, y + 5, desc, 30, desc_fg);
}

/* Superwhisper row: [△]  Superwhisper  [mic] <mode name> */
static void draw_superwhisper_row(int x, int y, const char *sw_mode, int active)
{
    uint32_t cap_bg = active ? COL_WHITE : COL_CHIP;
    uint32_t cap_fg = active ? COL_BG : COL_TEXT;
    uint32_t desc_fg = active ? COL_WHITE : COL_MUTED;
    uint32_t mode_fg = active ? COL_TEXT : COL_DIM;

    draw_icon_keycap(x, y, 48, 17, 4, ICON_TRIANGLE, cap_bg, cap_fg, 255);
    draw_text(x + 58, y + 5, "Superwhisper", desc_fg);

    int mic_x = x + 58 + text_width("Superwhisper") + 7;
    draw_icon12(mic_x, y + 2, ICON_MIC, mode_fg, 255);

    char mode_buf[18];
    const char *raw = (sw_mode && sw_mode[0]) ? sw_mode : "Default";
    format_truncated(mode_buf, sizeof(mode_buf), raw, 13);
    draw_text_len(mic_x + 15, y + 5, mode_buf, 13, mode_fg);
}

static void dim_screen(uint8_t alpha)
{
    if (alpha == 0) return;
    uint32_t keep = 255u - alpha;
    for (int y = 0; y < SCR_H; ++y) {
        uint32_t *line = backbuf[y];
        for (int x = 0; x < SCR_W; ++x) {
            uint32_t p = line[x];
            uint32_t r = ((p & 0xff) * keep) >> 8;
            uint32_t g = (((p >> 8) & 0xff) * keep) >> 8;
            uint32_t b = (((p >> 16) & 0xff) * keep) >> 8;
            line[x] = RGBA(r, g, b, 255);
        }
    }
}

static void init_wave_envelope(void)
{
    if (wave_ready) return;
    for (int i = 0; i < WAVE_BARS; ++i) {
        wave_env[i] = 1.0f; /* flat: bars keep full height edge to edge while scrolling */
        wave_target[i] = 0.0f;
        wave_cur[i] = 0.0f;
    }
    wave_ready = 1;
}

static float ease_out_quint(float t)
{
    float inv = 1.0f - t;
    float inv2 = inv * inv;
    return 1.0f - inv2 * inv2 * inv;
}

static float sw_eased_progress(void)
{
    if (sw_raw <= 0.0f) return 0.0f;
    if (sw_raw >= 1.0f) return 1.0f;
    if (sw_entering)
        return ease_out_quint(sw_raw);
    return 1.0f - ease_out_quint(1.0f - sw_raw);
}

static void update_superwhisper_anim(const UiState *state)
{
    init_wave_envelope();

    if (state->mic_recording) {
        sw_entering = 1;
        sw_raw += 1.0f / 9.0f;
        if (sw_raw > 1.0f) sw_raw = 1.0f;
    } else {
        sw_entering = 0;
        sw_raw -= 1.0f / 6.5f;
        if (sw_raw < 0.0f) sw_raw = 0.0f;
    }

    if (state->mic_sample_fresh) {
        float sample = (float)state->mic_sample / 100.0f;
        if (sample < 0.04f) sample = 0.0f;
        held_mic_level = sample;
    } else if (!state->mic_recording) {
        held_mic_level *= 0.65f;
    }

    wave_scroll_tick++;
    if (state->mic_sample_fresh || (wave_scroll_tick & 1) == 0) {
        for (int i = 0; i < WAVE_BARS - 1; ++i)
            wave_target[i] = wave_target[i + 1];
        float v = state->mic_recording ? held_mic_level : 0.0f;
        if (v > 0.03f) {
            int phase = (int)(state->frame & 15u);
            int tri = phase < 8 ? phase : (16 - phase);
            float mod = 0.76f + 0.04f * (float)tri;
            v *= mod;
            if (v > 1.0f) v = 1.0f;
        }
        wave_target[WAVE_BARS - 1] = v;
    }

    for (int i = 0; i < WAVE_BARS; ++i) {
        float tgt = wave_target[i] * wave_env[i];
        float rate = (tgt > wave_cur[i]) ? 0.48f : 0.24f;
        wave_cur[i] += (tgt - wave_cur[i]) * rate;
    }
}

static void draw_superwhisper_overlay(const UiState *state)
{
    float p = sw_eased_progress();
    if (p <= 0.01f)
        return;

    uint8_t alpha = (uint8_t)(p * 255.0f);
    dim_screen((uint8_t)(p * 204.0f));

    float scale = 0.95f + 0.05f * p;
    int card_w = (int)(396.0f * scale);
    int card_h = (int)(124.0f * scale);
    int offset_y = (int)((1.0f - p) * 6.0f);
    int cx = SCR_W / 2;
    int cy = SCR_H / 2 + offset_y;
    int x0 = cx - card_w / 2;
    int y0 = cy - card_h / 2;
    int outer_r = (int)(20.0f * scale);

    fill_round_rect(x0 - 1, y0 - 1, card_w + 2, card_h + 2, outer_r + 1, SW_BORDER, alpha);
    fill_round_rect(x0, y0, card_w, card_h, outer_r, SW_BG, alpha);

    if (p < 0.25f)
        return;

    /* Top-right: Cancel [O] */
    int top_rx = x0 + card_w - 13;
    draw_icon_keycap(top_rx - 20, y0 + 10, 20, 16, 4, ICON_CIRCLE, SW_KEY_BG, SW_ICON, alpha);
    draw_text_alpha(top_rx - 26 - text_width("Cancel"), y0 + 14, "Cancel", 6, SW_GLYPH, alpha);

    /* Mirrored vertical waveform bars across the upper zone */
    int pitch = 5;
    int total_w = (WAVE_BARS - 1) * pitch + 2;
    int wx0 = cx - total_w / 2;
    int wave_cy = y0 + (int)(card_h * 0.36f);
    int max_half = (int)(25.0f * scale);

    const int fade_bars = 8; /* outermost bars fade out in opacity (height untouched) */
    for (int i = 0; i < WAVE_BARS; ++i) {
        int bx = wx0 + i * pitch;
        float amp = wave_cur[i];
        if (amp < 0.0f) amp = 0.0f;
        if (amp > 1.0f) amp = 1.0f;
        int edge = i < WAVE_BARS - 1 - i ? i : WAVE_BARS - 1 - i;
        float f = edge < fade_bars ? (float)(edge + 1) / (float)(fade_bars + 1) : 1.0f;
        uint8_t bar_alpha = (uint8_t)((float)alpha * f * f * (3.0f - 2.0f * f));
        int half_h = (int)(amp * (float)max_half + 0.5f);
        if (half_h <= 1) {
            blend_col(bx, wave_cy, SW_DOT, bar_alpha);
            blend_col(bx + 1, wave_cy, SW_DOT, bar_alpha);
            blend_col(bx, wave_cy + 1, SW_DOT, bar_alpha);
            blend_col(bx + 1, wave_cy + 1, SW_DOT, bar_alpha);
        } else {
            uint8_t lum = (uint8_t)(175.0f + 80.0f * amp);
            uint32_t bar_col = RGBA(lum, lum, lum, 255);
            int top = wave_cy - half_h;
            int bot = wave_cy + half_h;
            for (int py = top; py <= bot; ++py) {
                uint8_t a = (py == top || py == bot) ? (uint8_t)(bar_alpha * 185 / 255) : bar_alpha;
                blend_col(bx, py, bar_col, a);
                blend_col(bx + 1, py, bar_col, a);
            }
        }
    }

    /* Concentric darker inset footer pill */
    int pad = 7;
    int foot_h = 30;
    int foot_x = x0 + pad;
    int foot_y = y0 + card_h - pad - foot_h;
    int foot_w = card_w - pad * 2;
    int inner_r = outer_r - pad;
    if (inner_r < 6) inner_r = 6;
    fill_round_rect(foot_x, foot_y, foot_w, foot_h, inner_r, SW_FOOTER_BG, alpha);

    /* Left inside inset bar: [▲] <Superwhisper mode name> */
    int row_mid = foot_y + foot_h / 2;
    draw_icon12(foot_x + 11, row_mid - 6, ICON_TRIANGLE_FILL, SW_ICON, alpha);

    char mode_buf[26];
    const char *raw_mode = (state->sw_mode && state->sw_mode[0]) ? state->sw_mode : "Superwhisper";
    format_truncated(mode_buf, sizeof(mode_buf), raw_mode, 22);
    draw_text_alpha(foot_x + 31, row_mid - 3, mode_buf, 23, SW_ICON, alpha);

    /* Right inside inset bar: Send [△] */
    int rx = foot_x + foot_w - 10;
    int cap_y = row_mid - 8;
    draw_icon_keycap(rx - 22, cap_y, 22, 17, 5, ICON_TRIANGLE, SW_KEY_BG, COL_WHITE, alpha);
    draw_text_alpha(rx - 28 - text_width("Send"), row_mid - 3, "Send", 4, SW_LABEL, alpha);
}

/* Box blur (running sums) of one channel-interleaved line; radius r, n pixels, stride in pixels */
static void blur_line(uint32_t *px, int n, int stride, int r)
{
    static uint32_t line[SCR_W > SCR_H ? SCR_W : SCR_H];
    for (int i = 0; i < n; ++i)
        line[i] = px[i * stride];
    unsigned s0 = 0, s1 = 0, s2 = 0;
    int win = 2 * r + 1;
    for (int k = -r; k <= r; ++k) {
        uint32_t p = line[k < 0 ? 0 : (k >= n ? n - 1 : k)];
        s0 += p & 0xff; s1 += (p >> 8) & 0xff; s2 += (p >> 16) & 0xff;
    }
    for (int i = 0; i < n; ++i) {
        px[i * stride] = RGBA(s0 / win, s1 / win, s2 / win, 255);
        int out = i - r, in = i + r + 1;
        uint32_t po = line[out < 0 ? 0 : out];
        uint32_t pi = line[in >= n ? n - 1 : in];
        s0 += (pi & 0xff) - (po & 0xff);
        s1 += ((pi >> 8) & 0xff) - ((po >> 8) & 0xff);
        s2 += ((pi >> 16) & 0xff) - ((po >> 16) & 0xff);
    }
}

/* Minimal lock: blurred + dimmed UI snapshot, centered lock glyph, one quiet line */
static uint32_t lock_bg[SCR_H][SCR_W];
static int lock_bg_valid = 0;
static float lock_p = 0.0f; /* spring position 0 (hidden) .. 1 (shown) */
static float lock_v = 0.0f;

static void draw_lock_overlay(const UiState *state)
{
    /* Critically damped spring (no bounce), interruptible mid-flight: retargeting keeps velocity.
       Enter settles in ~300 ms, exit faster (~200 ms) so unlocking feels instant. */
    float target = state->locked ? 1.0f : 0.0f;
    float omega = 6.2831853f / (state->locked ? 0.30f : 0.20f);
    const float dt = 1.0f / 120.0f; /* 2 substeps per 60 Hz frame */
    for (int step = 0; step < 2; ++step) {
        lock_v += (omega * omega * (target - lock_p) - 2.0f * omega * lock_v) * dt;
        lock_p += lock_v * dt;
    }
    if (lock_p < 0.0f) { lock_p = 0.0f; lock_v = 0.0f; }
    if (lock_p > 1.0f) { lock_p = 1.0f; lock_v = 0.0f; }
    float dist = target - lock_p;
    if (dist < 0.0f) dist = -dist;
    if (dist < 0.002f && lock_v < 0.01f && lock_v > -0.01f) { lock_p = target; lock_v = 0.0f; }
    if (lock_p <= 0.0f) {
        lock_bg_valid = 0;
        return;
    }
    if (!lock_bg_valid) {
        /* Snapshot once (controls are frozen while locked), blur 2x, darken */
        for (int y = 0; y < SCR_H; ++y)
            memcpy(lock_bg[y], backbuf[y], sizeof(lock_bg[y]));
        for (int pass = 0; pass < 2; ++pass) {
            for (int y = 0; y < SCR_H; ++y)
                blur_line(lock_bg[y], SCR_W, 1, 5);
            for (int x = 0; x < SCR_W; ++x)
                blur_line(&lock_bg[0][x], SCR_H, SCR_W, 5);
        }
        for (int y = 0; y < SCR_H; ++y)
            for (int x = 0; x < SCR_W; ++x) {
                uint32_t p = lock_bg[y][x];
                lock_bg[y][x] = RGBA(((p & 0xff) * 90) >> 8, (((p >> 8) & 0xff) * 90) >> 8,
                                     (((p >> 16) & 0xff) * 90) >> 8, 255);
            }
        lock_bg_valid = 1;
    }

    float p = lock_p;
    uint32_t k = (uint32_t)(p * 256.0f);
    for (int y = 0; y < SCR_H; ++y) {
        uint32_t *dst = backbuf[y];
        const uint32_t *src = lock_bg[y];
        for (int x = 0; x < SCR_W; ++x) {
            uint32_t d = dst[x], b = src[x];
            uint32_t r = ((d & 0xff) * (256 - k) + (b & 0xff) * k) >> 8;
            uint32_t g = (((d >> 8) & 0xff) * (256 - k) + ((b >> 8) & 0xff) * k) >> 8;
            uint32_t bl = (((d >> 16) & 0xff) * (256 - k) + ((b >> 16) & 0xff) * k) >> 8;
            dst[x] = RGBA(r, g, bl, 255);
        }
    }

    /* Content rides the same spring: background leads, icon follows, text trails slightly on enter */
    float pi_ = (p - 0.10f) / 0.90f;
    float pt = state->locked ? (p - 0.25f) / 0.75f : pi_;
    if (pi_ < 0.0f) pi_ = 0.0f;
    if (pt < 0.0f) pt = 0.0f;
    int icon_y = SCR_H / 2 - 14 + (int)((1.0f - pi_) * 5.0f + 0.5f);
    int text_y = SCR_H / 2 + 6 + (int)((1.0f - pt) * 5.0f + 0.5f);
    draw_icon12((SCR_W - ICON12_SIZE) / 2, icon_y, ICON_LOCK, COL_MUTED, (uint8_t)(pi_ * 255.0f));
    const char *sub = "Slide open to unlock";
    draw_text_alpha((SCR_W - text_width(sub)) / 2, text_y, sub, 32, COL_MUTED, (uint8_t)(pt * 255.0f));
}

/* Activity spinner: 8 anti-aliased dots on a ring, brightness trail stepping clockwise (~0.7 s/turn) */
static void draw_spinner(int x, int y, uint32_t col, unsigned int clock_ms)
{
    static const float ux[8] = {0.0f, 0.7071f, 1.0f, 0.7071f, 0.0f, -0.7071f, -1.0f, -0.7071f};
    static const float uy[8] = {-1.0f, -0.7071f, 0.0f, 0.7071f, 1.0f, 0.7071f, 0.0f, -0.7071f};
    uint8_t cr = (uint8_t)(col & 0xff), cg = (uint8_t)((col >> 8) & 0xff), cb = (uint8_t)((col >> 16) & 0xff);
    int head = (int)((clock_ms / 90u) & 7u);
    float cx = (float)x + 5.5f, cy = (float)y + 5.5f;
    for (int k = 0; k < 8; ++k) {
        int age = (head - k + 8) & 7; /* 0 = leading dot */
        float bright = 1.0f - (float)age * 0.11f;
        float dx0 = cx + ux[k] * 4.3f, dy0 = cy + uy[k] * 4.3f;
        for (int py = (int)dy0 - 2; py <= (int)dy0 + 2; ++py)
            for (int px = (int)dx0 - 2; px <= (int)dx0 + 2; ++px) {
                float ddx = (float)px + 0.5f - dx0, ddy = (float)py + 0.5f - dy0;
                float d2 = ddx * ddx + ddy * ddy;
                float cov = 1.6f - d2 * 0.9f; /* ~1.3 px soft dot */
                if (cov <= 0.0f) continue;
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = (uint8_t)(cov * bright * 255.0f);
                if (a) blend_px(px, py, cr, cg, cb, a);
            }
    }
}

static StatusKey resolve_status_key(const UiState *state)
{
    if (state->conn == UI_CONNECTED) {
        if (state->active_route && strcmp(state->active_route, "LAN") == 0)
            return STATUS_LAN;
        return STATUS_TUNNEL;
    }
    if (state->conn == UI_CONNECTING)
        return STATUS_SYNCING;
    return STATUS_OFFLINE;
}

void ui_init(void)
{
    uintptr_t edram = (uintptr_t)sceGeEdramGetAddr();
    vram_disp[0] = (void *)edram;
    vram_disp[1] = (void *)(edram + BUF_W * SCR_H * 4);
    vram_cpu[0] = (uint32_t *)(edram | 0x40000000u);
    vram_cpu[1] = (uint32_t *)((edram + BUF_W * SCR_H * 4) | 0x40000000u);
    memset(vram_cpu[0], 0, sizeof(backbuf));
    memset(vram_cpu[1], 0, sizeof(backbuf));
    current_buf = 0;
    sceDisplaySetMode(0, SCR_W, SCR_H);
    sceDisplayWaitVblankStart();
    sceDisplaySetFrameBuf(vram_disp[0], BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888,
                          PSP_DISPLAY_SETBUF_IMMEDIATE);
}

void ui_render(const UiState *state)
{
    update_superwhisper_anim(state);

    /* Pure #000000 black canvas */
    fill_rect(0, 0, SCR_W, SCR_H, COL_BG);

    /* === TOP HEADER ROW (direct on black) === */
    draw_logo(PAD_X, 12);
    draw_text(PAD_X + NDRT_LOGO_W + 8, 14, "LAB 01", COL_DIM);

    /* Right status indicator from STATUS_CONFIG map: ● [icon12] LABEL */
    const StatusEntry *st = &STATUS_CONFIG[resolve_status_key(state)];
    int tw = text_width(st->label);
    int tx = SCR_W - PAD_X - tw;
    int icon_x = tx - 5 - ICON12_SIZE;
    int dot_x = icon_x - 8;
    int pulse = state->conn == UI_CONNECTED || ((state->frame / 18) & 1) == 0;
    draw_circle_filled(dot_x, 17, pulse ? 3 : 2, st->dot_col);
    if (st->icon == ICON_LOADER)
        draw_spinner(icon_x, 11, st->icon_col, state->clock_ms);
    else
        draw_icon12(icon_x, 11, st->icon, st->icon_col, 255);
    draw_text(tx, 14, st->label, st->tag_col);

    /* === TOP-LEFT CARD: CONNECTION (--radius-surface: 2px) === */
    fill_round_rect(PAD_X, TOP_Y, LEFT_W, CONN_H, 2, COL_CARD, 255);

    draw_text(PAD_X + 12, TOP_Y + 10, "Connection", COL_DIM);
    draw_keycap(PAD_X + LEFT_W - 12 - 44, TOP_Y + 7, 44, 13, 4, state->route_mode, COL_CHIP, COL_MUTED, 255);

    char wifi_line[34];
    if (state->privacy) {
        /* Fixed-length asterisks hide the endpoint (never the real text): safe for screen recordings */
        /* Keep only the tunnel subdomain (e.g. "psp."); registrable domain + TLD become fixed asterisks.
           IP addresses (LAN) are masked entirely. */
        char masked[40] = "************";
        const char *ep = state->endpoint ? state->endpoint : "";
        const char *dot = strchr(ep, '.');
        int has_alpha = 0;
        for (const char *c = ep; *c; ++c)
            if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')) has_alpha = 1;
        if (has_alpha && dot && dot - ep > 0 && dot - ep <= 16)
            snprintf(masked, sizeof(masked), "%.*s.************", (int)(dot - ep), ep);
        draw_text(PAD_X + 12, TOP_Y + 29, masked, COL_WHITE);
        snprintf(wifi_line, sizeof(wifi_line), "%d - %s", state->wifi_profile,
                 state->wifi_name && state->wifi_name[0] ? state->wifi_name : "None");
        draw_icon12(PAD_X + 12, TOP_Y + 43, ICON_WIFI, COL_MUTED, 255);
        draw_text_len(PAD_X + 29, TOP_Y + 45, wifi_line, 24, COL_MUTED);
    } else {
        draw_text_len(PAD_X + 12, TOP_Y + 29,
                      state->endpoint && state->endpoint[0] ? state->endpoint : "---",
                      27, COL_WHITE);
        snprintf(wifi_line, sizeof(wifi_line), "%d - %s", state->wifi_profile,
                 state->wifi_name && state->wifi_name[0] ? state->wifi_name : "None");
        draw_icon12(PAD_X + 12, TOP_Y + 43, ICON_WIFI, COL_MUTED, 255);
        draw_text_len(PAD_X + 29, TOP_Y + 45, wifi_line, 24, COL_MUTED);
    }

    if (state->status_line && state->status_line[0]) {
        uint32_t scol = state->conn == UI_DISCONNECTED ? COL_RED : COL_DIM;
        draw_text_len(PAD_X + 12, TOP_Y + 67, state->status_line, 27, scol);
    }

    /* === BOTTOM-LEFT CARD: CURSOR / JOYSTICK (equal 6px gap) === */
    fill_round_rect(PAD_X, CURS_Y, LEFT_W, CURS_H, 2, COL_CARD, 255);

    draw_text(PAD_X + 12, CURS_Y + 10, "Cursor", COL_DIM);
    if (state->precision) {
        const char *plbl = "Precise";
        int pw = text_width(plbl);
        int px = PAD_X + LEFT_W - 12 - pw;
        draw_circle_filled(px - 7, CURS_Y + 13, 2, COL_LIME);
        draw_text(px, CURS_Y + 10, plbl, COL_WHITE);
    } else {
        const char *nlbl = "Normal";
        int nw = text_width(nlbl);
        draw_text(PAD_X + LEFT_W - 12 - nw, CURS_Y + 10, nlbl, COL_MUTED);
    }

    /* Analog joystick well */
    int scx = PAD_X + 46;
    int scy = CURS_Y + 66;
    int sr = 28;
    draw_circle_filled(scx, scy, sr, COL_WELL);
    put_px(scx, scy, COL_DIM);
    int dx = ((int)state->lx - 128) * (sr - 6) / 128;
    int dy = ((int)state->ly - 128) * (sr - 6) / 128;
    int moving = (dx * dx + dy * dy) > 9;
    draw_circle_filled(scx + dx, scy + dy, moving ? 4 : 3, moving ? COL_LIME : COL_TEXT);

    int info_x = PAD_X + 86;
    draw_text(info_x, CURS_Y + 46, "Joystick", COL_TEXT);
    draw_text(info_x, CURS_Y + 62, "Hold L: Scroll", COL_DIM);
    draw_text(info_x, CURS_Y + 78, "Hold SEL: Fine", COL_DIM);

    /* === RIGHT CARD: CONTROLS (equal 6px gap) === */
    unsigned int b = state->buttons;
    int l_held = (state->conn == UI_CONNECTED) && ((b & PSP_CTRL_LTRIGGER) != 0);
    int r_held = (state->conn == UI_CONNECTED) && ((b & PSP_CTRL_RTRIGGER) != 0);
    fill_round_rect(RIGHT_X, TOP_Y, RIGHT_W, RIGHT_H, 2, COL_CARD, 255);

    int rx_in = RIGHT_X + 12;
    if (l_held && r_held) {
        draw_circle_filled(rx_in + 3, TOP_Y + 13, 3, COL_LIME);
        draw_text(rx_in + 11, TOP_Y + 10, "L+R  Select Words", COL_WHITE);
    } else if (l_held) {
        draw_circle_filled(rx_in + 3, TOP_Y + 13, 3, COL_LIME);
        draw_text(rx_in + 11, TOP_Y + 10, "L  Back / Take", COL_WHITE);
    } else if (r_held) {
        draw_circle_filled(rx_in + 3, TOP_Y + 13, 3, COL_LIME);
        draw_text(rx_in + 11, TOP_Y + 10, "R  Forward / Put", COL_WHITE);
    } else {
        draw_text(rx_in, TOP_Y + 10, "Controls", COL_DIM);
        const char *hint = "Hold L / R";
        draw_text(RIGHT_X + RIGHT_W - 12 - text_width(hint), TOP_Y + 10, hint, COL_DIM);
    }

    /* L and R layers mirror row by row: same key, L = back / take, R = forward / put */
    int row0 = TOP_Y + 31;
    if (l_held && r_held) {
        draw_control_row(rx_in, row0 + 0 * 24,  NULL, NULL,  ICON_ARROWS_X, "Select Words (Sh+Opt)", (b & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) != 0, 1);
        draw_control_row(rx_in, row0 + 1 * 24,  NULL, NULL,  ICON_ARROWS_Y, "Select to Start / End",  (b & (PSP_CTRL_UP | PSP_CTRL_DOWN)) != 0, 1);
        draw_control_row(rx_in, row0 + 2 * 24,  NULL, NULL,  ICON_CROSS,    "Select All (Cmd + A)",  (b & PSP_CTRL_CROSS) != 0, 1);
        draw_control_row(rx_in, row0 + 3 * 24,  NULL, NULL,  ICON_CIRCLE,   "Esc",                   (b & PSP_CTRL_CIRCLE) != 0, 1);
    } else if (l_held) {
        draw_control_row(rx_in, row0 + 0 * 24,  "L+", NULL,  ICON_SQUARE,   "Undo (Cmd + Z)",        (b & PSP_CTRL_SQUARE) != 0, 1);
        draw_control_row(rx_in, row0 + 1 * 24,  "L+", NULL,  ICON_CIRCLE,   "Copy (Cmd + C)",        (b & PSP_CTRL_CIRCLE) != 0, 1);
        draw_control_row(rx_in, row0 + 2 * 24,  "L+", NULL,  ICON_CROSS,    "Cut (Cmd + X)",         (b & PSP_CTRL_CROSS) != 0, 1);
        draw_control_row(rx_in, row0 + 3 * 24,  "L+", NULL,  ICON_DPAD,     "Word / Doc Jump",       (b & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) != 0, 1);
        draw_control_row(rx_in, row0 + 4 * 24,  NULL, "L+ST",  NULL,        "Cmd + Enter",           (b & PSP_CTRL_START) != 0, 1);
        draw_control_row(rx_in, row0 + 5 * 24,  NULL, "L+SEL", NULL,        "Close Window (Cmd+W)",  (b & PSP_CTRL_SELECT) != 0, 1);
        draw_control_row(rx_in, row0 + 6 * 24,  NULL, "Stick", NULL,        "Scroll",                0, 1);
    } else if (r_held) {
        draw_control_row(rx_in, row0 + 0 * 24,  "R+", NULL,  ICON_SQUARE,   "Redo (Sh+Cmd+Z)",       (b & PSP_CTRL_SQUARE) != 0, 1);
        draw_control_row(rx_in, row0 + 1 * 24,  "R+", NULL,  ICON_CIRCLE,   "Paste (Cmd + V)",       (b & PSP_CTRL_CIRCLE) != 0, 1);
        draw_control_row(rx_in, row0 + 2 * 24,  "R+", NULL,  ICON_CROSS,    "Shift-Click (Extend)",  (b & PSP_CTRL_CROSS) != 0, 1);
        draw_control_row(rx_in, row0 + 3 * 24,  "R+", NULL,  ICON_ARROWS_X, "Select Chars (Shift)",  (b & (PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) != 0, 1);
        draw_control_row(rx_in, row0 + 4 * 24,  "R+", NULL,  ICON_ARROWS_Y, "Select Lines (Shift)",  (b & (PSP_CTRL_UP | PSP_CTRL_DOWN)) != 0, 1);
        draw_control_row(rx_in, row0 + 5 * 24,  NULL, "R+ST",  NULL,        "Shift + Enter",         (b & PSP_CTRL_START) != 0, 1);
        draw_control_row(rx_in, row0 + 6 * 24,  NULL, "L + R", NULL,        "All / Esc / Words",     0, 1);
    } else {
        draw_control_row(rx_in, row0 + 0 * 24,  NULL, NULL,    ICON_CROSS,  "Left Click / Drag",     (b & PSP_CTRL_CROSS) != 0, 0);
        draw_control_row(rx_in, row0 + 1 * 24,  NULL, NULL,    ICON_CIRCLE, "Right Click",           (b & PSP_CTRL_CIRCLE) != 0, 0);
        draw_control_row(rx_in, row0 + 2 * 24,  NULL, NULL,    ICON_SQUARE, "Backspace (hold: words)", (b & PSP_CTRL_SQUARE) != 0, 0);
        draw_superwhisper_row(rx_in, row0 + 3 * 24, state->sw_mode,         (b & PSP_CTRL_TRIANGLE) != 0);
        draw_control_row(rx_in, row0 + 4 * 24,  NULL, "2x L/R", NULL,       "Desktops / Hold: Layers", (b & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER)) != 0, 0);
        draw_control_row(rx_in, row0 + 5 * 24,  NULL, NULL,    ICON_DPAD,   "Arrows (move cursor)",  (b & (PSP_CTRL_UP | PSP_CTRL_DOWN | PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) != 0, 0);
        draw_control_row(rx_in, row0 + 6 * 24,  NULL, "ST/SEL", NULL,       "Return | Space",        (b & (PSP_CTRL_START | PSP_CTRL_SELECT)) != 0, 0);
    }

    /* === CLEAN FOOTER ON PURE BLACK (y:253) === */
    if (state->conn == UI_DISCONNECTED) {
        draw_icon12(PAD_X, 250, ICON_CROSS, COL_WHITE, 255);
        draw_text(PAD_X + 16, 253, "Retry", COL_WHITE);
        draw_icon12(PAD_X + 68, 250, ICON_ARROW_LEFT, COL_MUTED, 255);
        draw_icon12(PAD_X + 82, 250, ICON_ARROW_RIGHT, COL_MUTED, 255);
        draw_text(PAD_X + 98, 253, "Switch Wi-Fi", COL_MUTED);
        const char *rm = "R: Route mode";
        draw_text(SCR_W - PAD_X - text_width(rm), 253, rm, COL_MUTED);
    } else if (state->conn == UI_CONNECTING) {
        draw_text(PAD_X, 253, "Establishing secure connection...", COL_DIM);
    } else {
        draw_text(PAD_X, 253, "L: Undo Copy Cut  |  R: Redo Paste", COL_DIM);
        const char *ex = "HOME: Exit";
        draw_text(SCR_W - PAD_X - text_width(ex), 253, ex, COL_DIM);
    }

    /* === OVERLAYS === */
    draw_superwhisper_overlay(state);
    draw_lock_overlay(state);

    /* Present cleanly on VBlank */
    int next = current_buf ^ 1;
    memcpy(vram_cpu[next], backbuf, sizeof(backbuf));
    sceDisplaySetFrameBuf(vram_disp[next], BUF_W, PSP_DISPLAY_PIXEL_FORMAT_8888,
                          PSP_DISPLAY_SETBUF_NEXTFRAME);
    current_buf = next;
}
