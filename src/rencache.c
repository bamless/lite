#include <assert.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "renderer.h"
#include "rencache.h"

/* A cache over the software renderer -- all drawing operations are stored as
** commands when issued. At the end of the frame we write the commands to a grid
** of hash values, take the cells that have changed since the previous frame,
** merge them into dirty rectangles and redraw only those regions.
**
** Lua records frames on the main thread; a render thread diffs, rasterizes and
** presents them. The frame buffers form a ring counted by `free_slots` and
** `filled_slots`, so Lua runs at most one frame ahead. `LITE_SYNC_RENDER=1`
** renders inline instead. */

#ifndef MAX_SCREEN_WIDTH
#define MAX_SCREEN_WIDTH  7680
#endif
#ifndef MAX_SCREEN_HEIGHT
#define MAX_SCREEN_HEIGHT 4320
#endif

#define CELL_SIZE        48
#define CELLS_X          ((MAX_SCREEN_WIDTH  + CELL_SIZE - 1) / CELL_SIZE + 1)
#define CELLS_Y          ((MAX_SCREEN_HEIGHT + CELL_SIZE - 1) / CELL_SIZE + 1)
#define COMMAND_BUF_SIZE (1024 * 1024 * 5) /* 5Mib */
#define FRAMES_IN_FLIGHT 2

static_assert(FRAMES_IN_FLIGHT == 2, "Only a max of two frames in flight is supported");

enum { SET_CLIP, DRAW_TEXT, DRAW_RECT, DRAW_IMAGE };

typedef struct {
  RenRect rect;
  RenFont *font;
  RenImage *image;
  unsigned image_id;
  int type, size;
  RenColor color;
  int tab_width;          /* text: `1/REN_FX` px */
  int origin_x, origin_y; /* text: x in `1/REN_FX` px; images: whole px */
} Command;


/* returns the pointer to the text portion of a `DRAW_TEXT` command.
** the text bytes are always stored after the command's last field,
** including its padding bytes */
static inline char* command_text(Command* cmd) {
  assert(cmd->type == DRAW_TEXT && "Command is not a `DRAW_TEXT` command");
  return (char*)cmd + sizeof(Command);
}

/* returns the index of the next command inside a frame's `commands`, properly
** aligned for storing a `Command` struct. the stride is kept separate
** from a command's `size` to avoid hashing the extra padding bytes between
** one command and the next. */
static inline int command_stride(int size) {
  assert(size > 0);
  const unsigned align = alignof(Command);
  return (size + align - 1) & ~(align - 1);
}


// -----------------------------------------------------------------------------
// Frame buffers
// -----------------------------------------------------------------------------

enum { FREE_FONT, FREE_IMAGE };
typedef struct { int type; void *ptr; } PendingFree;
typedef struct { PendingFree *items; int count, capacity; } FreeList;

typedef struct {
  alignas(Command) char commands[COMMAND_BUF_SIZE];
  int size;
  RenRect screen_rect;
  bool invalidate;
  bool show_debug;
#ifdef LITE_DEV
  char *dump_dir;  /* dump the glyph cache here after drawing */
#endif
  FreeList frees;
} Frame;

static Frame frames[FRAMES_IN_FLIGHT];

/* Shared between the threads. */
static bool threaded;
static SDL_Thread *render_thread;
static SDL_threadID render_thread_id;
static SDL_sem *free_slots;
static SDL_sem *filled_slots;      /* also posted once on stop */
static SDL_sem *render_ready;
static SDL_sem *first_upload_sem;  /* first-frame handshake, see `end_frame` */
static SDL_sem *window_shown_sem;
static SDL_atomic_t stop;
static SDL_mutex *published_lock;
static SDL_mutex *window_lock;
static double last_present_time;

/* Lua thread only. */
static SDL_Window *window;
static bool window_shown;
static int record_idx;
static Frame *recording;
static bool slot_acquired;
static FreeList pending_frees;
static bool pending_invalidate;
static bool show_debug;
#ifdef LITE_DEV
static char *pending_dump_dir;
#endif
static RenRect screen_rect;

