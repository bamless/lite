#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <math.h>
#include "lib/stb/stb_truetype.h"
#include "lib/stb/stb_image.h"
#include "renderer.h"

#define MAX_CODEPOINT    0x10FFFF
#define PLANE_COUNT      17   /* Unicode planes of 0x10000 codepoints */

#define ASCII_KERN_FIRST 0x20
#define ASCII_KERN_COUNT (0x7f - ASCII_KERN_FIRST)

/* glyphs are placed at fractional x, to a `1/GLYPH_PHASES` fraction of a pixel */
#define GLYPH_PHASE_BITS 2
#define GLYPH_PHASES     (1 << GLYPH_PHASE_BITS)

static_assert((GLYPH_PHASES & (GLYPH_PHASES - 1)) == 0, "GLYPH_PHASES must be a power of two");

struct RenImage {
  RenColor *pixels;
  int width, height;
  unsigned id;
};

typedef struct {
  int glyph;          /* font glyph index, 0 if the font lacks it */
  int16_t xoff, yoff; /* bitmap position from the pen and the line top */
  int16_t w, h;       /* bitmap size, wide enough for every phase. 0 for glyphs that draw nothing */
  float xadvance;     /* rounded to whole pixels for monospace fonts */
} GlyphMetrics;

typedef struct FontFile {
  struct FontFile *next;
  char *path;
  void *data;
  int refs;
  int16_t *ascii_kern; /* in font units, built by the first kerning font */
} FontFile;

struct RenFont {
  FontFile *file;
  stbtt_fontinfo stbfont;
  GlyphMetrics **planes[PLANE_COUNT]; /* 256 blocks of 256 codepoints each, on demand */
  uint32_t id;                        /* glyph cache key */
  float size;
  float scale;                        /* font units to pixels */
  int height;
  bool monospace;                     /* advances snapped to whole pixels, no kerning */
  bool kerning;
  int32_t tab_advance;
};

static SDL_Window *window;
static struct { int left, top, right, bottom; } clip;

static SDL_Renderer *renderer;
static SDL_Texture *texture;
static bool has_vsync;
static struct { RenColor *pixels; int w, h; } framebuffer;
static uint64_t frame_count;


/* A glyph's advance in `1/REN_FX` px */
static inline int32_t glyph_advance(const GlyphMetrics *m) {
  return (int32_t) (m->xadvance * REN_FX + 0.5f);
}

static inline int ascii_kern_index(unsigned left, unsigned right) {
  unsigned l = left - ASCII_KERN_FIRST, r = right - ASCII_KERN_FIRST;
  if (l >= ASCII_KERN_COUNT || r >= ASCII_KERN_COUNT) { return -1; }
  return l * ASCII_KERN_COUNT + r;
}


static void* check_alloc(void *ptr) {
  if (!ptr) {
    fprintf(stderr, "Fatal error: memory allocation failed\n");
    exit(EXIT_FAILURE);
  }
  return ptr;
}

static void update_framebuffer_size(void) {
  int w, h;
#if __APPLE__
  SDL_GetWindowSize(window, &w, &h);
#else
  SDL_GetRendererOutputSize(renderer, &w, &h);
#endif
  if (w < 1) { w = 1; }
  if (h < 1) { h = 1; }
  if (texture && w == framebuffer.w && h == framebuffer.h) { return; }

  free(framebuffer.pixels);
  framebuffer.pixels = check_alloc(calloc((size_t) w * h, sizeof(RenColor)));
  framebuffer.w = w;
  framebuffer.h = h;

  /* `RenColor` is laid out b, g, r, a, which on a little-endian machine is
  ** the 32-bit `ARGB8888`, so pixels can be uploaded without conversion */
  if (texture) { SDL_DestroyTexture(texture); }
  texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
    SDL_TEXTUREACCESS_STREAMING, w, h);
  if (!texture) {
    fprintf(stderr, "Fatal error: could not create the window texture: %s\n", SDL_GetError());
    exit(EXIT_FAILURE);
  }
}

static const char* utf8_to_codepoint(const char* p, unsigned* dst) {
  const unsigned char* s = (const unsigned char*)p;
  unsigned res, n;
  if(s[0] < 0x80) {
      res = s[0];
      n = 0;
  } else if((s[0] & 0xe0) == 0xc0) {
      res = s[0] & 0x1f;
      n = 1;
  } else if((s[0] & 0xf0) == 0xe0) {
      res = s[0] & 0x0f;
      n = 2;
  } else if((s[0] & 0xf8) == 0xf0) {
      res = s[0] & 0x07;
      n = 3;
  } else {
      *dst = 0xFFFD;
      return p + 1;
  }
  for(unsigned i = 1; i <= n; i++) {
      if((s[i] & 0xc0) != 0x80) {
          *dst = 0xFFFD;
          return p + i;
      }
      res = (res << 6) | (s[i] & 0x3f);
  }
  *dst = res > MAX_CODEPOINT ? 0xFFFD : res;
  return p + n + 1;
}


