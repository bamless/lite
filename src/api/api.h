#ifndef API_H
#define API_H

#include "lauxlib.h"  // IWYU pragma: export
#include "lua.h"      // IWYU pragma: export
#include "lualib.h"   // IWYU pragma: export

#define API_TYPE_FONT       "Font"
#define API_TYPE_IMAGE      "Image"
#define API_TYPE_NET_CLIENT "NetClient"

void api_load_libs(lua_State *L);
void system_sleep(double seconds);

#endif
