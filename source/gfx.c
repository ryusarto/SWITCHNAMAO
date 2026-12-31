#include "gfx.h"

#include <switch.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static Framebuffer g_fb;
static uint32_t *g_fb_buf = NULL;
static uint32_t g_fb_stride_px = GFX_W;
static bool g_fb_inited = false;

static PlFontData g_sys_font;
static stbtt_fontinfo g_font_info;
static bool g_font_ok = false;

// Simple LRU-like glyph cache for fast smooth 720p rendering
#define GLYPH_CACHE_SIZE 512

typedef struct {
    uint32_t codepoint;
    int px_size;
    int w, h;
    int xoff, yoff;
    int advance;
    unsigned char *bitmap;
    bool used;
} CachedGlyph;

static CachedGlyph g_glyph_cache[GLYPH_CACHE_SIZE];
static int g_glyph_evict = 0;

static inline uint32_t blend_pixel(uint32_t dst, uint32_t src, uint8_t alpha) {
    if (alpha == 0) return dst;
    if (alpha == 255) return (src | 0xFF000000U);
    uint32_t sr = src & 0xFF;
    uint32_t sg = (src >> 8) & 0xFF;
    uint32_t sb = (src >> 16) & 0xFF;
    uint32_t dr = dst & 0xFF;
    uint32_t dg = (dst >> 8) & 0xFF;
    uint32_t db = (dst >> 16) & 0xFF;
    uint32_t inv = 255 - alpha;
    uint32_t r = (sr * alpha + dr * inv) / 255;
    uint32_t g = (sg * alpha + dg * inv) / 255;
    uint32_t b = (sb * alpha + db * inv) / 255;
    return 0xFF000000U | (b << 16) | (g << 8) | r;
}

static inline void put_px(int x, int y, uint32_t color) {
    if (!g_fb_buf || x < 0 || y < 0 || x >= GFX_W || y >= GFX_H) return;
    uint8_t a = (uint8_t)(color >> 24);
    uint32_t *p = &g_fb_buf[y * g_fb_stride_px + x];
    *p = blend_pixel(*p, color, a);
}

bool gfx_init(void) {
    NWindow *win = nwindowGetDefault();
    if (R_FAILED(framebufferCreate(&g_fb, win, GFX_W, GFX_H, PIXEL_FORMAT_RGBA_8888, 2))) {
        return false;
    }
    if (R_FAILED(framebufferMakeLinear(&g_fb))) {
        framebufferClose(&g_fb);
        return false;
    }
    g_fb_inited = true;

    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        if (R_SUCCEEDED(plGetSharedFontByType(&g_sys_font, PlSharedFontType_Standard))) {
            if (stbtt_InitFont(&g_font_info, (const unsigned char *)g_sys_font.address, 0)) {
                g_font_ok = true;
            }
        }
    }
    memset(g_glyph_cache, 0, sizeof(g_glyph_cache));
    return true;
}

void gfx_exit(void) {
    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        if (g_glyph_cache[i].bitmap) {
            stbtt_FreeBitmap(g_glyph_cache[i].bitmap, NULL);
            g_glyph_cache[i].bitmap = NULL;
        }
    }
    plExit();
    if (g_fb_inited) {
        framebufferClose(&g_fb);
        g_fb_inited = false;
    }
}

void gfx_begin_frame(void) {
    u32 stride = 0;
    g_fb_buf = (uint32_t *)framebufferBegin(&g_fb, &stride);
    g_fb_stride_px = stride / sizeof(uint32_t);
}

void gfx_end_frame(void) {
    framebufferEnd(&g_fb);
    g_fb_buf = NULL;
}

void gfx_clear(uint32_t color) {
    if (!g_fb_buf) return;
    uint32_t solid = color | 0xFF000000U;
    for (int y = 0; y < GFX_H; y++) {
        uint32_t *row = &g_fb_buf[y * g_fb_stride_px];
        for (int x = 0; x < GFX_W; x++) {
            row[x] = solid;
        }
    }
}

void gfx_rect(int x, int y, int w, int h, uint32_t color) {
    if (!g_fb_buf || w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > GFX_W) ? GFX_W : (x + w);
    int y1 = (y + h > GFX_H) ? GFX_H : (y + h);
    uint8_t a = (uint8_t)(color >> 24);
    if (a == 255) {
        uint32_t solid = color | 0xFF000000U;
        for (int py = y0; py < y1; py++) {
            uint32_t *row = &g_fb_buf[py * g_fb_stride_px];
            for (int px = x0; px < x1; px++) {
                row[px] = solid;
            }
        }
    } else if (a > 0) {
        for (int py = y0; py < y1; py++) {
            uint32_t *row = &g_fb_buf[py * g_fb_stride_px];
            for (int px = x0; px < x1; px++) {
                row[px] = blend_pixel(row[px], color, a);
            }
        }
    }
}