void ren_init(SDL_Window *win) {
  assert(win);
  window = win;

  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");

  /* Prefer a vsynced renderer. If that fails we take any renderer at all, and
  ** the main loop falls back to pacing itself with `system.sleep`. */
  renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
  if (!renderer) { renderer = SDL_CreateRenderer(window, -1, 0); }
  if (!renderer) {
    fprintf(stderr, "Fatal error: could not create a renderer: %s\n",
            SDL_GetError());
    exit(EXIT_FAILURE);
  }
  SDL_RendererInfo info;
  has_vsync = SDL_GetRendererInfo(renderer, &info) == 0 && (info.flags & SDL_RENDERER_PRESENTVSYNC);

  update_framebuffer_size();
  ren_set_clip_rect( (RenRect) { 0, 0, framebuffer.w, framebuffer.h } );
}


static void glyph_cache_free(void);

void ren_quit(void) {
  if (texture) { SDL_DestroyTexture(texture); }
  if (renderer) { SDL_DestroyRenderer(renderer); }
  free(framebuffer.pixels);
  glyph_cache_free();
  texture = NULL;
  renderer = NULL;
  framebuffer.pixels = NULL;
}


bool ren_has_vsync(void) {
  return has_vsync;
}


void ren_present(void) {
  frame_count++;
  SDL_RenderClear(renderer);
#if __APPLE__
  /* the framebuffer is sized in points there, so it must be stretched to the
  ** output's pixels */
  SDL_RenderCopy(renderer, texture, NULL, NULL);
#else
  SDL_Rect dst = { 0, 0, framebuffer.w, framebuffer.h };
  SDL_RenderCopy(renderer, texture, NULL, &dst);
#endif
  SDL_RenderPresent(renderer);
}


void ren_update_rects(RenRect *rects, int count) {
  for (int i = 0; i < count; i++) {
    RenRect r = rects[i];
    SDL_UpdateTexture(texture, (SDL_Rect*) &r,
      framebuffer.pixels + r.x + r.y * framebuffer.w,
      framebuffer.w * sizeof(RenColor));
  }
}


void ren_set_clip_rect(RenRect rect) {
  clip.left   = rect.x;
  clip.top    = rect.y;
  clip.right  = rect.x + rect.width;
  clip.bottom = rect.y + rect.height;
}


void ren_update_size(int *x, int *y) {
  update_framebuffer_size();
  *x = framebuffer.w;
  *y = framebuffer.h;
}


RenImage* ren_new_image(int width, int height) {
  assert(width > 0 && height > 0);
  RenImage *image = malloc(sizeof(RenImage) + width * height * sizeof(RenColor));
  check_alloc(image);
  image->pixels = (void*) (image + 1);
  image->width = width;
  image->height = height;
  static unsigned next_id = 0;
  image->id = ++next_id;
  return image;
}


RenImage* ren_load_image(const char *filename, const char **error) {
  int width, height, channels;
  unsigned char *data = stbi_load(filename, &width, &height, &channels, 4);
  if (!data) {
    *error = stbi_failure_reason();
    return NULL;
  }
  RenImage *image = ren_new_image(width, height);
  for (int i = 0; i < width * height; i++) {
    unsigned char *p = data + i * 4;
    image->pixels[i] = (RenColor) { .r = p[0], .g = p[1], .b = p[2], .a = p[3] };
  }
  stbi_image_free(data);
  return image;
}

RenImage* ren_load_image_bytes(const void* bytes, size_t len, const char** error) {
  int width, height, channels;
  unsigned char *data = stbi_load_from_memory(bytes, len, &width, &height, &channels, 4);
  if (!data) {
    *error = stbi_failure_reason();
    return NULL;
  }
  RenImage *image = ren_new_image(width, height);
  for (int i = 0; i < width * height; i++) {
    unsigned char *p = data + i * 4;
    image->pixels[i] = (RenColor) { .r = p[0], .g = p[1], .b = p[2], .a = p[3] };
  }
  stbi_image_free(data);
  return image;
}


