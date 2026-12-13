/*
 * termica - command palette model self tests (IP-103).
 */
#include "palette.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int failures;

static void check_palette(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static const char *first_label(const Palette *p)
{
    return p->result_count ? p->entries[p->results[0]].label : "";
}

static bool has_only_kind(const Palette *p, PaletteKind kind)
{
    for (int i = 0; i < p->result_count; i++)
        if (p->entries[p->results[i]].kind != kind)
            return false;
    return p->result_count > 0;
}

int palette_selftest(void)
{
    Palette p = { 0 };
    uint16_t positions[PALETTE_MATCH_MAX];
    int count = 0;

    failures = 0;

    check_palette(palette_score("nt", "New tab", positions, PALETTE_MATCH_MAX, &count) > 0 &&
                      count == 2 && positions[0] == 0 && positions[1] == 4,
                  "palette: letters match at word starts, with their positions");
    check_palette(palette_score("xyz", "New tab", nullptr, 0, nullptr) < 0 &&
                      palette_score("tabnew", "New tab", nullptr, 0, nullptr) < 0,
                  "palette: letters out of order or missing do not match");
    check_palette(palette_score("NEW", "new tab", nullptr, 0, nullptr) > 0,
                  "palette: matching ignores case");
    check_palette(palette_score("sp", "Split pane right", nullptr, 0, nullptr) >
                      palette_score("sp", "Close the session panel", nullptr, 0, nullptr),
                  "palette: a word-start match beats a scattered one");
    check_palette(palette_score("tab", "New tab", nullptr, 0, nullptr) >
                      palette_score("tab", "Toggle a border", nullptr, 0, nullptr),
                  "palette: consecutive letters beat a spread-out match");

    palette_add(&p, PALETTE_ACTION, 1, "New tab", "Ctrl+Shift+T", "action:new_tab");
    palette_add(&p, PALETTE_ACTION, 2, "Close tab", "Ctrl+Shift+W", "action:close_tab");
    palette_add(&p, PALETTE_ACTION, 3, "Split pane right", "Ctrl+Shift+Right", "action:split_right");
    palette_add(&p, PALETTE_LUA, 0, "Deploy staging", "Lua", "lua:deploy");
    palette_add(&p, PALETTE_THEME, 0, "Tokyo Night", "theme", "theme:tokyo-night");
    palette_add(&p, PALETTE_THEME, 0, "Catppuccin Latte", "theme", "theme:catppuccin-latte");
    palette_add(&p, PALETTE_TAB, 7, "Tab 1: pwsh", "C:\\work", "tab:7");
    palette_add(&p, PALETTE_WORKSPACE, 0, "Workspace 1", "", "workspace:0");
    palette_add(&p, PALETTE_SHELL, 0, "New tab: PowerShell", "pwsh", "shell:pwsh");
    palette_add(&p, PALETTE_DIRECTORY, 0, "C:\\work\\termica", "new tab here", "dir:C:\\work\\termica");

    palette_set_query(&p, "");
    check_palette(p.result_count == p.count && strcmp(first_label(&p), "New tab") == 0,
                  "palette: an empty query lists everything in order");
    palette_set_query(&p, "spr");
    check_palette(strcmp(first_label(&p), "Split pane right") == 0,
                  "palette: the best match comes first");
    palette_set_query(&p, "#");
    check_palette(p.result_count == 2 && has_only_kind(&p, PALETTE_THEME),
                  "palette: # lists only themes");
    palette_set_query(&p, "# latte");
    check_palette(p.result_count == 1 && strcmp(first_label(&p), "Catppuccin Latte") == 0,
                  "palette: text after a prefix filters within it");
    palette_set_query(&p, ">");
    check_palette(p.result_count == 4,
                  "palette: > lists actions and Lua commands");
    palette_set_query(&p, "@");
    check_palette(p.result_count == 3,
                  "palette: @ lists tabs, workspaces and shells");
    palette_set_query(&p, "/");
    check_palette(has_only_kind(&p, PALETTE_DIRECTORY),
                  "palette: / lists folders");
    palette_set_query(&p, "staging");
    check_palette(strcmp(first_label(&p), "Deploy staging") == 0,
                  "palette: Lua commands are searched with the rest");
    palette_set_query(&p, "shift+w");
    check_palette(strcmp(first_label(&p), "Close tab") == 0,
                  "palette: the detail (a chord) is searched too");

    palette_touch(&p, "action:close_tab");
    palette_touch(&p, "theme:tokyo-night");
    palette_set_query(&p, "");
    check_palette(strcmp(first_label(&p), "Tokyo Night") == 0 &&
                      strcmp(p.entries[p.results[1]].label, "Close tab") == 0,
                  "palette: recently used entries come first, newest first");
    palette_touch(&p, "action:close_tab");
    palette_set_query(&p, "");
    check_palette(strcmp(first_label(&p), "Close tab") == 0 && p.mru_count == 2,
                  "palette: using an entry again moves it to the front");

    palette_set_query(&p, "ta");
    palette_move(&p, 1);
    check_palette(p.selected == 1 && palette_selected(&p) != nullptr, "palette: arrows move the selection");
    palette_move(&p, -10);
    check_palette(p.selected == 0, "palette: the selection stops at the top");
    palette_set_query(&p, "zzzz");
    check_palette(p.result_count == 0 && palette_selected(&p) == nullptr,
                  "palette: no match selects nothing");

    palette_set_query(&p, "ab");
    palette_insert(&p, "\xC3\xA9");
    palette_backspace(&p);
    check_palette(strcmp(p.query, "ab") == 0 && p.cursor == 2,
                  "palette: backspace removes a whole UTF-8 character");

    /* 1,000 entries: build and filter well under the 50 ms budget. */
    {
        char label[64], key[64];
        clock_t started = clock();
        double ms;

        palette_clear(&p);
        for (int i = 0; i < 1000; i++) {
            snprintf(label, sizeof label, "Command number %d for the workspace", i);
            snprintf(key, sizeof key, "lua:cmd%d", i);
            palette_add(&p, PALETTE_LUA, i, label, "Lua", key);
        }
        palette_set_query(&p, "");
        palette_set_query(&p, "cmd 99");
        palette_set_query(&p, "nfw");
        ms = (double)(clock() - started) * 1000.0 / CLOCKS_PER_SEC;
        check_palette(p.result_count > 0 && ms < 50.0,
                      "palette: 1,000 entries build and filter in under 50 ms");
    }

    palette_free(&p);
    return failures;
}
