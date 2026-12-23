/*
 * termica - Lua bindings for serial consoles. See lua_serial.h.
 *
 * Every function that acts on a console takes an optional tab id last and
 * uses the active pane without one, because panel callbacks receive no
 * window or pane. Mistakes in arguments and refusals by the device both
 * come back as `nil, message`, so a script can show them.
 */
#include "lua_serial.h"

#include "app.h"
#include "lua_engine.h"
#include "session.h"

#include <SDL3/SDL.h>
#include <lauxlib.h>
#include <lualib.h>
#include <stdio.h>
#include <string.h>

static int refuse(lua_State *L, const char *message)
{
    lua_pushnil(L);
    lua_pushstring(L, message);
    return 2;
}

/* Enumerating and opening devices can take far longer than a hook may run. */
static void driver_done(lua_State *L, uint64_t start_ns)
{
    lua_engine_extend_budget(lua_engine_from_state(L), SDL_GetTicksNS() - start_ns);
}

/* The value at the top of the stack as an index into names, or -1. */
static int name_index(lua_State *L, const char *const *names)
{
    const char *text = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;

    for (int i = 0; text && names[i]; i++)
        if (strcmp(names[i], text) == 0)
            return i;
    return -1;
}

static bool read_integer(lua_State *L, lua_Integer low, lua_Integer high, lua_Integer *out)
{
    int is_integer = 0;

    *out = lua_type(L, -1) == LUA_TNUMBER ? lua_tointegerx(L, -1, &is_integer) : 0;
    return is_integer && *out >= low && *out <= high;
}

static bool read_boolean(lua_State *L, bool *out)
{
    *out = lua_toboolean(L, -1);
    return lua_isboolean(L, -1);
}

/* One setting: the value is at the top of the stack. */
static bool read_setting(lua_State *L, const char *key, SerialConfig *config, bool *known)
{
    lua_Integer number;
    int index;

    *known = true;
    if (strcmp(key, "port") == 0) {
        size_t length = 0;
        const char *port = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &length) : nullptr;

        if (!port || length >= sizeof config->port || strlen(port) != length)
            return false;
        memcpy(config->port, port, length + 1);
        return true;
    }
    if (strcmp(key, "baud") == 0) {
        if (!read_integer(L, 0, UINT32_MAX, &number))
            return false;
        config->baud = (uint32_t)number;
        return true;
    }
    if (strcmp(key, "data_bits") == 0) {
        if (!read_integer(L, 0, UINT8_MAX, &number))
            return false;
        config->data_bits = (uint8_t)number;
        return true;
    }
    if (strcmp(key, "stop_bits") == 0) {
        double bits = lua_type(L, -1) == LUA_TNUMBER ? lua_tonumber(L, -1) : 0.0;

        config->stop_bits = bits == 2.0 ? SERIAL_STOP_2
                            : bits == 1.5 ? SERIAL_STOP_1_5 : SERIAL_STOP_1;
        return bits == 1.0 || bits == 1.5 || bits == 2.0;
    }
    if (strcmp(key, "parity") == 0) {
        index = name_index(L, SERIAL_PARITY_NAMES);
        config->parity = (SerialParity)(index < 0 ? 0 : index);
        return index >= 0;
    }
    if (strcmp(key, "flow") == 0) {
        index = name_index(L, SERIAL_FLOW_NAMES);
        config->flow = (SerialFlow)(index < 0 ? 0 : index);
        return index >= 0;
    }
    if (strcmp(key, "newline") == 0) {
        index = name_index(L, SERIAL_NEWLINE_NAMES);
        config->newline = (SerialNewline)(index < 0 ? 0 : index);
        return index >= 0;
    }
    if (strcmp(key, "implicit_cr") == 0)
        return read_boolean(L, &config->implicit_cr);
    if (strcmp(key, "local_echo") == 0)
        return read_boolean(L, &config->local_echo);
    if (strcmp(key, "dtr") == 0)
        return read_boolean(L, &config->dtr);
    if (strcmp(key, "rts") == 0)
        return read_boolean(L, &config->rts);
    *known = false;
    return false;
}

/* Lay the table at idx over config. A misspelled key is an error: silently
 * keeping the default would look like a broken device. */
static bool read_config(lua_State *L, int idx, SerialConfig *config,
                        char *error, size_t error_size)
{
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        const char *key = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?";
        bool known = false;

        if (!read_setting(L, key, config, &known)) {
            snprintf(error, error_size, known ? "invalid value for serial setting '%.40s'"
                                              : "unknown serial setting '%.40s'", key);
            lua_pop(L, 2);
            return false;
        }
        lua_pop(L, 1);
    }
    return serial_config_validate(config, error, error_size);
}

static App *require_app(lua_State *L)
{
    App *app = lua_engine_app(lua_engine_from_state(L));

    if (!app)
        luaL_error(L, "window instance is unavailable");
    return app;
}