RenImage* ren_resize_image(RenImage *src, int width, int height) {
  RenImage *dst = ren_new_image(width, height);
  for (int y = 0; y < height; y++) {
    int sy0 = (int64_t) y * src->height / height;
    int sy1 = (int64_t) (y + 1) * src->height / height;
    if (sy1 <= sy0) { sy1 = sy0 + 1; }
    for (int x = 0; x < width; x++) {
      int sx0 = (int64_t) x * src->width / width;
      int sx1 = (int64_t) (x + 1) * src->width / width;
      if (sx1 <= sx0) { sx1 = sx0 + 1; }
      uint64_t r = 0, g = 0, b = 0, a = 0, n = 0;
      for (int sy = sy0; sy < sy1; sy++) {
        for (int sx = sx0; sx < sx1; sx++) {
          RenColor c = src->pixels[sx + sy * src->width];
          r += c.r * c.a; g += c.g * c.a; b += c.b * c.a; a += c.a;
          n++;
        }
      }
      dst->pixels[x + y * width] = a == 0 ? (RenColor) { 0 } : (RenColor) {
        .r = r / a, .g = g / a, .b = b / a, .a = a / n };
    }
  }
  return dst;
}


void ren_get_image_size(RenImage *image, int *width, int *height) {
  *width = image->width;
  *height = image->height;
}


unsigned ren_get_image_id(RenImage *image) {
  return image->id;
}


void ren_free_image(RenImage *image) {
  free(image);
}


static GlyphMetrics* load_metrics(RenFont *font, int idx) {
  GlyphMetrics *block = check_alloc(calloc(256, sizeof(GlyphMetrics)));

  int ascent;
  stbtt_GetFontVMetrics(&font->stbfont, &ascent, NULL, NULL);
  int scaled_ascent = ascent * font->scale + 0.5;

  for (int i = 0; i < 256; i++) {
    GlyphMetrics *m = &block[i];

    int advance, x0, y0, x1, y1;
    m->glyph = stbtt_FindGlyphIndex(&font->stbfont, idx * 256 + i);
    stbtt_GetGlyphHMetrics(&font->stbfont, m->glyph, &advance, NULL);
    stbtt_GetGlyphBitmapBox(&font->stbfont, m->glyph, font->scale, font->scale,
                            &x0, &y0, &x1, &y1);

    int shifted_x1;
    stbtt_GetGlyphBitmapBoxSubpixel(&font->stbfont, m->glyph, font->scale, font->scale,
                                    (GLYPH_PHASES - 1) / (float) GLYPH_PHASES, 0,
                                    NULL, NULL, &shifted_x1, NULL);
    if (x1 > x0 && shifted_x1 > x1) { x1 = shifted_x1; }

    m->xoff = x0;
    m->yoff = y0 + scaled_ascent;
    m->w = x1 - x0;
    m->h = y1 - y0;
    m->xadvance = font->scale * advance;
    if (font->monospace) { m->xadvance = roundf(m->xadvance); }
  }

  return block;
}


static GlyphMetrics* get_metrics(RenFont *font, unsigned codepoint) {
  GlyphMetrics ***plane = &font->planes[codepoint >> 16];
  if (!*plane) { *plane = check_alloc(calloc(256, sizeof(**plane))); }
  GlyphMetrics **block = &(*plane)[(codepoint >> 8) & 0xff];
  if (!*block) { *block = load_metrics(font, codepoint >> 8); }
  return &(*block)[codepoint & 0xff];
}


static GlyphMetrics* get_loaded_metrics(RenFont *font, unsigned codepoint) {
  GlyphMetrics **plane = font->planes[codepoint >> 16];
  GlyphMetrics *block = plane ? plane[(codepoint >> 8) & 0xff] : NULL;
  assert(block && "glyph metrics not loaded before drawing; was the text measured?");
  return &block[codepoint & 0xff];
}


static FontFile *font_files;
static SDL_SpinLock font_files_lock;


static FontFile* font_file_acquire(const char *path) {
  SDL_AtomicLock(&font_files_lock);
  FontFile *file = font_files;
  while (file && strcmp(file->path, path) != 0) { file = file->next; }
  if (file) { file->refs++; }
  SDL_AtomicUnlock(&font_files_lock);
  if (file) { return file; }

  FILE *fp = fopen(path, "rb");
  if (!fp) { return NULL; }
  fseek(fp, 0, SEEK_END); long size = ftell(fp); fseek(fp, 0, SEEK_SET);
  void *data = size > 0 ? check_alloc(malloc(size)) : NULL;
  bool ok = data && fread(data, 1, size, fp) == (size_t) size;
  fclose(fp);
  if (!ok) { free(data); return NULL; }

  file = check_alloc(malloc(sizeof(FontFile)));
  *file = (FontFile) { .path = check_alloc(strdup(path)), .data = data, .refs = 1 };
  SDL_AtomicLock(&font_files_lock);
  file->next = font_files;
  font_files = file;
  SDL_AtomicUnlock(&font_files_lock);
  return file;
}


