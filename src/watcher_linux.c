#include "watcher.h"

#include <SDL2/SDL.h>
#include <errno.h>
#include <poll.h>
#include <stdalign.h>
#include <stdbool.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

static struct {
  bool running;
  int fd, quit_fd;
  SDL_Thread *thread;
  SDL_sem *drained;
  SDL_atomic_t notified, quit;
  size_t offset, length;
  alignas(struct inotify_event) char buffer[64 * 1024];
} w;

static int watcher_main(void *data) {
  (void)data;

  struct pollfd fds[] = {
    { .fd = w.fd, .events = POLLIN },
    { .fd = w.quit_fd, .events = POLLIN },
  };

  while (!SDL_AtomicGet(&w.quit)) {
    if (poll(fds, 2, -1) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    if (fds[1].revents) break;

    SDL_AtomicSet(&w.notified, 1);
    SDL_Event event = { .type = watcher_event_type };
    while (SDL_PushEvent(&event) <= 0) {
      if (SDL_AtomicGet(&w.quit)) return 0;
      SDL_Delay(10);
    }
    SDL_SemWait(w.drained);
  }

  return 0;
}

static bool start(const char **error) {
  if (w.running) return true;
  if (watcher_event_type == (uint32_t)-1) {
    *error = "SDL_RegisterEvents failed";
    return false;
  }

  w.quit_fd = -1;
  w.fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
  if (w.fd < 0) {
    *error = errno == EMFILE ? "inotify instance limit reached" : strerror(errno);
    return false;
  }
  w.quit_fd = eventfd(0, EFD_CLOEXEC);
  if (w.quit_fd < 0) { *error = strerror(errno); goto fail; }
  w.drained = SDL_CreateSemaphore(0);
  if (!w.drained) { *error = SDL_GetError(); goto fail; }
  w.thread = SDL_CreateThread(watcher_main, "watcher", NULL);
  if (!w.thread) { *error = SDL_GetError(); goto fail; }

  w.running = true;
  return true;

fail:
  if (w.drained) SDL_DestroySemaphore(w.drained);
  w.drained = NULL;
  if (w.quit_fd >= 0) close(w.quit_fd);
  close(w.fd);
  return false;
}

void watcher_shutdown(void) {
  if (!w.running) return;
  w.running = false;
  SDL_AtomicSet(&w.quit, 1);
  eventfd_write(w.quit_fd, 1);
  SDL_SemPost(w.drained);
  SDL_WaitThread(w.thread, NULL);
  SDL_DestroySemaphore(w.drained);
  close(w.quit_fd);
  close(w.fd);
}

int watcher_add(const char *path, const char **error) {
  if (!start(error)) return 0;
  int wd = inotify_add_watch(w.fd, path, IN_CREATE | IN_DELETE | IN_MOVED_FROM |
                             IN_MOVED_TO | IN_MODIFY | IN_ATTRIB | IN_MOVE_SELF |
                             IN_ONLYDIR | IN_EXCL_UNLINK);
  if (wd < 0) {
    *error = errno == ENOSPC
      ? "inotify watch limit reached, see fs.inotify.max_user_watches"
      : strerror(errno);
    return 0;
  }
  return wd;
}

void watcher_remove(int id) {
  if (w.running) inotify_rm_watch(w.fd, id);
}

static bool translate(const struct inotify_event *e, Watch_Event *event) {
  event->id = e->wd;
  event->name = e->len > 0 ? e->name : NULL;

  if (e->mask & IN_Q_OVERFLOW) {
    event->id = 0;
    event->kind = WATCH_OVERFLOW;
  } else if (e->mask & IN_IGNORED) {
    event->kind = WATCH_INVALID;
  } else if (e->mask & IN_MOVE_SELF) {
    /* the watch would follow the directory to its new path */
    inotify_rm_watch(w.fd, e->wd);
    event->kind = WATCH_INVALID;
  } else if (e->mask & (IN_CREATE | IN_MOVED_TO)) {
    event->kind = WATCH_CREATE;
  } else if (e->mask & (IN_DELETE | IN_MOVED_FROM)) {
    event->kind = WATCH_DELETE;
  } else if (e->mask & (IN_MODIFY | IN_ATTRIB)) {
    event->kind = WATCH_MODIFY;
  } else {
    return false;  /* IN_UNMOUNT, which IN_IGNORED follows */
  }
  return true;
}

bool watcher_poll(Watch_Event *event) {
  if (!w.running) return false;
  for (;;) {
    if (w.offset >= w.length) {
      ssize_t n = read(w.fd, w.buffer, sizeof(w.buffer));
      if (n < 0 && errno == EINTR) continue;
      w.offset = 0;
      w.length = n > 0 ? (size_t)n : 0;
      if (n <= 0) {
        if (SDL_AtomicSet(&w.notified, 0)) SDL_SemPost(w.drained);
        return false;
      }
    }
    const struct inotify_event *e = (const void *)(w.buffer + w.offset);
    w.offset += sizeof(*e) + e->len;
    if (translate(e, event)) return true;
  }
}
