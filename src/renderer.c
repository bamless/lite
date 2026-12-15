#include <stdio.h>
#include <stdbool.h>
#include <assert.h>
#include <math.h>
#include "lib/stb/stb_truetype.h"
#include "lib/stb/stb_image.h"
#include "renderer.h"

/* Glyphs are baked in sets of 256 consecutive codepoints, enough to cover all of Unicode. */
#define MAX_CODEPOINT 0x10FFFF
#define MAX_GLYPHSET ((MAX_CODEPOINT + 1) / 256)

struct RenImage {
  RenColor *pixels;
  int width, height;
  unsigned id;
};

typedef struct {
  uint8_t *pixels;
  int width, height;
  stbtt_bakedchar glyphs[256];
  int glyph_index[256];  /* font glyph indices for kerning lookups */
} GlyphSet;

/* A glyph's advance in 1/REN_FX px */
static inline int32_t glyph_advance(const stbtt_bakedchar *g) {
  return (int32_t) (g->xadvance * REN_FX + 0.5f);
}

struct RenFont {
  void *data;
  stbtt_fontinfo stbfont;
  GlyphSet *sets[MAX_GLYPHSET];
  float size;
  float scale;         /* font units to pixels */
  int height;
  bool monospace;      /* advances snapped to whole pixels, no kerning */
  int32_t tab_advance;
  int16_t *ascii_kern; /* NULL for fonts that don't kern (monospace) */
};

#define ASCII_KERN_FIRST 0x20
#define ASCII_KERN_COUNT (0x7f - ASCII_KERN_FIRST)

static inline int ascii_kern_index(unsigned left, unsigned right) {
  unsigned l = left - ASCII_KERN_FIRST, r = right - ASCII_KERN_FIRST;
  if (l >= ASCII_KERN_COUNT || r >= ASCII_KERN_COUNT) { return -1; }
  return l * ASCII_KERN_COUNT + r;
}


static SDL_Window *window;
static struct { int left, top, right, bottom; } clip;

static SDL_Renderer *renderer;
static SDL_Texture *texture;
static bool has_vsync;
static struct { RenColor *pixels; int w, h; } framebuffer;


static void* check_alloc(void *ptr);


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