static void font_file_release(FontFile *file) {
  SDL_AtomicLock(&font_files_lock);
  bool last = --file->refs == 0;
  if (last) {
    FontFile **link = &font_files;
    while (*link != file) { link = &(*link)->next; }
    *link = file->next;
  }
  SDL_AtomicUnlock(&font_files_lock);
  if (last) {
    free(file->path);
    free(file->data);
    free(file->ascii_kern);
    free(file);
  }
}


RenFont* ren_load_font(const char *filename, float size) {
  static uint32_t next_font_id = 0;

  RenFont *font = check_alloc(calloc(1, sizeof(RenFont)));
  font->size = size;
  font->id = ++next_font_id;

  font->file = font_file_acquire(filename);
  if (!font->file) { goto fail; }
  /* 0 for a plain font, the first font's offset in a collection (.ttc), -1
  ** if the file is neither. TODO: let a font name pick another index */
  int offset = stbtt_GetFontOffsetForIndex(font->file->data, 0);
  if (offset < 0 || !stbtt_InitFont(&font->stbfont, font->file->data, offset)) { goto fail; }

  /* get height and scale */
  int ascent, descent, linegap;
  stbtt_GetFontVMetrics(&font->stbfont, &ascent, &descent, &linegap);
  font->scale = stbtt_ScaleForMappingEmToPixels(&font->stbfont, size);
  font->height = (ascent - descent + linegap) * font->scale + 0.5;

  /* A font is monospace when a few glyphs of very different widths share
  ** one advance */
  int space_advance;
  stbtt_GetCodepointHMetrics(&font->stbfont, ' ', &space_advance, NULL);
  font->monospace = true;
  for (const char *c = "iMW0"; *c; c++) {
    int advance;
    stbtt_GetCodepointHMetrics(&font->stbfont, *c, &advance, NULL);
    if (advance != space_advance) { font->monospace = false; }
  }

  font->kerning = !font->monospace && (font->stbfont.kern || font->stbfont.gpos);

  /* make tab and newline glyphs invisible. `monospace` must be set first, as
  ** loading metrics depends on it */
  GlyphMetrics *tab = get_metrics(font, '\t'), *newline = get_metrics(font, '\n');
  tab->w = tab->h = newline->w = newline->h = 0;
  font->tab_advance = glyph_advance(tab);

  /* load ASCII kerning pairs in font units once */
  if (font->kerning && !font->file->ascii_kern) {
    int16_t *kern = check_alloc(malloc(sizeof(int16_t) * ASCII_KERN_COUNT * ASCII_KERN_COUNT));
    for (int l = 0; l < ASCII_KERN_COUNT; l++) {
      for (int r = 0; r < ASCII_KERN_COUNT; r++) {
        kern[l * ASCII_KERN_COUNT + r] = stbtt_GetCodepointKernAdvance(&font->stbfont,
          ASCII_KERN_FIRST + l, ASCII_KERN_FIRST + r);
      }
    }
    font->file->ascii_kern = kern;
  }

  return font;

fail:
  if (font->file) { font_file_release(font->file); }
  free(font);
  return NULL;
}


void ren_free_font(RenFont *font) {
  for (int p = 0; p < PLANE_COUNT; p++) {
    if (!font->planes[p]) { continue; }
    for (int i = 0; i < 256; i++) { free(font->planes[p][i]); }
    free(font->planes[p]);
  }
  font_file_release(font->file);
  free(font);
}


void ren_set_font_tab_width(RenFont *font, int tab_fx) {
  font->tab_advance = tab_fx;
}


int ren_get_font_tab_width(RenFont *font) {
  return font->tab_advance;
}


/* walks `text` one glyph at a time, keeping the pen position. Every function
** that measures, hit-tests or draws text goes through it, so they all agree on
** where each glyph is, kerning included.
**
** after `text_walk_next` returns true, `glyph_x` is the pixel x the glyph's
** bitmap is drawn at, `phase` the bitmap's shift in `GLYPH_PHASES` fractions
** of a pixel, `glyph_pen` the fractional pen there (after kerning) and `pen`
** is past the glyph's advance. */
typedef struct {
  RenFont *font;
  const char *p, *start;   /* next char, and the current char */
  bool render_thread;      /* render thread: only read already loaded metrics */
  int32_t pen, glyph_pen, tab_advance;
  unsigned prev_codepoint;
  int prev_glyph;
  int glyph_x, phase;
  GlyphMetrics *m;
} TextWalk;


/* Rounds a fixed point x to the nearest whole pixel, halves rounding up  */
static inline int fx_round(int32_t x_fx) { return (x_fx + REN_FX / 2) >> 6; }
static inline int fx_floor(int32_t x_fx) { return x_fx >> 6; }
static inline int fx_ceil(int32_t x_fx)  { return (x_fx + REN_FX - 1) >> 6; }

