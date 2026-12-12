/*
 * termica - close confirmation and reopen-closed-tab self tests (IP-002).
 */
#include "close_guard.h"
#include "closed_tabs.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_close(bool ok, const char *description)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        failures++;
}

static void test_sanitize(void)
{
    char out[CLOSE_GUARD_TITLE_MAX + 4];
    char long_title[200];

    close_guard_sanitize_title("vim\x1b[31m\x07 notes.md", out, sizeof out);
    check_close(strcmp(out, "vim[31m notes.md") == 0,
                "close guard: titles lose escape and bell characters");

    close_guard_sanitize_title("safe\xE2\x80\xAE" "dm.exe", out, sizeof out);
    check_close(strcmp(out, "safedm.exe") == 0,
                "close guard: titles lose bidi override characters");

    memset(long_title, 'a', sizeof long_title - 1);
    long_title[sizeof long_title - 1] = '\0';
    close_guard_sanitize_title(long_title, out, sizeof out);
    check_close(strlen(out) <= CLOSE_GUARD_TITLE_MAX &&
                strstr(out, "\xE2\x80\xA6") != NULL,
                "close guard: long titles are cut with an ellipsis");

    memset(out, 'x', sizeof out);
    close_guard_sanitize_title("\xC3\xA9t\xC3\xA9", out, 4);
    check_close(strlen(out) < 4 && out[4] == 'x',
                "close guard: a tiny buffer is never overrun");

    close_guard_sanitize_title(NULL, out, sizeof out);
    check_close(out[0] == '\0', "close guard: a NULL title is empty");

    close_guard_sanitize_title("ab\xE2\x80", out, sizeof out);
    check_close(strcmp(out, "ab") == 0,
                "close guard: a truncated UTF-8 sequence is dropped");
}

static void test_describe(void)
{
    char heading[64], body[512];
    const char *one[] = { "vim notes.md" };
    const char *many[] = { "cargo build", "", "ssh prod", "htop" };

    close_guard_describe(CLOSE_GUARD_TAB, 1, one, 1, heading, sizeof heading,
                         body, sizeof body);
    check_close(strcmp(heading, "Close tab?") == 0 &&
                strstr(body, "\"vim notes.md\" is still running in this tab") &&
                strstr(body, "Closing ends it"),
                "close guard: one busy pane is named in the tab dialog");

    close_guard_describe(CLOSE_GUARD_WINDOW, 5, many, 4, heading,
                         sizeof heading, body, sizeof body);
    check_close(strcmp(heading, "Quit termica?") == 0 &&
                strstr(body, "5 panes in this window") &&
                strstr(body, "\"cargo build\", \"ssh prod\", \"htop\" and 2 more") &&
                strstr(body, "Quitting ends them"),
                "close guard: the quit dialog names three panes and counts the rest");

    close_guard_describe(CLOSE_GUARD_PANE, 1, NULL, 0, heading, sizeof heading,
                         body, sizeof body);
    check_close(strcmp(heading, "Close pane?") == 0 &&
                strstr(body, "A program is still running in this pane"),
                "close guard: an untitled pane still gets a clear message");

    check_close(strcmp(close_guard_button(CLOSE_GUARD_WINDOW), "Quit") == 0 &&
                strcmp(close_guard_button(CLOSE_GUARD_TAB), "Close tab") == 0,
                "close guard: confirm buttons name the action");
}

static const char *test_cwd(const Pane *pane, void *ctx)
{
    static char buffer[32];
    (void)ctx;
    snprintf(buffer, sizeof buffer, "/work/%u", (unsigned)pane->id);
    return buffer;
}

/* Pane "logs" was started from Lua as wsl -d Ubuntu with one variable. */
static uint32_t profiled_pane;
static SpawnProfile profile;

static const SpawnProfile *test_profile(const Pane *pane, void *ctx)
{
    static const char *const argv[] = { "wsl", "-d", "Ubuntu" };
    static const SettingsEnv env[] = { { "AGENT", "1" } };
    (void)ctx;
    if (pane->id != profiled_pane)
        return NULL;
    if (profile.argc == 0)
        spawn_profile_set(&profile, argv, 3, env, 1);
    return &profile;
}

static Tab *add_tab(Layout *layout, Workspace *ws)
{
    Pane *pane = layout_create_pane(layout, 0, NULL);
    return pane ? layout_add_tab(layout, ws, pane) : NULL;
}