void gfx_hline(int x, int y, int w, uint32_t color) {
    gfx_rect(x, y, w, 1, color);
}

void gfx_vline(int x, int y, int h, uint32_t color) {
    gfx_rect(x, y, 1, h, color);
}

void gfx_rounded_rect(int x, int y, int w, int h, int radius, uint32_t color) {
    if (w <= 0 || h <= 0) return;
    if (radius <= 0) {
        gfx_rect(x, y, w, h, color);
        return;
    }
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;

    // Middle vertical band
    gfx_rect(x, y + radius, w, h - 2 * radius, color);
    // Top and bottom center strips
    gfx_rect(x + radius, y, w - 2 * radius, radius, color);
    gfx_rect(x + radius, y + h - radius, w - 2 * radius, radius, color);

    // 4 rounded corners
    int r2 = radius * radius;
    for (int dy = 0; dy < radius; dy++) {
        for (int dx = 0; dx < radius; dx++) {
            int cx = radius - 1 - dx;
            int cy = radius - 1 - dy;
            if (cx * cx + cy * cy <= r2) {
                put_px(x + dx, y + dy, color);
                put_px(x + w - 1 - dx, y + dy, color);
                put_px(x + dx, y + h - 1 - dy, color);
                put_px(x + w - 1 - dx, y + h - 1 - dy, color);
            }
        }
    }
}

void gfx_rounded_rect_outline(int x, int y, int w, int h, int radius, int thickness, uint32_t color) {
    if (w <= 0 || h <= 0 || thickness <= 0) return;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;

    gfx_rect(x + radius, y, w - 2 * radius, thickness, color);
    gfx_rect(x + radius, y + h - thickness, w - 2 * radius, thickness, color);
    gfx_rect(x, y + radius, thickness, h - 2 * radius, color);
    gfx_rect(x + w - thickness, y + radius, thickness, h - 2 * radius, color);

    int outer_r2 = radius * radius;
    int inner_r = radius - thickness;
    int inner_r2 = inner_r > 0 ? inner_r * inner_r : 0;
    for (int dy = 0; dy < radius; dy++) {
        for (int dx = 0; dx < radius; dx++) {
            int cx = radius - 1 - dx;
            int cy = radius - 1 - dy;
            int d2 = cx * cx + cy * cy;
            if (d2 <= outer_r2 && d2 >= inner_r2) {
                put_px(x + dx, y + dy, color);
                put_px(x + w - 1 - dx, y + dy, color);
                put_px(x + dx, y + h - 1 - dy, color);
                put_px(x + w - 1 - dx, y + h - 1 - dy, color);
            }
        }
    }
}

void gfx_circle(int cx, int cy, int r, uint32_t color) {
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) {
                put_px(cx + dx, cy + dy, color);
            }
        }
    }
}

bool gfx_image_load_mem(GfxImage *img, const unsigned char *data, int len) {
    if (!img || !data || len <= 0) return false;
    int ch = 0;
    img->pixels = stbi_load_from_memory(data, len, &img->w, &img->h, &ch, 4);
    return img->pixels != NULL;
}

void gfx_image_free(GfxImage *img) {
    if (!img) return;
    if (img->pixels) {
        stbi_image_free(img->pixels);
        img->pixels = NULL;
    }
    img->w = img->h = 0;
}

void gfx_draw_image_scaled_circle(const GfxImage *img, int dx, int dy, int size) {
    if (!img || !img->pixels || size <= 0) return;
    float r = size * 0.5f;
    float r2 = r * r;
    for (int y = 0; y < size; y++) {
        float cy = (y + 0.5f) - r;
        int sy = (y * img->h) / size;
        for (int x = 0; x < size; x++) {
            float cx = (x + 0.5f) - r;
            if (cx * cx + cy * cy > r2) continue;
            int sx = (x * img->w) / size;
            const unsigned char *p = &img->pixels[(sy * img->w + sx) * 4];
            put_px(dx + x, dy + y, gfx_rgba(p[0], p[1], p[2], p[3]));
        }
    }
}