/* The serial console named by the optional tab id at idx, or NULL. */
static Session *find_console(lua_State *L, int idx)
{
    App *app = require_app(L);
    Session *s;

    if (lua_isnoneornil(L, idx)) {
        s = app_active_session(app);
    } else {
        lua_Integer id = luaL_checkinteger(L, idx);

        s = id > 0 ? app_session_by_tab_id(app, (uint64_t)id, nullptr) : nullptr;
    }
    return session_is_serial(s) ? s : nullptr;
}

static int l_serial_list_ports(lua_State *L)
{
    SerialPortInfo ports[SERIAL_LIST_MAX];
    uint64_t start = SDL_GetTicksNS();
    int count = serial_list_ports(ports, SERIAL_LIST_MAX);

    driver_done(L, start);
    lua_createtable(L, count, 0);
    for (int i = 0; i < count; i++) {
        lua_createtable(L, 0, 2);
        lua_pushstring(L, ports[i].name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, ports[i].description);
        lua_setfield(L, -2, "description");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

/* termica.serial.check(settings) -> true, or nil and what is wrong. */
static int l_serial_check(lua_State *L)
{
    SerialConfig config;
    char error[160] = "";

    luaL_checktype(L, 1, LUA_TTABLE);
    serial_config_default(&config);
    if (!read_config(L, 1, &config, error, sizeof error))
        return refuse(L, error);
    lua_pushboolean(L, true);
    return 1;
}

static int l_serial_open(lua_State *L)
{
    SerialConfig config;
    SessionSpawnOptions opts = { .serial = &config };
    char error[160] = "";
    bool activate = true;
    uint64_t tab_id = 0, start;
    App *app;
    bool ok;

    luaL_checktype(L, 1, LUA_TTABLE);
    if (lua_istable(L, 2)) {
        lua_getfield(L, 2, "activate");
        activate = lua_isnil(L, -1) || lua_toboolean(L, -1);
        lua_pop(L, 1);
    }
    app = require_app(L);
    serial_config_default(&config);
    if (!read_config(L, 1, &config, error, sizeof error))
        return refuse(L, error);
    start = SDL_GetTicksNS();
    ok = app_new_tab_ex(app, &opts, activate, &tab_id);
    driver_done(L, start);
    if (!ok)
        return refuse(L, "could not open a tab for the serial console");
    lua_pushinteger(L, (lua_Integer)tab_id);
    return 1;
}

static int l_serial_info(lua_State *L)
{
    static const double stop_bits[] = { 1.0, 1.5, 2.0 };
    Session *s = find_console(L, 1);
    const SerialConfig *config;
    SerialSignals signals;
    bool connected;

    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    config = &s->profile.serial;
    connected = session_serial_connected(s);
    lua_createtable(L, 0, 18);
    lua_pushinteger(L, (lua_Integer)s->tab_id);
    lua_setfield(L, -2, "tab_id");
    lua_pushboolean(L, connected);
    lua_setfield(L, -2, "connected");
    lua_pushstring(L, config->port);
    lua_setfield(L, -2, "port");
    lua_pushinteger(L, config->baud);
    lua_setfield(L, -2, "baud");
    lua_pushinteger(L, config->data_bits);
    lua_setfield(L, -2, "data_bits");
    lua_pushnumber(L, stop_bits[config->stop_bits]);
    lua_setfield(L, -2, "stop_bits");
    lua_pushstring(L, SERIAL_PARITY_NAMES[config->parity]);
    lua_setfield(L, -2, "parity");
    lua_pushstring(L, SERIAL_FLOW_NAMES[config->flow]);
    lua_setfield(L, -2, "flow");
    lua_pushstring(L, SERIAL_NEWLINE_NAMES[config->newline]);
    lua_setfield(L, -2, "newline");
    lua_pushboolean(L, config->implicit_cr);
    lua_setfield(L, -2, "implicit_cr");
    lua_pushboolean(L, config->local_echo);
    lua_setfield(L, -2, "local_echo");
    lua_pushboolean(L, config->dtr);
    lua_setfield(L, -2, "dtr");
    lua_pushboolean(L, config->rts);
    lua_setfield(L, -2, "rts");
    /* Absent when the port has no modem lines. */
    if (connected && serial_port_signals(pty_serial_device(s->pty), &signals)) {
        lua_pushboolean(L, signals.cts);
        lua_setfield(L, -2, "cts");
        lua_pushboolean(L, signals.dsr);
        lua_setfield(L, -2, "dsr");
        lua_pushboolean(L, signals.ri);
        lua_setfield(L, -2, "ri");
        lua_pushboolean(L, signals.cd);
        lua_setfield(L, -2, "cd");
    }
    return 1;
}

static int finish(lua_State *L, bool ok, const char *message)
{
    if (!ok)
        return refuse(L, message);
    lua_pushboolean(L, true);
    return 1;
}

static const char NOT_A_CONSOLE[] = "that tab is not a serial console";

static int l_serial_configure(lua_State *L)
{
    Session *s;
    SerialConfig config;
    char error[256] = "";
    uint64_t start;
    bool ok;

    luaL_checktype(L, 1, LUA_TTABLE);
    s = find_console(L, 2);
    if (!s)
        return refuse(L, NOT_A_CONSOLE);
    config = s->profile.serial;
    if (!read_config(L, 1, &config, error, sizeof error))
        return refuse(L, error);
    start = SDL_GetTicksNS();
    ok = session_serial_configure(s, &config, error, sizeof error);
    driver_done(L, start);
    return finish(L, ok, error);
}

static int l_serial_send_break(lua_State *L)
{
    lua_Integer ms = luaL_optinteger(L, 1, SERIAL_BREAK_MS_DEFAULT);
    Session *s = find_console(L, 2);

    if (!s)
        return refuse(L, NOT_A_CONSOLE);
    if (ms < 1 || ms > SERIAL_BREAK_MS_MAX)
        return refuse(L, "a break lasts from 1 to 5000 ms");
    return finish(L, pty_serial_break(s->pty, (uint32_t)ms), "the port is not connected");
}

static int l_serial_set_line(lua_State *L)
{
    static const char *const lines[] = { "dtr", "rts", nullptr };
    int line = luaL_checkoption(L, 1, nullptr, lines);
    Session *s;

    luaL_checktype(L, 2, LUA_TBOOLEAN);
    s = find_console(L, 3);
    if (!s)
        return refuse(L, NOT_A_CONSOLE);
    return finish(L, session_serial_set_line(s, line ? SERIAL_LINE_RTS : SERIAL_LINE_DTR,
                                             lua_toboolean(L, 2)),
                  "the port is not connected, has no such line, or flow control drives it");
}

static int l_serial_connect(lua_State *L)
{
    Session *s = find_console(L, 1);
    uint64_t start = SDL_GetTicksNS();
    bool ok;

    if (!s)
        return refuse(L, NOT_A_CONSOLE);
    ok = session_serial_connect(s);
    driver_done(L, start);
    return finish(L, ok, "could not open the port");
}

static int l_serial_disconnect(lua_State *L)
{
    Session *s = find_console(L, 1);
    uint64_t start = SDL_GetTicksNS();

    if (!s)
        return refuse(L, NOT_A_CONSOLE);
    session_serial_disconnect(s);
    driver_done(L, start);
    return finish(L, true, nullptr);
}

void lua_serial_register(lua_State *L)
{
    static const luaL_Reg functions[] = {
        { "list_ports", l_serial_list_ports },
        { "check",      l_serial_check },
        { "open",       l_serial_open },
        { "info",       l_serial_info },
        { "configure",  l_serial_configure },
        { "send_break", l_serial_send_break },
        { "set_line",   l_serial_set_line },
        { "connect",    l_serial_connect },
        { "disconnect", l_serial_disconnect },
        { nullptr, nullptr }
    };

    luaL_newlib(L, functions);
    lua_setfield(L, -2, "serial");
}

/* ------------------------------------------------------------------------- */
/* Self test                                                                  */
/* ------------------------------------------------------------------------- */

int lua_serial_selftest(void)
{
    static const char script[] =
        "local s = termica.serial\n"
        "local P = PORT\n"
        "local function bad(t, what)\n"
        "  local ok, e = s.check(t)\n"
        "  assert(ok == nil and e:find(what, 1, true), tostring(e))\n"
        "end\n"
        "assert(s.check({ port = P }))\n"
        "assert(s.check({ port = P, baud = 9600, data_bits = 7, parity = 'even',\n"
        "  stop_bits = 2, flow = 'rtscts', newline = 'crlf', implicit_cr = true,\n"
        "  local_echo = true, dtr = false, rts = false }))\n"
        "bad({}, 'port')\n"
        "bad({ port = P, bauds = 9600 }, \"unknown serial setting 'bauds'\")\n"
        "bad({ port = P, baud = '9600' }, 'baud')\n"
        "bad({ port = P, baud = 9600.5 }, 'baud')\n"
        "bad({ port = P, baud = -1 }, 'baud')\n"
        "bad({ port = P, parity = 'evn' }, 'parity')\n"
        "bad({ port = P, stop_bits = 3 }, 'stop_bits')\n"
        "bad({ port = P, dtr = 1 }, 'dtr')\n"
        "bad({ port = P .. '\\0x' }, 'port')\n"
        "bad({ port = '../x' }, 'port')\n"
        "for _, p in ipairs(s.list_ports()) do\n"
        "  assert(#p.name > 0 and type(p.description) == 'string')\n"
        "  assert(s.check({ port = p.name }))\n"
        "end\n";
    lua_State *L = luaL_newstate();
    bool ok = false;

    if (L) {
        luaL_openlibs(L);
        lua_newtable(L);
        lua_serial_register(L);
        lua_setglobal(L, "termica");
#ifdef _WIN32
        lua_pushstring(L, "COM3");
#else
        lua_pushstring(L, "/dev/ttyUSB0");
#endif
        lua_setglobal(L, "PORT");
        ok = luaL_dostring(L, script) == LUA_OK;
        if (!ok)
            printf("      %s\n", lua_tostring(L, -1));
        lua_close(L);
    }
    printf("%s  lua serial: settings are checked and ports are listed\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