static TextWalk text_walk(RenFont *font, const char *text, int32_t x_fx,
                          int32_t tab_fx, bool render_thread) {
  return (TextWalk) { .font = font, .p = text, .pen = x_fx,
    .tab_advance = tab_fx, .render_thread = render_thread };
}


static bool text_walk_next(TextWalk *w) {
  if (!*w->p) { return false; }

  unsigned codepoint;
  w->start = w->p;
  w->p = utf8_to_codepoint(w->p, &codepoint);
  w->m = w->render_thread ? get_loaded_metrics(w->font, codepoint)
                          : get_metrics(w->font, codepoint);

  /* glyph 0 never kerns: it stands for missing glyphs, control characters
  ** (so a tab or newline breaks kerning) and fonts that don't kern */
  int glyph = w->font->kerning && codepoint >= 0x20 ? w->m->glyph : 0;
  if (w->prev_glyph && glyph) {
    int k = ascii_kern_index(w->prev_codepoint, codepoint);
    int kern = k >= 0 ? w->font->file->ascii_kern[k]
                      : stbtt_GetGlyphKernAdvance(&w->font->stbfont, w->prev_glyph, glyph);
    /* rounds half away from zero, like `lroundf` */
    float kern_fx = kern * w->font->scale * REN_FX;
    w->pen += kern_fx < 0 ? -(int32_t) (0.5f - kern_fx) : (int32_t) (kern_fx + 0.5f);
  }
  w->prev_glyph = glyph;
  w->prev_codepoint = codepoint;

  w->glyph_pen = w->pen;

  /* the pen rounded to the nearest phase */
  int32_t phased = fx_round(w->pen * GLYPH_PHASES);
  w->phase = phased & (GLYPH_PHASES - 1);
  w->glyph_x = (phased >> GLYPH_PHASE_BITS) + w->m->xoff;
  w->pen += codepoint == '\t' ? w->tab_advance : glyph_advance(w->m);

  return true;
}


int ren_get_font_width(RenFont *font, const char *text) {
  TextWalk w = text_walk(font, text, 0, font->tab_advance, false);
  while (text_walk_next(&w)) {}
  return w.pen;
}


/* Returns the byte offset in `text` of the character boundary nearest to
** `x_fx`, measured from the start of the text: a character is included once
** `x_fx` reaches past its middle. */
int ren_get_text_offset_at(RenFont *font, const char *text, int x_fx) {
  TextWalk w = text_walk(font, text, 0, font->tab_advance, false);
  while (text_walk_next(&w)) {
    if (w.glyph_pen + (w.pen - w.glyph_pen) / 2 > x_fx) {
      return w.start - text;
    }
  }
  return w.p - text;
}


/* Returns the advance width of `text`, like `ren_get_font_width`, and stores
** in `bounds` a rect covering every pixel `ren_draw_text` can touch when
** drawing it at (x_fx, y). That's the line box (advance width by font height)
** grown by glyph ink reaching outside it. */
int ren_get_text_bounds(RenFont *font, const char *text, int x_fx, int y, RenRect *bounds) {
  int x1 = fx_floor(x_fx), y1 = y, x2 = x1, y2 = y + font->height;
  TextWalk w = text_walk(font, text, x_fx, font->tab_advance, false);
  while (text_walk_next(&w)) {
    int gw = w.m->w;
    int gh = w.m->h;
    /* invisible glyphs (tab, newline) draw nothing */
    if (gw > 0 && gh > 0) {
      int gx = w.glyph_x;
      int gy = y + w.m->yoff;
      if (gx < x1) { x1 = gx; }
      if (gy < y1) { y1 = gy; }
      if (gx + gw > x2) { x2 = gx + gw; }
      if (gy + gh > y2) { y2 = gy + gh; }
    }
  }
  if (fx_ceil(w.pen) > x2) { x2 = fx_ceil(w.pen); }
  *bounds = (RenRect) { x1, y1, x2 - x1, y2 - y1 };
  return w.pen - x_fx;
}


int ren_get_font_height(RenFont *font) {
  return font->height;
}


static inline RenColor blend_pixel(RenColor dst, RenColor src) {
  int ia = 0xff - src.a;
  dst.r = ((src.r * src.a) + (dst.r * ia)) >> 8;
  dst.g = ((src.g * src.a) + (dst.g * ia)) >> 8;
  dst.b = ((src.b * src.a) + (dst.b * ia)) >> 8;
  return dst;
}


#define rect_draw_loop(expr)        \
  for (int j = y1; j < y2; j++) {   \
    for (int i = x1; i < x2; i++) { \
      *d = expr;                    \
      d++;                          \
    }                               \
    d += dr;                        \
  }

