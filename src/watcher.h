#ifndef WATCHER_H
#define WATCHER_H

#include <stdbool.h>
#include <stdint.h>

extern uint32_t watcher_event_type;

typedef enum {
  WATCH_CREATE,
  WATCH_DELETE,
  WATCH_MODIFY,
  WATCH_INVALID,   /* the watch is gone and its id is no longer valid */
  WATCH_OVERFLOW,  /* events were lost; not tied to a watch, `id` is 0 */
} Watch_Kind;

typedef struct {
  int id;
  Watch_Kind kind;
  const char *name;  /* relative to the watched directory, NULL if unknown */
} Watch_Event;

bool watcher_init(void);
void watcher_shutdown(void);

/* Watches the direct children of a directory. Returns 0 on failure. Watching
** the same directory twice may return the same id. */
int watcher_add(const char *path, const char **error);
void watcher_remove(int id);

/* `watcher_event_type` is pushed once when events arrive, and not again until
** this has returned false. `event->name` is valid until the next call. */
bool watcher_poll(Watch_Event *event);

#endif