/* Render thread only. */
static unsigned cells_buf1[CELLS_X * CELLS_Y];
static unsigned cells_buf2[CELLS_X * CELLS_Y];
static unsigned *cells_prev = cells_buf1;
static unsigned *cells = cells_buf2;
static RenRect rect_buf[CELLS_X * CELLS_Y / 2];
static RenRect render_rect;  /* area the cells describe */
static int render_idx;
static bool presented_once;
static struct { int w, h; } woken_for_size;

uint32_t render_event_type = (uint32_t)-1;


static inline int min(int a, int b) { return a < b ? a : b; }
static inline int max(int a, int b) { return a > b ? a : b; }

/* 32bit fnv-1a hash */
#define HASH_INITIAL 2166136261

static void hash(unsigned *h, const void *data, int size) {
  const unsigned char *p = data;
  while (size--) {
    *h = (*h ^ *p++) * 16777619;
  }
}


static inline int cell_idx(int x, int y) {
  return x + y * CELLS_X;
}


static RenRect intersect_rects(RenRect a, RenRect b) {
  int x1 = max(a.x, b.x);
  int y1 = max(a.y, b.y);
  int x2 = min(a.x + a.width, b.x + b.width);
  int y2 = min(a.y + a.height, b.y + b.height);
  return (RenRect) { x1, y1, max(0, x2 - x1), max(0, y2 - y1) };
}


/* whether two rects overlap, rects that only touch on an edge count as overlapping */
static inline bool rects_overlap(RenRect a, RenRect b) {
  return b.x + b.width  >= a.x && b.x <= a.x + a.width
      && b.y + b.height >= a.y && b.y <= a.y + a.height;
}


/* unlike `rects_overlap`, rects that only touch at an edge don't count */
static inline bool rects_intersect(RenRect a, RenRect b) {
  RenRect r = intersect_rects(a, b);
  return r.width > 0 && r.height > 0;
}


static inline bool rects_equal(RenRect a, RenRect b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}


static RenRect merge_rects(RenRect a, RenRect b) {
  int x1 = min(a.x, b.x);
  int y1 = min(a.y, b.y);
  int x2 = max(a.x + a.width, b.x + b.width);
  int y2 = max(a.y + a.height, b.y + b.height);
  return (RenRect) { x1, y1, x2 - x1, y2 - y1 };
}


static bool next_command(Frame *f, Command **prev) {
  if (*prev == NULL) {
    *prev = (Command*) f->commands;
  } else {
    *prev = (Command*) (((char*) *prev) + command_stride((*prev)->size));
  }
  return *prev != ((Command*) (f->commands + f->size));
}


static void free_list_run(FreeList *list) {
  for (int i = 0; i < list->count; i++) {
    PendingFree *it = &list->items[i];
    if (it->type == FREE_FONT) {
      ren_free_font(it->ptr);
    } else {
      ren_free_image(it->ptr);
    }
  }
  list->count = 0;
}


// -----------------------------------------------------------------------------
// Recording (Lua thread)
// -----------------------------------------------------------------------------

static Command* push_command(int type, int size) {
  if (!recording) {
    static bool warned;
    if (!warned) {
      fprintf(stderr, "Warning: (" __FILE__ "): drawing outside of a frame, ignored\n");
      warned = true;
    }
    return NULL;
  }
  Command *cmd = (Command*) (recording->commands + recording->size);
  int n = recording->size + command_stride(size);
  if (n > COMMAND_BUF_SIZE) {
    fprintf(stderr, "Warning: (" __FILE__ "): exhausted command buffer\n");
    return NULL;
  }
  recording->size = n;
  assert((uintptr_t)cmd % alignof(Command) == 0 && "Command is misaligned");
  memset(cmd, 0, sizeof(Command));
  cmd->type = type;
  cmd->size = size;
  return cmd;
}


static void push_free(int type, void *ptr) {
  FreeList *list = &pending_frees;
  if (list->count == list->capacity) {
    int capacity = list->capacity ? list->capacity * 2 : 16;
    PendingFree *items = realloc(list->items, capacity * sizeof(*items));
    if (!items) {
      fprintf(stderr, "Fatal error: memory allocation failed\n");
      exit(EXIT_FAILURE);
    }
    list->items = items;
    list->capacity = capacity;
  }
  list->items[list->count++] = (PendingFree) { type, ptr };
}


