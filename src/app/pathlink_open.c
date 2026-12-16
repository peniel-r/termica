/*
 * termica - opening file paths from terminal text (IP-104). See
 * pathlink_open.h.
 *
 * Strict C23.
 */
#include "pathlink_open.h"

#include "hyperlink.h"
#include "palette_ui.h"
#include "pathlink.h"
#include "toast.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include "pty.h"
#else
#include <sys/stat.h>
#endif

typedef struct PathProbe {
    int    count;
    char   paths[PATHLINK_CANDIDATES][PATHLINK_PATH_MAX];
    int    lines[PATHLINK_CANDIDATES];
    int    columns[PATHLINK_CANDIDATES];
    char   shown[PATHLINK_PATH_MAX];   /* the longest candidate, as printed */
    int    found;                      /* index, or -1                     */
    bool   is_dir;
} PathProbe;

/* Worth a "No such file" toast: a separator, an extension or a line number,
 * so Ctrl+click on an ordinary word stays quiet. */
static bool looks_like_path(const PathLinkCandidate *c)
{
    const char *dot = strrchr(c->path, '.');

    if (c->line > 0 || strchr(c->path, '/') || strchr(c->path, '\\'))
        return true;
    return dot && dot != c->path && dot[1] && dot[1] != '.';
}

static bool path_exists(const char *path, bool *is_dir)
{
#ifdef _WIN32
    wchar_t wide[PATHLINK_PATH_MAX];
    DWORD attrs;

    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide,
                             PATHLINK_PATH_MAX))
        return false;
    attrs = GetFileAttributesW(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return false;
    *is_dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
#else
    struct stat st;

    if (stat(path, &st) != 0)
        return false;
    *is_dir = S_ISDIR(st.st_mode);
    return true;
#endif
}

static int SDLCALL probe_thread(void *data)
{
    PathProbe *probe = (PathProbe *)data;
    SDL_Event event = { 0 };

    probe->found = -1;
    for (int i = 0; i < probe->count; i++) {
        bool is_dir = false;

        if (path_exists(probe->paths[i], &is_dir)) {
            probe->found = i;
            probe->is_dir = is_dir;
            break;
        }
    }
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_PATH_PROBE;
    event.user.data1 = probe;
    if (!SDL_PushEvent(&event))
        free(probe);
    return 0;
}

static void home_folder(char *out, size_t cap)
{
    const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME);
    size_t n;

    snprintf(out, cap, "%s", home ? home : "");
    n = strlen(out);
    while (n > 1 && (out[n - 1] == '/' || out[n - 1] == '\\'))
        out[--n] = '\0';
}

bool pathlink_open_at(App *app, Session *s, int cx, int cy)
{
    LinkLine *line = (LinkLine *)malloc(sizeof *line);
    PathLinkCandidate *candidates;
    PathProbe *probe;
    char home[PATHLINK_PATH_MAX];
    const char *cwd;
    bool denied_network = false;
    int count;
    SDL_Thread *thread;

    if (!line)
        return false;
    candidates = (PathLinkCandidate *)malloc(PATHLINK_CANDIDATES * sizeof *candidates);
    if (!candidates || !hyperlink_line_at(&s->term, cx, cy, line)) {
        free(candidates);
        free(line);
        return false;
    }
    count = pathlink_candidates(line->text, line->length, line->hover_byte, candidates,
                                PATHLINK_CANDIDATES);
    free(line);
    if (count == 0) {
        free(candidates);
        return false;
    }
    probe = (PathProbe *)calloc(1, sizeof *probe);
    if (!probe) {
        free(candidates);
        return false;
    }
    cwd = term_pwd(&s->term);
    home_folder(home, sizeof home);
    snprintf(probe->shown, sizeof probe->shown, "%s", candidates[0].path);
    for (int i = 0; i < count; i++) {
        if (!looks_like_path(&candidates[i]))
            continue;
        if (pathlink_check(candidates[i].path) == PATHLINK_DENY_NETWORK) {
            denied_network = true;
            continue;
        }
        if (!pathlink_resolve(candidates[i].path, cwd, home, probe->paths[probe->count],
                              sizeof probe->paths[0])) {
            /* A relative path inside a network folder resolves to one. */
            if (cwd && pathlink_check(cwd) == PATHLINK_DENY_NETWORK)
                denied_network = true;
            continue;
        }
        probe->lines[probe->count] = candidates[i].line;
        probe->columns[probe->count] = candidates[i].column;
        probe->count++;
    }
    free(candidates);
    if (probe->count == 0) {
        free(probe);
        if (!denied_network)
            return false;
        toast_show(TOAST_WARNING, TR("Not opening a network or device path"));
        return true;
    }
    thread = SDL_CreateThread(probe_thread, "termica-pathlink", probe);
    if (!thread) {
        free(probe);
        return false;
    }
    SDL_DetachThread(thread);
    (void)app;
    return true;
}

static bool spawn_argv(const char *const *argv, int argc)
{
#ifdef _WIN32
    wchar_t *line = pty_build_command_line(argv, argc);
    STARTUPINFOW startup = { .cb = sizeof startup };
    PROCESS_INFORMATION child = { 0 };
    bool ok;

    if (!line)
        return false;
    /* A console editor gets its own window; a GUI one ignores this. */
    ok = CreateProcessW(NULL, line, NULL, NULL, FALSE,
                        CREATE_NEW_CONSOLE | CREATE_UNICODE_ENVIRONMENT, NULL, NULL,
                        &startup, &child) != 0;
    free(line);
    if (ok) {
        CloseHandle(child.hThread);
        CloseHandle(child.hProcess);
    }
    return ok;
#else
    SDL_PropertiesID props = SDL_CreateProperties();
    const char *args[20];
    SDL_Process *process = NULL;

    if (argc >= (int)(sizeof args / sizeof args[0]))
        return false;
    for (int i = 0; i < argc; i++)
        args[i] = argv[i];
    args[argc] = NULL;
    if (props && SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args) &&
        SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true))
        process = SDL_CreateProcessWithProperties(props);
    SDL_DestroyProperties(props);
    if (process)
        SDL_DestroyProcess(process);
    return process != NULL;
