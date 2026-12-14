/* termica - the agent approval queue. See approvals.h. */
#include "approvals.h"

#include "program_status.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS (APPROVALS_PENDING_MAX + APPROVALS_DONE_MAX)

#ifdef _WIN32
#define PATHS_FOLD_CASE true
#else
#define PATHS_FOLD_CASE false
#endif

const char *approvals_kind_name(ApprovalKind kind)
{
    switch (kind) {
    case APPROVAL_COMMAND:   return "command";
    case APPROVAL_SEND_TEXT: return "send_text";
    case APPROVAL_NEW_TAB:   return "new_tab";
    case APPROVAL_PROMPT:    return "prompt";
    }
    return "command";
}

const char *approvals_source_name(ApprovalSource source)
{
    switch (source) {
    case APPROVAL_SOURCE_HOOK:    return "hook";
    case APPROVAL_SOURCE_IPC:     return "ipc";
    case APPROVAL_SOURCE_MCP:     return "mcp";
    case APPROVAL_SOURCE_OSC7501: return "osc7501";
    }
    return "ipc";
}

const char *approvals_state_name(ApprovalState state)
{
    switch (state) {
    case APPROVAL_PENDING:   return "pending";
    case APPROVAL_APPROVED:  return "approved";
    case APPROVAL_DENIED:    return "denied";
    case APPROVAL_EXPIRED:   return "expired";
    case APPROVAL_CANCELLED: return "cancelled";
    }
    return "pending";
}

const char *approvals_decided_by_name(ApprovalDecidedBy by)
{
    switch (by) {
    case APPROVAL_BY_NONE:         return "";
    case APPROVAL_BY_USER:         return "user";
    case APPROVAL_BY_SESSION_RULE: return "session_rule";
    case APPROVAL_BY_PROJECT_RULE: return "project_rule";
    case APPROVAL_BY_TIMEOUT:      return "timeout";
    case APPROVAL_BY_QUEUE_FULL:   return "queue_full";
    case APPROVAL_BY_TOO_LONG:     return "too_long";
    case APPROVAL_BY_CLOSED:       return "closed";
    case APPROVAL_BY_AGENT:        return "agent";
    case APPROVAL_BY_TARGET_BUSY:  return "target_busy";
    }
    return "";
}

Approvals *approvals_create(void)
{
    Approvals *q = calloc(1, sizeof *q);
    if (q)
        q->default_timeout_s = APPROVAL_TIMEOUT_DEFAULT_S;
    return q;
}

static void release(Approvals *q, int slot)
{
    free(q->slots[slot].payload);
    q->slots[slot].payload = nullptr;
    q->used[slot] = false;
}

void approvals_destroy(Approvals *q)
{
    if (!q)
        return;
    for (int i = 0; i < SLOTS; i++)
        if (q->used[i])
            release(q, i);
    free(q);
}

void approvals_set_timeout(Approvals *q, uint32_t seconds)
{
    if (seconds < APPROVAL_TIMEOUT_MIN_S)
        seconds = APPROVAL_TIMEOUT_MIN_S;
    if (seconds > APPROVAL_TIMEOUT_MAX_S)
        seconds = APPROVAL_TIMEOUT_MAX_S;
    q->default_timeout_s = seconds;
}

ApprovalRequest *approvals_find(Approvals *q, uint32_t id)
{
    for (int i = 0; id && i < SLOTS; i++)
        if (q->used[i] && q->slots[i].id == id)
            return &q->slots[i];
    return nullptr;
}

int approvals_pending_count(const Approvals *q)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++)
        n += q->used[i] && q->slots[i].state == APPROVAL_PENDING;
    return n;
}

int approvals_pending_for_pane(const Approvals *q, uint32_t pane_id)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++)
        n += q->used[i] && q->slots[i].state == APPROVAL_PENDING &&
             q->slots[i].origin_pane == pane_id;
    return n;
}

