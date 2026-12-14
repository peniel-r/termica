/*
 * termica - project workspaces (IP-201): the `.termica.toml` schema and the
 * trust store. Pure functions over text and paths; the app layer
 * (app/project_ui.c) reads files, prompts and opens workspaces.
 *
 * Schema v1 (top level only):
 *
 *   version = 1                    # required
 *   name    = "termica"            # workspace name (default: folder name)
 *   theme   = "Dracula"            # while the workspace is active
 *   [env]                          # every pane started in the workspace
 *   RUST_LOG = "debug"
 *   [[tabs]]                       # tabs opened with the workspace
 *   title = "code"
 *   cwd   = "src"                  # relative to the project folder
 *   run   = "nvim ."               # typed at the shell's first prompt
 *   [[tabs.panes]]                 # more panes, each split off the last
 *   split = "right"                # or "down"
 *   cwd   = "."
 *   run   = "cargo watch"
 *
 * Schema v2 adds saved agent approvals (IP-306). A rule approves an agent's
 * request from a pane in this workspace whose cwd is inside the project
 * folder (or the rule's cwd); a high-risk request always asks. Exactly one
 * of `command` (exact match) or `prefix` (word boundary, simple commands
 * only) per rule:
 *
 *   version = 2
 *   [[agents.allow]]
 *   command = "zig build test"
 *   [[agents.allow]]
 *   prefix  = "git status"
 *   agent   = "claude"             # optional
 *   cwd     = "."                  # optional, relative
 *
 * Strict C23.
 */
#ifndef TERMICA_PROJECT_H
#define TERMICA_PROJECT_H

#include "settings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PROJECT_FILE_NAME   ".termica.toml"
#define PROJECT_FILE_MAX    (64 * 1024)
#define PROJECT_PATH_MAX    1024
#define PROJECT_MAX_TABS    8
#define PROJECT_MAX_PANES   4
#define PROJECT_RUN_MAX     1024
#define PROJECT_NAME_MAX    64
#define PROJECT_THEME_MAX   128
#define PROJECT_TITLE_MAX   128
#define PROJECT_VERSION_MAX 2
#define PROJECT_AGENT_RULES_MAX   32
#define PROJECT_AGENT_COMMAND_MAX 1024
#define PROJECT_AGENT_PREFIX_MAX  256
#define PROJECT_AGENT_NAME_MAX    64

typedef struct ProjectPane {
    bool split_down;                      /* false: split right */
    char cwd[PROJECT_PATH_MAX];           /* relative, "" = the project folder */
    char run[PROJECT_RUN_MAX];            /* "" = none */
} ProjectPane;

typedef struct ProjectTab {
    char        title[PROJECT_TITLE_MAX];
    ProjectPane panes[PROJECT_MAX_PANES]; /* [0] is the tab's first pane */
    int         pane_count;
} ProjectTab;

typedef struct ProjectAgentRule {
    char command[PROJECT_AGENT_COMMAND_MAX];  /* exact command, or ""      */
    char prefix[PROJECT_AGENT_PREFIX_MAX];    /* word-boundary prefix, or "" */
    char agent[PROJECT_AGENT_NAME_MAX];       /* "" = any agent            */
    char cwd[PROJECT_PATH_MAX];               /* relative, "" = the project */
} ProjectAgentRule;

typedef struct ProjectConfig {
    int         version;                  /* 1 or 2 */
    char        name[PROJECT_NAME_MAX];
    char        theme[PROJECT_THEME_MAX];
    SettingsEnv env[SETTINGS_MAX_ENV];
    int         env_count;
    ProjectTab  tabs[PROJECT_MAX_TABS];
    int         tab_count;                /* 0: one tab in the project folder */
    ProjectAgentRule agent_rules[PROJECT_AGENT_RULES_MAX];   /* version 2 */
    int         agent_rule_count;
} ProjectConfig;

/* Parse and validate a project file. On failure `error` names the problem
 * (and the line when there is one) and `out` must not be used. */
bool project_parse(const char *text, size_t length, ProjectConfig *out,
                   char *error, size_t error_cap);

/* Does a file exist at `path`? Injected so the search can be tested. */
typedef bool (*ProjectExistsFn)(const char *path, void *ctx);

/* The nearest folder at or above `cwd` that holds PROJECT_FILE_NAME.
 * Network (\\server, //server) and device (\\?\, \\.\) paths are never
 * searched. */
bool project_find_root(const char *cwd, ProjectExistsFn exists, void *ctx,
                       char *root, size_t root_cap);

/* `root` joined with a relative pane folder, with the platform separator. */
bool project_join(const char *root, const char *relative, char *out, size_t cap);

/* The folder's last component, for a default workspace name. */
void project_folder_name(const char *root, char *out, size_t cap);

/* What the trust prompt shows: everything the file would do. */
void project_describe(const ProjectConfig *config, const char *root,
                      const char *sha256_hex, char *out, size_t cap);

/* ---- trust store ---------------------------------------------------------- */

typedef enum ProjectDecision : uint8_t {
    PROJECT_TRUST = 0,        /* this folder, this file content        */
    PROJECT_TRUST_CHILDREN,   /* this folder and below, any content    */
    PROJECT_NEVER,            /* never apply this folder's file        */
} ProjectDecision;

typedef struct ProjectTrustEntry {
    char            path[PROJECT_PATH_MAX];
    char            sha256[65];
    ProjectDecision decision;
} ProjectTrustEntry;

#define PROJECT_TRUST_MAX 256

typedef struct ProjectTrust {
    ProjectTrustEntry entries[PROJECT_TRUST_MAX];
    int               count;
} ProjectTrust;

typedef enum ProjectTrustState : uint8_t {
    PROJECT_STATE_UNKNOWN = 0,   /* never answered: ask                  */
    PROJECT_STATE_TRUSTED,
    PROJECT_STATE_CHANGED,       /* trusted, but the file changed: ask   */
    PROJECT_STATE_DENIED,
} ProjectTrustState;

ProjectTrustState project_trust_check(const ProjectTrust *trust, const char *root,
                                      const char *sha256_hex);
/* Record an answer; replaces this folder's previous answer. */
bool project_trust_set(ProjectTrust *trust, const char *root, const char *sha256_hex,
                       ProjectDecision decision);
/* Forget this folder's answer (and nothing else). True if there was one. */
bool project_trust_remove(ProjectTrust *trust, const char *root);

/* The store's text form, and back. A malformed store loads as empty with
 * an error, so a broken file can never grant trust. */
bool project_trust_parse(const char *text, size_t length, ProjectTrust *out,
                         char *error, size_t error_cap);
char *project_trust_format(const ProjectTrust *trust);   /* malloc'd */

/* Same folder? Case-insensitive on Windows, trailing separators ignored. */
bool project_same_path(const char *a, const char *b);
/* Is `path` strictly inside `folder`? */
bool project_path_inside(const char *path, const char *folder);

int project_selftest(void);

#endif /* TERMICA_PROJECT_H */
