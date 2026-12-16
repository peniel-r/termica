/*
 * termica - security and privacy dashboard and secure input (IP-307).
 *
 * `policy_dashboard` opens the palette on one list of what termica lets
 * programs, agents and plugins do: OSC 52 clipboard reads, copy on
 * select, OSC 9/777 and OSC 7501 notifications, agent approval, the IPC
 * pipe, recording, project trust and each plugin with its grants.
 *
 * `toggle_secure_input` is for typing secrets. While it is on: keystrokes
 * are left out of recordings, Lua key bindings do not run, plugins cannot
 * read the terminal or receive events carrying its text, IPC/MCP clients
 * cannot read the screen, and a badge stays on the active pane. It is per
 * window and never saved.
 *
 * Strict C23.
 */
#ifndef TERMICA_POLICY_UI_H
#define TERMICA_POLICY_UI_H

#include <stdbool.h>

typedef struct App App;
typedef struct JsonBuf JsonBuf;

void policy_ui_open(App *app);
void policy_ui_pick(App *app, const char *key);
void policy_ui_set_secure_input(App *app, bool on);
void policy_ui_draw_badge(App *app);
/* Appends ,"policy":{...} to automation_state. */
void policy_ui_state_json(App *app, JsonBuf *out);

#endif /* TERMICA_POLICY_UI_H */
