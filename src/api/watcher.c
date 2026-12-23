#include "api.h"
#include "watcher.h"

static const char *kind_names[] = {
  [WATCH_CREATE]   = "create",
  [WATCH_DELETE]   = "delete",
  [WATCH_MODIFY]   = "modify",
  [WATCH_INVALID]  = "invalid",
  [WATCH_OVERFLOW] = "overflow",
};

/* watcher.add(path) -> id, or nil and an error */
static int f_add(lua_State *L) {
  const char *error = NULL;
  int id = watcher_add(luaL_checkstring(L, 1), &error);
  if (!id) {
    lua_pushnil(L);
    lua_pushstring(L, error);
    return 2;
  }
  lua_pushinteger(L, id);
  return 1;
}

static int f_remove(lua_State *L) {
  watcher_remove(luaL_checkinteger(L, 1));
  return 0;
}

/* watcher.poll() -> id, kind, name or nil */
static int f_poll(lua_State *L) {
  Watch_Event event;
  if (!watcher_poll(&event)) return 0;
  lua_pushinteger(L, event.id);
  lua_pushstring(L, kind_names[event.kind]);
  lua_pushstring(L, event.name);
  return 3;
}

static const luaL_Reg lib[] = {
  { "add",    f_add    },
  { "remove", f_remove },
  { "poll",   f_poll   },
  { NULL, NULL }
};

int luaopen_watcher(lua_State *L) {
  luaL_newlib(L, lib);
  return 1;
}