static void test_closed_tabs(void)
{
    Layout layout;
    ClosedTabs stack = {0};
    Workspace *ws;
    Tab *tab;
    Pane *a, *b, *c;
    ClosedTab *closed;
    bool split;

    layout_init(&layout);
    ws = layout_add_workspace(&layout, "main");
    add_tab(&layout, ws);
    tab = add_tab(&layout, ws);
    a = tab ? layout_find_pane(&layout, tab->active_pane_id) : NULL;
    b = layout_create_pane(&layout, 0, NULL);
    c = layout_create_pane(&layout, 0, NULL);
    split = a && b && c &&
            layout_split_pane(&layout, tab, a->id, SPLIT_LEFT_RIGHT, 0.3f, b) &&
            layout_split_pane(&layout, tab, b->id, SPLIT_TOP_BOTTOM, 0.6f, c);
    check_close(split, "closed tabs: test layout builds three panes");
    if (!split) {
        layout_free(&layout, NULL, NULL);
        return;
    }
    tab->active_pane_id = b->id;
    tab->zoomed_pane_id = c->id;
    strcpy(tab->title, "build");
    strcpy(b->title_override, "logs");
    profiled_pane = b->id;

    check_close(closed_tabs_push(&stack, &layout, ws, 1, test_cwd, test_profile, NULL) &&
                stack.count == 1,
                "closed tabs: a closing tab is remembered");
    closed = closed_tabs_pop(&stack);
    check_close(closed && stack.count == 0 && closed->pane_count == 3 &&
                closed->index == 1 && closed->workspace_id == ws->id &&
                strcmp(closed->title, "build") == 0,
                "closed tabs: position, title and pane count are kept");
    if (closed) {
        const SplitNode *root = closed->root;
        int active = closed->active_slot;
        int zoomed = closed->zoomed_slot;
        bool tree = root && root->kind == SPLIT_NODE_BRANCH &&
                    root->dir == SPLIT_LEFT_RIGHT && root->ratio > 0.29f &&
                    root->ratio < 0.31f &&
                    root->first->kind == SPLIT_NODE_LEAF &&
                    root->second->kind == SPLIT_NODE_BRANCH &&
                    root->second->dir == SPLIT_TOP_BOTTOM &&
                    root->second->parent == root &&
                    root->first->pane_id < 3 &&
                    root->second->first->pane_id < 3 &&
                    root->second->second->pane_id < 3;
        check_close(tree, "closed tabs: split directions, ratios and nesting are kept");
        check_close(active >= 0 && active < 3 &&
                    strcmp(closed->panes[active].title_override, "logs") == 0 &&
                    zoomed >= 0 && zoomed != active,
                    "closed tabs: focus, zoom and pane titles are kept");
        check_close(closed->panes[0].cwd && strncmp(closed->panes[0].cwd, "/work/", 6) == 0,
                    "closed tabs: each pane's working directory is kept");
        check_close(closed->panes[active].profile.argc == 3 &&
                    strcmp(closed->panes[active].profile.argv[2], "Ubuntu") == 0 &&
                    closed->panes[active].profile.env_count == 1 &&
                    strcmp(closed->panes[active].profile.env[0].key, "AGENT") == 0 &&
                    closed->panes[zoomed].profile.argc == 0 &&
                    closed->panes[zoomed].profile.env_count == 0,
                    "closed tabs: each pane's program and environment are kept");
        spawn_profile_free(&profile);
        closed_tab_free(closed);
    }

    for (int i = 0; i < CLOSED_TABS_MAX + 3; i++)
        closed_tabs_push(&stack, &layout, ws, i % 2, NULL, NULL, NULL);
    check_close(stack.count == CLOSED_TABS_MAX,
                "closed tabs: the stack is bounded and drops the oldest");
    closed = closed_tabs_pop(&stack);
    check_close(closed && closed->index == (CLOSED_TABS_MAX + 2) % 2 &&
                closed->panes[0].cwd == NULL,
                "closed tabs: pop returns the most recent close");
    closed_tabs_put_back(&stack, closed);
    check_close(stack.count == CLOSED_TABS_MAX &&
                stack.items[CLOSED_TABS_MAX - 1] == closed,
                "closed tabs: a failed reopen goes back on top");
    check_close(!closed_tabs_push(&stack, &layout, ws, 7, NULL, NULL, NULL),
                "closed tabs: an out-of-range tab is refused");
    closed_tabs_clear(&stack);
    check_close(stack.count == 0 && closed_tabs_pop(&stack) == NULL,
                "closed tabs: clear empties the stack");

    layout_free(&layout, NULL, NULL);
}

static void test_move_tab(void)
{
    Layout layout;
    Workspace *ws;
    Tab *tabs[4];
    bool built = true;

    layout_init(&layout);
    ws = layout_add_workspace(&layout, "main");
    for (int i = 0; i < 4; i++) {
        tabs[i] = add_tab(&layout, ws);
        built = built && tabs[i];
    }
    if (!built) {
        check_close(false, "layout: move-tab fixture builds");
        layout_free(&layout, NULL, NULL);
        return;
    }
    ws->active_tab = 3;
    layout_move_tab(ws, 3, 1);
    check_close(ws->tabs[0] == tabs[0] && ws->tabs[1] == tabs[3] &&
                ws->tabs[2] == tabs[1] && ws->tabs[3] == tabs[2] &&
                ws->active_tab == 1,
                "layout: moving a tab left shifts the others and keeps focus on it");
    layout_move_tab(ws, 0, 99);
    check_close(ws->tabs[3] == tabs[0] && ws->tabs[0] == tabs[3] &&
                ws->active_tab == 0,
                "layout: moving past the end clamps; the active tab follows its tab");
    check_close(!layout_move_tab(ws, 4, 0),
                "layout: moving a missing tab is refused");
    layout_free(&layout, NULL, NULL);
}

int close_guard_selftest(void)
{
    failures = 0;
    test_sanitize();
    test_describe();
    test_closed_tabs();
    test_move_tab();
    return failures;
}
