/*
 * termica - termica.serial: list ports, open serial consoles and control
 * the line from Lua. Plugins do not get this table (plugin_host.lua).
 *
 * Strict C23.
 */
#ifndef TERMICA_LUA_SERIAL_H
#define TERMICA_LUA_SERIAL_H

#include <lua.h>

/* Set `serial` on the termica module table at the top of the stack. */
void lua_serial_register(lua_State *L);

/* Self tests; returns the failure count. */
int lua_serial_selftest(void);

#endif /* TERMICA_LUA_SERIAL_H */
