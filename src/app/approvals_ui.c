/*
 * termica - the agent approval queue in the window (IP-306). See
 * approvals_ui.h.
 *
 * Strict C23.
 */
#include "approvals_ui.h"

#include "agent_ledger_store.h"
#include "app.h"
#include "automation.h"
#include "chrome.h"
#include "dialogs.h"
#include "export.h"
#include "inbox_ui.h"
#include "ipc.h"
#include "keys.h"
#include "lua_engine.h"
#include "palette.h"
#include "palette_ui.h"
#include "paste_guard.h"
#include "pty.h"
#include "redact.h"
#include "toast.h"
#include "i18n.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define APPROVALS_SLOTS (APPROVALS_PENDING_MAX + APPROVALS_DONE_MAX)
#define CARD_BUTTONS    5
#define CARD_PREVIEW_LINES 8

typedef enum CardButton : uint8_t {
    CARD_APPROVE = 0,
    CARD_SESSION,
    CARD_DENY,
    CARD_NEXT,
    CARD_GOTO,
} CardButton;

typedef struct ApprovalsUi {
    Approvals        *q;
    AgentLedgerStore *store;
    char              run_prefix[16];   /* ledger ids: "<run>-<request>" */
    uint32_t          sent_count;       /* ids of `sent`/`observed` entries */
    uint32_t          card_id;          /* the request on the card, 0 none */
    bool              viewing;          /* the card shows `entry` instead  */
    AgentLedgerEntry  entry;
    uint64_t          armed_at_ms;
    SDL_TimerID       timer;
    uint64_t          timer_due_ms;
    uint64_t          link_base[APPROVALS_SLOTS]; /* newest block before the run */
    int               linking;          /* requests waiting for a block     */
    uint32_t          palette_changes;  /* queue view last filled at        */
    uint64_t          ledger_changes;
    SDL_FRect         buttons[CARD_BUTTONS];
    bool              button_shown[CARD_BUTTONS];
    ApprovalRule      rules[APPROVAL_RULES_MAX];
} ApprovalsUi;

/* release_pane has no App; there is one window per process. */
static App *g_app;

static uint64_t ticks(void)
{
    return SDL_GetTicks();
}

static int64_t wall_offset_ms(void)
{
    SDL_Time now = 0;

    if (!SDL_GetCurrentTime(&now))
        return 0;
    return (int64_t)(now / 1000000) - (int64_t)SDL_GetTicks();
}

static void copy_text(char *out, size_t cap, const char *text)
{
    snprintf(out, cap, "%s", text ? text : "");
}

/* ---- panes and tabs --------------------------------------------------- */

static Pane *pane_of_session(App *app, const Session *s)
{
    for (int i = 0; s && i < app->layout.pane_count; i++)
        if (app->layout.panes[i]->session == s)
            return app->layout.panes[i];
    return nullptr;
}

static Pane *pane_of_tab(App *app, uint64_t tab_id)
{
    int index = -1;
    Session *s = tab_id ? app_session_by_tab_id(app, tab_id, &index) : nullptr;
    return pane_of_session(app, s);
}

/* "Tab 2", "work · Tab 1", or "a closed tab". */
static void tab_label(App *app, uint64_t tab_id, char *out, size_t cap)
{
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
    snprintf(out, cap, "%s", tab_id ? TR("a closed tab") : TR("no tab"));
}

static uint32_t workspace_of_pane(App *app, const Pane *pane)
{
    for (int w = 0; pane && pane->session && w < app->layout.workspace_count; w++) {
        const Workspace *ws = app->layout.workspaces[w];
        for (int t = 0; t < ws->tab_count; t++)
            if (ws->tabs[t]->id == pane->session->tab_id)
                return ws->id;
    }
    return 0;
}

static bool pane_in_front(App *app, const Pane *pane)
{
    return pane && app_window_focused(app) && pane == layout_active_pane(&app->layout);
}

static void go_to_pane(App *app, uint32_t pane_id)
{
    Pane *pane = layout_find_pane(&app->layout, pane_id);

    if (!pane || !pane->session || !app_focus_tab_id(app, pane->session->tab_id)) {
        toast_show(TOAST_INFO, TR("That pane has closed"));
        return;
    }
    app_focus_pane(app, pane->id);
    app->needs_redraw = true;
}

/* ---- lifecycle -------------------------------------------------------- */

static ApprovalsUi *ui_of(const App *app)
{
    return app ? app->approvals : nullptr;
}

void approvals_ui_init(App *app)
{
    char dir[1024];

    approvals_ui_init_ex(app, config_directory(dir, sizeof dir) ? dir : nullptr);
}

void approvals_ui_init_ex(App *app, const char *ledger_dir)
{
    ApprovalsUi *ui;
    SDL_Time now = 0;

    if (app->approvals)
        return;
    ui = (ApprovalsUi *)calloc(1, sizeof *ui);
    if (!ui)
        return;
    ui->q = approvals_create();
    if (!ui->q) {
        free(ui);
        return;
    }
    ui->store = agent_ledger_store_open(ledger_dir);
    (void)SDL_GetCurrentTime(&now);
    /* Request ids restart with each run; this keeps ledger ids unique. */
    snprintf(ui->run_prefix, sizeof ui->run_prefix, "%" PRIx64, (uint64_t)(now / 1000000000));
    app->approvals = ui;
    g_app = app;
}

static void sync(App *app);

void approvals_ui_shutdown(App *app)
{
    ApprovalsUi *ui = ui_of(app);

    if (!ui)
        return;
    if (ui->timer)
        SDL_RemoveTimer(ui->timer);
    (void)approvals_close_all(ui->q, ticks());
    ui->linking = 0;
    sync(app);
    agent_ledger_store_close(ui->store);
    approvals_destroy(ui->q);
    free(ui);
    app->approvals = nullptr;
    g_app = nullptr;
}

bool approvals_ui_gating(const App *app)
{
    return app && app->settings.agent_approval;
}

AgentLedgerStore *approvals_ui_ledger_store(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    return ui ? ui->store : nullptr;
}

/* ---- timer ------------------------------------------------------------ */

static Uint32 SDLCALL timer_fired(void *userdata, SDL_TimerID id, Uint32 interval)
{
    SDL_Event event;

    (void)userdata;
    (void)id;
    (void)interval;
    SDL_zero(event);
    event.type = SDL_EVENT_USER;
    event.user.code = APP_EVENT_APPROVALS;
    SDL_PushEvent(&event);
    return 0;
}

static void push_tick(void)
{
    (void)timer_fired(nullptr, 0, 0);
}

/* Only while something is pending, the card is arming or counting down, or
 * a run waits to be linked to its block. */
static void schedule(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    uint64_t now = ticks();
    uint64_t due = approvals_next_deadline(ui->q);

    if (ui->card_id && !ui->viewing) {
        uint64_t next = ui->armed_at_ms > now ? ui->armed_at_ms : now + 1000u;
        if (!due || next < due)
            due = next;
    }
    for (int i = 0; ui->linking && i < APPROVALS_SLOTS; i++) {
        const ApprovalRequest *r = &ui->q->slots[i];
        if (ui->q->used[i] && r->link_pane && (!due || r->link_until_ms < due))
            due = r->link_until_ms;
    }
    if (!due) {
        if (ui->timer)
            SDL_RemoveTimer(ui->timer);
        ui->timer = 0;
        ui->timer_due_ms = 0;
        return;
    }
    if (ui->timer && ui->timer_due_ms == due)
        return;
    if (ui->timer)
        SDL_RemoveTimer(ui->timer);
    ui->timer_due_ms = due;
    ui->timer = SDL_AddTimer(due > now ? (Uint32)SDL_min(due - now, 0x7fffffffu) : 1u,
                             timer_fired, nullptr);
}

/* ---- ledger ----------------------------------------------------------- */