void rencache_show_debug(bool enable) {
  show_debug = enable;
}


#ifdef LITE_DEV
void rencache_dump_glyph_cache(const char *dir) {
  free(pending_dump_dir);
  pending_dump_dir = strdup(dir);
  if (!pending_dump_dir) {
    fprintf(stderr, "Fatal error: memory allocation failed\n");
    exit(EXIT_FAILURE);
  }
}
#endif


void rencache_free_font(RenFont *font) {
  push_free(FREE_FONT, font);
}


void rencache_free_image(RenImage *image) {
  push_free(FREE_IMAGE, image);
}


void rencache_set_clip_rect(RenRect rect) {
  Command *cmd = push_command(SET_CLIP, sizeof(Command));
  if (cmd) { cmd->rect = intersect_rects(rect, screen_rect); }
}


void rencache_draw_rect(RenRect rect, RenColor color) {
  if (!rects_overlap(screen_rect, rect)) { return; }
  Command *cmd = push_command(DRAW_RECT, sizeof(Command));
  if (cmd) {
    cmd->rect = rect;
    cmd->color = color;
  }
}


void rencache_draw_image(RenImage *image, int x, int y) {
  RenRect rect = { x, y, 0, 0 };
  ren_get_image_size(image, &rect.width, &rect.height);
  if (!rects_overlap(screen_rect, rect)) { return; }
  Command *cmd = push_command(DRAW_IMAGE, sizeof(Command));
  if (cmd) {
    cmd->rect = rect;
    cmd->image = image;
    cmd->image_id = ren_get_image_id(image);
    cmd->origin_x = x;
    cmd->origin_y = y;
  }
}


int rencache_draw_text(RenFont *font, const char *text, int x_fx, int y, RenColor color) {
  /* also loads the glyph metrics the render thread will need */
  RenRect bounds;
  int width = ren_get_text_bounds(font, text, x_fx, y, &bounds);

  if (rects_overlap(screen_rect, bounds)) {
    int sz = strlen(text) + 1;
    Command *cmd = push_command(DRAW_TEXT, sizeof(Command) + sz);
    if (cmd) {
      memcpy(command_text(cmd), text, sz);
      cmd->color = color;
      cmd->font = font;
      cmd->rect = bounds;
      cmd->origin_x = x_fx;
      cmd->origin_y = y;
      cmd->tab_width = ren_get_font_tab_width(font);
    }
  }

  return x_fx + width;
}


void rencache_invalidate(void) {
  pending_invalidate = true;
}


static void render_frame(Frame *f);


void rencache_get_size(int *w, int *h) {
  if (!threaded) {
    ren_update_size(w, h);
    return;
  }
#if SDL_VERSION_ATLEAST(2, 26, 0)
  SDL_GetWindowSizeInPixels(window, w, h);
#else
  /* TODO: older SDL (the win32 bundle ships 2.0.10) can only report pixel
  ** sizes through the renderer. Without DPI scaling the window size in
  ** points matches it */
  SDL_GetWindowSize(window, w, h);
#endif
  if (*w < 1) { *w = 1; }
  if (*h < 1) { *h = 1; }
}


void rencache_lock_window(void) {
  if (threaded) { SDL_LockMutex(window_lock); }
}


void rencache_unlock_window(void) {
  if (threaded) { SDL_UnlockMutex(window_lock); }
}


/* Waits until the render thread has finished every submitted frame. */
void rencache_wait_idle(void) {
  if (!threaded || !slot_acquired) { return; }
  SDL_SemWait(free_slots);
  SDL_SemPost(free_slots);
}


double rencache_get_present_time(void) {
  SDL_LockMutex(published_lock);
  double t = last_present_time;
  SDL_UnlockMutex(published_lock);
  return t;
}