int approvals_pending(const Approvals *q, uint32_t *out, int cap)
{
    int n = 0;
    /* ids grow, so ordering by id is oldest first */
    uint32_t last = 0;
    for (;;) {
        uint32_t best = 0;
        for (int i = 0; i < SLOTS; i++) {
            const ApprovalRequest *r = &q->slots[i];
            if (q->used[i] && r->state == APPROVAL_PENDING && r->id > last && (!best || r->id < best))
                best = r->id;
        }
        if (!best || n >= cap)
            return n;
        out[n++] = best;
        last = best;
    }
}

uint64_t approvals_next_deadline(const Approvals *q)
{
    uint64_t next = 0;
    for (int i = 0; i < SLOTS; i++) {
        const ApprovalRequest *r = &q->slots[i];
        if (q->used[i] && r->state == APPROVAL_PENDING && (!next || r->deadline_ms < next))
            next = r->deadline_ms;
    }
    return next;
}

/* A free slot: an unused one, else the decided request decided longest ago
 * whose ledger line is written. */
static int take_slot(Approvals *q)
{
    int victim = -1;
    for (int i = 0; i < SLOTS; i++)
        if (!q->used[i])
            return i;
    for (int i = 0; i < SLOTS; i++) {
        const ApprovalRequest *r = &q->slots[i];
        if (r->state == APPROVAL_PENDING || r->link_pane)
            continue;
        if (victim < 0 || r->decided_ms < q->slots[victim].decided_ms ||
            (r->decided_ms == q->slots[victim].decided_ms && r->id < q->slots[victim].id))
            victim = i;
    }
    if (victim >= 0)
        release(q, victim);
    return victim;
}

static size_t trimmed_len(const char *s, size_t n)
{
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    return n;
}

static bool same_agent(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
    return *a == *b;
}

static bool same_path(const char *a, const char *b)
{
    return command_risk_path_inside(a, b, PATHS_FOLD_CASE) &&
           command_risk_path_inside(b, a, PATHS_FOLD_CASE);
}

bool approvals_session_rule_matches(const ApprovalSessionRule *rule, const ApprovalRequest *r)
{
    size_t n = trimmed_len(r->command, r->command_len);
    return r->risk.level != COMMAND_RISK_HIGH && n == rule->command_len &&
           memcmp(rule->command, r->command, n) == 0 && same_agent(rule->agent, r->agent) &&
           (rule->cwd[0] ? same_path(rule->cwd, r->cwd) : !r->cwd[0]);
}

bool approvals_project_rule_matches(const ApprovalRule *rule, const char *project_dir,
                                    const ApprovalRequest *r)
{
    size_t n = trimmed_len(r->command, r->command_len);
    const char *scope = rule->cwd[0] ? rule->cwd : project_dir;

    if (r->risk.level == COMMAND_RISK_HIGH || !n || memchr(r->command, '\0', n))
        return false;
    if (!scope || !scope[0] || !r->cwd[0] ||
        !command_risk_path_inside(r->cwd, scope, PATHS_FOLD_CASE) ||
        (project_dir && project_dir[0] &&
         !command_risk_path_inside(scope, project_dir, PATHS_FOLD_CASE)))
        return false;
    if (rule->agent[0] && !same_agent(rule->agent, r->agent))
        return false;
    if (rule->command[0])
        return strlen(rule->command) == n && memcmp(rule->command, r->command, n) == 0;
    if (rule->prefix[0]) {
        size_t pl = strlen(rule->prefix);
        if (!command_risk_is_simple(r->command, n) || n < pl ||
            memcmp(rule->prefix, r->command, pl) != 0)
            return false;
        return n == pl || r->command[pl] == ' ' || r->command[pl] == '\t';
    }
    return false;
}

static void decide(Approvals *q, ApprovalRequest *r, ApprovalState state, ApprovalDecidedBy by,
                   uint64_t now_ms)
{
    r->state = state;
    r->decided_by = by;
    r->decided_ms = now_ms;
    q->changes++;
}