void gfx_icon_folder(int x, int y, int size, uint32_t color) {
    int tab_w = (size * 42) / 100;
    int tab_h = (size * 20) / 100;
    gfx_rounded_rect(x, y + 2, tab_w, tab_h + 4, 3, color);
    gfx_rounded_rect(x, y + tab_h + 1, size, size - tab_h - 3, 4, color);
}

void gfx_icon_file(int x, int y, int size, uint32_t color, bool is_archive) {
    int w = (size * 78) / 100;
    int h = size;
    int ox = x + (size - w) / 2;
    gfx_rounded_rect_outline(ox, y, w, h, 3, 2, color);
    if (is_archive) {
        // Zipper stripe down center
        int zx = ox + w / 2 - 2;
        for (int zy = y + 4; zy < y + h - 4; zy += 4) {
            gfx_rect(zx + ((zy / 4) % 2 ? 2 : 0), zy, 3, 2, color);
        }
    } else {
        // Folded corner hint + text lines
        gfx_rect(ox + 4, y + h / 2 - 2, w - 8, 2, color);
        gfx_rect(ox + 4, y + h / 2 + 3, w - 10, 2, color);
    }
}

void gfx_icon_download(int x, int y, int size, uint32_t color) {
    int cx = x + size / 2;
    // Vertical shaft
    gfx_rect(cx - 1, y + 2, 2, size - 7, color);
    // Arrow head
    for (int i = 0; i < 4; i++) {
        gfx_rect(cx - 1 - i, y + size - 6 - i, 2 + 2 * i, 1, color);
    }
    // Tray bottom
    gfx_rect(x + 2, y + size - 3, size - 4, 2, color);
    gfx_rect(x + 2, y + size - 6, 2, 3, color);
    gfx_rect(x + size - 4, y + size - 6, 2, 3, color);
}

void gfx_icon_refresh(int x, int y, int size, uint32_t color) {
    int r = size / 2;
    gfx_rounded_rect_outline(x + 2, y + 2, size - 4, size - 4, r - 2, 2, color);
    gfx_rect(x + size - 5, y + 3, 4, 4, color);
}

void gfx_icon_drive_triangle(int x, int y, int size) {
    // Simplified iconic 3-color Google Drive triangle
    uint32_t c_blue   = gfx_rgb(66, 133, 244);
    uint32_t c_yellow = gfx_rgb(251, 188, 4);
    uint32_t c_green  = gfx_rgb(52, 168, 83);
    int h = size;
    for (int row = 0; row < h; row++) {
        int half = (row * (size / 2)) / h;
        int cx = x + size / 2;
        if (row > (h * 68) / 100) {
            // Bottom blue bar
            gfx_rect(cx - half, y + row, half * 2, 1, c_blue);
        } else {
            // Left green leg, right yellow leg
            int thick = size / 4;
            gfx_rect(cx - half, y + row, thick, 1, c_green);
            gfx_rect(cx + half - thick, y + row, thick, 1, c_yellow);
        }
    }
}

void gfx_icon_dropbox_box(int x, int y, int size, uint32_t color) {
    // Iconic Dropbox diamond grid
    int s = size / 4;
    int cx = x + size / 2;
    int cy = y + size / 2;
    // Draw 4 small diamonds
    const int ox[4] = { -s, s, -s, s };
    const int oy[4] = { -s, -s, 0, 0 };
    for (int k = 0; k < 4; k++) {
        int dcx = cx + ox[k];
        int dcy = cy + oy[k];
        for (int dy = -s + 1; dy < s; dy++) {
            int span = s - abs(dy);
            gfx_rect(dcx - span, dcy + dy, span * 2, 1, color);
        }
    }
    // Bottom center diamond
    for (int dy = -s + 2; dy < s - 1; dy++) {
        int span = (s - 1) - abs(dy);
        gfx_rect(cx - span, cy + s + dy, span * 2, 1, color);
    }
}

// UTF-8 decoder
static uint32_t next_utf8(const char **s) {
    const unsigned char *p = (const unsigned char *)(*s);
    if (!p || !*p) return 0;
    uint32_t cp = 0;
    if (p[0] < 0x80) {
        cp = p[0];
        *s += 1;
    } else if ((p[0] & 0xE0) == 0xC0 && p[1]) {
        cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
        *s += 2;
    } else if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) {
        cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        *s += 3;
    } else if ((p[0] & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
        cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
        *s += 4;
    } else {
        cp = '?';
        *s += 1;
    }
    return cp;
}

