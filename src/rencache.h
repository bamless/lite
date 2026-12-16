#ifndef RENCACHE_H
#define RENCACHE_H

#include <stdbool.h>
#include <stdint.h>
#include "renderer.h"

extern uint32_t render_event_type;

void rencache_init(SDL_Window *window);
void rencache_shutdown(void);
void rencache_get_size(int *w, int *h);
double rencache_get_present_time(void);

void rencache_lock_window(void);
void rencache_wait_idle(void);
void rencache_unlock_window(void);

void rencache_show_debug(bool enable);
#ifdef LITE_DEV
void rencache_dump_glyph_cache(const char *dir);  /* done by the next frame */
#endif
void rencache_free_font(RenFont *font);
void rencache_free_image(RenImage *image);
void rencache_set_clip_rect(RenRect rect);
void rencache_draw_rect(RenRect rect, RenColor color);
int  rencache_draw_text(RenFont *font, const char *text, int x_fx, int y, RenColor color);
void rencache_draw_image(RenImage *image, int x, int y);
void rencache_invalidate(void);
void rencache_begin_frame(void);
void rencache_end_frame(void);

#endif
