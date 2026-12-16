/*
 * termica - project workspaces in the app (IP-201).
 *
 * When the focused pane enters a folder with a `.termica.toml`, ask whether
 * to trust it (unless already answered for this content), then open the
 * project as its own workspace: its tabs and splits, its environment for
 * every pane started there, its startup commands typed at the first prompt,
 * and its theme while the workspace is active. See config/project.h for the
 * file and the trust store, and docs/projects.md for the user's view.
 *
 * Strict C23.
 */
#ifndef TERMICA_PROJECT_UI_H
#define TERMICA_PROJECT_UI_H

#include "colors.h"
#include "layout.h"
#include "project.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct App App;
typedef struct Session Session;

typedef struct ProjectOpen {
    uint32_t       workspace_id;
    char           root[PROJECT_PATH_MAX];
    char           sha256[65];
    ProjectConfig *config;       /* owned */
} ProjectOpen;

/* Answers to the trust prompt, as SDL message box button ids. */
typedef enum ProjectAnswer : uint8_t {
    PROJECT_ANSWER_NONE = 0,
    PROJECT_ANSWER_TRUST,
    PROJECT_ANSWER_TRUST_CHILDREN,
    PROJECT_ANSWER_NOT_NOW,
    PROJECT_ANSWER_NEVER,
} ProjectAnswer;

#define PROJECT_REMEMBER_MAX 16

typedef struct ProjectUiState {
    ProjectTrust *trust;                   /* loaded on first use */
    bool          trust_loaded;
    ProjectOpen   open[LAYOUT_MAX_WORKSPACES];
    int           open_count;
    /* "Not now" for this run, and broken files already reported: root plus
     * content hash, so an edit is looked at again. */
    char          quiet[PROJECT_REMEMBER_MAX][PROJECT_PATH_MAX + 66];
    int           quiet_count;
    bool          theme_active;            /* a project theme is shown     */
    uint32_t      theme_workspace;
    ColorScheme   saved_colors;            /* what to go back to           */
    bool          mux_warned;
    /* A directory change waiting to be looked at outside the output loop. */
    uint32_t      pending_pane;
    char          pending_dir[PROJECT_PATH_MAX];
    /* Automation (TERMICA_AUTOMATION=1): the next prompt's answer, and what
     * the last prompt said. */
    ProjectAnswer next_answer;
    char          last_prompt[4096];
    uint32_t      prompt_count;
} ProjectUiState;

/* The focused session's directory changed. */
void project_ui_directory(App *app, Session *s, const char *cwd);

/* The active workspace changed: apply or restore the project theme, and
 * forget projects whose workspace has closed. */
void project_ui_workspace_changed(App *app);

/* A theme was chosen and saved by the user: it replaces what a project
 * theme would restore. */
void project_ui_theme_chosen(App *app);

/* The project environment for a pane started in `workspace_id`, written to
 * `out`. Returns the count (0 outside a project workspace). */
int project_ui_env(const App *app, uint32_t workspace_id, SettingsEnv *out, int cap);

/* The project open in a workspace, or nullptr. */
const ProjectOpen *project_ui_for_workspace(const App *app, uint32_t workspace_id);

/* Type pending startup commands into shells that reached their prompt. */
void project_ui_tick(App *app);

/* revoke_project_trust: forget the answer for the active workspace's
 * project (or the focused pane's folder). */
void project_ui_revoke(App *app);
/* IP-307: folders trusted (with or without children) and refused. */
void project_ui_trust_counts(App *app, int *trusted, int *refused);

void project_ui_free(App *app);

#endif /* TERMICA_PROJECT_UI_H */
