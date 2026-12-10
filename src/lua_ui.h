#ifndef TERMICA_LUA_UI_H
#define TERMICA_LUA_UI_H

/* Lua bindings for Clay declarative panels, async filesystem scanning, and
 * workspace layout orchestration. Keeps clay.h completely out of Lua headers. */

#include <lua.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct App App;
typedef struct LuaEngine LuaEngine;
typedef struct LuaUiState LuaUiState;

LuaUiState *lua_ui_create(void);
void        lua_ui_destroy(LuaUiState *ui, lua_State *L);

/* Registers termica.panel, termica.fs, termica.workspace, and termica.UiBuilder. */
void lua_ui_register(lua_State *L, LuaEngine *engine);

/* Attach/detach build and event callbacks between App::ui_layout and LuaEngine. */
void lua_ui_attach(App *app);
void lua_ui_detach(App *app);
void lua_ui_sync_after_reload(App *app);

/* Drains completed FsWorker results and dispatches pending Lua callbacks. */
bool lua_ui_poll_fs(App *app);

#endif /* TERMICA_LUA_UI_H */
