/*
 * termica - the agent approval queue (IP-306).
 *
 * Agents ask before termica runs something for them (IPC/MCP send_text with
 * a line break, new_tab with a command) and harness hooks ask before their
 * own tools run a command (`termica ctl approve`). Each request waits here
 * until the user decides in the window, a rule decides, it expires, or its
 * pane or window closes. Nothing in this module lets a caller other than
 * the window's own input decide; see ADR-029.
 *
 * One queue per window. At most APPROVALS_PENDING_MAX pending requests and
 * APPROVALS_PER_PANE_MAX per origin pane; one over a cap is denied at once
 * ("queue full") and still recorded. Decided requests stay a while so their
 * callers can poll the outcome, then the oldest go. Pure model, no SDL,
 * unit tested like the inbox.
 *
 * Strict C23.
 */
#ifndef TERMICA_APPROVALS_H
#define TERMICA_APPROVALS_H

#include "command_risk.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define APPROVALS_PENDING_MAX        32
#define APPROVALS_PER_PANE_MAX       8
#define APPROVALS_DONE_MAX           64
#define APPROVALS_SESSION_RULES_MAX  32
#define APPROVAL_COMMAND_MAX         4096
#define APPROVAL_AGENT_MAX           64
#define APPROVAL_REASON_MAX          256
#define APPROVAL_CWD_MAX             512
#define APPROVAL_SHELL_MAX           64
#define APPROVAL_ARM_MS              500
#define APPROVAL_TIMEOUT_DEFAULT_S   120
#define APPROVAL_TIMEOUT_MIN_S       10
#define APPROVAL_TIMEOUT_MAX_S       3600
#define APPROVAL_LINK_MS             10000   /* OSC 133 C must follow within this */

/* Project rules (.termica.toml [[agents.allow]]). */
#define APPROVAL_RULES_MAX           32
#define APPROVAL_RULE_COMMAND_MAX    1024
#define APPROVAL_RULE_PREFIX_MAX     256

typedef enum ApprovalKind : uint8_t {
    APPROVAL_COMMAND = 0,   /* a harness asks before running it itself */
    APPROVAL_SEND_TEXT,     /* termica would type it into a tab         */
    APPROVAL_NEW_TAB,       /* termica would start it in a new tab      */
    APPROVAL_PROMPT,        /* a program waits in its pane (OSC 7501)   */
} ApprovalKind;

typedef enum ApprovalSource : uint8_t {
    APPROVAL_SOURCE_HOOK = 0,   /* termica ctl approve */
    APPROVAL_SOURCE_IPC,
    APPROVAL_SOURCE_MCP,
    APPROVAL_SOURCE_OSC7501,
} ApprovalSource;

typedef enum ApprovalState : uint8_t {
    APPROVAL_PENDING = 0,
    APPROVAL_APPROVED,
    APPROVAL_DENIED,
    APPROVAL_EXPIRED,
    APPROVAL_CANCELLED,
} ApprovalState;

typedef enum ApprovalDecidedBy : uint8_t {
    APPROVAL_BY_NONE = 0,
    APPROVAL_BY_USER,
    APPROVAL_BY_SESSION_RULE,
    APPROVAL_BY_PROJECT_RULE,
    APPROVAL_BY_TIMEOUT,
    APPROVAL_BY_QUEUE_FULL,
    APPROVAL_BY_TOO_LONG,
    APPROVAL_BY_CLOSED,        /* its pane or window closed       */
    APPROVAL_BY_AGENT,         /* approval_cancel from its pane   */
    APPROVAL_BY_TARGET_BUSY,   /* the target tab changed or went  */
} ApprovalDecidedBy;

typedef enum ApprovalChoice : uint8_t {
    APPROVAL_CHOICE_ONCE = 0,  /* A */
    APPROVAL_CHOICE_SESSION,   /* S: this command, cwd and agent until the window closes */
    APPROVAL_CHOICE_DENY,      /* D */
} ApprovalChoice;

/* What a caller asks. Strings need not outlive the call. */
typedef struct ApprovalInput {
    ApprovalKind       kind;
    ApprovalSource     source;
    uint32_t           origin_pane;   /* 0: from outside termica */
    uint64_t           origin_tab;
    uint64_t           target_tab;    /* send_text's tab; 0 otherwise */
    const char        *agent;
    const char        *command;
    size_t             command_len;
    const char        *cwd;           /* the request's folder              */
    const char        *pane_cwd;      /* the origin pane's OSC 7 folder    */
    const char        *shell;
    const char        *reason;
    uint32_t           timeout_s;     /* 0: the configured timeout          */
    const char *const *roots;         /* project workspace folders (risk)   */
    int                root_count;
    /* The request to replay once approved (IPC params JSON); copied. */
    const char        *payload;
    size_t             payload_len;
} ApprovalInput;