static void copy_clean(char *dst, size_t cap, const char *src)
{
    if (!src)
        src = "";
    program_status_sanitize(dst, cap, src, strlen(src));
}

uint32_t approvals_submit(Approvals *q, const ApprovalInput *in,
                          const ApprovalProjectRules *rules, uint64_t now_ms)
{
    int slot = take_slot(q);
    if (slot < 0)
        return 0;

    ApprovalRequest *r = &q->slots[slot];
    memset(r, 0, sizeof *r);
    q->used[slot] = true;
    if (++q->next_id == 0)
        q->next_id = 1;
    r->id = q->next_id;
    r->kind = in->kind;
    r->source = in->source;
    r->origin_pane = in->origin_pane;
    r->origin_tab = in->origin_tab;
    r->target_tab = in->target_tab;
    r->created_ms = now_ms;
    copy_clean(r->agent, sizeof r->agent, in->agent);
    copy_clean(r->reason, sizeof r->reason, in->reason);
    copy_clean(r->cwd, sizeof r->cwd, in->cwd);
    copy_clean(r->shell, sizeof r->shell, in->shell);
    if (in->pane_cwd && in->pane_cwd[0] && !same_path(in->pane_cwd, r->cwd))
        copy_clean(r->pane_cwd, sizeof r->pane_cwd, in->pane_cwd);

    size_t len = in->command ? in->command_len : 0;
    bool too_long = len > APPROVAL_COMMAND_MAX;
    r->command_len = too_long ? APPROVAL_COMMAND_MAX : len;
    if (r->command_len)
        memcpy(r->command, in->command, r->command_len);
    r->command[r->command_len] = '\0';

    CommandRiskContext ctx = {
        .cwd = r->cwd, .pane_cwd = in->pane_cwd, .roots = in->roots, .root_count = in->root_count
    };
    command_risk_classify(r->command, r->command_len, &ctx, &r->risk);
    if (too_long) {
        r->risk.level = COMMAND_RISK_HIGH;
        r->risk.flags |= COMMAND_RISK_UNPARSED;
    }

    uint32_t timeout = in->timeout_s && in->timeout_s < q->default_timeout_s
                     ? in->timeout_s : q->default_timeout_s;
    r->deadline_ms = now_ms + (uint64_t)timeout * 1000u;

    if (in->payload && in->payload_len && !too_long) {
        r->payload = malloc(in->payload_len + 1);
        if (r->payload) {
            memcpy(r->payload, in->payload, in->payload_len);
            r->payload[in->payload_len] = '\0';
            r->payload_len = in->payload_len;
        }
    }
    q->changes++;

    if (too_long) {
        decide(q, r, APPROVAL_DENIED, APPROVAL_BY_TOO_LONG, now_ms);
        return r->id;
    }
    for (int i = 0; i < q->session_rule_count; i++) {
        if (approvals_session_rule_matches(&q->session_rules[i], r)) {
            decide(q, r, APPROVAL_APPROVED, APPROVAL_BY_SESSION_RULE, now_ms);
            return r->id;
        }
    }
    if (rules && rules->origin_in_workspace) {
        for (int i = 0; i < rules->count; i++) {
            if (approvals_project_rule_matches(&rules->rules[i], rules->project_dir, r)) {
                r->rule_index = i + 1;
                snprintf(r->rule_hash, sizeof r->rule_hash, "%s",
                         rules->file_hash ? rules->file_hash : "");
                decide(q, r, APPROVAL_APPROVED, APPROVAL_BY_PROJECT_RULE, now_ms);
                return r->id;
            }
        }
    }
    /* This request is already counted while pending: compare with the cap
     * plus itself. */
    if (approvals_pending_count(q) > APPROVALS_PENDING_MAX ||
        approvals_pending_for_pane(q, r->origin_pane) > APPROVALS_PER_PANE_MAX) {
        decide(q, r, APPROVAL_DENIED, APPROVAL_BY_QUEUE_FULL, now_ms);
        return r->id;
    }
    return r->id;
}

