#include "watcher.h"

#include <SDL2/SDL.h>

uint32_t watcher_event_type = (uint32_t)-1;

bool watcher_init(void) {
  watcher_event_type = SDL_RegisterEvents(1);
  return watcher_event_type != (uint32_t)-1;
}

#if defined(__linux__)
  #include "watcher_linux.c"
#else
/* TODO: native backends for Windows and macOS. Both should cover a project
** with one recursive watch */

void watcher_shutdown(void) {}

int watcher_add(const char *path, const char **error) {
  (void)path;
  *error = "not supported on this platform";
  return 0;
}

void watcher_remove(int id) {
    (void)id;
}

bool watcher_poll(Watch_Event *event) {
  (void)event;
  return false;
}
#endif