static void ledger_add(App *app, const AgentLedgerEntry *e)
{
    ApprovalsUi *ui = ui_of(app);

    agent_ledger_store_add(ui->store, e, app->settings.agent_ledger);
}

static void log_request(App *app, const ApprovalRequest *r)
{
    AgentLedgerEntry *e = (AgentLedgerEntry *)malloc(sizeof *e);

    if (!e)
        return;
    agent_ledger_from_request(e, r, ui_of(app)->run_prefix, wall_offset_ms());
    ledger_add(app, e);
    free(e);
}

static void fill_tabs(App *app, AgentLedgerEntry *e, const Pane *origin, uint64_t target_tab)
{
    (void)app;
    e->origin_tab = origin && origin->session ? (uint32_t)origin->session->tab_id : 0;
    e->target_tab = (uint32_t)target_tab;
}

static void quick_entry(App *app, AgentLedgerEntry *e, const char *kind, const char *source,
                        AgentLedgerState state)
{
    ApprovalsUi *ui = ui_of(app);
    SDL_Time now = 0;

    memset(e, 0, sizeof *e);
    (void)SDL_GetCurrentTime(&now);
    snprintf(e->id, sizeof e->id, "%s-s%" PRIu32, ui->run_prefix, ++ui->sent_count);
    e->created_ms = (uint64_t)(now / 1000000);
    e->decided_ms = e->created_ms;
    copy_text(e->kind, sizeof e->kind, kind);
    copy_text(e->source, sizeof e->source, source);
    e->state = state;
    copy_text(e->decided_by, sizeof e->decided_by, "none");
}

static void agent_for(App *app, const Pane *origin, const char *asked, char *out, size_t cap)
{
    (void)app;
    out[0] = '\0';
    if (asked && asked[0]) {
        copy_text(out, cap, asked);
        return;
    }
    if (!origin || !origin->session)
        return;
    const char *name = term_get_user_var(&origin->session->term, "AGENT_NAME");
    if (name && name[0]) {
        copy_text(out, cap, name);
        return;
    }
    const ProgramStatus *ps = &origin->session->term.program_status;
    int top = program_status_top(ps);
    if (top >= 0)
        copy_text(out, cap, program_status_app(ps, top));
}

void approvals_ui_record_sent(App *app, const ApprovalsUiCall *call, uint64_t target_tab)
{
    approvals_ui_record_call(app, call, AGENT_LEDGER_SENT, target_tab);
}

void approvals_ui_record_call(App *app, const ApprovalsUiCall *call, AgentLedgerState state,
                              uint64_t target_tab)
{
    ApprovalsUi *ui = ui_of(app);
    AgentLedgerEntry *e;
    Pane *origin;
    Pane *target;
    char agent[APPROVAL_AGENT_MAX];

    if (!ui || !call)
        return;
    e = (AgentLedgerEntry *)malloc(sizeof *e);
    if (!e)
        return;
    origin = approvals_ui_origin(app, call->client_pid);
    target = pane_of_tab(app, target_tab);
    quick_entry(app, e, approvals_kind_name(call->kind), approvals_source_name(call->source),
                state);
    agent_for(app, origin, call->agent, agent, sizeof agent);
    program_status_sanitize(e->agent, sizeof e->agent, agent, strlen(agent));
    fill_tabs(app, e, origin, target_tab);
    if (call->cwd && call->cwd[0])
        program_status_sanitize(e->cwd, sizeof e->cwd, call->cwd, strlen(call->cwd));
    else if (target && target->session && term_pwd(&target->session->term))
        program_status_sanitize(e->cwd, sizeof e->cwd, term_pwd(&target->session->term),
                                strlen(term_pwd(&target->session->term)));
    if (call->reason && call->reason[0])
        program_status_sanitize(e->reason, sizeof e->reason, call->reason, strlen(call->reason));
    agent_ledger_set_command(e, call->command ? call->command : "", call->command_len);
    command_risk_classify(call->command ? call->command : "", call->command_len, nullptr,
                          &e->risk);
    ledger_add(app, e);
    free(e);
}

void approvals_ui_observed(App *app, const Pane *pane, const char *program,
                           const char *message)
{
    ApprovalsUi *ui = ui_of(app);
    AgentLedgerEntry *e;

    if (!ui || !pane || !pane->session)
        return;
    e = (AgentLedgerEntry *)malloc(sizeof *e);
    if (!e)
        return;
    quick_entry(app, e, "prompt", "osc7501", AGENT_LEDGER_OBSERVED);
    program_status_sanitize(e->agent, sizeof e->agent, program ? program : "",
                            program ? strlen(program) : 0);
    program_status_sanitize(e->reason, sizeof e->reason, message ? message : "",
                            message ? strlen(message) : 0);
    fill_tabs(app, e, pane, 0);
    if (term_pwd(&pane->session->term))
        program_status_sanitize(e->cwd, sizeof e->cwd, term_pwd(&pane->session->term),
                                strlen(term_pwd(&pane->session->term)));
    agent_ledger_set_command(e, "", 0);
    ledger_add(app, e);
    free(e);
}

/* ---- requests --------------------------------------------------------- */

Pane *approvals_ui_origin(App *app, uint32_t pid)
{
    if (!app || !pid)
        return nullptr;
    for (int i = 0; i < app->layout.pane_count; i++) {
        Pane *pane = app->layout.panes[i];
        if (pane->session && pane->session->pty && pty_owns_process(pane->session->pty, pid))
            return pane;
    }
    return nullptr;
}

/* The trusted project open in the origin pane's workspace, as rules. */
static bool project_rules(App *app, const Pane *origin, ApprovalProjectRules *out)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t ws = workspace_of_pane(app, origin);

    for (int i = 0; ws && i < app->project.open_count; i++) {
        const ProjectOpen *open = &app->project.open[i];
        const ProjectConfig *config = open->config;
        int n = 0;

        if (open->workspace_id != ws || !config || config->agent_rule_count <= 0)
            continue;
        for (int k = 0; k < config->agent_rule_count && n < APPROVAL_RULES_MAX; k++) {
            const ProjectAgentRule *src = &config->agent_rules[k];
            ApprovalRule *rule = &ui->rules[n++];
            const char *sep = strchr(open->root, '\\') ? "\\" : "/";

            memset(rule, 0, sizeof *rule);
            copy_text(rule->command, sizeof rule->command, src->command);
            copy_text(rule->prefix, sizeof rule->prefix, src->prefix);
            copy_text(rule->agent, sizeof rule->agent, src->agent);
            if (src->cwd[0] && strcmp(src->cwd, ".") != 0)
                snprintf(rule->cwd, sizeof rule->cwd, "%s%s%s", open->root, sep, src->cwd);
        }
        out->project_dir = open->root;
        out->file_hash = open->sha256;
        out->rules = ui->rules;
        out->count = n;
        out->origin_in_workspace = true;
        return true;
    }
    return false;
}

