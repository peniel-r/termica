/*
 * termica - the agent approval queue in the window (IP-306). See
 * approvals.h for the model and ADR-029 for who may decide.
 *
 * Requests come from the IPC server (approval_request, and send_text or
 * new_tab while approvals are on). Each one is tied to the pane whose
 * process asked, never to the tab it claims. A pending request raises the
 * blocked attention on that pane, adds an inbox entry, notifies the desktop
 * while the window is unfocused and opens the card when its pane is in
 * front. Only the card's keys and buttons decide (and the automation IPC,
 * which drives them). Decided requests are carried out, recorded in the run
 * ledger and, for commands termica typed, linked to the shell's next
 * command block for the exit code. A timer runs only while something is
 * pending, the card is arming, or a run is waiting to be linked.
 *
 * Strict C23.
 */
#ifndef TERMICA_APPROVALS_UI_H
#define TERMICA_APPROVALS_UI_H

#include "approvals.h"
#include "agent_ledger.h"

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct App App;
typedef struct Pane Pane;
typedef struct Palette Palette;
typedef struct AgentLedgerStore AgentLedgerStore;

/* What the IPC server asks on a client's behalf. Strings need not outlive
 * the call. */
typedef struct ApprovalsUiCall {
    ApprovalKind   kind;
    ApprovalSource source;
    uint32_t       client_pid;     /* the connecting process; 0 unknown */
    uint64_t       target_tab;     /* send_text's tab                   */
    const char    *command;
    size_t         command_len;
    const char    *cwd;
    const char    *shell;
    const char    *agent;
    const char    *reason;
    uint32_t       timeout_s;
    const char    *payload;        /* IPC params to replay once approved */
    size_t         payload_len;
} ApprovalsUiCall;

void approvals_ui_init(App *app);
/* As above with the ledger kept in `ledger_dir`; nullptr keeps it in memory
 * (the self tests). */
void approvals_ui_init_ex(App *app, const char *ledger_dir);
/* Cancels what is pending (the window closes), records it and writes the
 * ledger out. */
void approvals_ui_shutdown(App *app);

/* terminal.agent_approval is "ask". */
bool approvals_ui_gating(const App *app);

/* The pane whose program `pid` belongs to, or nullptr (outside termica). */
Pane *approvals_ui_origin(App *app, uint32_t pid);

/* Queues a request (or decides it at once by rule or cap). 0 when it could
 * not even be recorded. */
uint32_t approvals_ui_submit(App *app, const ApprovalsUiCall *call);
ApprovalRequest *approvals_ui_find(App *app, uint32_t id);
/* approval_cancel and approval_report: only from the request's origin pane. */
bool approvals_ui_cancel(App *app, uint32_t id, uint32_t client_pid);
bool approvals_ui_report(App *app, uint32_t id, uint32_t client_pid, int32_t exit_code,
                         uint64_t duration_ms);
/* Text typed into a tab with no approval needed (no line break, or
 * approvals off): recorded as `sent`. */
void approvals_ui_record_sent(App *app, const ApprovalsUiCall *call, uint64_t target_tab);
/* Any client call recorded with a given state: `sent` for what went
 * through unasked, `observed` for hooks that only report. */
void approvals_ui_record_call(App *app, const ApprovalsUiCall *call, AgentLedgerState state,
                              uint64_t target_tab);
/* A program reported blocked through OSC 7501: recorded as `observed`. */
void approvals_ui_observed(App *app, const Pane *pane, const char *program,
                           const char *message);

/* Timer and housekeeping (APP_EVENT_APPROVALS). */
void approvals_ui_tick(App *app);
/* The focused pane changed: a pending request from it opens its card. */
void approvals_ui_focus_changed(App *app);
/* A pane is going away (any path): its pending requests are cancelled. */
void approvals_ui_pane_released(uint32_t pane_id);
/* After a pane's output batch: links a typed command to its block. */
void approvals_ui_pane_output(App *app, Pane *pane);

/* The card. */
bool approvals_ui_card_open(const App *app);
void approvals_ui_show(App *app, uint32_t id);
void approvals_ui_close_card(App *app);
/* Key and text routing while the card is open; true when consumed. */
bool approvals_ui_key(App *app, const SDL_KeyboardEvent *event);
bool approvals_ui_text(App *app, const char *text);
bool approvals_ui_mouse_down(App *app, float x, float y);
void approvals_ui_draw(App *app);
/* The user's decision, as the card's keys make it (automation drives the
 * same path). False when the request is not pending, the keys are not armed
 * yet, or `S` was asked for a high-risk request. */
bool approvals_ui_decide(App *app, uint32_t id, ApprovalChoice choice);
bool approvals_ui_armed(const App *app);

/* The queue in the palette: pending requests first (oldest first), then
 * programs waiting in their panes. */
void approvals_ui_open_queue(App *app);
void approvals_ui_fill_queue(App *app, Palette *p);
void approvals_ui_queue_pick(App *app, int64_t value);

/* The ledger: search in the palette, view one entry, export. */
AgentLedgerStore *approvals_ui_ledger_store(App *app);
void approvals_ui_open_ledger(App *app);
/* The palette's query changed while it shows the ledger. */
void approvals_ui_ledger_query(App *app);
/* Enter on an entry ("ledger:<id>"): shows it on the card. */
void approvals_ui_ledger_pick(App *app, const char *key);
/* `G` on an entry: goes to its tab when it is still open. */
void approvals_ui_ledger_goto(App *app, const char *key);
void approvals_ui_export_ledger(App *app);

/* Lua: pending requests oldest first; ledger entries newest first matching
 * a query. Fill `out` up to `cap`, return the count. */
int approvals_ui_pending_requests(App *app, const ApprovalRequest **out, int cap);
int approvals_ui_ledger_search(App *app, const char *query, const AgentLedgerEntry **out,
                               int cap);

/* automation_state: the card, the queue and the newest ledger entries. */
struct JsonBuf;
void approvals_ui_state_json(App *app, struct JsonBuf *out);

#endif /* TERMICA_APPROVALS_UI_H */