void rencache_begin_frame(void) {
  if (recording) { return; }

  int w, h;
  rencache_get_size(&w, &h);
  if (w > MAX_SCREEN_WIDTH || h > MAX_SCREEN_HEIGHT) {
    fprintf(stderr, "lite: window is %dx%d, larger than the %dx%d the "
      "renderer cache covers. Raise MAX_SCREEN_WIDTH/MAX_SCREEN_HEIGHT.\n",
      w, h, MAX_SCREEN_WIDTH, MAX_SCREEN_HEIGHT);
    exit(EXIT_FAILURE);
  }
  screen_rect = (RenRect) { 0, 0, w, h };

  if (!slot_acquired) { SDL_SemWait(free_slots); }
  slot_acquired = false;
  recording = &frames[record_idx];
  recording->size = 0;
  recording->screen_rect = screen_rect;
}


void rencache_end_frame(void) {
  if (!recording) { return; }
  Frame *f = recording;
  recording = NULL;

  FreeList tmp = f->frees;
  f->frees = pending_frees;
  pending_frees = tmp;
  f->invalidate = pending_invalidate;
  pending_invalidate = false;
  f->show_debug = show_debug;
#ifdef LITE_DEV
  f->dump_dir = pending_dump_dir;
  pending_dump_dir = NULL;
#endif

  record_idx = (record_idx + 1) % FRAMES_IN_FLIGHT;

  if (threaded) {
    SDL_SemPost(filled_slots);
  } else {
    render_frame(f);
    SDL_SemPost(free_slots);
  }

  /* Show the window before the first present: presenting into a hidden
  ** window can block forever on Wayland, and showing must happen here. */
  if (!window_shown) {
    SDL_SemWait(first_upload_sem);
    SDL_ShowWindow(window);
    window_shown = true;
    SDL_SemPost(window_shown_sem);
  }

  /* Wait for the next buffer here, not in `begin_frame`, so input is polled
  ** after the wait. */
  SDL_SemWait(free_slots);
  slot_acquired = true;
}


// -----------------------------------------------------------------------------
// Render thread
// -----------------------------------------------------------------------------

static void push_rect(RenRect r, int *count) {
  /* try to merge with existing rectangle */
  for (int i = *count - 1; i >= 0; i--) {
    RenRect *rp = &rect_buf[i];
    if (rects_overlap(*rp, r)) {
      *rp = merge_rects(*rp, r);
      return;
    }
  }
  /* couldn't merge with previous rectangle: push */
  rect_buf[(*count)++] = r;
}


static unsigned hash_command_for_cells(const Command *cmd) {
  static_assert(offsetof(Command, rect) == 0,
                "`rect` must be the first member of `Command` for correct cell hashing");
  unsigned h = HASH_INITIAL;
  /* Hash everything about a command except its bounds: its rect is folded in per
  ** cell by `update_overlapping_cells`, so that a command that only grows or shrinks
  ** without moving leaves the cells it already covered unchanged. */
  hash(&h, (char*)cmd + sizeof(RenRect), cmd->size - sizeof(RenRect));
  return h;
}


static void update_overlapping_cells(RenRect r, unsigned cmd_hash) {
  int x1 = r.x / CELL_SIZE;
  int y1 = r.y / CELL_SIZE;
  int x2 = (r.x + r.width  - 1) / CELL_SIZE;
  int y2 = (r.y + r.height - 1) / CELL_SIZE;

  for (int y = y1; y <= y2; y++) {
    for (int x = x1; x <= x2; x++) {
      int idx = cell_idx(x, y);
      RenRect cell = { x * CELL_SIZE, y * CELL_SIZE, CELL_SIZE, CELL_SIZE };
      RenRect part = intersect_rects(r, cell);
      unsigned cell_hash = cmd_hash;
      /* mix in the command's bounds falling into this cell.
      ** this makes us skip re-drawing the cell if the command's
      ** bounds change, but does not affect this specific cell.
      ** this is also the reason `rect` is skipped from
      ** `hash_command_for_cell` above. */
      hash(&cell_hash, &part, sizeof(part));
      hash(&cells[idx], &cell_hash, sizeof(cell_hash));
    }
  }
}