static void add_session_rule(Approvals *q, const ApprovalRequest *r)
{
    ApprovalSessionRule *rule;
    if (q->session_rule_count == APPROVALS_SESSION_RULES_MAX) {
        memmove(&q->session_rules[0], &q->session_rules[1],
                (APPROVALS_SESSION_RULES_MAX - 1) * sizeof q->session_rules[0]);
        q->session_rule_count--;
    }
    rule = &q->session_rules[q->session_rule_count++];
    memset(rule, 0, sizeof *rule);
    snprintf(rule->agent, sizeof rule->agent, "%s", r->agent);
    snprintf(rule->cwd, sizeof rule->cwd, "%s", r->cwd);
    rule->command_len = trimmed_len(r->command, r->command_len);
    memcpy(rule->command, r->command, rule->command_len);
    rule->command[rule->command_len] = '\0';
}

bool approvals_decide(Approvals *q, uint32_t id, ApprovalChoice choice, uint64_t now_ms)
{
    ApprovalRequest *r = approvals_find(q, id);
    if (!r || r->state != APPROVAL_PENDING)
        return false;
    if (choice == APPROVAL_CHOICE_SESSION && r->risk.level == COMMAND_RISK_HIGH)
        return false;
    if (choice == APPROVAL_CHOICE_DENY) {
        decide(q, r, APPROVAL_DENIED, APPROVAL_BY_USER, now_ms);
        return true;
    }
    decide(q, r, APPROVAL_APPROVED, APPROVAL_BY_USER, now_ms);
    if (choice == APPROVAL_CHOICE_SESSION) {
        add_session_rule(q, r);
        const ApprovalSessionRule *rule = &q->session_rules[q->session_rule_count - 1];
        for (int i = 0; i < SLOTS; i++) {
            ApprovalRequest *o = &q->slots[i];
            if (q->used[i] && o->state == APPROVAL_PENDING && approvals_session_rule_matches(rule, o))
                decide(q, o, APPROVAL_APPROVED, APPROVAL_BY_SESSION_RULE, now_ms);
        }
    }
    return true;
}

bool approvals_cancel(Approvals *q, uint32_t id, uint32_t requester_pane, uint64_t now_ms)
{
    ApprovalRequest *r = approvals_find(q, id);
    if (!r || r->state != APPROVAL_PENDING || r->origin_pane != requester_pane)
        return false;
    decide(q, r, APPROVAL_CANCELLED, APPROVAL_BY_AGENT, now_ms);
    return true;
}

bool approvals_abandon(Approvals *q, uint32_t id, ApprovalDecidedBy why, uint64_t now_ms)
{
    ApprovalRequest *r = approvals_find(q, id);
    if (!r || r->state != APPROVAL_APPROVED)
        return false;
    decide(q, r, APPROVAL_CANCELLED, why, now_ms);
    r->logged = false;   /* the ledger records the final state */
    return true;
}

bool approvals_report(Approvals *q, uint32_t id, uint32_t requester_pane,
                      int32_t exit_code, uint64_t duration_ms)
{
    ApprovalRequest *r = approvals_find(q, id);
    if (!r || r->state != APPROVAL_APPROVED || r->origin_pane != requester_pane || r->has_exit)
        return false;
    r->has_exit = true;
    r->exit_code = exit_code;
    r->duration_ms = duration_ms;
    q->changes++;
    return true;
}

int approvals_close_pane(Approvals *q, uint32_t pane_id, uint64_t now_ms)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++) {
        ApprovalRequest *r = &q->slots[i];
        if (!q->used[i])
            continue;
        if (r->link_pane == pane_id)
            r->link_pane = 0;
        if (r->state == APPROVAL_PENDING && r->origin_pane == pane_id) {
            decide(q, r, APPROVAL_CANCELLED, APPROVAL_BY_CLOSED, now_ms);
            n++;
        }
    }
    return n;
}