uint32_t approvals_ui_submit(App *app, const ApprovalsUiCall *call)
{
    ApprovalsUi *ui = ui_of(app);
    const char *roots[LAYOUT_MAX_WORKSPACES];
    ApprovalProjectRules rules = {};
    char agent[APPROVAL_AGENT_MAX];
    const char *pane_cwd = nullptr;
    const char *cwd = call ? call->cwd : nullptr;
    Pane *origin;
    uint32_t id;

    if (!ui || !call)
        return 0;
    origin = approvals_ui_origin(app, call->client_pid);
    agent_for(app, origin, call->agent, agent, sizeof agent);
    if (origin && origin->session)
        pane_cwd = term_pwd(&origin->session->term);
    if (!cwd || !cwd[0]) {
        /* send_text runs in its target's folder; the rest in the asker's. */
        Pane *target = call->kind == APPROVAL_SEND_TEXT ? pane_of_tab(app, call->target_tab)
                                                        : nullptr;
        cwd = target && target->session ? term_pwd(&target->session->term) : pane_cwd;
    }
    for (int i = 0; i < app->project.open_count; i++)
        roots[i] = app->project.open[i].root;

    ApprovalInput in = {
        .kind = call->kind,
        .source = call->source,
        .origin_pane = origin ? origin->id : 0,
        .origin_tab = origin && origin->session ? origin->session->tab_id : 0,
        .target_tab = call->target_tab,
        .agent = agent,
        .command = call->command ? call->command : "",
        .command_len = call->command ? call->command_len : 0,
        .cwd = cwd ? cwd : "",
        .pane_cwd = pane_cwd,
        .shell = call->shell,
        .reason = call->reason,
        .timeout_s = call->timeout_s,
        .roots = roots,
        .root_count = app->project.open_count,
        .payload = call->payload,
        .payload_len = call->payload_len,
    };
    approvals_set_timeout(ui->q, (uint32_t)app->settings.agent_approval_timeout);
    id = approvals_submit(ui->q, &in, project_rules(app, origin, &rules) ? &rules : nullptr,
                          ticks());
    sync(app);
    return id;
}

ApprovalRequest *approvals_ui_find(App *app, uint32_t id)
{
    ApprovalsUi *ui = ui_of(app);
    return ui ? approvals_find(ui->q, id) : nullptr;
}

static uint32_t requester_pane(App *app, uint32_t pid)
{
    Pane *pane = approvals_ui_origin(app, pid);
    return pane ? pane->id : 0;
}

bool approvals_ui_cancel(App *app, uint32_t id, uint32_t client_pid)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t pane = requester_pane(app, client_pid);

    /* A request from outside termica has no pane to cancel it from. */
    if (!ui || !pane || !approvals_cancel(ui->q, id, pane, ticks()))
        return false;
    sync(app);
    return true;
}

bool approvals_ui_report(App *app, uint32_t id, uint32_t client_pid, int32_t exit_code,
                         uint64_t duration_ms)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t pane = requester_pane(app, client_pid);

    if (!ui || !pane || !approvals_report(ui->q, id, pane, exit_code, duration_ms))
        return false;
    sync(app);
    return true;
}

/* ---- the life of a request -------------------------------------------- */

static void first_line(const char *text, size_t length, char *out, size_t cap)
{
    size_t n = 0;

    while (n < length && text[n] != '\r' && text[n] != '\n')
        n++;
    paste_guard_preview(text, n, out, cap);
    char *nl = strchr(out, '\n');
    if (nl)
        *nl = '\0';
}

static void summary_of(const ApprovalRequest *r, char *out, size_t cap)
{
    char line[128];

    first_line(r->command, r->command_len, line, sizeof line);
    snprintf(out, cap, TR("%s asks to run: %s"), r->agent[0] ? r->agent : TR("An agent"),
             line[0] ? line : TR("(the current input line)"));
}

static void announce(App *app, ApprovalRequest *r)
{
    ApprovalsUi *ui = ui_of(app);
    Pane *pane = r->origin_pane ? layout_find_pane(&app->layout, r->origin_pane) : nullptr;
    bool focused = app_window_focused(app);
    bool watched = pane_in_front(app, pane);
    char summary[256];
    char title[96];
    char where[96];

    r->announced = true;
    summary_of(r, summary, sizeof summary);
    if (pane)
        inbox_ui_record(app, pane, INBOX_BLOCKED, TR("Approval needed"), summary, watched);
    if (watched || (!pane && focused)) {
        if (!ui->card_id)
            approvals_ui_show(app, r->id);
    } else if (pane) {
        app_raise_attention(app, pane, ATTENTION_BLOCKED);
    }
    if (!focused) {
        if (pane && pane->session)
            tab_label(app, pane->session->tab_id, where, sizeof where);
        snprintf(title, sizeof title, "termica \xC2\xB7 %s",
                 pane ? where : TR("approval needed"));
        if (!app_notify_desktop(app, pane ? pane->id : 0, title, summary))
            toast_show(TOAST_WARNING, TR("The desktop could not display the notification"));
    } else if (!watched) {
        char chord[48] = "";
        char message[384];
        KeyAction route = pane ? KEY_ACTION_NEXT_ATTENTION : KEY_ACTION_APPROVAL_QUEUE;

        if (pane && pane->session)
            tab_label(app, pane->session->tab_id, where, sizeof where);
        else
            copy_text(where, sizeof where, TR("From outside termica"));
        if (keys_chord_for_action(&app->settings.keys, route, chord, sizeof chord))
            snprintf(message, sizeof message, "%s \xC2\xB7 %s \xE2\x80\x94 %s", where, summary,
                     chord);
        else
            snprintf(message, sizeof message, "%s \xC2\xB7 %s", where, summary);
        toast_show(TOAST_WARNING, message);
    }
    lua_engine_emit_approval(app->lua, app, false, r);
}

/* An approved send_text or new_tab is typed or started now. */
static void carry_out(App *app, ApprovalRequest *r)
{
    ApprovalsUi *ui = ui_of(app);
    uint64_t now = ticks();
    char error[160] = "";
    Session *target = nullptr;
    int index = -1;

    if (r->kind == APPROVAL_SEND_TEXT) {
        target = app_session_by_tab_id(app, r->target_tab, &index);
        /* The tab may have moved on while the user decided. */
        if (!target || term_alternate_screen(&target->term) || target->term.command_running) {
            (void)approvals_abandon(ui->q, r->id, APPROVAL_BY_TARGET_BUSY, now);
            return;
        }
        const Block *newest = blocks_newest(&target->term.blocks, 0);
        ui->link_base[r - ui->q->slots] = newest ? newest->id : 0;
    }
    if (!ipc_replay_approved(app, r, error, sizeof error)) {
        (void)approvals_abandon(ui->q, r->id, APPROVAL_BY_TARGET_BUSY, now);
        return;
    }
    if (r->kind == APPROVAL_SEND_TEXT && r->command_len > 0) {
        Pane *pane = pane_of_session(app, target);
        if (pane) {
            r->link_pane = pane->id;
            r->link_until_ms = now + APPROVAL_LINK_MS;
            ui->linking++;
        }
    }
}

static void refresh_queue_palette(App *app);

static void card_follow(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    const ApprovalRequest *r;
    uint32_t ids[APPROVALS_PENDING_MAX];
    int n;

    if (!ui->card_id || ui->viewing)
        return;
    r = approvals_find(ui->q, ui->card_id);
    if (r && r->state == APPROVAL_PENDING)
        return;
    /* Decided or gone: the next pending request, oldest first. */
    n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);
    if (n > 0)
        approvals_ui_show(app, ids[0]);
    else
        approvals_ui_close_card(app);
}

static void sync(App *app)
{
    ApprovalsUi *ui = ui_of(app);

    if (!ui)
        return;
    for (int i = 0; i < APPROVALS_SLOTS; i++) {
        ApprovalRequest *r = &ui->q->slots[i];

        if (!ui->q->used[i])
            continue;
        if (r->state == APPROVAL_PENDING) {
            if (!r->announced)
                announce(app, r);
            continue;
        }
        if (!r->logged) {
            if (r->state == APPROVAL_APPROVED && r->payload &&
                (r->kind == APPROVAL_SEND_TEXT || r->kind == APPROVAL_NEW_TAB))
                carry_out(app, r);
            r->announced = true;
            r->logged = true;
            r->outcome_logged = r->has_exit;
            log_request(app, r);
            lua_engine_emit_approval(app->lua, app, true, r);
            continue;
        }
        if (r->has_exit && !r->outcome_logged) {
            r->outcome_logged = true;
            log_request(app, r);
        }
    }
    card_follow(app);
    refresh_queue_palette(app);
    schedule(app);
    app->needs_redraw = true;
}