void ren_draw_rect(RenRect rect, RenColor color) {
  if (color.a == 0) { return; }

  int x1 = rect.x < clip.left ? clip.left : rect.x;
  int y1 = rect.y < clip.top  ? clip.top  : rect.y;
  int x2 = rect.x + rect.width;
  int y2 = rect.y + rect.height;
  x2 = x2 > clip.right  ? clip.right  : x2;
  y2 = y2 > clip.bottom ? clip.bottom : y2;

  RenColor *d = framebuffer.pixels;
  d += x1 + y1 * framebuffer.w;
  int dr = framebuffer.w - (x2 - x1);

  if (color.a == 0xff) {
    rect_draw_loop(color);
  } else {
    rect_draw_loop(blend_pixel(*d, color));
  }
}


static bool clip_image(RenRect *sub, int *x, int *y) {
  int n;
  if ((n = clip.left - *x) > 0) { sub->width  -= n; sub->x += n; *x += n; }
  if ((n = clip.top  - *y) > 0) { sub->height -= n; sub->y += n; *y += n; }
  if ((n = *x + sub->width  - clip.right ) > 0) { sub->width  -= n; }
  if ((n = *y + sub->height - clip.bottom) > 0) { sub->height -= n; }
  return sub->width > 0 && sub->height > 0;
}


/* Draws a whole image as is. Opaque pixels are copied exactly. */
void ren_blit_image(RenImage *image, int x, int y) {
  RenRect sub = { 0, 0, image->width, image->height };
  if (!clip_image(&sub, &x, &y)) { return; }

  RenColor *s = image->pixels + sub.x + sub.y * image->width;
  RenColor *d = framebuffer.pixels + x + y * framebuffer.w;
  for (int j = 0; j < sub.height; j++) {
    for (int i = 0; i < sub.width; i++) {
      if (s[i].a == 0xff) {
        d[i] = s[i];
      } else if (s[i].a != 0) {
        d[i] = blend_pixel(d[i], s[i]);
      }
    }
    s += image->width;
    d += framebuffer.w;
  }
}

// -----------------------------------------------------------------------------
// Glyph cache
// -----------------------------------------------------------------------------

/* glyph bitmaps are rasterized on first draw into a fixed pool of atlas pages
** shared by all fonts, and populated by the render thread.
**
** pages are packed in shelves: rows as tall as the glyphs they hold, filled
** left to right. When the pool is full, the page drawn from least recently is
** emptied.
**
** a set-associative index maps (font id, glyph, phase) to the glyph's page and
** position: a key hashes to a set of a few ways, and a full set overwrites its
** least recently drawn way. An overwritten glyph's pixels stay in its page,
** unused, until the page is emptied. Entries record their page's generation,
** which emptying the page bumps. */

#define ATLAS_PAGE_SIZE   512
#define ATLAS_PAGE_COUNT  8
#define ATLAS_MAX_SHELVES 64
#define GLYPH_SET_BITS    11
#define GLYPH_SETS        (1 << GLYPH_SET_BITS)
#define GLYPH_WAYS        8

typedef struct { int16_t y, height, x; } Shelf;  /* x: next free column */

typedef struct {
  uint8_t *pixels;      /* allocated on first use, reused after eviction */
  Shelf shelves[ATLAS_MAX_SHELVES];
  int shelf_count;
  int bottom;           /* first row no shelf uses yet */
  uint64_t last_used;   /* `frame_count` the page was last drawn from */
  uint32_t generation;  /* bumped when the page is emptied. 0 before first use */
} AtlasPage;

typedef struct {
  uint32_t font_id;
  uint16_t glyph;
  int16_t x, y;
  uint8_t page;
  uint8_t phase;
  uint32_t generation;  /* the page's generation when cached. when 0: empty way */
  uint32_t last_used;   /* `frame_count` the glyph was last drawn */
} GlyphEntry;

static AtlasPage atlas_pages[ATLAS_PAGE_COUNT];
static int atlas_page_count;
static GlyphEntry glyph_sets[GLYPH_SETS][GLYPH_WAYS];


static inline unsigned glyph_hash(uint32_t font_id, int glyph, int phase) {
  uint32_t key = (font_id << 16 | (uint32_t) glyph) * GLYPH_PHASES + phase;
  return (key * 0x9E3779B1u) >> (32 - GLYPH_SET_BITS);
}

static bool glyph_entry_valid(const GlyphEntry *e) {
  return e->generation != 0 && e->generation == atlas_pages[e->page].generation;
}

static int evict_lru_page(void) {
  int lru = 0;
  for (int i = 1; i < atlas_page_count; i++) {
    if (atlas_pages[i].last_used < atlas_pages[lru].last_used) { lru = i; }
  }
  atlas_pages[lru].shelf_count = 0;
  atlas_pages[lru].bottom = 0;
  atlas_pages[lru].generation++;
  return lru;
}