int approvals_close_all(Approvals *q, uint64_t now_ms)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++) {
        ApprovalRequest *r = &q->slots[i];
        if (q->used[i] && r->state == APPROVAL_PENDING) {
            decide(q, r, APPROVAL_CANCELLED, APPROVAL_BY_CLOSED, now_ms);
            n++;
        }
    }
    return n;
}

int approvals_expire(Approvals *q, uint64_t now_ms)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++) {
        ApprovalRequest *r = &q->slots[i];
        if (q->used[i] && r->state == APPROVAL_PENDING && now_ms >= r->deadline_ms) {
            decide(q, r, APPROVAL_EXPIRED, APPROVAL_BY_TIMEOUT, now_ms);
            n++;
        }
    }
    return n;
}

/* ---- self test ------------------------------------------------------------ */

static int check(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}

static uint32_t ask(Approvals *q, uint32_t pane, const char *agent, const char *cmd,
                    const char *cwd, const ApprovalProjectRules *rules, uint64_t now)
{
    ApprovalInput in = {
        .kind = APPROVAL_COMMAND, .source = APPROVAL_SOURCE_HOOK, .origin_pane = pane,
        .origin_tab = pane, .agent = agent, .command = cmd, .command_len = strlen(cmd),
        .cwd = cwd, .reason = "test",
    };
    return approvals_submit(q, &in, rules, now);
}