void approvals_ui_tick(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    uint64_t now = ticks();

    if (!ui)
        return;
    ui->timer = 0;
    ui->timer_due_ms = 0;
    (void)approvals_expire(ui->q, now);
    for (int i = 0; ui->linking && i < APPROVALS_SLOTS; i++) {
        ApprovalRequest *r = &ui->q->slots[i];
        if (ui->q->used[i] && r->link_pane &&
            (now >= r->link_until_ms || !layout_find_pane(&app->layout, r->link_pane))) {
            r->link_pane = 0;
            ui->linking--;
        }
    }
    sync(app);
}

void approvals_ui_pane_released(uint32_t pane_id)
{
    ApprovalsUi *ui = ui_of(g_app);

    if (ui && approvals_close_pane(ui->q, pane_id, ticks()) > 0)
        push_tick();
}

static bool same_command(const char *a, size_t a_len, const char *b)
{
    size_t b_len = strlen(b);

    while (a_len && (a[a_len - 1] == ' ' || a[a_len - 1] == '\r' || a[a_len - 1] == '\n'))
        a_len--;
    while (a_len && *a == ' ') {
        a++;
        a_len--;
    }
    while (b_len && b[b_len - 1] == ' ')
        b_len--;
    while (b_len && *b == ' ') {
        b++;
        b_len--;
    }
    return a_len == b_len && memcmp(a, b, a_len) == 0;
}

void approvals_ui_pane_output(App *app, Pane *pane)
{
    ApprovalsUi *ui = ui_of(app);
    bool changed = false;

    if (!ui || !ui->linking || !pane || !pane->session)
        return;
    for (int i = 0; i < APPROVALS_SLOTS; i++) {
        ApprovalRequest *r = &ui->q->slots[i];
        TermBlocks *tb = &pane->session->term.blocks;

        if (!ui->q->used[i] || r->link_pane != pane->id)
            continue;
        if (!r->block_id) {
            /* The oldest block after the run that holds the command. */
            for (int k = tb->count - 1; k >= 0; k--) {
                const Block *b = blocks_newest(tb, k);
                if (b->id <= ui->link_base[i] ||
                    (b->state != BLOCK_RUNNING && b->state != BLOCK_DONE))
                    continue;
                if (same_command(r->command, r->command_len, b->command))
                    r->block_id = b->id;
                break;
            }
        }
        if (r->block_id) {
            const Block *b = blocks_find(tb, r->block_id);
            if (!b) {
                r->link_pane = 0;
                ui->linking--;
            } else if (b->state == BLOCK_DONE) {
                r->has_exit = b->has_exit;
                r->exit_code = b->exit_code;
                r->duration_ms = b->ended_ms > b->started_ms ? b->ended_ms - b->started_ms : 0;
                /* No exit status still finishes the entry, with the block. */
                r->outcome_logged = false;
                if (!r->has_exit)
                    log_request(app, r), r->outcome_logged = true;
                r->link_pane = 0;
                ui->linking--;
                changed = true;
            }
        }
    }
    if (changed)
        sync(app);
}

/* ---- the card --------------------------------------------------------- */

bool approvals_ui_card_open(const App *app)
{
    const ApprovalsUi *ui = ui_of(app);
    return ui && ui->card_id;
}

bool approvals_ui_armed(const App *app)
{
    const ApprovalsUi *ui = ui_of(app);
    return ui && ui->card_id && ticks() >= ui->armed_at_ms;
}

void approvals_ui_show(App *app, uint32_t id)
{
    ApprovalsUi *ui = ui_of(app);
    const ApprovalRequest *r = ui ? approvals_find(ui->q, id) : nullptr;

    if (!r || r->state != APPROVAL_PENDING)
        return;
    if (ui->card_id != id || ui->viewing)
        ui->armed_at_ms = ticks() + APPROVAL_ARM_MS;
    ui->card_id = id;
    ui->viewing = false;
    schedule(app);
    app->needs_redraw = true;
}

void approvals_ui_close_card(App *app)
{
    ApprovalsUi *ui = ui_of(app);

    if (!ui)
        return;
    ui->card_id = 0;
    ui->viewing = false;
    schedule(app);
    app->needs_redraw = true;
}

void approvals_ui_focus_changed(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    Pane *pane = layout_active_pane(&app->layout);
    uint32_t ids[APPROVALS_PENDING_MAX];

    if (!ui || !pane || (ui->card_id && !ui->viewing))
        return;
    int n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);
    for (int i = 0; i < n; i++) {
        const ApprovalRequest *r = approvals_find(ui->q, ids[i]);
        if (r && r->origin_pane == pane->id) {
            approvals_ui_show(app, r->id);
            return;
        }
    }
}

bool approvals_ui_decide(App *app, uint32_t id, ApprovalChoice choice)
{
    ApprovalsUi *ui = ui_of(app);

    /* Only the request on the card, once its keys are armed. */
    if (!ui || ui->viewing || id != ui->card_id || !approvals_ui_armed(app))
        return false;
    if (!approvals_decide(ui->q, id, choice, ticks()))
        return false;
    sync(app);
    return true;
}

static void card_next(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t ids[APPROVALS_PENDING_MAX];
    int n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);

    for (int i = 0; i < n; i++) {
        if (ids[i] == ui->card_id) {
            approvals_ui_show(app, ids[(i + 1) % n]);
            return;
        }
    }
    if (n > 0)
        approvals_ui_show(app, ids[0]);
}

static void card_goto(App *app)
{
    ApprovalsUi *ui = ui_of(app);

    if (ui->viewing) {
        uint64_t tab = ui->entry.target_tab ? ui->entry.target_tab : ui->entry.origin_tab;
        if (!tab || !app_focus_tab_id(app, tab))
            toast_show(TOAST_INFO, TR("That tab has closed"));
        approvals_ui_close_card(app);
        return;
    }
    const ApprovalRequest *r = approvals_find(ui->q, ui->card_id);
    if (r && r->origin_pane)
        go_to_pane(app, r->origin_pane);
    else
        toast_show(TOAST_INFO, TR("This request came from outside termica"));
}

static void card_press(App *app, CardButton button)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t id = ui->card_id;

    switch (button) {
    case CARD_APPROVE: (void)approvals_ui_decide(app, id, APPROVAL_CHOICE_ONCE); break;
    case CARD_SESSION: (void)approvals_ui_decide(app, id, APPROVAL_CHOICE_SESSION); break;
    case CARD_DENY:    (void)approvals_ui_decide(app, id, APPROVAL_CHOICE_DENY); break;
    case CARD_NEXT:    card_next(app); break;
    case CARD_GOTO:    card_goto(app); break;
    }
    app->needs_redraw = true;
}

bool approvals_ui_key(App *app, const SDL_KeyboardEvent *event)
{
    ApprovalsUi *ui = ui_of(app);

    if (!ui || !ui->card_id || app->palette.open)
        return false;
    /* Shortcuts still work; the card never types into the terminal. */
    if (event->mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))
        return false;
    app->swallow_text = true;
    if (event->repeat)
        return true;
    switch (event->key) {
    case SDLK_ESCAPE: approvals_ui_close_card(app); break;
    case SDLK_A:      if (!ui->viewing) card_press(app, CARD_APPROVE); break;
    case SDLK_S:      if (!ui->viewing) card_press(app, CARD_SESSION); break;
    case SDLK_D:      if (!ui->viewing) card_press(app, CARD_DENY); break;
    case SDLK_TAB:    if (!ui->viewing) card_press(app, CARD_NEXT); break;
    case SDLK_G:      card_press(app, CARD_GOTO); break;
    default:          break;   /* Enter alone never approves */
    }
    app->needs_redraw = true;
    return true;
}

bool approvals_ui_text(App *app, const char *text)
{
    const ApprovalsUi *ui = ui_of(app);

    (void)text;
    return ui && ui->card_id && !app->palette.open;
}

