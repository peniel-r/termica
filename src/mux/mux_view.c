#include "mux_view.h"

#include "mux_server.h"
#include "session.h"
#include "cast.h"

#include <SDL3/SDL.h>

#include <stdlib.h>
#include <string.h>

typedef struct WireText {
    const uint8_t *bytes;
    size_t length;
} WireText;

typedef struct Replica {
    uint32_t id, tab_id;
    uint16_t cols, rows;
    bool exited;
    WireText cwd, title;
    Pane *previous;
} Replica;

typedef struct Leaf {
    uint32_t id, tab_id;
} Leaf;

typedef struct StateSnapshot {
    Layout layout;
    uint32_t ids[LAYOUT_MAX_WORKSPACES + 2 * LAYOUT_MAX_PANES];
    size_t id_count;
    Leaf leaves[LAYOUT_MAX_PANES];
    size_t leaf_count;
} StateSnapshot;

static bool read_text(MuxReader *r, WireText *text, size_t cap)
{
    const size_t start = r->pos;
    if (!mux_read_str(r, NULL, 0) || r->pos - start - 2 >= cap)
        return false;
    *text = (WireText){r->data + start + 2, r->pos - start - 2};
    return true;
}

static void update_text(char *dest, WireText text, bool *changed)
{
    if (strlen(dest) == text.length && !memcmp(dest, text.bytes, text.length))
        return;
    memcpy(dest, text.bytes, text.length);
    dest[text.length] = '\0';
    *changed = true;
}

static bool read_grid(MuxReader *r, uint16_t *cols, uint16_t *rows)
{
    return mux_read_u16(r, cols) && mux_read_u16(r, rows) &&
           *cols > 0 && *cols <= MUX_GRID_MAX && *rows > 0 && *rows <= MUX_GRID_MAX;
}

static bool read_exited(MuxReader *r, bool *exited)
{
    uint8_t value;
    if (!mux_read_u8(r, &value) || value > 1)
        return false;
    *exited = value != 0;
    return true;
}

static bool register_id(StateSnapshot *snapshot, uint32_t id)
{
    if (!id || id == UINT32_MAX || snapshot->id_count == sizeof snapshot->ids / sizeof *snapshot->ids)
        return false;
    for (size_t i = 0; i < snapshot->id_count; ++i)
        if (snapshot->ids[i] == id)
            return false;
    snapshot->ids[snapshot->id_count++] = id;
    if (id >= snapshot->layout.next_id)
        snapshot->layout.next_id = id + 1;
    return true;
}

static bool collect_leaves(StateSnapshot *snapshot, const SplitNode *node, uint32_t tab_id)
{
    if (node->kind == SPLIT_NODE_BRANCH)
        return collect_leaves(snapshot, node->first, tab_id) &&
               collect_leaves(snapshot, node->second, tab_id);
    if (snapshot->leaf_count == LAYOUT_MAX_PANES || !register_id(snapshot, node->pane_id))
        return false;
    snapshot->leaves[snapshot->leaf_count++] = (Leaf){node->pane_id, tab_id};
    return true;
}

static bool read_tab(StateSnapshot *snapshot, Workspace *ws, MuxReader *r)
{
    uint8_t pinned = 0;
    Tab *tab = calloc(1, sizeof *tab);
    if (!tab)
        return false;
    ws->tabs[ws->tab_count++] = tab;
    if (!mux_read_u32(r, &tab->id) || !register_id(snapshot, tab->id) ||
        !mux_read_str(r, tab->title, sizeof tab->title) ||
        !mux_read_u8(r, &tab->color) || !mux_read_u8(r, &pinned) || pinned > 1 ||
        !mux_read_str(r, tab->icon, sizeof tab->icon) ||
        !mux_read_u32(r, &tab->active_pane_id) || !mux_read_u32(r, &tab->zoomed_pane_id))
        return false;
    tab->pinned = pinned != 0;
    tab->root = mux_server_read_tree(r);
    size_t start = snapshot->leaf_count;
    if (!tab->root || !collect_leaves(snapshot, tab->root, tab->id))
        return false;
    bool active = false, zoom = tab->zoomed_pane_id == 0;
    for (size_t i = start; i < snapshot->leaf_count; ++i) {
        uint32_t id = snapshot->leaves[i].id;
        active |= id == tab->active_pane_id;
        zoom |= id == tab->zoomed_pane_id;
    }
    return active && zoom;
}