static bool atlas_page_alloc(AtlasPage *page, int w, int h, int *x, int *y) {
  int height = (h + 3) & ~3;
  int max_height = h + h / 4 + 2;
  if (max_height < height) { max_height = height; }

  Shelf *best = NULL;
  for (int i = 0; i < page->shelf_count; i++) {
    Shelf *shelf = &page->shelves[i];
    if (shelf->height >= h && shelf->height <= max_height
        && ATLAS_PAGE_SIZE - shelf->x >= w
        && (!best || shelf->height < best->height)) {
      best = shelf;
    }
  }

  if (!best) {
    if (page->shelf_count == ATLAS_MAX_SHELVES) { return false; }
    if (page->bottom + h > ATLAS_PAGE_SIZE) { return false; }
    if (height > ATLAS_PAGE_SIZE - page->bottom) { height = ATLAS_PAGE_SIZE - page->bottom; }
    best = &page->shelves[page->shelf_count++];
    *best = (Shelf) { page->bottom, height, 0 };
    page->bottom += height;
  }

  *x = best->x;
  *y = best->y;
  best->x += w;

  return true;
}

static int atlas_place(int w, int h, int *x, int *y) {
  for (int i = 0; i < atlas_page_count; i++) {
    if (atlas_page_alloc(&atlas_pages[i], w, h, x, y)) { return i; }
  }

  int page;
  if (atlas_page_count < ATLAS_PAGE_COUNT) {
    page = atlas_page_count++;
    atlas_pages[page].pixels = check_alloc(malloc(ATLAS_PAGE_SIZE * ATLAS_PAGE_SIZE));
    atlas_pages[page].generation = 1;
  } else {
    page = evict_lru_page();
  }

  bool ok = atlas_page_alloc(&atlas_pages[page], w, h, x, y);
  assert(ok && "a glyph no bigger than a page must fit in an empty page");
  (void) ok;

  return page;
}

static const uint8_t* glyph_cache_get(RenFont *font, const GlyphMetrics *m, int phase) {
  if (m->w > ATLAS_PAGE_SIZE || m->h > ATLAS_PAGE_SIZE) {
    // TODO: give oversized glyphs (font sizes of ~400px) a page of their own.
    static bool warned;
    if (!warned) {
      fprintf(stderr, "Warning: glyph too big for the glyph cache, not drawn\n");
      warned = true;
    }
    return NULL;
  }

  GlyphEntry *set = glyph_sets[glyph_hash(font->id, m->glyph, phase)];
  GlyphEntry *entry = NULL;
  for (int i = 0; i < GLYPH_WAYS; i++) {
    GlyphEntry *e = &set[i];
    if (e->font_id == font->id && e->glyph == m->glyph && e->phase == phase
        && glyph_entry_valid(e)) {
      entry = e;
      break;
    }
  }

  if (!entry) {
    int x, y;
    int page = atlas_place(m->w, m->h, &x, &y);
    uint8_t *dst = atlas_pages[page].pixels + x + y * ATLAS_PAGE_SIZE;

    /* a phase shift can move the bitmap's left edge a pixel right of `m->xoff`:
    ** rasterize past that column, and clear it */
    float shift = phase / (float) GLYPH_PHASES;
    int shifted_x0;
    stbtt_GetGlyphBitmapBoxSubpixel(&font->stbfont, m->glyph, font->scale, font->scale,
                                    shift, 0, &shifted_x0, NULL, NULL, NULL);
    int skip = shifted_x0 - m->xoff;
    assert(skip >= 0 && skip <= 1);
    for (int j = 0; j < m->h && skip; j++) { dst[j * ATLAS_PAGE_SIZE] = 0; }
    stbtt_MakeGlyphBitmapSubpixel(&font->stbfont, dst + skip, m->w - skip, m->h,
                                  ATLAS_PAGE_SIZE, font->scale, font->scale, shift, 0,
                                  m->glyph);

    entry = &set[0];
    for (int i = 0; i < GLYPH_WAYS; i++) {
      GlyphEntry *e = &set[i];
      if (!glyph_entry_valid(e)) { entry = e; break; }
      if (e->last_used < entry->last_used) { entry = e; }
    }
    *entry = (GlyphEntry) { font->id, m->glyph, x, y, page, phase,
                            atlas_pages[page].generation, 0 };
  }

  AtlasPage *page = &atlas_pages[entry->page];
  entry->last_used = page->last_used = frame_count;
  return page->pixels + entry->x + entry->y * ATLAS_PAGE_SIZE;
}

static void glyph_cache_free(void) {
  for (int i = 0; i < atlas_page_count; i++) {
    free(atlas_pages[i].pixels);
  }
  memset(atlas_pages, 0, sizeof(atlas_pages));
  memset(glyph_sets, 0, sizeof(glyph_sets));
  atlas_page_count = 0;
}