typedef struct ApprovalRequest {
    uint32_t          id;             /* never 0; grows               */
    ApprovalKind      kind;
    ApprovalSource    source;
    ApprovalState     state;
    ApprovalDecidedBy decided_by;
    uint32_t          origin_pane;
    uint64_t          origin_tab;
    uint64_t          target_tab;
    char              agent[APPROVAL_AGENT_MAX];
    char              command[APPROVAL_COMMAND_MAX + 1];
    size_t            command_len;
    char              cwd[APPROVAL_CWD_MAX];
    char              pane_cwd[APPROVAL_CWD_MAX];  /* only when it differs */
    char              shell[APPROVAL_SHELL_MAX];
    char              reason[APPROVAL_REASON_MAX];
    CommandRisk       risk;
    uint64_t          created_ms;
    uint64_t          deadline_ms;
    uint64_t          decided_ms;
    int               rule_index;     /* project rule number (1-based), 0 none */
    char              rule_hash[65];  /* the project file's SHA-256 */
    char             *payload;        /* owned; nullptr when none   */
    size_t            payload_len;
    /* Outcome, when known (approval_report, or the linked OSC 133 block). */
    bool              has_exit;
    int32_t           exit_code;
    uint64_t          duration_ms;
    uint64_t          block_id;
    /* Replay results for the caller's poll. */
    uint64_t          result_tab_id;
    uint64_t          result_bytes;
    /* Bookkeeping for the window. */
    bool              logged;         /* its ledger line is written       */
    bool              outcome_logged; /* ...and its outcome line          */
    bool              announced;      /* attention/inbox/notification raised */
    uint32_t          link_pane;      /* waiting for an OSC 133 C here    */
    uint64_t          link_until_ms;
} ApprovalRequest;

typedef struct ApprovalRule {
    char command[APPROVAL_RULE_COMMAND_MAX];  /* exact match, or ""       */
    char prefix[APPROVAL_RULE_PREFIX_MAX];    /* word-boundary prefix, or "" */
    char agent[APPROVAL_AGENT_MAX];           /* "" any agent             */
    char cwd[APPROVAL_CWD_MAX];               /* absolute; "" the project */
} ApprovalRule;

/* A trusted project's rules, as the window sees them for one request. */
typedef struct ApprovalProjectRules {
    const char         *project_dir;
    const char         *file_hash;
    const ApprovalRule *rules;
    int                 count;
    bool                origin_in_workspace;  /* the origin pane is in it */
} ApprovalProjectRules;

typedef struct ApprovalSessionRule {
    char   agent[APPROVAL_AGENT_MAX];
    char   cwd[APPROVAL_CWD_MAX];
    char   command[APPROVAL_COMMAND_MAX + 1];
    size_t command_len;
} ApprovalSessionRule;

typedef struct Approvals {
    ApprovalRequest     slots[APPROVALS_PENDING_MAX + APPROVALS_DONE_MAX];
    bool                used[APPROVALS_PENDING_MAX + APPROVALS_DONE_MAX];
    uint32_t            next_id;
    uint32_t            default_timeout_s;
    ApprovalSessionRule session_rules[APPROVALS_SESSION_RULES_MAX];
    int                 session_rule_count;
    uint32_t            changes;      /* bumped on every state change */
} Approvals;

/* Heap-allocated (it is large); nullptr when out of memory. */
Approvals *approvals_create(void);
void approvals_destroy(Approvals *q);

/* Clamped to APPROVAL_TIMEOUT_MIN_S..MAX_S. */
void approvals_set_timeout(Approvals *q, uint32_t seconds);

/* Queues a request, or decides it at once (too long, queue full, a session
 * or project rule). Returns its id; 0 only when there is no room even to
 * record it. `rules` may be nullptr. */
uint32_t approvals_submit(Approvals *q, const ApprovalInput *in,
                          const ApprovalProjectRules *rules, uint64_t now_ms);

ApprovalRequest *approvals_find(Approvals *q, uint32_t id);

/* The user's decision on a pending request. False when it is not pending,
 * or SESSION was asked for a high-risk request. SESSION also approves every
 * other pending request it matches. */
bool approvals_decide(Approvals *q, uint32_t id, ApprovalChoice choice, uint64_t now_ms);

/* approval_cancel: only a process in the request's origin pane may withdraw
 * it. False otherwise or when it is not pending. */
bool approvals_cancel(Approvals *q, uint32_t id, uint32_t requester_pane, uint64_t now_ms);

/* An approved request could not be carried out (target busy, tab gone). */
bool approvals_abandon(Approvals *q, uint32_t id, ApprovalDecidedBy why, uint64_t now_ms);

/* approval_report: how a command the harness ran itself ended. Only from the
 * origin pane, and only for an approved request. */
bool approvals_report(Approvals *q, uint32_t id, uint32_t requester_pane,
                      int32_t exit_code, uint64_t duration_ms);

/* Its pane or the window closed: pending requests are cancelled. Returns
 * how many changed. pane 0 with all=true cancels every pending request. */
int approvals_close_pane(Approvals *q, uint32_t pane_id, uint64_t now_ms);
int approvals_close_all(Approvals *q, uint64_t now_ms);

/* Expires pending requests past their deadline; returns how many. */
int approvals_expire(Approvals *q, uint64_t now_ms);

/* The earliest pending deadline, or 0 when nothing is pending (so no timer
 * runs while the queue is empty). */
uint64_t approvals_next_deadline(const Approvals *q);

int approvals_pending_count(const Approvals *q);
int approvals_pending_for_pane(const Approvals *q, uint32_t pane_id);

/* Pending requests oldest first; fills `out` with ids, returns the count. */
int approvals_pending(const Approvals *q, uint32_t *out, int cap);

/* Matching, exposed for the self test and the trust prompt. */
bool approvals_session_rule_matches(const ApprovalSessionRule *rule, const ApprovalRequest *r);
bool approvals_project_rule_matches(const ApprovalRule *rule, const char *project_dir,
                                    const ApprovalRequest *r);

const char *approvals_kind_name(ApprovalKind kind);
const char *approvals_source_name(ApprovalSource source);
const char *approvals_state_name(ApprovalState state);
const char *approvals_decided_by_name(ApprovalDecidedBy by);

int approvals_selftest(void);

#endif /* TERMICA_APPROVALS_H */
