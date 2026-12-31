#ifndef SNM_GFX_H
#define SNM_GFX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GFX_W 1280
#define GFX_H 720

// RGBA8888 helper (libnx PIXEL_FORMAT_RGBA_8888 is little-endian: 0xAABBGGRR)
static inline uint32_t gfx_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

static inline uint32_t gfx_rgb(uint8_t r, uint8_t g, uint8_t b) {
    return gfx_rgba(r, g, b, 255);
}

bool gfx_init(void);
void gfx_exit(void);

void gfx_begin_frame(void);
void gfx_end_frame(void);

void gfx_clear(uint32_t color);
void gfx_rect(int x, int y, int w, int h, uint32_t color);
void gfx_rounded_rect(int x, int y, int w, int h, int radius, uint32_t color);
void gfx_rounded_rect_outline(int x, int y, int w, int h, int radius, int thickness, uint32_t color);
void gfx_circle(int cx, int cy, int r, uint32_t color);
void gfx_hline(int x, int y, int w, uint32_t color);
void gfx_vline(int x, int y, int h, uint32_t color);

// Image decoding and drawing (RGBA buffer)
typedef struct {
    unsigned char *pixels;
    int w;
    int h;
} GfxImage;

bool gfx_image_load_mem(GfxImage *img, const unsigned char *data, int len);
void gfx_image_free(GfxImage *img);
void gfx_draw_image_scaled_circle(const GfxImage *img, int dx, int dy, int size);

// Vector-like icon primitives
void gfx_icon_folder(int x, int y, int size, uint32_t color);
void gfx_icon_file(int x, int y, int size, uint32_t color, bool is_archive);
void gfx_icon_download(int x, int y, int size, uint32_t color);
void gfx_icon_refresh(int x, int y, int size, uint32_t color);
void gfx_icon_drive_triangle(int x, int y, int size);
void gfx_icon_dropbox_box(int x, int y, int size, uint32_t color);

// Anti-aliased UTF-8 text rendering using Nintendo Switch system font
int gfx_text_width(const char *utf8, float pixel_height);
void gfx_text(int x, int y, float pixel_height, uint32_t color, const char *utf8);
void gfx_text_clipped(int x, int y, int max_w, float pixel_height, uint32_t color, const char *utf8);
void gfx_text_centered(int cx, int y, float pixel_height, uint32_t color, const char *utf8);

#ifdef __cplusplus
}
#endif

#endif // GFX_H