bool approvals_ui_mouse_down(App *app, float x, float y)
{
    ApprovalsUi *ui = ui_of(app);

    if (!ui || !ui->card_id || app->palette.open)
        return false;
    for (int i = 0; i < CARD_BUTTONS; i++) {
        const SDL_FRect *b = &ui->buttons[i];
        if (ui->button_shown[i] && x >= b->x && x < b->x + b->w && y >= b->y &&
            y < b->y + b->h) {
            card_press(app, (CardButton)i);
            return true;
        }
    }
    return false;    /* non-modal: the click goes on to the terminal */
}

/* ---- drawing ---------------------------------------------------------- */

typedef struct CardPen {
    App      *app;
    float     x, y, w;      /* text area */
    float     line_h;
    int       columns;
    int       label_cols;   /* where text starts after a label (IP-302) */
} CardPen;

/* Columns a UTF-8 string takes on the card (one per code point). */
static int text_cols(const char *s)
{
    int n = 0;
    for (; s && *s; s++)
        n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

static float draw_cells(App *app, const char *text, float x, float y, int max_cols,
                        SDL_Color color, bool bold)
{
    const char *p = text;
    int cols = 0;

    while (*p && cols < max_cols) {
        char utf8[8];
        char *end;
        Uint32 cp = SDL_StepUTF8(&p, nullptr);

        if (!cp)
            break;
        if (cols == max_cols - 1 && *p) {
            cp = 0x2026;   /* the rest does not fit */
        }
        end = SDL_UCS4ToUTF8(cp, utf8);
        glyphs_draw_text(&app->glyphs, utf8, (size_t)(end - utf8), x, y, bold, false, color);
        x += (float)app->glyphs.cell_width;
        cols++;
        if (cp == 0x2026)
            break;
    }
    return x;
}

static void pen_line(CardPen *pen, const char *label, const char *text, SDL_Color label_color,
                     SDL_Color color, bool bold)
{
    float x = pen->x;
    int used = 0;

    if (label && label[0]) {
        draw_cells(pen->app, label, x, pen->y, pen->columns, label_color, false);
        used = SDL_max(pen->label_cols, text_cols(label) + 1);
        x += (float)used * (float)pen->app->glyphs.cell_width;
    }
    draw_cells(pen->app, text, x, pen->y, pen->columns - used, color, bold);
    pen->y += pen->line_h;
}

static int count_lines(const char *text)
{
    int n = 1;
    for (const char *p = text; *p; p++)
        n += *p == '\n';
    return n;
}

static void risk_text(const CommandRisk *risk, char *out, size_t cap)
{
    size_t used;

    snprintf(out, cap, "%s", TR(command_risk_level_name(risk->level)));
    for (int i = 0; i < 32 && i < COMMAND_RISK_FLAG_COUNT; i++) {
        if (!(risk->flags & (1u << i)))
            continue;
        used = strlen(out);
        snprintf(out + used, cap - used, "%s%s", used && strchr(out, ':') ? ", " : ": ",
                 TR(command_risk_flag_label(1u << i)));
    }
}

void approvals_ui_draw(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    bool light = ((int)app->settings.colors.background.r +
                  (int)app->settings.colors.background.g +
                  (int)app->settings.colors.background.b) > 384;
    SDL_Color bg = light ? (SDL_Color){ 246, 248, 251, 250 } : (SDL_Color){ 28, 32, 40, 250 };
    SDL_Color field = light ? (SDL_Color){ 230, 234, 240, 255 } : (SDL_Color){ 44, 50, 61, 255 };
    SDL_Color fg = light ? (SDL_Color){ 24, 30, 38, 255 } : (SDL_Color){ 230, 235, 242, 255 };
    SDL_Color dim = light ? (SDL_Color){ 100, 108, 120, 255 } : (SDL_Color){ 140, 150, 165, 255 };
    SDL_Color accent = light ? (SDL_Color){ 24, 116, 178, 255 } : (SDL_Color){ 136, 192, 208, 255 };
    SDL_Color warn = light ? (SDL_Color){ 176, 104, 0, 255 } : (SDL_Color){ 235, 180, 90, 255 };
    SDL_Color danger = light ? (SDL_Color){ 186, 40, 40, 255 } : (SDL_Color){ 240, 110, 110, 255 };
    float cw = (float)app->glyphs.cell_width;
    float ch = (float)app->glyphs.cell_height;
    float pad = 8.0f * app->display_scale;
    float grid_w = (float)(app->columns * app->glyphs.cell_width);
    float box_w;
    float box_h;
    float box_x;
    float box_y;
    char preview[2048];
    char line[512];
    char a[96], b[96];
    const ApprovalRequest *r = nullptr;
    const AgentLedgerEntry *e = nullptr;
    int lines;
    uint64_t now = ticks();
    bool armed = approvals_ui_armed(app);
    CardPen pen;

    for (int i = 0; ui && i < CARD_BUTTONS; i++)
        ui->button_shown[i] = false;
    if (!ui || !ui->card_id || app->palette.open || cw <= 0.0f)
        return;
    if (ui->viewing)
        e = &ui->entry;
    else {
        r = approvals_find(ui->q, ui->card_id);
        if (!r || r->state != APPROVAL_PENDING)
            return;
    }

    if (r)
        paste_guard_preview(r->command, r->command_len, preview, sizeof preview);
    else
        paste_guard_preview(e->command, strlen(e->command), preview, sizeof preview);
    lines = SDL_min(count_lines(preview), CARD_PREVIEW_LINES);
    box_w = SDL_min(grid_w - 4.0f * cw, 88.0f * cw);
    if (box_w < 30.0f * cw)
        box_w = grid_w;
    /* Title, from, runs in, folder, risk, reason, blank, command, blank,
     * buttons, and the automation line. */
    box_h = 2.0f * pad + (float)(9 + lines + (automation_enabled() ? 1 : 0)) * (ch + 2.0f);
    box_x = (float)app->grid_left + (grid_w - box_w) / 2.0f;
    box_y = (float)app->grid_top + ch;

    chrome_fill_rect(app->renderer, box_x - 1.0f, box_y - 1.0f, box_w + 2.0f, box_h + 2.0f,
                     r && r->risk.level == COMMAND_RISK_HIGH ? danger : accent);
    chrome_fill_rect(app->renderer, box_x, box_y, box_w, box_h, bg);
    pen = (CardPen){ app, box_x + pad, box_y + pad, box_w - 2.0f * pad, ch + 2.0f,
                     (int)((box_w - 2.0f * pad) / cw), 0 };
    {
        /* The text column starts after the widest label, in any language. */
        static const char *const labels[] = {
            N_("From"), N_("Types in"), N_("Starts"), N_("Runs in"), N_("Folder"),
            N_("Risk"), N_("Reason"), N_("Request"), N_("Tabs"),
        };
        for (size_t i = 0; i < sizeof labels / sizeof labels[0]; i++)
            pen.label_cols = SDL_max(pen.label_cols, text_cols(TR(labels[i])) + 1);
        pen.label_cols = SDL_min(pen.label_cols, pen.columns / 3);
    }

    if (r) {
        uint32_t ids[APPROVALS_PENDING_MAX];
        int n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);
        int at = 1;
        for (int i = 0; i < n; i++)
            if (ids[i] == r->id)
                at = i + 1;
        snprintf(line, sizeof line, TR("%s wants to run a command  (%d of %d)"),
                 r->agent[0] ? r->agent : TR("An agent"), at, n);
        pen_line(&pen, "", line, fg, fg, true);

        if (r->origin_pane)
            tab_label(app, r->origin_tab, a, sizeof a);
        else
            copy_text(a, sizeof a, TR("outside termica"));
        pen_line(&pen, TR("From"), a, dim, r->origin_pane ? fg : warn, false);
        if (r->kind == APPROVAL_SEND_TEXT) {
            tab_label(app, r->target_tab, b, sizeof b);
            bool other = r->target_tab != r->origin_tab;
            if (other)
                snprintf(line, sizeof line, TR("%s  (not the tab that asked)"), b);
            else
                copy_text(line, sizeof line, b);
            pen_line(&pen, TR("Types in"), line, dim, other ? warn : fg, other);
        } else if (r->kind == APPROVAL_NEW_TAB) {
            pen_line(&pen, TR("Starts"), TR("a new tab"), dim, fg, false);
        } else {
            pen_line(&pen, TR("Runs in"), TR("the agent's own tool (termica only advises)"), dim,
                     fg, false);
        }
        if (r->pane_cwd[0])
            snprintf(line, sizeof line, TR("%s  (pane is in %s)"), r->cwd, r->pane_cwd);
        else
            copy_text(line, sizeof line, r->cwd[0] ? r->cwd : TR("unknown"));
        pen_line(&pen, TR("Folder"), line, dim, r->pane_cwd[0] ? warn : fg, false);
        risk_text(&r->risk, line, sizeof line);
        pen_line(&pen, TR("Risk"), line, dim,
                 r->risk.level == COMMAND_RISK_HIGH ? danger
                 : r->risk.level == COMMAND_RISK_REVIEW ? warn : fg,
                 r->risk.level == COMMAND_RISK_HIGH);
        pen_line(&pen, TR("Reason"), r->reason[0] ? r->reason : TR("none given"), dim,
                 r->reason[0] ? fg : dim, false);
    } else {
        char when[32];
        agent_ledger_iso8601(e->created_ms, when);
        snprintf(line, sizeof line, "%s %s  (%s)", e->agent[0] ? e->agent : TR("An agent"),
                 TR(agent_ledger_state_name(e->state)), when);
        pen_line(&pen, "", line, fg, fg, true);
        snprintf(line, sizeof line, TR("%s via %s, decided by %s"), e->kind, e->source,
                 e->decided_by);
        pen_line(&pen, TR("Request"), line, dim, fg, false);
        tab_label(app, e->origin_tab, a, sizeof a);
        tab_label(app, e->target_tab, b, sizeof b);
        snprintf(line, sizeof line, "%s%s%s", e->origin_tab ? a : TR("outside termica"),
                 e->target_tab ? " \xE2\x86\x92 " : "", e->target_tab ? b : "");
        pen_line(&pen, TR("Tabs"), line, dim, fg, false);
        pen_line(&pen, TR("Folder"), e->cwd[0] ? e->cwd : TR("unknown"), dim, fg, false);
        risk_text(&e->risk, line, sizeof line);
        if (e->has_exit)
            snprintf(line + strlen(line), sizeof line - strlen(line),
                     TR("   exit %ld after %llu ms"), (long)e->exit_code,
                     (unsigned long long)e->duration_ms);
        pen_line(&pen, TR("Risk"), line, dim, fg, false);
        pen_line(&pen, TR("Reason"), e->reason[0] ? e->reason : TR("none given"), dim, fg, false);
    }

    /* The command, as paste protection shows it: ^X and <U+XXXX>. */
    pen.y += pen.line_h / 2.0f;
    chrome_fill_rect(app->renderer, box_x + pad / 2.0f, pen.y - 2.0f, box_w - pad,
                     (float)lines * pen.line_h + 4.0f, field);
    {
        const char *p = preview;
        for (int i = 0; i < lines; i++) {
            const char *nl = strchr(p, '\n');
            size_t n = nl ? (size_t)(nl - p) : strlen(p);
            snprintf(line, sizeof line, "%.*s", (int)SDL_min(n, sizeof line - 1), p);
            if (i == CARD_PREVIEW_LINES - 1 && nl && nl[1])
                copy_text(line, sizeof line, TR("\xE2\x80\xA6 (more lines)"));
            pen_line(&pen, "", line[0] || i ? line : TR("(the current input line)"), fg, fg, false);
            if (!nl)
                break;
            p = nl + 1;
        }
    }
    pen.y += pen.line_h / 2.0f;

    if (r) {
        uint64_t left = r->deadline_ms > now ? (r->deadline_ms - now + 999u) / 1000u : 0;
        static const char *const labels[CARD_BUTTONS] = {
            N_("A approve once"), N_("S approve for this window"), N_("D deny"), N_("Tab next"), N_("G go to pane"),
        };
        float x = pen.x;
        for (int i = 0; i < CARD_BUTTONS; i++) {
            const char *label = TR(labels[i]);
            float w = (float)text_cols(label) * cw + cw;
            bool decision = i <= CARD_DENY;

            if (i == CARD_SESSION && r->risk.level == COMMAND_RISK_HIGH)
                continue;
            if (i == CARD_GOTO && !r->origin_pane)
                continue;
            if (x + w > box_x + box_w - pad)
                break;
            ui->buttons[i] = (SDL_FRect){ x, pen.y - 1.0f, w, ch + 2.0f };
            ui->button_shown[i] = true;
            chrome_fill_rect(app->renderer, x, pen.y - 1.0f, w, ch + 2.0f, field);
            draw_cells(app, label, x + cw / 2.0f, pen.y, 64,
                       decision && !armed ? dim : i == CARD_DENY ? danger : accent, false);
            x += w + cw;
        }
        pen.y += pen.line_h;
        snprintf(line, sizeof line,
                 armed ? TR("Expires in %llu s.  Escape leaves it waiting.")
                       : TR("Expires in %llu s.  Escape leaves it waiting.  Keys arm in a moment."),
                 (unsigned long long)left);
        pen_line(&pen, "", line, dim, dim, false);
    } else {
        pen_line(&pen, "", TR("G go to tab   Escape close"), dim, dim, false);
    }
    if (automation_enabled())
        pen_line(&pen, "", TR("Automation is on (TERMICA_AUTOMATION=1): it can answer this queue."),
                 warn, warn, false);
}