static bool read_workspaces(StateSnapshot *snapshot, MuxReader *r)
{
    uint32_t active_ws, count;
    if (!mux_read_u32(r, &active_ws) || !mux_read_u32(r, &count) ||
        count > LAYOUT_MAX_WORKSPACES || (count ? active_ws >= count : active_ws != 0))
        return false;
    snapshot->layout.active_workspace = (int)active_ws;
    for (uint32_t i = 0; i < count; ++i) {
        Workspace *ws = calloc(1, sizeof *ws);
        if (!ws)
            return false;
        snapshot->layout.workspaces[snapshot->layout.workspace_count++] = ws;
        uint32_t active_tab, tabs;
        if (!mux_read_u32(r, &ws->id) || !register_id(snapshot, ws->id) ||
            !mux_read_str(r, ws->name, sizeof ws->name) ||
            !mux_read_u32(r, &active_tab) || !mux_read_u32(r, &tabs) ||
            tabs > LAYOUT_MAX_TABS || (tabs ? active_tab >= tabs : active_tab != 0))
            return false;
        ws->active_tab = (int)active_tab;
        for (uint32_t j = 0; j < tabs; ++j)
            if (!read_tab(snapshot, ws, r))
                return false;
    }
    return true;
}

static bool read_replicas(StateSnapshot *snapshot, Replica *replicas, MuxReader *r)
{
    uint32_t count;
    if (!mux_read_u32(r, &count) || count != snapshot->leaf_count)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        Replica *replica = &replicas[i];
        if (!mux_read_u32(r, &replica->id) || !replica->id ||
            !read_grid(r, &replica->cols, &replica->rows) || !read_exited(r, &replica->exited) ||
            !read_text(r, &replica->cwd, sizeof ((Term *)0)->pwd) ||
            !read_text(r, &replica->title, sizeof ((Term *)0)->title))
            return false;
        size_t j = 0;
        while (j < count && snapshot->leaves[j].id != replica->id)
            ++j;
        if (j == count)
            return false;
        replica->tab_id = snapshot->leaves[j].tab_id;
        snapshot->leaves[j].id = 0; /* Consume the matching leaf exactly once. */
    }
    return r->pos == r->len;
}

static bool send_remote(void *ctx, uint32_t id, const void *data, size_t length)
{
    return mux_client_send_input(ctx, id, data, length);
}

static void free_replica(Pane *pane, void *ctx)
{
    (void)ctx;
    if (pane->session) {
        session_free(pane->session);
        free(pane->session);
    }
}

static void resize_replica(Session *session, uint16_t cols, uint16_t rows)
{
    Term *term = &session->term;
    if (term->columns != cols || term->rows != rows)
        session_resize(session, cols, rows, term->cell_width, term->cell_height);
}

static bool apply_state(Layout *layout, MuxClient *client, MuxReader *r)
{
    StateSnapshot snapshot = {0};
    Replica replicas[LAYOUT_MAX_PANES];
    Layout *next = &snapshot.layout;
    next->next_id = layout->next_id;
    if (!read_workspaces(&snapshot, r) || !read_replicas(&snapshot, replicas, r))
        goto fail;

    /* Prepare all new sessions first. Sessions borrowed from the current
     * layout are not modified or transferred until no fallible work remains. */
    for (size_t i = 0; i < snapshot.leaf_count; ++i) {
        Replica *replica = &replicas[i];
        Pane *pane = calloc(1, sizeof *pane);
        if (!pane)
            goto fail;
        pane->id = replica->id;
        next->panes[next->pane_count++] = pane;
        replica->previous = layout_find_pane(layout, pane->id);
        if (replica->previous)
            continue;
        Session *session = calloc(1, sizeof *session);
        if (!session)
            goto fail;
        if (!term_init(&session->term, replica->cols, replica->rows)) {
            free(session);
            goto fail;
        }
        pane->session = session;
    }
    for (size_t i = 0; i < snapshot.leaf_count; ++i) {
        const Replica *replica = &replicas[i];
        Pane *pane = next->panes[i];
        if (replica->previous) {
            pane->session = replica->previous->session;
            replica->previous->session = NULL;
        }
        Session *s = pane->session;
        s->tab_id = replica->tab_id;
        s->remote_send = send_remote;
        s->remote_ctx = client;
        s->remote_id = pane->id;
        s->shell_exited = replica->exited;
        s->lua_tab_title_valid = false;
        update_text(s->term.pwd, replica->cwd, &s->term.pwd_changed);
        update_text(s->term.title, replica->title, &s->term.title_changed);
        resize_replica(s, replica->cols, replica->rows);
    }
    layout_free(layout, free_replica, NULL);
    *layout = *next;
    return true;

fail:
    layout_free(next, free_replica, NULL);
    return false;
}

