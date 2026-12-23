#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <SDL2/SDL.h>
#include <string.h>
#include "api/api.h"
#include "renderer.h"
#include "rencache.h"
#include "net.h"
#include "watcher.h"

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || \
    defined(__NetBSD__)
  #define OS_POSIX 1
#endif

#if _WIN32
  #include <windows.h>
#elif OS_POSIX
  #include <unistd.h>
  #include <fcntl.h>

  #define POSIX_CHECK(expr) do { \
      if ((expr) == -1) {        \
          perror(#expr);         \
          _exit(1);              \
      }                          \
  } while (0)

static void detatch_process() {
  pid_t pid = fork();
  POSIX_CHECK(pid);

  if (pid > 0) _exit(0);

  POSIX_CHECK(setsid());

  int fd = open("/dev/null", O_RDWR);
  POSIX_CHECK(fd);

  POSIX_CHECK(dup2(fd, STDIN_FILENO));
  POSIX_CHECK(dup2(fd, STDOUT_FILENO));
  POSIX_CHECK(dup2(fd, STDERR_FILENO));

  if (fd > STDERR_FILENO) {
    close(fd);
  }
}
#endif

#ifdef __APPLE__
  #include <mach-o/dyld.h>
#endif


#ifndef LITE_DATADIR
  #define LITE_DATADIR "../share/lite"
#endif


SDL_Window *window;


static void get_exe_filename(char *buf, int sz) {
#if _WIN32
  int len = GetModuleFileName(NULL, buf, sz - 1);
  buf[len] = '\0';
#elif __linux__
  char path[512];
  sprintf(path, "/proc/%d/exe", getpid());
  int len = readlink(path, buf, sz - 1);
  buf[len] = '\0';
#elif __APPLE__
  unsigned size = sz;
  _NSGetExecutablePath(buf, &size);
#else
  strcpy(buf, "./lite");
#endif
}


static void init_window_icon(void) {
#ifndef _WIN32
  #include "../res/icon.inl"
  (void) icon_rgba_len; /* unused */
  SDL_Surface *surf = SDL_CreateRGBSurfaceFrom(
    icon_rgba, 64, 64,
    32, 64 * 4,
    0x000000ff,
    0x0000ff00,
    0x00ff0000,
    0xff000000);
  SDL_SetWindowIcon(window, surf);
  SDL_FreeSurface(surf);
#endif
}


int main(int argc, char **argv) {
#ifdef _WIN32
  HINSTANCE lib = LoadLibrary("user32.dll");
  int (*SetProcessDPIAware)() = (void*) GetProcAddress(lib, "SetProcessDPIAware");
  SetProcessDPIAware();
#endif

#if OS_POSIX
  if(argc <= 1 || strcmp(argv[1], "--foreground") != 0) {
    detatch_process();
  }
#endif

  SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
  SDL_EnableScreenSaver();
  SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
  atexit(SDL_Quit);

#ifdef SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR /* Available since 2.0.8 */
  SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
#endif
#if SDL_VERSION_ATLEAST(2, 0, 5)
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
#endif

  SDL_DisplayMode dm;
  SDL_GetCurrentDisplayMode(0, &dm);

  window = SDL_CreateWindow(
    "", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, dm.w * 0.8, dm.h * 0.8,
    SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN);

  init_window_icon();

  rencache_init(window);
  atexit(rencache_shutdown);

  if(!net_init()) return 1;

  /* without it, directories are polled instead */
  watcher_init();
  atexit(watcher_shutdown);

  lua_State *L = luaL_newstate();
  luaL_openlibs(L);
  api_load_libs(L);


  lua_newtable(L);
  for (int i = 0; i < argc; i++) {
    lua_pushstring(L, argv[i]);
    lua_rawseti(L, -2, i + 1);
  }
  lua_setglobal(L, "ARGS");

  lua_pushstring(L, "1.11");
  lua_setglobal(L, "VERSION");

  lua_pushstring(L, SDL_GetPlatform());
  lua_setglobal(L, "PLATFORM");

  char exename[2048];
  get_exe_filename(exename, sizeof(exename));
  lua_pushstring(L, exename);
  lua_setglobal(L, "EXEFILE");

  /* Where the installed data lives, relative to the executable. Only used
   * when there is no `data` directory next to the executable. */
  lua_pushstring(L, LITE_DATADIR);
  lua_setglobal(L, "LITE_DATADIR");

  (void) luaL_dostring(L,
    "local core\n"
    "xpcall(function()\n"
    "  PATHSEP = package.config:sub(1, 1)\n"
    "  EXEDIR = EXEFILE:match(\"^(.+)[/\\\\].*$\")\n"
    "  PORTABLE = system.get_file_info(EXEDIR .. '/data/core') ~= nil\n"
    "  if PORTABLE then\n"
    "    DATADIR = EXEDIR .. '/data'\n"
    "    USERDIR = DATADIR\n"
    "  else\n"
    "    DATADIR = EXEDIR .. '/' .. LITE_DATADIR\n"
    "    local config_home = os.getenv('XDG_CONFIG_HOME')\n"
    "    if not config_home or config_home == '' then\n"
    "      config_home = (os.getenv('HOME') or '.') .. '/.config'\n"
    "    end\n"
    "    system.mkdir(config_home)\n"
    "    USERDIR = config_home .. '/lite'\n"
    "    system.mkdir(USERDIR)\n"
    "  end\n"
    "  package.path = DATADIR .. '/?.lua;' .. DATADIR .. '/?/init.lua;' .. package.path\n"
    "  if USERDIR ~= DATADIR then\n"
    "    package.path = USERDIR .. '/?.lua;' .. USERDIR .. '/?/init.lua;' .. package.path\n"
    "  end\n"
    "  core = require('core')\n"
    "  core.init()\n"
    "  core.run()\n"
    "end, function(err)\n"
    "  print('Error: ' .. tostring(err))\n"
    "  print(debug.traceback(nil, 2))\n"
    "  if core and core.on_error then\n"
    "    pcall(core.on_error, err)\n"
    "  end\n"
    "  os.exit(1)\n"
    "end)");


  lua_close(L);
  rencache_shutdown();
  net_quit();
  watcher_shutdown();
  SDL_DestroyWindow(window);

  return EXIT_SUCCESS;
}