/* ---- the queue in the palette ------------------------------------------ */

static void refresh_queue_palette(App *app)
{
    ApprovalsUi *ui = ui_of(app);
    Palette *p = &app->palette;
    char query[PALETTE_QUERY_MAX];
    int selected;

    if (!p->open || !app->palette_approvals || ui->palette_changes == ui->q->changes)
        return;
    selected = p->selected;
    snprintf(query, sizeof query, "%s", p->query);
    palette_clear(p);
    approvals_ui_fill_queue(app, p);
    palette_set_query(p, query);
    palette_move(p, selected);
}

void approvals_ui_open_queue(App *app)
{
    palette_ui_open(app, "");
    palette_clear(&app->palette);
    app->palette_approvals = true;
    approvals_ui_fill_queue(app, &app->palette);
    palette_set_query(&app->palette, "");
}

void approvals_ui_fill_queue(App *app, Palette *p)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t ids[APPROVALS_PENDING_MAX];
    char label[PALETTE_LABEL_MAX];
    char detail[PALETTE_DETAIL_MAX];
    char where[96];
    char key[48];
    int n;

    if (!ui)
        return;
    ui->palette_changes = ui->q->changes;
    n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);
    for (int i = 0; i < n; i++) {
        const ApprovalRequest *r = approvals_find(ui->q, ids[i]);
        char cmd[96];

        if (!r)
            continue;
        first_line(r->command, r->command_len, cmd, sizeof cmd);
        snprintf(label, sizeof label, "%s: %s", r->agent[0] ? r->agent : TR("agent"),
                 cmd[0] ? cmd : TR("(current input line)"));
        if (r->origin_pane)
            tab_label(app, r->origin_tab, where, sizeof where);
        else
            copy_text(where, sizeof where, TR("outside termica"));
        snprintf(detail, sizeof detail, "%s \xC2\xB7 %s", where,
                 TR(command_risk_level_name(r->risk.level)));
        snprintf(key, sizeof key, "approval:%" PRIu32, r->id);
        (void)palette_add(p, PALETTE_APPROVAL, r->id, label, detail, key);
    }
    /* Programs that wait in their pane (OSC 7501): only Go to pane. */
    for (int i = 0; i < app->layout.pane_count; i++) {
        const Pane *pane = app->layout.panes[i];
        const ProgramStatus *ps;
        int top;

        if (!pane->session)
            continue;
        ps = &pane->session->term.program_status;
        top = program_status_top(ps);
        if (top < 0 || ps->records[top].state != PROGRAM_STATUS_BLOCKED)
            continue;
        snprintf(label, sizeof label, "%s: %s", program_status_app(ps, top),
                 ps->records[top].message[0] ? ps->records[top].message : TR("waiting for you"));
        tab_label(app, pane->session->tab_id, where, sizeof where);
        snprintf(detail, sizeof detail, TR("waiting in pane \xC2\xB7 %s"), where);
        snprintf(key, sizeof key, "approval-pane:%" PRIu32, pane->id);
        (void)palette_add(p, PALETTE_APPROVAL, -(int64_t)pane->id, label, detail, key);
    }
}

