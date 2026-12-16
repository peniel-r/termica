/* termica - the SSH host browser. See ssh_ui.h. */
#include "ssh_ui.h"

#include "app.h"
#include "i18n.h"
#include "json.h"
#include "palette.h"
#include "palette_ui.h"
#include "ssh_config.h"
#include "toast.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include "pty.h"
#endif

static int  host_count;
static char last_launch[300];

void ssh_ui_open(App *app)
{
    SshHosts *hosts = calloc(1, sizeof *hosts);
    Palette *p = &app->palette;

    if (!hosts)
        return;
    ssh_config_load(SDL_getenv("TERMICA_SSH_CONFIG"), hosts);
    palette_ui_open(app, "");
    palette_clear(p);
    app->palette_ssh = true;
    host_count = hosts->count;
    for (int i = 0; i < hosts->count; i++) {
        const SshHost *h = &hosts->hosts[i];
        char detail[PALETTE_DETAIL_MAX], key[PALETTE_KEY_MAX], port[16] = "";
        if (h->port)
            snprintf(port, sizeof port, ":%d", h->port);
        snprintf(detail, sizeof detail, "%s%s%s%s", h->user, h->user[0] ? "@" : "",
                 h->hostname[0] ? h->hostname : h->alias, port);
        snprintf(key, sizeof key, "ssh:%s", h->alias);
        (void)palette_add(p, PALETTE_SSH_HOST, i, h->alias, detail, key);
    }
    free(hosts);
    palette_set_query(p, "");
    if (host_count == 0)
        toast_show(TOAST_INFO, TR("No hosts in ~/.ssh/config"));
}

void ssh_ui_pick(App *app, const char *key, bool attach)
{
    const char *host = key + strlen("ssh:");
    char ssh[1024];

    if (strncmp(key, "ssh:", 4) != 0 || !ssh_host_valid(host))
        return;
    if (!attach) {
        const char *argv[3] = { ssh, host, nullptr };
        SessionSpawnOptions opts = { .command = argv, .command_argc = 2 };
#ifdef _WIN32
        const char *ssh_name = "ssh.exe";
#else
        const char *ssh_name = "ssh";
#endif
        if (!palette_ui_find_executable(ssh_name, ssh, sizeof ssh)) {
            toast_show(TOAST_ERROR, TR("ssh was not found; install the OpenSSH client"));
            return;
        }
        snprintf(last_launch, sizeof last_launch, "tab ssh %s", host);
        app_new_tab_ex(app, &opts, true, nullptr);
        return;
    }
#ifdef _WIN32
    {
        wchar_t exe_w[MAX_PATH];
        char exe[MAX_PATH * 3];
        const char *argv[] = { exe, "mux", "attach", "--ssh", host, "default", nullptr };
        STARTUPINFOW si = { .cb = sizeof si };
        PROCESS_INFORMATION pi;
        wchar_t *line;
        char message[256];

        GetModuleFileNameW(NULL, exe_w, MAX_PATH);
        WideCharToMultiByte(CP_UTF8, 0, exe_w, -1, exe, sizeof exe, NULL, NULL);
        line = pty_build_command_line(argv, 6);
        if (line && CreateProcessW(NULL, line, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            snprintf(last_launch, sizeof last_launch, "attach %s default", host);
            snprintf(message, sizeof message, TR("Connecting to the default session on %s..."), host);
            toast_show(TOAST_INFO, message);
        } else {
            toast_show(TOAST_ERROR, TR("Could not start termica mux attach"));
        }
        free(line);
    }
#else
    (void)app;
    toast_show(TOAST_INFO, TR("Remote mux attach is only built for Windows so far"));
#endif
}

void ssh_ui_state_json(App *app, JsonBuf *out)
{
    jbuf_append(out, ",\"ssh\":{\"open\":");
    jbuf_append_bool(out, app->palette.open && app->palette_ssh);
    jbuf_append(out, ",\"hosts\":");
    jbuf_append_int(out, host_count);
    jbuf_append(out, ",\"last_launch\":");
    jbuf_append_cstr(out, last_launch);
    jbuf_append(out, "}");
}