static void* check_alloc(void *ptr) {
  if (!ptr) {
    fprintf(stderr, "Fatal error: memory allocation failed\n");
    exit(EXIT_FAILURE);
  }
  return ptr;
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


bool ren_has_vsync(void) {
  return has_vsync;
}


void ren_quit(void) {
  if (texture) { SDL_DestroyTexture(texture); }
  if (renderer) { SDL_DestroyRenderer(renderer); }
  free(framebuffer.pixels);
  texture = NULL;
  renderer = NULL;
  framebuffer.pixels = NULL;
}


void ren_present(void) {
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


static GlyphSet* load_glyphset(RenFont *font, int idx) {
  GlyphSet *set = check_alloc(calloc(1, sizeof(GlyphSet)));

  int width = 128;
  int height = 128;
retry:
  set->pixels = check_alloc(malloc((size_t) width * height));
  set->width = width;
  set->height = height;

  /* load glyphs */
  float s = stbtt_ScaleForMappingEmToPixels(&font->stbfont, 1) /
            stbtt_ScaleForPixelHeight(&font->stbfont, 1);
  int res = stbtt_BakeFontBitmap(font->data, 0, font->size * s, set->pixels,
                                 width, height, idx * 256, 256, set->glyphs);

  /* retry with a larger buffer if the buffer wasn't large enough */
  if (res < 0) {
    width *= 2;
    height *= 2;
    free(set->pixels);
    goto retry;
  }

  int ascent, descent, linegap;
  stbtt_GetFontVMetrics(&font->stbfont, &ascent, &descent, &linegap);
  int scaled_ascent = ascent * font->scale + 0.5;
  bool kerning = !font->monospace && (font->stbfont.kern || font->stbfont.gpos);
  for (int i = 0; i < 256; i++) {
    stbtt_bakedchar *g = &set->glyphs[i];
    g->yoff += scaled_ascent;
    if (font->monospace) {
      g->xadvance = roundf(g->xadvance);
    }
    int codepoint = idx * 256 + i;
    if (kerning && codepoint >= 0x20) {
      set->glyph_index[i] = stbtt_FindGlyphIndex(&font->stbfont, codepoint);
    }
  }

  return set;
}


/* Lua thread only. Every string is measured before it is recorded, so the
** render thread only reads baked sets (`get_loaded_glyphset`). */
static GlyphSet* get_glyphset(RenFont *font, int codepoint) {
  int idx = codepoint >> 8;
  if (!font->sets[idx]) {
    font->sets[idx] = load_glyphset(font, idx);
  }
  return font->sets[idx];
}


static GlyphSet* get_loaded_glyphset(RenFont *font, int codepoint) {
  GlyphSet *set = font->sets[codepoint >> 8];
  assert(set && "glyph set not baked before drawing; was the text measured?");
  return set;
}


RenFont* ren_load_font(const char *filename, float size) {
  RenFont *font = NULL;
  FILE *fp = NULL;

  /* init font */
  font = check_alloc(calloc(1, sizeof(RenFont)));
  font->size = size;

  /* load font into buffer */
  fp = fopen(filename, "rb");
  if (!fp) { goto fail; }
  /* get size */
  fseek(fp, 0, SEEK_END); long buf_size = ftell(fp); fseek(fp, 0, SEEK_SET);
  if (buf_size <= 0) { goto fail; }
  /* load */
  font->data = check_alloc(malloc(buf_size));
  int _ = fread(font->data, 1, buf_size, fp); (void) _;
  fclose(fp);
  fp = NULL;

  /* init stbfont */
  int ok = stbtt_InitFont(&font->stbfont, font->data, 0);
  if (!ok) { goto fail; }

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

  /* make tab and newline glyphs invisible; `monospace` must be set first, as
  ** baking depends on it */
  GlyphSet *set = get_glyphset(font, '\n');
  set->glyphs['\t'].x1 = set->glyphs['\t'].x0;
  set->glyphs['\n'].x1 = set->glyphs['\n'].x0;
  font->tab_advance = glyph_advance(&set->glyphs['\t']);

  if (!font->monospace && (font->stbfont.kern || font->stbfont.gpos)) {
    font->ascii_kern = check_alloc(malloc(sizeof(int16_t) * ASCII_KERN_COUNT * ASCII_KERN_COUNT));
    for (int l = 0; l < ASCII_KERN_COUNT; l++) {
      for (int r = 0; r < ASCII_KERN_COUNT; r++) {
        int kern = stbtt_GetCodepointKernAdvance(&font->stbfont,
          ASCII_KERN_FIRST + l, ASCII_KERN_FIRST + r);
        font->ascii_kern[l * ASCII_KERN_COUNT + r] = lroundf(kern * font->scale * REN_FX);
      }
    }
  }

  return font;

fail:
  if (fp) { fclose(fp); }
  if (font) { free(font->data); }
  free(font);
  return NULL;
}


void ren_free_font(RenFont *font) {
  for (int i = 0; i < MAX_GLYPHSET; i++) {
    GlyphSet *set = font->sets[i];
    if (set) {
      free(set->pixels);
      free(set);
    }
  }
  free(font->ascii_kern);
  free(font->data);
  free(font);
}


void ren_set_font_tab_width(RenFont *font, int tab_fx) {
  font->tab_advance = tab_fx;
}


int ren_get_font_tab_width(RenFont *font) {
  return font->tab_advance;
}


/* Rounds a fixed point x to the nearest whole pixel, halves rounding up  */
static inline int fx_round(int32_t x_fx) { return (x_fx + REN_FX / 2) >> 6; }
static inline int fx_floor(int32_t x_fx) { return x_fx >> 6; }
static inline int fx_ceil(int32_t x_fx)  { return (x_fx + REN_FX - 1) >> 6; }


/* Walks `text` one glyph at a time, keeping the pen position. Every function
** that measures, hit-tests or draws text goes through it, so they all agree on
** where each glyph is, kerning included.
** After `text_walk_next` returns true, `glyph_x` is the pixel x the glyph's
** origin is drawn at, `glyph_pen` the fractional pen there (after kerning)
** and `pen` is past the glyph's advance. */
typedef struct {
  RenFont *font;
  const char *p, *start;   /* next char, and the current char */
  bool render_thread;      /* render thread: only read already baked glyphs */
  int32_t pen, glyph_pen, tab_advance;
  unsigned prev_codepoint;
  int prev_glyph;
  int glyph_x;
  GlyphSet *set;
  stbtt_bakedchar *g;
} TextWalk;


static TextWalk text_walk(RenFont *font, const char *text, int32_t x_fx,
                          int32_t tab_fx, bool render_thread) {
  return (TextWalk) { .font = font, .p = text, .pen = x_fx,
    .tab_advance = tab_fx, .render_thread = render_thread };
}


static inline bool text_walk_next(TextWalk *w) {
  if (!*w->p) { return false; }
  unsigned codepoint;
  w->start = w->p;
  w->p = utf8_to_codepoint(w->p, &codepoint);
  w->set = w->render_thread ? get_loaded_glyphset(w->font, codepoint)
                            : get_glyphset(w->font, codepoint);
  int i = codepoint & 0xff;
  w->g = &w->set->glyphs[i];

  /* `glyph_index` is only filled in for fonts that kern */
  int glyph = w->set->glyph_index[i];
  if (w->prev_glyph && glyph) {
    int k = ascii_kern_index(w->prev_codepoint, codepoint);
    if (k >= 0) {
      w->pen += w->font->ascii_kern[k];
    } else {
      int kern = stbtt_GetGlyphKernAdvance(&w->font->stbfont, w->prev_glyph, glyph);
      w->pen += lroundf(kern * w->font->scale * REN_FX);
    }
  }
  w->prev_glyph = glyph;
  w->prev_codepoint = codepoint;

  w->glyph_pen = w->pen;
  w->glyph_x = fx_round(w->pen) + (int) w->g->xoff;
  w->pen += codepoint == '\t' ? w->tab_advance : glyph_advance(w->g);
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
** grown by glyph ink reaching outside it: typographic metrics don't bound
** glyph bitmaps, and even the bundled fonts overhang by 1-2px (e.g. `j`, `(`,
** accented capitals). Glyph positions come from the same `TextWalk` as
** `ren_draw_text`'s. */
int ren_get_text_bounds(RenFont *font, const char *text, int x_fx, int y, RenRect *bounds) {
  int x1 = fx_floor(x_fx), y1 = y, x2 = x1, y2 = y + font->height;
  TextWalk w = text_walk(font, text, x_fx, font->tab_advance, false);
  while (text_walk_next(&w)) {
    stbtt_bakedchar *g = w.g;
    int gw = g->x1 - g->x0;
    int gh = g->y1 - g->y0;
    /* invisible glyphs (tab, newline) draw nothing */
    if (gw > 0 && gh > 0) {
      int gx = w.glyph_x;
      int gy = y + g->yoff;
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


/* `RenColor` is b, g, r, a in memory, so a pixel read as a little-endian
** `uint32_t` is 0xAARRGGBB, the same layout the window texture uses */
static_assert(sizeof(RenColor) == 4, "RenColor must be a packed 32-bit pixel");

static void draw_glyph(GlyphSet *set, RenRect sub, int x, int y, RenColor color) {
  if (!clip_image(&sub, &x, &y)) { return; }

  uint32_t col = (uint32_t) color.r << 16 | (uint32_t) color.g << 8 | color.b;
  uint32_t col_rb = col & 0x00ff00ff;
  bool opaque = color.a == 0xff;

  const uint8_t *s = set->pixels + sub.x + sub.y * set->width;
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
    s += set->width;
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
    stbtt_bakedchar *g = w.g;
    RenRect rect = { g->x0, g->y0, g->x1 - g->x0, g->y1 - g->y0 };
    draw_glyph(w.set, rect, w.glyph_x, y + g->yoff, color);
  }
  return w.pen;
}