void approvals_ui_queue_pick(App *app, int64_t value)
{
    if (value > 0)
        approvals_ui_show(app, (uint32_t)value);
    else if (value < 0)
        go_to_pane(app, (uint32_t)(-value));
}

/* ---- the ledger in the palette ----------------------------------------- */

static void ledger_label(const AgentLedgerEntry *e, char *label, size_t lcap, char *detail,
                         size_t dcap, App *app)
{
    char cmd[96];
    char where[64];
    SDL_DateTime dt;
    char when[24] = "";

    first_line(e->command, strlen(e->command), cmd, sizeof cmd);
    snprintf(label, lcap, "%s \xC2\xB7 %s: %s", TR(agent_ledger_state_name(e->state)),
             e->agent[0] ? e->agent : TR("agent"),
             cmd[0] ? cmd : e->reason[0] ? e->reason : e->kind);
    if (SDL_TimeToDateTime((SDL_Time)e->created_ms * 1000000, &dt, true))
        snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d", dt.year, dt.month, dt.day,
                 dt.hour, dt.minute);
    tab_label(app, e->target_tab ? e->target_tab : e->origin_tab, where, sizeof where);
    snprintf(detail, dcap, "%s \xC2\xB7 %s",
             e->origin_tab || e->target_tab ? where : TR("outside"), when);
}

/* Structured filters from the query, then the palette's fuzzy match on the
 * rest; newest first. */
static int ledger_collect(App *app, const char *query, const AgentLedgerEntry **out, int cap)
{
    AgentLedger *ledger = agent_ledger_store_ledger(ui_of(app)->store);
    AgentLedgerQuery q;
    char text[sizeof q.text];
    int n = 0;

    if (!ledger)
        return 0;
    agent_ledger_query_parse(&q, query ? query : "");
    snprintf(text, sizeof text, "%s", q.text);
    q.text[0] = '\0';
    for (int i = 0; i < ledger->count && n < cap; i++) {
        const AgentLedgerEntry *e = agent_ledger_get(ledger, i);
        char label[PALETTE_LABEL_MAX];
        char detail[PALETTE_DETAIL_MAX];

        if (!e || !agent_ledger_matches(&q, e))
            continue;
        if (text[0]) {
            AgentLedgerQuery plain = {};
            snprintf(plain.text, sizeof plain.text, "%s", text);
            ledger_label(e, label, sizeof label, detail, sizeof detail, app);
            if (palette_score(text, label, nullptr, 0, nullptr) < 0 &&
                !agent_ledger_matches(&plain, e))
                continue;
        }
        out[n++] = e;
    }
    return n;
}

static void ledger_fill(App *app)
{
    Palette *p = &app->palette;
    ApprovalsUi *ui = ui_of(app);
    const AgentLedgerEntry **found;
    char query[PALETTE_QUERY_MAX];
    int n;

    found = (const AgentLedgerEntry **)malloc(AGENT_LEDGER_MEMORY_MAX * sizeof *found);
    if (!found)
        return;
    snprintf(query, sizeof query, "%s", p->query);
    n = ledger_collect(app, query, found, AGENT_LEDGER_MEMORY_MAX);
    palette_clear(p);
    for (int i = 0; i < n; i++) {
        char label[PALETTE_LABEL_MAX];
        char detail[PALETTE_DETAIL_MAX];
        char key[PALETTE_KEY_MAX];

        ledger_label(found[i], label, sizeof label, detail, sizeof detail, app);
        snprintf(key, sizeof key, "ledger:%s", found[i]->id);
        (void)palette_add(p, PALETTE_LEDGER, i, label, detail, key);
    }
    palette_filter(p);
    AgentLedger *ledger = agent_ledger_store_ledger(ui->store);
    ui->ledger_changes = ledger ? ledger->changes : 0;
    free(found);
    app->needs_redraw = true;
}

void approvals_ui_open_ledger(App *app)
{
    if (!ui_of(app))
        return;
    palette_ui_open(app, "");
    palette_clear(&app->palette);
    app->palette_ledger = true;
    app->palette.keep_order = true;
    palette_set_query(&app->palette, "");
    ledger_fill(app);
}

void approvals_ui_ledger_query(App *app)
{
    if (app->palette.open && app->palette_ledger)
        ledger_fill(app);
}

static const AgentLedgerEntry *entry_for_key(App *app, const char *key)
{
    AgentLedger *ledger = agent_ledger_store_ledger(ui_of(app)->store);

    if (!ledger || !key || strncmp(key, "ledger:", 7) != 0)
        return nullptr;
    return agent_ledger_find(ledger, key + 7);
}

void approvals_ui_ledger_pick(App *app, const char *key)
{
    ApprovalsUi *ui = ui_of(app);
    const AgentLedgerEntry *e = ui ? entry_for_key(app, key) : nullptr;

    if (!e)
        return;
    ui->entry = *e;
    ui->viewing = true;
    ui->card_id = UINT32_MAX;    /* the card is up, showing the entry */
    schedule(app);
    app->needs_redraw = true;
}

void approvals_ui_ledger_goto(App *app, const char *key)
{
    const AgentLedgerEntry *e = ui_of(app) ? entry_for_key(app, key) : nullptr;
    uint64_t tab = e ? (e->target_tab ? e->target_tab : e->origin_tab) : 0;

    if (!e)
        return;
    palette_ui_close(app);
    if (!tab || !app_focus_tab_id(app, tab))
        toast_show(TOAST_INFO, TR("That tab has closed"));
}

/* ---- export ------------------------------------------------------------ */

typedef struct ExportJob {
    char query[PALETTE_QUERY_MAX];
} ExportJob;