static CachedGlyph *get_glyph(uint32_t cp, int px_size) {
    for (int i = 0; i < GLYPH_CACHE_SIZE; i++) {
        if (g_glyph_cache[i].used && g_glyph_cache[i].codepoint == cp && g_glyph_cache[i].px_size == px_size) {
            return &g_glyph_cache[i];
        }
    }
    CachedGlyph *slot = &g_glyph_cache[g_glyph_evict];
    g_glyph_evict = (g_glyph_evict + 1) % GLYPH_CACHE_SIZE;
    if (slot->bitmap) {
        stbtt_FreeBitmap(slot->bitmap, NULL);
        slot->bitmap = NULL;
    }

    float scale = stbtt_ScaleForPixelHeight(&g_font_info, (float)px_size);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&g_font_info, (int)cp, &adv, &lsb);

    slot->codepoint = cp;
    slot->px_size = px_size;
    slot->advance = (int)(adv * scale + 0.5f);
    slot->bitmap = stbtt_GetCodepointBitmap(&g_font_info, 0, scale, (int)cp, &slot->w, &slot->h, &slot->xoff, &slot->yoff);
    slot->used = true;
    return slot;
}

int gfx_text_width(const char *utf8, float pixel_height) {
    if (!g_font_ok || !utf8) return 0;
    int px_size = (int)(pixel_height + 0.5f);
    int w = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = next_utf8(&p);
        CachedGlyph *g = get_glyph(cp, px_size);
        w += g->advance;
    }
    return w;
}

static void draw_text_internal(int x, int y, int max_w, float pixel_height, uint32_t color, const char *utf8) {
    if (!g_font_ok || !g_fb_buf || !utf8) return;
    int px_size = (int)(pixel_height + 0.5f);
    float scale = stbtt_ScaleForPixelHeight(&g_font_info, (float)px_size);
    int ascent = 0, descent = 0, lineGap = 0;
    stbtt_GetFontVMetrics(&g_font_info, &ascent, &descent, &lineGap);
    int baseline = y + (int)(ascent * scale + 0.5f);

    int pen_x = x;
    int ellipsis_w = (max_w > 0) ? gfx_text_width("...", pixel_height) : 0;
    const char *p = utf8;

    while (*p) {
        const char *before = p;
        uint32_t cp = next_utf8(&p);
        CachedGlyph *g = get_glyph(cp, px_size);

        if (max_w > 0 && (pen_x - x + g->advance) > (max_w - ellipsis_w) && *p != '\0') {
            // Draw "..." and stop
            const char *dots = "...";
            while (*dots) {
                uint32_t dcp = next_utf8(&dots);
                CachedGlyph *dg = get_glyph(dcp, px_size);
                if (dg->bitmap) {
                    for (int gy = 0; gy < dg->h; gy++) {
                        int py = baseline + dg->yoff + gy;
                        if (py < 0 || py >= GFX_H) continue;
                        uint32_t *row = &g_fb_buf[py * g_fb_stride_px];
                        for (int gx = 0; gx < dg->w; gx++) {
                            int px = pen_x + dg->xoff + gx;
                            if (px < 0 || px >= GFX_W) continue;
                            uint8_t a = dg->bitmap[gy * dg->w + gx];
                            if (a) row[px] = blend_pixel(row[px], color, a);
                        }
                    }
                }
                pen_x += dg->advance;
            }
            (void)before;
            break;
        }

        if (g->bitmap) {
            for (int gy = 0; gy < g->h; gy++) {
                int py = baseline + g->yoff + gy;
                if (py < 0 || py >= GFX_H) continue;
                uint32_t *row = &g_fb_buf[py * g_fb_stride_px];
                for (int gx = 0; gx < g->w; gx++) {
                    int px = pen_x + g->xoff + gx;
                    if (px < 0 || px >= GFX_W) continue;
                    uint8_t a = g->bitmap[gy * g->w + gx];
                    if (a) row[px] = blend_pixel(row[px], color, a);
                }
            }
        }
        pen_x += g->advance;
    }
}

void gfx_text(int x, int y, float pixel_height, uint32_t color, const char *utf8) {
    draw_text_internal(x, y, 0, pixel_height, color, utf8);
}

void gfx_text_clipped(int x, int y, int max_w, float pixel_height, uint32_t color, const char *utf8) {
    draw_text_internal(x, y, max_w, pixel_height, color, utf8);
}

void gfx_text_centered(int cx, int y, float pixel_height, uint32_t color, const char *utf8) {
    int w = gfx_text_width(utf8, pixel_height);
    draw_text_internal(cx - w / 2, y, 0, pixel_height, color, utf8);
}