static void render_frame(Frame *f) {
  int w, h;
  rencache_lock_window();
  ren_update_size(&w, &h);
  rencache_unlock_window();

  RenRect framebuffer_rect = { 0, 0, min(w, MAX_SCREEN_WIDTH), min(h, MAX_SCREEN_HEIGHT) };
  RenRect screen = intersect_rects(f->screen_rect, framebuffer_rect);

  /* Lua reads the window size itself, but a frame recorded just before a
  ** resize can still arrive here at the old size; wake Lua (once per size) so
  ** an idle loop records a matching one */
  bool size_mismatch = w != f->screen_rect.width || h != f->screen_rect.height;
  if (!size_mismatch) {
    woken_for_size.w = woken_for_size.h = 0;
  } else if (threaded && (w != woken_for_size.w || h != woken_for_size.h)) {
    woken_for_size.w = w;
    woken_for_size.h = h;
    SDL_Event event = { .type = render_event_type };
    SDL_PushEvent(&event);
  }

  if (f->invalidate || !rects_equal(screen, render_rect)) {
    render_rect = screen;
    memset(cells_prev, 0xff, sizeof(cells_buf1));
  }

  /* update cells from commands */
  Command *cmd = NULL;
  RenRect clip = render_rect;
  while (next_command(f, &cmd)) {
    if (cmd->type == SET_CLIP) {
      clip = intersect_rects(cmd->rect, render_rect);
      /* no point in hashing clip commands; they don't draw, only affect bounds */
      continue;
    }
    RenRect r = intersect_rects(cmd->rect, clip);
    if (r.width == 0 || r.height == 0) continue;
    update_overlapping_cells(r, hash_command_for_cells(cmd));
  }

  /* push rects for all cells changed from last frame, reset cells */
  int rect_count = 0;
  int max_x = render_rect.width / CELL_SIZE + 1;
  int max_y = render_rect.height / CELL_SIZE + 1;
  for (int y = 0; y < max_y; y++) {
    for (int x = 0; x < max_x; x++) {
      /* compare previous and current cell for change */
      int idx = cell_idx(x, y);
      if (cells[idx] != cells_prev[idx]) {
        push_rect((RenRect) { x, y, 1, 1 }, &rect_count);
      }
      cells_prev[idx] = HASH_INITIAL;
    }
  }

  /* expand rects from cells to pixels */
  for (int i = 0; i < rect_count; i++) {
    RenRect *r = &rect_buf[i];
    r->x *= CELL_SIZE;
    r->y *= CELL_SIZE;
    r->width *= CELL_SIZE;
    r->height *= CELL_SIZE;
    *r = intersect_rects(*r, render_rect);
  }

  /* redraw updated regions */
  for (int i = 0; i < rect_count; i++) {
    /* draw */
    RenRect r = rect_buf[i];

    RenRect clip = r;
    ren_set_clip_rect(clip);

    /* Skip draw commands entirely outside the current clip */
    cmd = NULL;
    while (next_command(f, &cmd)) {
      switch (cmd->type) {
        case SET_CLIP:
          clip = intersect_rects(cmd->rect, r);
          ren_set_clip_rect(clip);
          break;
        case DRAW_RECT:
          if (!rects_intersect(cmd->rect, clip)) { break; }
          ren_draw_rect(cmd->rect, cmd->color);
          break;
        case DRAW_TEXT:
          if (!rects_intersect(cmd->rect, clip)) { break; }
          ren_draw_text(cmd->font, command_text(cmd), cmd->origin_x, cmd->origin_y,
                        cmd->color, cmd->tab_width);
          break;
        case DRAW_IMAGE:
          if (!rects_intersect(cmd->rect, clip)) { break; }
          ren_blit_image(cmd->image, cmd->rect.x, cmd->rect.y);
          break;
      }
    }

    if (f->show_debug) {
      RenColor color = { rand(), rand(), rand(), 50 };
      ren_draw_rect(r, color);
    }
  }

  bool skip_present = rect_count == 0 && presented_once;

  if (!skip_present) {
    rencache_lock_window();
    ren_update_rects(rect_buf, rect_count);
    rencache_unlock_window();
  }

#ifdef LITE_DEV
  if (f->dump_dir) {
    ren_dump_glyph_cache(f->dump_dir);
    free(f->dump_dir);
    f->dump_dir = NULL;
  }
#endif

  if (!presented_once) {
    presented_once = true;
    if (threaded) {
      SDL_SemPost(first_upload_sem);
      SDL_SemWait(window_shown_sem);
    } else {
      SDL_ShowWindow(window);
      window_shown = true;
    }
  }

  if (skip_present) {
    SDL_LockMutex(published_lock);
    last_present_time = 0;
    SDL_UnlockMutex(published_lock);
  } else if (!SDL_AtomicGet(&stop)) {
    uint64_t start = SDL_GetPerformanceCounter();
    rencache_lock_window();
    ren_present();
    rencache_unlock_window();
    double elapsed = (SDL_GetPerformanceCounter() - start) / (double) SDL_GetPerformanceFrequency();
    SDL_LockMutex(published_lock);
    last_present_time = elapsed;
    SDL_UnlockMutex(published_lock);
  }

  free_list_run(&f->frees);

  /* swap cell buffer and reset */
  unsigned *tmp = cells;
  cells = cells_prev;
  cells_prev = tmp;
}


