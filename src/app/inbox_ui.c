/* termica - the notification inbox in the window. See inbox_ui.h. */
#include "inbox_ui.h"

#include "app.h"
#include "palette.h"
#include "palette_ui.h"
#include "toast.h"
#include "i18n.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

/* Refills an open inbox so it shows the change, keeping the selection. */
static void changed(App *app)
{
    Palette *p = &app->palette;
    app->needs_redraw = true;
    if (!p->open || !app->palette_inbox)
        return;
    int selected = p->selected;
    char query[PALETTE_QUERY_MAX];
    snprintf(query, sizeof query, "%s", p->query);
    palette_clear(p);
    inbox_ui_fill(app, p);
    palette_set_query(p, query);
    palette_move(p, selected);
}

void inbox_ui_record(App *app, const Pane *pane, InboxKind kind, const char *title,
                     const char *body, bool read)
{
    SDL_Time now = 0;
    if (!pane)
        return;
    if (!SDL_GetCurrentTime(&now))
        now = 0;
    inbox_add(&app->inbox, pane->id, pane->session ? pane->session->tab_id : 0, kind,
              title, body, now, read);
    changed(app);
}

void inbox_ui_pane_viewed(App *app, uint32_t pane_id)
{
    if (inbox_mark_pane_read(&app->inbox, pane_id))
        changed(app);
}

void inbox_ui_open(App *app)
{
    palette_ui_open(app, "");
    palette_clear(&app->palette);
    app->palette_inbox = true;
    inbox_ui_fill(app, &app->palette);
    palette_set_query(&app->palette, "");
}

/* Where an entry came from now: "Tab 2", "work · Tab 1", or "closed". */
static void source_name(App *app, const InboxEntry *e, char *out, size_t cap)
{
    const Pane *pane = layout_find_pane(&app->layout, e->pane_id);
    uint32_t tab_id = pane && pane->session ? pane->session->tab_id : 0;
    for (int w = 0; tab_id && w < app->layout.workspace_count; w++) {
        const Workspace *ws = app->layout.workspaces[w];
        for (int t = 0; t < ws->tab_count; t++) {
            if (ws->tabs[t]->id != tab_id)
                continue;
            if (w == app->layout.active_workspace)
                snprintf(out, cap, TR("Tab %d"), t + 1);
            else
                snprintf(out, cap, TR("%s \xC2\xB7 Tab %d"), ws->name, t + 1);
            return;
        }
    }
    snprintf(out, cap, "%s", TR("closed"));
}

void inbox_ui_fill(App *app, Palette *p)
{
    for (int i = app->inbox.count - 1; i >= 0; i--) {
        const InboxEntry *e = &app->inbox.entries[i];
        char source[96], label[PALETTE_LABEL_MAX], detail[PALETTE_DETAIL_MAX], key[32];
        SDL_DateTime dt;

        source_name(app, e, source, sizeof source);
        /* OSC 9 has no title: just the text. */
        snprintf(label, sizeof label, "%s %s%s%s", e->read ? " " : "\xE2\x97\x8F",
                 e->title, e->title[0] && e->body[0] ? ": " : "", e->body);
        if (e->time && SDL_TimeToDateTime(e->time, &dt, true))
            snprintf(detail, sizeof detail, "%s  %02d:%02d", source, dt.hour, dt.minute);
        else
            snprintf(detail, sizeof detail, "%s", source);
        snprintf(key, sizeof key, "inbox:%u", e->id);
        (void)palette_add(p, PALETTE_NOTIFICATION, e->id, label, detail, key);
    }
}

bool inbox_ui_jump(App *app, uint32_t id)
{
    InboxEntry *e = inbox_find(&app->inbox, id);
    if (!e)
        return false;
    uint32_t pane_id = e->pane_id;
    (void)inbox_mark_read(&app->inbox, id);
    Pane *pane = layout_find_pane(&app->layout, pane_id);
    if (!pane || !pane->session || !app_focus_tab_id(app, pane->session->tab_id)) {
        toast_show(TOAST_INFO, TR("The pane that sent this notification was closed"));
        app->needs_redraw = true;
        return false;
    }
    app_focus_pane(app, pane->id);
    inbox_ui_pane_viewed(app, pane->id);
    attention_clear(&pane->session->attention);
    pane->session->lua_tab_title_valid = false;
    app->needs_redraw = true;
    return true;
}

void inbox_ui_mark_all_read(App *app)
{
    int n = inbox_mark_all_read(&app->inbox);
    changed(app);
    if (!app->palette.open)
        toast_show(TOAST_INFO, n ? TR("Notifications marked read") : TR("No unread notifications"));
}

void inbox_ui_clear(App *app)
{
    inbox_clear(&app->inbox);
    changed(app);
    if (!app->palette.open)
        toast_show(TOAST_INFO, TR("Notification inbox cleared"));
}

void inbox_ui_dismiss(App *app, uint32_t id)
{
    if (inbox_remove(&app->inbox, id))
        changed(app);
}