#ifdef LITE_DEV
void ren_dump_glyph_cache(const char *dir) {
  char path[4096];
  snprintf(path, sizeof(path), "%s/pages.txt", dir);
  FILE *info = fopen(path, "w");
  if (!info) {
    fprintf(stderr, "glyph cache: cannot write %s\n", path);
    return;
  }
  fprintf(info, "frame %llu pages %d size %d sets %d ways %d\n",
          (unsigned long long) frame_count, atlas_page_count, ATLAS_PAGE_SIZE,
          GLYPH_SETS, GLYPH_WAYS);

  for (int p = 0; p < atlas_page_count; p++) {
    AtlasPage *page = &atlas_pages[p];
    snprintf(path, sizeof(path), "%s/page_%d.pgm", dir, p);
    FILE *fp = fopen(path, "wb");
    if (!fp) {
      fprintf(stderr, "glyph cache: cannot write %s\n", path);
    } else {
      fprintf(fp, "P5\n%d %d\n255\n", ATLAS_PAGE_SIZE, ATLAS_PAGE_SIZE);
      /* rows from `bottom` down may hold stale pixels from before the page was emptied */
      static const uint8_t blank[ATLAS_PAGE_SIZE];
      for (int y = 0; y < ATLAS_PAGE_SIZE; y++) {
        fwrite(y < page->bottom ? page->pixels + y * ATLAS_PAGE_SIZE : blank, 1, ATLAS_PAGE_SIZE, fp);
      }
      fclose(fp);
    }

    int entries = 0;
    for (int s = 0; s < GLYPH_SETS; s++) {
      for (int w = 0; w < GLYPH_WAYS; w++) {
        if (glyph_entry_valid(&glyph_sets[s][w]) && glyph_sets[s][w].page == p) { entries++; }
      }
    }
    fprintf(info, "page %d generation %u last_used %llu bottom %d shelves %d entries %d\n",
            p, page->generation, (unsigned long long) page->last_used, page->bottom,
            page->shelf_count, entries);
    for (int i = 0; i < page->shelf_count; i++) {
      Shelf *s = &page->shelves[i];
      fprintf(info, "shelf %d %d %d %d\n", p, s->y, s->height, s->x);
    }
  }
  fclose(info);
  fprintf(stderr, "glyph cache: %d pages written to %s\n", atlas_page_count, dir);
}
#endif


static void draw_glyph(const uint8_t *src, int stride, RenRect sub, int x, int y, RenColor color) {
  if (!clip_image(&sub, &x, &y)) { return; }

  uint32_t col = (uint32_t) color.r << 16 | (uint32_t) color.g << 8 | color.b;
  uint32_t col_rb = col & 0x00ff00ff;
  bool opaque = color.a == 0xff;

  const uint8_t *s = src + sub.x + sub.y * stride;
  uint32_t *d = (uint32_t*) framebuffer.pixels + x + y * framebuffer.w;
  for (int j = 0; j < sub.height; j++) {
    for (int i = 0; i < sub.width; i++) {
      uint32_t cov = s[i];
      if (cov == 0) { continue; }
      uint32_t px = d[i];
      if (cov == 0xff && opaque) {
        d[i] = (px & 0xff000000) | col;
        continue;
      }
      uint32_t a = opaque ? cov : (cov * color.a) >> 8;
      uint32_t ia = 0xff - a;
      uint32_t rb = (((px & 0x00ff00ff) * ia + col_rb * a) >> 8) & 0x00ff00ff;
      uint32_t g = (((px >> 8) & 0xff) * ia + color.g * a) >> 8;
      d[i] = (px & 0xff000000) | rb | g << 8;
    }
    s += stride;
    d += framebuffer.w;
  }
}


int ren_draw_text(RenFont *font, const char *text, int x_fx, int y, RenColor color, int tab_fx) {
  TextWalk w = text_walk(font, text, x_fx, tab_fx, true);
  if (color.a == 0) {
    while (text_walk_next(&w)) {}
    return w.pen;
  }
  while (text_walk_next(&w)) {
    const GlyphMetrics *m = w.m;
    int gx = w.glyph_x, gy = y + m->yoff;
    /* invisible glyph */
    if (m->w <= 0 || m->h <= 0) { continue; }
    /* skip glyphs outside the clip before they cost a lookup or a raster */
    if (gx >= clip.right || gy >= clip.bottom
        || gx + m->w <= clip.left || gy + m->h <= clip.top) {
      continue;
    }
    const uint8_t *bitmap = glyph_cache_get(font, m, w.phase);
    if (bitmap) {
      draw_glyph(bitmap, ATLAS_PAGE_SIZE, (RenRect) { 0, 0, m->w, m->h }, gx, gy, color);
    }
  }
  return w.pen;
}
