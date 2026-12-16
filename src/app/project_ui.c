/*
 * termica - project workspaces in the app (IP-201). See project_ui.h.
 *
 * Strict C23.
 */
#include "project_ui.h"

#include "app.h"
#include "export.h"
#include "sha256.h"
#include "toast.h"
#include "i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

#define STARTUP_FALLBACK_MS 5000

/* ---- helpers ------------------------------------------------------------- */

static bool file_exists(const char *path, void *ctx)
{
    SDL_PathInfo info;

    (void)ctx;
    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_FILE;
}

static bool dir_exists(const char *path)
{
    SDL_PathInfo info;

    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

static bool workspace_alive(const App *app, uint32_t id)
{
    for (int w = 0; w < app->layout.workspace_count; w++)
        if (app->layout.workspaces[w]->id == id)
            return true;
    return false;
}

static int workspace_index(const App *app, uint32_t id)
{
    for (int w = 0; w < app->layout.workspace_count; w++)
        if (app->layout.workspaces[w]->id == id)
            return w;
    return -1;
}

static uint32_t workspace_of_pane(const App *app, uint32_t pane_id)
{
    const Layout *l = &app->layout;
    Pane *members[LAYOUT_MAX_PANES];

    for (int w = 0; w < l->workspace_count; w++) {
        const Workspace *ws = l->workspaces[w];

        for (int t = 0; t < ws->tab_count; t++) {
            int n = layout_collect_tab_panes(l, ws->tabs[t], members, LAYOUT_MAX_PANES);

            for (int i = 0; i < n; i++)
                if (members[i]->id == pane_id)
                    return ws->id;
        }
    }
    return 0;
}

static void release(ProjectUiState *p, int index)
{
    free(p->open[index].config);
    memmove(&p->open[index], &p->open[index + 1],
            (size_t)(p->open_count - index - 1) * sizeof p->open[0]);
    p->open_count--;
}

/* Forget projects whose workspace has been closed. */
static void prune(App *app)
{
    ProjectUiState *p = &app->project;

    for (int i = p->open_count - 1; i >= 0; i--)
        if (!workspace_alive(app, p->open[i].workspace_id))
            release(p, i);
}

static ProjectOpen *open_for_root(App *app, const char *root)
{
    for (int i = 0; i < app->project.open_count; i++)
        if (project_same_path(app->project.open[i].root, root))
            return &app->project.open[i];
    return nullptr;
}

const ProjectOpen *project_ui_for_workspace(const App *app, uint32_t workspace_id)
{
    for (int i = 0; i < app->project.open_count; i++)
        if (app->project.open[i].workspace_id == workspace_id)
            return &app->project.open[i];
    return nullptr;
}

static bool is_quiet(const ProjectUiState *p, const char *key)
{
    for (int i = 0; i < p->quiet_count; i++)
        if (strcmp(p->quiet[i], key) == 0)
            return true;
    return false;
}

static void make_quiet(ProjectUiState *p, const char *key)
{
    if (is_quiet(p, key))
        return;
    if (p->quiet_count == PROJECT_REMEMBER_MAX) {
        memmove(p->quiet[0], p->quiet[1], sizeof p->quiet[0] * (PROJECT_REMEMBER_MAX - 1));
        p->quiet_count--;
    }
    snprintf(p->quiet[p->quiet_count++], sizeof p->quiet[0], "%s", key);
}

/* ---- trust store ----------------------------------------------------------- */

static bool trust_path(char *out, size_t cap)
{
    char dir[PROJECT_PATH_MAX];

    if (!config_directory(dir, sizeof dir))
        return false;
    return snprintf(out, cap, "%s" SEP "trusted_projects.toml", dir) < (int)cap;
}

static ProjectTrust *trust_store(App *app, bool *broken)
{
    ProjectUiState *p = &app->project;
    static bool store_broken;

    if (!p->trust_loaded) {
        char path[PROJECT_PATH_MAX + 32];
        char error[256];
        size_t size = 0;
        void *text;

        p->trust = (ProjectTrust *)calloc(1, sizeof *p->trust);
        p->trust_loaded = true;
        store_broken = false;
        if (p->trust && trust_path(path, sizeof path) && (text = SDL_LoadFile(path, &size))) {
            if (!project_trust_parse((const char *)text, size, p->trust, error, sizeof error)) {
                char msg[384];

                snprintf(msg, sizeof msg,
                         TR("trusted_projects.toml is invalid (%s): no project is trusted until it is fixed"),
                         error);
                toast_show(TOAST_WARNING, msg);
                store_broken = true;
            }
            SDL_free(text);
        }
    }
    if (broken)
        *broken = store_broken;
    return p->trust;
}

static void trust_save(App *app)
{
    bool broken = false;
    ProjectTrust *trust = trust_store(app, &broken);
    char path[PROJECT_PATH_MAX + 32];
    char error[256];
    char *text;

    /* Never overwrite a store the user has to repair. */
    if (!trust || broken || !trust_path(path, sizeof path))
        return;
    text = project_trust_format(trust);
    if (!text || !export_write_file(path, text, strlen(text), error, sizeof error))
        toast_show(TOAST_WARNING, TR("Could not save trusted_projects.toml"));
    free(text);
}

/* ---- theme -------------------------------------------------------------------- */

void project_ui_workspace_changed(App *app)
{
    ProjectUiState *p = &app->project;
    const Workspace *ws;
    const ProjectOpen *open;

    prune(app);
    ws = layout_active_workspace(&app->layout);
    open = ws ? project_ui_for_workspace(app, ws->id) : nullptr;
    if (open && open->config->theme[0]) {
        char error[256] = "";

        if (p->theme_active && p->theme_workspace == open->workspace_id)
            return;
        if (!p->theme_active)
            p->saved_colors = app->settings.colors;
        if (app_preview_theme(app, open->config->theme, error, sizeof error)) {
            p->theme_active = true;
            p->theme_workspace = open->workspace_id;
        } else {
            char msg[384];

            snprintf(msg, sizeof msg, TR("Project theme \"%s\": %s"), open->config->theme,
                     error[0] ? error : TR("not found"));
            toast_show(TOAST_WARNING, msg);
        }
        return;
    }
    if (p->theme_active) {
        p->theme_active = false;
        p->theme_workspace = 0;
        app_show_colors(app, &p->saved_colors);
    }
}

void project_ui_theme_chosen(App *app)
{
    app->project.theme_active = false;
    app->project.theme_workspace = 0;
}

/* ---- env ----------------------------------------------------------------------- */

int project_ui_env(const App *app, uint32_t workspace_id, SettingsEnv *out, int cap)
{
    const ProjectOpen *open = project_ui_for_workspace(app, workspace_id);
    int n = 0;

    for (int i = 0; open && i < open->config->env_count && n < cap; i++)
        out[n++] = open->config->env[i];
    return n;
}

/* ---- startup commands ------------------------------------------------------------ */

static Uint32 SDLCALL wake(void *userdata, SDL_TimerID id, Uint32 interval)
{
    SDL_Event event = { .type = SDL_EVENT_USER };

    (void)userdata;
    (void)id;
    (void)interval;
    event.user.code = APP_EVENT_PTY;
    SDL_PushEvent(&event);
    return 0;
}

static void queue_run(Session *s, const char *run)
{
    if (!s || !run || !run[0])
        return;
    free(s->startup_input);
    s->startup_input = strdup(run);
    s->startup_deadline = SDL_GetTicks() + STARTUP_FALLBACK_MS;
    SDL_AddTimer(STARTUP_FALLBACK_MS + 100, wake, nullptr);
}

static void run_startup(App *app)
{
    uint64_t now = SDL_GetTicks();

    for (int i = 0; i < app->layout.pane_count; i++) {
        Session *s = app->layout.panes[i]->session;

        if (!s || !s->startup_input)
            continue;
        /* At the first prompt (shell integration), or after a while. */
        if (!s->term.prompt_input_active && now < s->startup_deadline)
            continue;
        session_send_text(s, s->startup_input);
        session_send(s, "\r", 1);
        free(s->startup_input);
        s->startup_input = nullptr;
    }
}

/* ---- opening a project ------------------------------------------------------------ */

static void pane_dir(const char *root, const char *relative, char *out, size_t cap)
{
    if (!project_join(root, relative, out, cap) || !dir_exists(out))
        snprintf(out, cap, "%s", root);
}

static bool open_tab(App *app, const char *root, const ProjectTab *tab)
{
    static const ProjectPane none;
    const ProjectPane *first = tab ? &tab->panes[0] : &none;
    char cwd[PROJECT_PATH_MAX];
    SessionSpawnOptions opts = { .cwd = cwd };
    Tab *made;
    Pane *pane;
    uint32_t first_id;

    pane_dir(root, first->cwd, cwd, sizeof cwd);
    if (!app_new_tab_ex(app, &opts, true, nullptr))
        return false;
    made = layout_active_tab(&app->layout);
    pane = layout_active_pane(&app->layout);
    if (!made || !pane)
        return false;
    first_id = pane->id;
    if (tab && tab->title[0])
        snprintf(made->title, sizeof made->title, "%s", tab->title);
    queue_run(pane->session, first->run);
    for (int k = 1; tab && k < tab->pane_count; k++) {
        const ProjectPane *spec = &tab->panes[k];

        pane_dir(root, spec->cwd, cwd, sizeof cwd);
        if (!app_split_pane_ex(app, spec->split_down ? SPLIT_TOP_BOTTOM : SPLIT_LEFT_RIGHT, &opts))
            break;
        pane = layout_active_pane(&app->layout);
        if (pane)
            queue_run(pane->session, spec->run);
    }
    app_focus_pane(app, first_id);
    return true;
}

static void open_project(App *app, const char *root, const char *sha, ProjectConfig *config)
{
    ProjectUiState *p = &app->project;
    Layout *l = &app->layout;
    char name[PROJECT_NAME_MAX];
    int previous = l->active_workspace;
    int tabs = config->tab_count ? config->tab_count : 1;
    int opened = 0;
    ProjectOpen *open;
    Workspace *ws;
    char msg[160];

    if (l->workspace_count >= LAYOUT_MAX_WORKSPACES || p->open_count >= LAYOUT_MAX_WORKSPACES) {
        toast_show(TOAST_WARNING, TR("Too many workspaces to open the project"));
        free(config);
        return;
    }
    if (config->name[0])
        snprintf(name, sizeof name, "%s", config->name);
    else
        project_folder_name(root, name, sizeof name);
    ws = layout_add_workspace(l, name);
    if (!ws) {
        free(config);
        return;
    }
    /* Recorded first: the new panes take the project's environment. */
    open = &p->open[p->open_count++];
    open->workspace_id = ws->id;
    snprintf(open->root, sizeof open->root, "%s", root);
    snprintf(open->sha256, sizeof open->sha256, "%s", sha);
    open->config = config;
    l->active_workspace = l->workspace_count - 1;

    for (int t = 0; t < tabs; t++) {
        if (!open_tab(app, root, config->tab_count ? &config->tabs[t] : nullptr))
            break;
        opened++;
    }
    if (opened == 0) {
        int index = workspace_index(app, ws->id);

        release(p, p->open_count - 1);
        if (index >= 0)
            layout_remove_workspace(l, index, nullptr, nullptr);
        l->active_workspace = previous < l->workspace_count ? previous : 0;
        app_refresh_focus(app);
        toast_show(TOAST_WARNING, TR("Could not open the project workspace"));
        return;
    }
    if (opened < tabs)
        toast_show(TOAST_WARNING, TR("Opened the project with fewer tabs"));
    app_switch_tab(app, 0);
    app_refresh_focus(app);
    snprintf(msg, sizeof msg, TR("Project %s"), name);
    toast_show(TOAST_INFO, msg);
}

/* ---- the prompt ------------------------------------------------------------------ */

static ProjectAnswer ask(App *app, const char *root, const char *sha, const ProjectConfig *config,
                         bool changed)
{
    ProjectUiState *p = &app->project;
    const SDL_MessageBoxButtonData buttons[] = {
        { 0, PROJECT_ANSWER_TRUST, TR("Trust and open") },
        { 0, PROJECT_ANSWER_TRUST_CHILDREN, TR("Trust folder and below") },
        { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, PROJECT_ANSWER_NOT_NOW, TR("Not now") },
        { 0, PROJECT_ANSWER_NEVER, TR("Never for this folder") },
    };
    char *text = (char *)malloc(8192);
    char *details = (char *)malloc(6144);
    SDL_MessageBoxData box = { SDL_MESSAGEBOX_WARNING | SDL_MESSAGEBOX_BUTTONS_LEFT_TO_RIGHT,
                               app->window, TR("Open project workspace?"), nullptr,
                               SDL_arraysize(buttons), buttons, nullptr };
    int choice = PROJECT_ANSWER_NOT_NOW;

    if (!text || !details) {
        free(text);
        free(details);
        return PROJECT_ANSWER_NOT_NOW;
    }
    project_describe(config, root, sha, details, 6144);
    snprintf(text, 8192,
             TR("%s\n\n%s\n"
                "Trust it only if you trust this folder: its commands run in your shell.\n"
                "\"Trust folder and below\" also trusts the project files in its subfolders, "
                "including later edits."),
             changed ? TR("This project's .termica.toml has changed since you trusted it.")
                     : TR("This folder has a .termica.toml project file."),
             details);
    box.message = text;
    snprintf(p->last_prompt, sizeof p->last_prompt, "%s", text);
    p->prompt_count++;
    if (p->next_answer != PROJECT_ANSWER_NONE) {
        choice = p->next_answer;
        p->next_answer = PROJECT_ANSWER_NONE;
    } else if (!SDL_ShowMessageBox(&box, &choice) || choice < PROJECT_ANSWER_TRUST ||
               choice > PROJECT_ANSWER_NEVER) {
        choice = PROJECT_ANSWER_NOT_NOW;
    }
    free(text);
    free(details);
    return (ProjectAnswer)choice;
}

/* ---- entering a folder -------------------------------------------------------------- */

static void enter(App *app, uint32_t pane_id, const char *cwd)
{
    ProjectUiState *p = &app->project;
    char root[PROJECT_PATH_MAX];
    char file[PROJECT_PATH_MAX + 32];
    char sha[65];
    char key[PROJECT_PATH_MAX + 66];
    char error[256];
    size_t size = 0;
    void *text;
    ProjectConfig *config;
    ProjectOpen *open;
    ProjectTrust *trust;
    ProjectTrustState state;
    bool broken = false;
    uint32_t here;

    if (!project_find_root(cwd, file_exists, nullptr, root, sizeof root))
        return;
    prune(app);
    here = workspace_of_pane(app, pane_id);
    open = open_for_root(app, root);
    if (open && open->workspace_id == here)
        return;   /* already in the project's workspace */
    if (app->mux) {
        if (!p->mux_warned)
            toast_show(TOAST_INFO, TR("Project workspaces are not available in a mux session"));
        p->mux_warned = true;
        return;
    }
    {
        char last = root[strlen(root) - 1];

        /* A drive root ("C:\") already ends with the separator. */
        snprintf(file, sizeof file, "%s%s%s", root, last == '\\' || last == '/' ? "" : SEP,
                 PROJECT_FILE_NAME);
    }
    text = SDL_LoadFile(file, &size);
    if (!text)
        return;
    if (size > PROJECT_FILE_MAX) {
        SDL_free(text);
        snprintf(key, sizeof key, "%s|big", root);
        if (!is_quiet(p, key))
            toast_show(TOAST_WARNING, TR("The project's .termica.toml is too large to read"));
        make_quiet(p, key);
        return;
    }
    sha256_hex(text, size, sha);
    snprintf(key, sizeof key, "%s|%s", root, sha);
    if (is_quiet(p, key)) {
        SDL_free(text);
        return;
    }

    trust = trust_store(app, &broken);
    state = trust ? project_trust_check(trust, root, sha) : PROJECT_STATE_UNKNOWN;
    if (broken)
        state = PROJECT_STATE_DENIED;
    if (state == PROJECT_STATE_DENIED) {
        SDL_free(text);
        return;
    }
    /* Trust was removed since the workspace opened: it is no longer the
     * project's, and the prompt below decides again. */
    if (open && state != PROJECT_STATE_TRUSTED) {
        release(p, (int)(open - p->open));
        open = nullptr;
        project_ui_workspace_changed(app);
    }
    if (open && state == PROJECT_STATE_TRUSTED) {
        SDL_free(text);
        app_switch_workspace(app, workspace_index(app, open->workspace_id));
        return;
    }

    config = (ProjectConfig *)calloc(1, sizeof *config);
    if (!config) {
        SDL_free(text);
        return;
    }
    if (!project_parse((const char *)text, size, config, error, sizeof error)) {
        char msg[PROJECT_PATH_MAX + 320];

        snprintf(msg, sizeof msg, "%s: %s", file, error);
        toast_show(TOAST_WARNING, msg);
        make_quiet(p, key);
        free(config);
        SDL_free(text);
        return;
    }
    SDL_free(text);

    if (state != PROJECT_STATE_TRUSTED) {
        switch (ask(app, root, sha, config, state == PROJECT_STATE_CHANGED)) {
        case PROJECT_ANSWER_TRUST:
            project_trust_set(trust, root, sha, PROJECT_TRUST);
            trust_save(app);
            break;
        case PROJECT_ANSWER_TRUST_CHILDREN:
            project_trust_set(trust, root, sha, PROJECT_TRUST_CHILDREN);
            trust_save(app);
            break;
        case PROJECT_ANSWER_NEVER:
            project_trust_set(trust, root, sha, PROJECT_NEVER);
            trust_save(app);
            free(config);
            return;
        case PROJECT_ANSWER_NOT_NOW:
        default:
            make_quiet(p, key);
            free(config);
            return;
        }
    }
    open_project(app, root, sha, config);
}

void project_ui_directory(App *app, Session *s, const char *cwd)
{
    Pane *pane = layout_active_pane(&app->layout);

    if (!pane || pane->session != s || !cwd || !cwd[0])
        return;
    app->project.pending_pane = pane->id;
    snprintf(app->project.pending_dir, sizeof app->project.pending_dir, "%s", cwd);
}

void project_ui_tick(App *app)
{
    ProjectUiState *p = &app->project;

    if (p->pending_dir[0]) {
        char cwd[PROJECT_PATH_MAX];
        uint32_t pane = p->pending_pane;

        /* Taken first: the prompt below runs a modal loop. */
        snprintf(cwd, sizeof cwd, "%s", p->pending_dir);
        p->pending_dir[0] = '\0';
        enter(app, pane, cwd);
    }
    run_startup(app);
}

/* ---- revoke ------------------------------------------------------------------------ */

void project_ui_trust_counts(App *app, int *trusted, int *refused)
{
    ProjectTrust *trust = trust_store(app, nullptr);
    *trusted = *refused = 0;
    for (int i = 0; trust && i < trust->count; i++) {
        if (trust->entries[i].decision == PROJECT_NEVER)
            (*refused)++;
        else
            (*trusted)++;
    }
}

void project_ui_revoke(App *app)
{
    ProjectUiState *p = &app->project;
    const Workspace *ws = layout_active_workspace(&app->layout);
    const ProjectOpen *open = ws ? project_ui_for_workspace(app, ws->id) : nullptr;
    Session *s = app_active_session(app);
    char root[PROJECT_PATH_MAX];
    ProjectTrust *trust = trust_store(app, nullptr);
    char msg[PROJECT_PATH_MAX + 96];

    if (open)
        snprintf(root, sizeof root, "%s", open->root);
    else if (!s || !project_find_root(term_pwd(&s->term), file_exists, nullptr, root, sizeof root)) {
        toast_show(TOAST_INFO, TR("Not in a project folder"));
        return;
    }
    if (!trust || !project_trust_remove(trust, root)) {
        snprintf(msg, sizeof msg, TR("No saved answer for %s"), root);
        toast_show(TOAST_INFO, msg);
        return;
    }
    trust_save(app);
    if (open)
        release(p, (int)(open - p->open));
    /* Forget "not now" too, so the next entry asks. */
    p->quiet_count = 0;
    project_ui_workspace_changed(app);
    snprintf(msg, sizeof msg, TR("Forgot the trust answer for %s"), root);
    toast_show(TOAST_INFO, msg);
}

void project_ui_free(App *app)
{
    ProjectUiState *p = &app->project;

    while (p->open_count > 0)
        release(p, p->open_count - 1);
    free(p->trust);
    p->trust = nullptr;
    p->trust_loaded = false;
}