static bool apply_pane(Session *session, MuxReader *r)
{
    uint16_t cols, rows, decoded_cols, decoded_rows, count;
    bool exited;
    Term fresh;
    if (!read_grid(r, &cols, &rows) || !read_exited(r, &exited) ||
        !mux_read_u16(r, &count) || count > TERM_USER_VARS_MAX)
        return false;
    TermUserVar vars[TERM_USER_VARS_MAX];
    for (unsigned i = 0; i < count; i++) {
        if (!mux_read_str(r, vars[i].key, sizeof vars[i].key) ||
            !mux_read_str(r, vars[i].value, sizeof vars[i].value))
            return false;
    }
    if (r->pos == r->len || !term_init_snapshot(&fresh, cols, rows, r->data + r->pos, r->len - r->pos))
        return false;
    if (ghostty_terminal_get(fresh.handle, GHOSTTY_TERMINAL_DATA_COLS, &decoded_cols) != GHOSTTY_SUCCESS ||
        ghostty_terminal_get(fresh.handle, GHOSTTY_TERMINAL_DATA_ROWS, &decoded_rows) != GHOSTTY_SUCCESS ||
        decoded_cols != cols || decoded_rows != rows ||
        ghostty_terminal_set(fresh.handle, GHOSTTY_TERMINAL_OPT_USERDATA, &session->term) != GHOSTTY_SUCCESS) {
        term_free(&fresh);
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        if (!term_set_user_var(&fresh, vars[i].key, vars[i].value)) {
            term_free(&fresh);
            return false;
        }
    }

    /* Cwd and title were carried by STATE_SNAPSHOT, not by parser callbacks
     * during binary decode. The replica still has no terminal reply writer. */
    Term *old = &session->term;
    memcpy(fresh.pwd, old->pwd, strlen(old->pwd) + 1);
    memcpy(fresh.title, old->title, strlen(old->title) + 1);
    fresh.pwd_changed = old->pwd_changed;
    fresh.title_changed = old->title_changed;
    fresh.cell_width = old->cell_width;
    fresh.cell_height = old->cell_height;
    fresh.progress_changed = true;
    term_free(old);
    *old = fresh;
    search_invalidate(&session->search);
    session->select = (SelectionDrag){0};
    session->mouse_held = session->bar_drag = false;
    session->autoscroll = 0;
    session->shell_exited = exited;
    session->lua_tab_title_valid = false;
    session->remote_synced = true;
    return true;
}

bool mux_view_apply(Layout *layout, MuxClient *client, const MuxEvent *event)
{
    if (!event->payload || event->length > MUX_MAX_MSG_BYTES)
        return false;
    MuxReader r = {event->payload, event->length, 0};
    if (event->type == MUX_MSG_STATE_SNAPSHOT)
        return apply_state(layout, client, &r);

    uint32_t id;
    if (!mux_read_u32(&r, &id))
        return false;
    Pane *pane = layout_find_pane(layout, id);
    if (!pane || !pane->session)
        return false;
    Session *session = pane->session;
    if (event->type != MUX_MSG_PANE_SNAPSHOT && !session->remote_synced)
        return false;
    switch (event->type) {
    case MUX_MSG_PANE_SNAPSHOT:
        return apply_pane(session, &r);
    case MUX_MSG_OUTPUT: {
        if (r.pos == r.len)
            return false;
        bool running = session->term.command_running;
        term_write(&session->term, r.data + r.pos, r.len - r.pos);
        if (session->cast)
            cast_output(session->cast, SDL_GetTicksNS(), r.data + r.pos, r.len - r.pos);
        search_output_changed(&session->search, &session->term);
        if (running != session->term.command_running || session->term.title_changed || session->term.pwd_changed)
            session->lua_tab_title_valid = false;
        return true;
    }
    case MUX_MSG_PANE_EXITED: {
        uint32_t code;
        if (!mux_read_u32(&r, &code) || r.pos != r.len)
            return false;
        session->shell_exited = true;
        session->lua_tab_title_valid = false;
        return true;
    }
    case MUX_MSG_RESIZE: {
        uint16_t cols, rows;
        if (!read_grid(&r, &cols, &rows) || r.pos != r.len)
            return false;
        resize_replica(session, cols, rows);
        return true;
    }
    case MUX_MSG_USER_VAR: {
        char key[TERM_USER_VAR_KEY_MAX], value[TERM_USER_VAR_VAL_MAX];
        return mux_read_str(&r, key, sizeof key) && mux_read_str(&r, value, sizeof value) &&
               r.pos == r.len && term_set_user_var(&session->term, key, value);
    }
    default:
        return false;
    }
}