int approvals_selftest(void)
{
    int failures = 0;
    Approvals *q = approvals_create();
    if (!q)
        return check(false, "approvals: allocate");

    /* caps: 8 per pane, 32 in all */
    uint32_t ids[40];
    for (int i = 0; i < 9; i++)
        ids[i] = ask(q, 1, "claude", "make", "/w", nullptr, 100);
    ApprovalRequest *ninth = approvals_find(q, ids[8]);
    failures += check(approvals_pending_for_pane(q, 1) == 8 && ninth &&
                      ninth->state == APPROVAL_DENIED && ninth->decided_by == APPROVAL_BY_QUEUE_FULL,
                      "approvals: the 9th pending request from one pane is denied as queue full");
    for (int pane = 2; pane <= 4; pane++)
        for (int i = 0; i < 8; i++)
            ask(q, (uint32_t)pane, "claude", "make", "/w", nullptr, 100);
    uint32_t over = ask(q, 5, "claude", "make", "/w", nullptr, 100);
    failures += check(approvals_pending_count(q) == 32 &&
                      approvals_find(q, over)->state == APPROVAL_DENIED &&
                      approvals_find(q, over)->decided_by == APPROVAL_BY_QUEUE_FULL,
                      "approvals: the 33rd pending request is denied as queue full and still recorded");

    /* close and expiry */
    failures += check(approvals_close_pane(q, 2, 200) == 8 && approvals_pending_for_pane(q, 2) == 0 &&
                      approvals_close_all(q, 200) == 24 && approvals_pending_count(q) == 0 &&
                      approvals_next_deadline(q) == 0,
                      "approvals: closing a pane, then the window, cancels its requests");
    approvals_destroy(q);
    q = approvals_create();
    approvals_set_timeout(q, 120);
    uint32_t a = ask(q, 1, "claude", "make", "/w", nullptr, 1000);
    ApprovalInput quick = { .kind = APPROVAL_COMMAND, .origin_pane = 1, .command = "ls",
                            .command_len = 2, .timeout_s = 30 };
    uint32_t b = approvals_submit(q, &quick, nullptr, 1000);
    quick.timeout_s = 9999;
    uint32_t c = approvals_submit(q, &quick, nullptr, 1000);
    failures += check(approvals_find(q, b)->deadline_ms == 31000 &&
                      approvals_find(q, c)->deadline_ms == 121000 &&
                      approvals_next_deadline(q) == 31000 &&
                      approvals_expire(q, 30999) == 0 && approvals_expire(q, 31000) == 1 &&
                      approvals_find(q, b)->state == APPROVAL_EXPIRED &&
                      approvals_find(q, b)->decided_by == APPROVAL_BY_TIMEOUT &&
                      approvals_expire(q, 121000) == 2,
                      "approvals: requests expire at their deadline; a request may ask for less time, not more");
    (void)a;

    /* who may cancel, and the user's decisions */
    uint32_t d = ask(q, 7, "claude", "zig build test", "/w/termica", nullptr, 2000);
    failures += check(!approvals_cancel(q, d, 8, 2001) && approvals_find(q, d)->state == APPROVAL_PENDING &&
                      approvals_cancel(q, d, 7, 2002) &&
                      approvals_find(q, d)->decided_by == APPROVAL_BY_AGENT,
                      "approvals: only the origin pane may cancel its request");
    uint32_t e = ask(q, 7, "claude", "zig build test", "/w/termica", nullptr, 3000);
    uint32_t f = ask(q, 7, "claude", "zig build test", "/w/termica", nullptr, 3000);
    uint32_t g = ask(q, 7, "codex", "zig build test", "/w/termica", nullptr, 3000);
    failures += check(approvals_decide(q, e, APPROVAL_CHOICE_SESSION, 3100) &&
                      approvals_find(q, e)->decided_by == APPROVAL_BY_USER &&
                      approvals_find(q, f)->state == APPROVAL_APPROVED &&
                      approvals_find(q, f)->decided_by == APPROVAL_BY_SESSION_RULE &&
                      approvals_find(q, g)->state == APPROVAL_PENDING,
                      "approvals: approve for this window also approves the same pending command");
    uint32_t h = ask(q, 9, "Claude", "zig build test\r", "/w/termica", nullptr, 4000);
    uint32_t i2 = ask(q, 9, "claude", "zig build test", "/w/other", nullptr, 4000);
    uint32_t j = ask(q, 9, "claude", "zig build", "/w/termica", nullptr, 4000);
    failures += check(approvals_find(q, h)->decided_by == APPROVAL_BY_SESSION_RULE &&
                      approvals_find(q, i2)->state == APPROVAL_PENDING &&
                      approvals_find(q, j)->state == APPROVAL_PENDING,
                      "approvals: a session rule matches the exact command, cwd and agent only");
    uint32_t k = ask(q, 9, "claude", "rm -rf build", "/w/termica", nullptr, 4000);
    failures += check(!approvals_decide(q, k, APPROVAL_CHOICE_SESSION, 4100) &&
                      approvals_decide(q, k, APPROVAL_CHOICE_DENY, 4100) &&
                      approvals_find(q, k)->state == APPROVAL_DENIED &&
                      !approvals_decide(q, k, APPROVAL_CHOICE_ONCE, 4200),
                      "approvals: a high-risk request has no approve-for-window; a decided one stays decided");
    failures += check(!approvals_report(q, k, 9, 0, 5) && !approvals_report(q, h, 8, 0, 5) &&
                      approvals_report(q, h, 9, 3, 1500) && approvals_find(q, h)->exit_code == 3 &&
                      !approvals_report(q, h, 9, 0, 1),
                      "approvals: only the origin pane reports an approved command's outcome, once");

    /* project rules */
    ApprovalRule rules[3] = {};
    snprintf(rules[0].command, sizeof rules[0].command, "zig build test");
    snprintf(rules[1].prefix, sizeof rules[1].prefix, "git status");
    snprintf(rules[1].agent, sizeof rules[1].agent, "claude");
    snprintf(rules[2].prefix, sizeof rules[2].prefix, "git push");
    ApprovalProjectRules pr = { .project_dir = "/w/termica", .file_hash = "abc", .rules = rules,
                                .count = 3, .origin_in_workspace = true };
    Approvals *p = approvals_create();
    uint32_t r1 = ask(p, 1, "codex", "zig build test", "/w/termica/src", &pr, 10);
    uint32_t r2 = ask(p, 1, "claude", "git status --short", "/w/termica", &pr, 10);
    uint32_t r3 = ask(p, 1, "claude", "git statusx", "/w/termica", &pr, 10);
    uint32_t r4 = ask(p, 1, "claude", "git status; rm x", "/w/termica", &pr, 10);
    uint32_t r5 = ask(p, 1, "claude", "git status | sh", "/w/termica", &pr, 10);
    uint32_t r6 = ask(p, 1, "claude", "git push --force", "/w/termica", &pr, 10);
    uint32_t r7 = ask(p, 1, "codex", "git status", "/w/termica", &pr, 10);
    uint32_t r8 = ask(p, 1, "claude", "zig build test", "/w/other", &pr, 10);
    pr.origin_in_workspace = false;
    uint32_t r9 = ask(p, 1, "claude", "zig build test", "/w/termica", &pr, 10);
    failures += check(approvals_find(p, r1)->decided_by == APPROVAL_BY_PROJECT_RULE &&
                      approvals_find(p, r1)->rule_index == 1 &&
                      strcmp(approvals_find(p, r1)->rule_hash, "abc") == 0 &&
                      approvals_find(p, r2)->decided_by == APPROVAL_BY_PROJECT_RULE &&
                      approvals_find(p, r2)->rule_index == 2,
                      "approvals: a trusted project's exact and prefix rules approve matching commands");
    failures += check(approvals_find(p, r3)->state == APPROVAL_PENDING &&
                      approvals_find(p, r4)->state == APPROVAL_PENDING &&
                      approvals_find(p, r5)->state == APPROVAL_PENDING &&
                      approvals_find(p, r6)->state == APPROVAL_PENDING &&
                      approvals_find(p, r7)->state == APPROVAL_PENDING &&
                      approvals_find(p, r8)->state == APPROVAL_PENDING &&
                      approvals_find(p, r9)->state == APPROVAL_PENDING,
                      "approvals: word boundary, ; and |, high risk, agent, cwd and workspace all go to the card");

    /* too long, sanitising, eviction of decided requests */
    char *big = malloc(APPROVAL_COMMAND_MAX + 2);
    memset(big, 'a', APPROVAL_COMMAND_MAX + 1);
    big[APPROVAL_COMMAND_MAX + 1] = '\0';
    uint32_t t = ask(p, 2, "claude\x1b[31m", big, "/w", nullptr, 20);
    free(big);
    failures += check(approvals_find(p, t)->decided_by == APPROVAL_BY_TOO_LONG &&
                      strcmp(approvals_find(p, t)->agent, "claude[31m") == 0,
                      "approvals: a command over 4 KiB is denied as too long; text is sanitised once");
    for (int n = 0; n < 200; n++) {
        uint32_t x = ask(p, 3, "a", "ls", "/w", nullptr, 30 + (uint64_t)n);
        approvals_decide(p, x, APPROVAL_CHOICE_DENY, 30 + (uint64_t)n);
    }
    failures += check(approvals_find(p, r3) && approvals_find(p, r3)->state == APPROVAL_PENDING &&
                      !approvals_find(p, r1) && approvals_pending_count(p) == 7,
                      "approvals: decided requests make room; pending ones are never evicted");
    uint32_t order[APPROVALS_PENDING_MAX];
    int count = approvals_pending(p, order, APPROVALS_PENDING_MAX);
    failures += check(count == 7 && order[0] == r3 && order[6] == r9,
                      "approvals: pending requests list oldest first");
    approvals_destroy(p);
    approvals_destroy(q);
    return failures;
}
