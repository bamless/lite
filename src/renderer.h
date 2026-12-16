#ifndef RENDERER_H
#define RENDERER_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct RenImage RenImage;
typedef struct RenFont RenFont;

typedef struct { uint8_t b, g, r, a; } RenColor;
typedef struct { int x, y, width, height; } RenRect;


void ren_init(SDL_Window *win);
void ren_update_rects(RenRect *rects, int count);
void ren_present(void);
void ren_quit(void);
bool ren_has_vsync(void);
void ren_set_clip_rect(RenRect rect);
void ren_update_size(int *x, int *y);

RenImage* ren_new_image(int width, int height);
RenImage* ren_load_image(const char *filename, const char **error);
RenImage* ren_load_image_bytes(const void* bytes, size_t len, const char **error);
RenImage* ren_resize_image(RenImage *image, int width, int height);
void ren_get_image_size(RenImage *image, int *width, int *height);
unsigned ren_get_image_id(RenImage *image);
void ren_free_image(RenImage *image);

/* Horizontal text positions and widths are fixed point in `1/REN_FX` pixels,
** so proportional fonts can keep their fractional advances */
#define REN_FX 64

RenFont* ren_load_font(const char *filename, float size);
void ren_free_font(RenFont *font);
void ren_set_font_tab_width(RenFont *font, int tab_fx);
int ren_get_font_tab_width(RenFont *font);
int ren_get_font_width(RenFont *font, const char *text);
int ren_get_text_bounds(RenFont *font, const char *text, int x_fx, int y, RenRect *bounds);
int ren_get_text_offset_at(RenFont *font, const char *text, int x_fx);
int ren_get_font_height(RenFont *font);

void ren_draw_rect(RenRect rect, RenColor color);
void ren_blit_image(RenImage *image, int x, int y);
int ren_draw_text(RenFont *font, const char *text, int x_fx, int y, RenColor color, int tab_fx);

#ifdef LITE_DEV
void ren_dump_glyph_cache(const char *dir);
#endif

#endif