static void export_done(App *app, void *userdata, const char *chosen, int filter,
                        const char *dialog_error)
{
    ExportJob *job = (ExportJob *)userdata;
    const AgentLedgerEntry **found = nullptr;
    bool csv;
    size_t length;
    char message[1400];
    char error[256] = "";
    char *masked = nullptr;
    char *path = nullptr;
    int n = 0;
    int redacted = 0;
    JsonBuf out;

    jbuf_init(&out, 64u * 1024u);
    if (!chosen) {
        if (dialog_error) {
            snprintf(message, sizeof message, TR("The save dialog failed: %s"), dialog_error);
            toast_show(TOAST_ERROR, message);
        }
        goto done;
    }
    length = strlen(chosen);
    csv = filter == 1 || (length > 4 && SDL_strcasecmp(chosen + length - 4, ".csv") == 0);
    if (length > 6 && SDL_strcasecmp(chosen + length - 6, ".jsonl") == 0)
        csv = false;
    path = (char *)malloc(length + 8);
    if (!path)
        goto done;
    if ((csv && length > 4 && SDL_strcasecmp(chosen + length - 4, ".csv") == 0) ||
        (!csv && length > 6 && SDL_strcasecmp(chosen + length - 6, ".jsonl") == 0))
        snprintf(path, length + 8, "%s", chosen);
    else
        snprintf(path, length + 8, "%s%s", chosen, csv ? ".csv" : ".jsonl");

    found = (const AgentLedgerEntry **)malloc(AGENT_LEDGER_MEMORY_MAX * sizeof *found);
    if (!found)
        goto done;
    n = ledger_collect(app, job->query, found, AGENT_LEDGER_MEMORY_MAX);
    if (csv)
        agent_ledger_csv_header(&out);
    for (int i = n - 1; i >= 0; i--) {   /* oldest first, like the file */
        if (csv)
            agent_ledger_format_csv(found[i], &out);
        else
            agent_ledger_format(found[i], &out);
    }
    if (out.oom) {
        toast_show(TOAST_ERROR, TR("Could not export the ledger: out of memory"));
        goto done;
    }
    /* IP-205: commands are masked already; look at the rest too. */
    {
        RedactFinding findings[16];
        RedactOptions options = { .json = !csv };
        int found_count = redact_scan(out.data, out.len, &options, findings, 16);

        if (found_count > 0) {
            const char *const buttons[] = { TR("Cancel"), TR("Save as is"), TR("Redact and save") };
            char preview[1024];
            int choice;

            redact_preview(out.data, findings, SDL_min(found_count, 16), 6, preview,
                           sizeof preview);
            snprintf(message, sizeof message,
                     TRN(found_count, "Found %d possible secret:\n\n%s\nRedact replaces each with [REDACTED].",
                         "Found %d possible secrets:\n\n%s\nRedact replaces each with [REDACTED]."),
                     found_count, preview);
            choice = app_ask(app, TR("Possible secrets"), message, buttons, 3);
            if (choice == 0) {
                toast_show(TOAST_INFO, TR("Not saved"));
                goto done;
            }
            if (choice == 2) {
                size_t masked_length = 0;
                masked = redact_apply(out.data, out.len, &options, &masked_length, &redacted);
                if (!masked) {
                    toast_show(TOAST_ERROR, TR("Could not export the ledger: out of memory"));
                    goto done;
                }
                jbuf_free(&out);
                out.data = masked;
                out.len = masked_length;
                out.cap = masked_length;
                masked = nullptr;
            }
        }
    }
    if (export_write_file(path, out.data, out.len, error, sizeof error)) {
        if (redacted)
            snprintf(message, sizeof message,
                     TRN(n, "Saved %d ledger entry to %s (secrets redacted)",
                         "Saved %d ledger entries to %s (secrets redacted)"), n, path);
        else
            snprintf(message, sizeof message,
                     TRN(n, "Saved %d ledger entry to %s", "Saved %d ledger entries to %s"), n, path);
        toast_show(TOAST_INFO, message);
    } else {
        snprintf(message, sizeof message, TR("Could not save %s: %s"), path, error);
        toast_show(TOAST_ERROR, message);
    }
done:
    jbuf_free(&out);
    free(masked);
    free(found);
    free(path);
    free(job);
}

void approvals_ui_export_ledger(App *app)
{
    static const SDL_DialogFileFilter filters[] = {
        { "JSON Lines", "jsonl" },
        { "CSV", "csv" },
    };
    ExportJob *job;

    if (!ui_of(app))
        return;
    job = (ExportJob *)calloc(1, sizeof *job);
    if (!job)
        return;
    /* From the ledger search: what it shows; otherwise everything. */
    if (app->palette.open && app->palette_ledger)
        snprintf(job->query, sizeof job->query, "%s", app->palette.query);
    if (app->palette.open)
        palette_ui_close(app);
    agent_ledger_store_flush(ui_of(app)->store);
    app_save_dialog(app, filters, 2, "agent-ledger.jsonl", export_done, job);
}

/* ---- Lua --------------------------------------------------------------- */

int approvals_ui_pending_requests(App *app, const ApprovalRequest **out, int cap)
{
    ApprovalsUi *ui = ui_of(app);
    uint32_t ids[APPROVALS_PENDING_MAX];
    int n;
    int m = 0;

    if (!ui)
        return 0;
    n = approvals_pending(ui->q, ids, APPROVALS_PENDING_MAX);
    for (int i = 0; i < n && m < cap; i++) {
        const ApprovalRequest *r = approvals_find(ui->q, ids[i]);
        if (r)
            out[m++] = r;
    }
    return m;
}

int approvals_ui_ledger_search(App *app, const char *query, const AgentLedgerEntry **out,
                               int cap)
{
    return ui_of(app) ? ledger_collect(app, query, out, cap) : 0;
}

/* ---- automation --------------------------------------------------------- */

void approvals_ui_state_json(App *app, JsonBuf *out)
{
    ApprovalsUi *ui = ui_of(app);
    AgentLedger *ledger;

    jbuf_append(out, "{\"card\":");
    jbuf_append_int(out, ui && ui->card_id && !ui->viewing ? (int64_t)ui->card_id : 0);
    jbuf_append(out, ",\"viewing_entry\":");
    jbuf_append_bool(out, ui && ui->viewing);
    jbuf_append(out, ",\"armed\":");
    jbuf_append_bool(out, approvals_ui_armed(app));
    jbuf_append(out, ",\"queue_open\":");
    jbuf_append_bool(out, app->palette.open && app->palette_approvals);
    jbuf_append(out, ",\"ledger_open\":");
    jbuf_append_bool(out, app->palette.open && app->palette_ledger);
    jbuf_append(out, ",\"timer\":");
    jbuf_append_bool(out, ui && ui->timer != 0);
    jbuf_append(out, ",\"requests\":[");
    for (int i = 0, n = 0; ui && i < APPROVALS_SLOTS; i++) {
        const ApprovalRequest *r = &ui->q->slots[i];

        if (!ui->q->used[i])
            continue;
        if (n++)
            jbuf_append_ch(out, ',');
        jbuf_append(out, "{\"id\":");
        jbuf_append_int(out, r->id);
        jbuf_append(out, ",\"kind\":");
        jbuf_append_cstr(out, approvals_kind_name(r->kind));
        jbuf_append(out, ",\"state\":");
        jbuf_append_cstr(out, approvals_state_name(r->state));
        jbuf_append(out, ",\"decided_by\":");
        jbuf_append_cstr(out, approvals_decided_by_name(r->decided_by));
        jbuf_append(out, ",\"risk\":");
        jbuf_append_cstr(out, command_risk_level_name(r->risk.level));
        jbuf_append(out, ",\"agent\":");
        jbuf_append_cstr(out, r->agent);
        jbuf_append(out, ",\"origin_pane\":");
        jbuf_append_int(out, r->origin_pane);
        jbuf_append(out, ",\"target_tab\":");
        jbuf_append_int(out, (int64_t)r->target_tab);
        jbuf_append(out, ",\"has_exit\":");
        jbuf_append_bool(out, r->has_exit);
        jbuf_append(out, ",\"exit_code\":");
        jbuf_append_int(out, r->exit_code);
        jbuf_append_ch(out, '}');
    }
    jbuf_append(out, "],\"ledger\":[");
    ledger = ui ? agent_ledger_store_ledger(ui->store) : nullptr;
    for (int i = 0; ledger && i < ledger->count && i < 20; i++) {
        if (i)
            jbuf_append_ch(out, ',');
        agent_ledger_format(agent_ledger_get(ledger, i), out);
        /* format ends the line; JSON arrays do not want it */
        if (out->len && out->data[out->len - 1] == '\n')
            out->data[--out->len] = '\0';
    }
    jbuf_append(out, "]}");
}