static int render_main(void *data) {
  ren_init(data);
  SDL_SemPost(render_ready);

  for (;;) {
    SDL_SemWait(filled_slots);
    if (SDL_AtomicGet(&stop)) { break; }
    render_frame(&frames[render_idx]);
    render_idx = (render_idx + 1) % FRAMES_IN_FLIGHT;
    SDL_SemPost(free_slots);
  }

  ren_quit();
  return 0;
}


// -----------------------------------------------------------------------------
// Lifecycle
// -----------------------------------------------------------------------------

void rencache_init(SDL_Window *win) {
  window = win;
  render_event_type = SDL_RegisterEvents(1);

  const char *sync = SDL_getenv("LITE_SYNC_RENDER");
  threaded = !(sync && *sync && strcmp(sync, "0") != 0);
#ifdef __APPLE__
  /* TODO: untested off the main thread on macOS */
  threaded = false;
#endif

  free_slots = SDL_CreateSemaphore(FRAMES_IN_FLIGHT);
  published_lock = SDL_CreateMutex();
  window_lock = SDL_CreateMutex();
  if (!free_slots || !published_lock || !window_lock) {
    fprintf(stderr, "Fatal error: could not create the renderer's locks: %s\n", SDL_GetError());
    exit(EXIT_FAILURE);
  }

  if (threaded) {
    filled_slots = SDL_CreateSemaphore(0);
    render_ready = SDL_CreateSemaphore(0);
    first_upload_sem = SDL_CreateSemaphore(0);
    window_shown_sem = SDL_CreateSemaphore(0);
    bool ok = filled_slots && render_ready && first_upload_sem && window_shown_sem;
    render_thread = ok ? SDL_CreateThread(render_main, "render", win) : NULL;
    if (!render_thread) {
      fprintf(stderr, "Warning: could not start the render thread (%s), "
        "drawing on the main thread\n", SDL_GetError());
      SDL_sem *sems[] = { filled_slots, render_ready, first_upload_sem, window_shown_sem };
      for (int i = 0; i < 4; i++) { if (sems[i]) { SDL_DestroySemaphore(sems[i]); } }
      threaded = false;
    }
  }

  if (!threaded) {
    ren_init(win);
    return;
  }

  render_thread_id = SDL_GetThreadID(render_thread);
  SDL_SemWait(render_ready);
}


void rencache_shutdown(void) {
  static bool done;
  if (done) { return; }

  /* `exit` on the render thread lands here too; don't join ourselves */
  if (threaded && SDL_ThreadID() == render_thread_id) { return; }
  done = true;

  if (threaded) {
    SDL_AtomicSet(&stop, 1);
    SDL_SemPost(filled_slots);
    SDL_SemPost(window_shown_sem);
    SDL_WaitThread(render_thread, NULL);
    render_thread = NULL;
  } else {
    ren_quit();
  }

  for (int i = 0; i < FRAMES_IN_FLIGHT; i++) { free_list_run(&frames[i].frees); }
  free_list_run(&pending_frees);
}