#endif
}

/* cmd.exe expands % inside quotes, so a batch-file editor never gets one. */
static bool batch_program(const char *program)
{
    const char *dot = strrchr(program, '.');

    return dot && (SDL_strcasecmp(dot, ".cmd") == 0 || SDL_strcasecmp(dot, ".bat") == 0);
}

static bool open_in_editor(App *app, const char *path, int line, int column)
{
    char argv_buf[16][PATHLINK_PATH_MAX + 64];
    const char *argv[17];
    char program[1024];
    int argc;

    argc = pathlink_expand_argv((const char (*)[256])app->settings.editor_command,
                                app->settings.editor_command_argc, path, line, column,
                                argv_buf, 16);
    if (argc <= 0)
        return false;
    if (palette_ui_find_executable(argv_buf[0], program, sizeof program) &&
        batch_program(program) && strchr(path, '%')) {
        toast_show(TOAST_WARNING, TR("Not passing a path containing a percent sign to a batch-file editor"));
        return true;
    }
    for (int i = 0; i < argc; i++)
        argv[i] = argv_buf[i];
    argv[argc] = NULL;
    if (!spawn_argv(argv, argc))
        toast_show(TOAST_ERROR, TR("Could not start config.editor.command"));
    return true;
}

/* VS Code's own executable next to its bin\code.cmd, so no batch file sees
 * the path. */
static bool open_in_vscode(const char *path, int line, int column)
{
    char where[1024], target[PATHLINK_PATH_MAX + 64];
#ifdef _WIN32
    char exe[1100];
    char *bin;

    if (!palette_ui_find_executable("code.cmd", where, sizeof where))
        return false;
    bin = strrchr(where, '\\');
    if (!bin)
        return false;
    *bin = '\0';                           /* ...\bin              */
    bin = strrchr(where, '\\');
    if (!bin)
        return false;
    *bin = '\0';                           /* ...\Microsoft VS Code */
    snprintf(exe, sizeof exe, "%s\\Code.exe", where);
    if (GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES)
        return false;
    snprintf(target, sizeof target, "%s:%d:%d", path, line > 0 ? line : 1,
             column > 0 ? column : 1);
    {
        const char *argv[] = { exe, "--goto", target, NULL };
        return spawn_argv(argv, 3);
    }
#else
    if (!palette_ui_find_executable("code", where, sizeof where))
        return false;
    snprintf(target, sizeof target, "%s:%d:%d", path, line > 0 ? line : 1,
             column > 0 ? column : 1);
    {
        const char *argv[] = { where, "--goto", target, NULL };
        return spawn_argv(argv, 3);
    }
#endif
}

static bool open_default(const char *path)
{
#ifdef _WIN32
    wchar_t wide[PATHLINK_PATH_MAX];

    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide,
                             PATHLINK_PATH_MAX))
        return false;
    return (INT_PTR)ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL) > 32;
#else
    char uri[PATHLINK_PATH_MAX + 16];

    snprintf(uri, sizeof uri, "file://%s", path);
    return SDL_OpenURL(uri);
#endif
}

/* No app is registered for the file's type: let the user pick one in the
 * Windows "Open with" dialog (which can also remember the choice). */
static bool open_with_dialog(const char *path)
{
#ifdef _WIN32
    wchar_t wide[PATHLINK_PATH_MAX];
    OPENASINFO info = { 0 };

    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide,
                             PATHLINK_PATH_MAX))
        return false;
    info.pcszFile = wide;
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_EXEC;
    HRESULT result = SHOpenWithDialog(NULL, &info);
    /* Cancelling is an answer, not a failure. */
    return SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED);
#else
    (void)path;
    return false;
#endif
}

void pathlink_open_finish(App *app, void *job)
{
    PathProbe *probe = (PathProbe *)job;
    const char *path;
    int line, column;
    char message[PATHLINK_PATH_MAX + 64];

    if (!probe)
        return;
    if (probe->found < 0) {
        snprintf(message, sizeof message, TR("No such file: %.200s"), probe->shown);
        toast_show(TOAST_INFO, message);
        free(probe);
        return;
    }
    path = probe->paths[probe->found];
    line = probe->lines[probe->found];
    column = probe->columns[probe->found];
    if (probe->is_dir) {
        if (!open_default(path))
            toast_show(TOAST_ERROR, TR("Could not open the folder"));
    } else if (app->settings.editor_command_argc > 0) {
        open_in_editor(app, path, line, column);
    } else if (open_in_vscode(path, line, column)) {
        /* opened */
    } else if (pathlink_is_executable(path)) {
        toast_show(TOAST_WARNING, TR("Not running a program: set config.editor.command to open it in an editor"));
    } else if (!open_default(path)) {
        /* Usually no app is registered for the extension (.c, .rs, ...). */
        toast_show(TOAST_INFO, TR("No app opens this file type: pick one, or set config.editor.command"));
        if (!open_with_dialog(path))
            toast_show(TOAST_ERROR, TR("No app is set to open this file"));
    }
    app->needs_redraw = true;
    free(probe);
}
