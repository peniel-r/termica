/*
 * termica - the agent run ledger (IP-306).
 *
 * One entry per agent request once it is decided, per ungated send_text and
 * per OSC 7501 wait (`observed`): who asked, what, where, the risk, what was
 * decided and, when known, how the command ended. The command is masked by
 * the IP-205 redact scanner before it is stored; command_sha256 is of the
 * unmasked text so a repeat can be matched without keeping it.
 *
 * This module is pure: entries, the JSON Lines and CSV formats, queries
 * and a bounded in-memory ring. File I/O lives in agent_ledger_io.c. A
 * later line with an id already in the ring replaces that entry, so an
 * outcome (exit code, duration) is written as the whole entry again.
 *
 * Strict C23.
 */
#ifndef TERMICA_AGENT_LEDGER_H
#define TERMICA_AGENT_LEDGER_H

#include "approvals.h"
#include "command_risk.h"
#include "json.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AGENT_LEDGER_VERSION        1
#define AGENT_LEDGER_MEMORY_MAX     500
#define AGENT_LEDGER_ID_MAX         32
#define AGENT_LEDGER_COMMAND_MAX    (APPROVAL_COMMAND_MAX + 256)  /* masking can grow it */
#define AGENT_LEDGER_LINE_MAX       (64 * 1024)
#define AGENT_LEDGER_ROTATE_BYTES   (4u * 1024u * 1024u)
#define AGENT_LEDGER_FILE           "agent-ledger.jsonl"
#define AGENT_LEDGER_FILE_OLD       "agent-ledger.1.jsonl"

typedef enum AgentLedgerState : uint8_t {
    AGENT_LEDGER_APPROVED,
    AGENT_LEDGER_DENIED,
    AGENT_LEDGER_EXPIRED,
    AGENT_LEDGER_CANCELLED,
    AGENT_LEDGER_SENT,
    AGENT_LEDGER_OBSERVED,
} AgentLedgerState;

typedef struct AgentLedgerEntry {
    char             id[AGENT_LEDGER_ID_MAX];
    uint64_t         created_ms;      /* Unix epoch milliseconds */
    uint64_t         decided_ms;
    char             kind[16];        /* command, send_text, new_tab, prompt */
    char             source[16];      /* hook, ipc, mcp, osc7501 */
    char             agent[APPROVAL_AGENT_MAX];
    uint32_t         origin_tab;
    uint32_t         target_tab;
    char             cwd[APPROVAL_CWD_MAX];
    char             shell[APPROVAL_SHELL_MAX];
    char             command[AGENT_LEDGER_COMMAND_MAX + 1];  /* masked */
    char             command_sha256[65];
    char             reason[APPROVAL_REASON_MAX];
    CommandRisk      risk;
    AgentLedgerState state;
    char             decided_by[16];
    int              rule_index;      /* 1-based project rule, 0 none */
    char             rule_hash[65];
    bool             has_block;
    uint64_t         block_id;
    bool             has_exit;
    int32_t          exit_code;
    bool             has_duration;
    uint64_t         duration_ms;
} AgentLedgerEntry;

typedef struct AgentLedger {
    AgentLedgerEntry *ring;           /* AGENT_LEDGER_MEMORY_MAX entries */
    int               head;           /* index of the oldest entry */
    int               count;
    uint64_t          changes;        /* bumps on every add; for views */
} AgentLedger;

typedef struct AgentLedgerQuery {
    char     agent[APPROVAL_AGENT_MAX];
    char     state[16];
    char     risk[16];
    char     cwd[APPROVAL_CWD_MAX];
    bool     has_tab;
    uint32_t tab;                     /* origin or target tab */
    char     text[256];               /* the rest, matched case-insensitively */
} AgentLedgerQuery;

const char *agent_ledger_state_name(AgentLedgerState state);
bool agent_ledger_state_parse(const char *name, AgentLedgerState *out);

/* Stores `command` masked, and the SHA-256 of the unmasked text. */
void agent_ledger_set_command(AgentLedgerEntry *e, const char *command, size_t length);

/* An entry for a decided request. `id_prefix` keeps ids unique across runs
 * (the run's start time in hex); the id is "<prefix>-<request id>".
 * `wall_offset_ms` turns the request's tick times into epoch times. */
void agent_ledger_from_request(AgentLedgerEntry *e, const ApprovalRequest *r,
                               const char *id_prefix, int64_t wall_offset_ms);

/* "2026-12-14T21:34:21.123Z"; out needs 32 bytes. */
void agent_ledger_iso8601(uint64_t epoch_ms, char out[32]);
bool agent_ledger_parse_iso8601(const char *text, size_t length, uint64_t *epoch_ms);

/* One JSON object and '\n'. */
void agent_ledger_format(const AgentLedgerEntry *e, JsonBuf *out);
/* False for a line that is not a version 1 entry. */
bool agent_ledger_parse(const char *line, size_t length, AgentLedgerEntry *e);

/* The CSV header line and one row, each ending in "\r\n". Cells that a
 * spreadsheet would read as a formula are prefixed with '. */
void agent_ledger_csv_header(JsonBuf *out);
void agent_ledger_format_csv(const AgentLedgerEntry *e, JsonBuf *out);

AgentLedger *agent_ledger_create(void);
void agent_ledger_destroy(AgentLedger *ledger);
/* Adds e, replacing an entry with the same id in place. Returns the stored
 * entry. When full the oldest entry goes. */
const AgentLedgerEntry *agent_ledger_add(AgentLedger *ledger, const AgentLedgerEntry *e);
/* i = 0 is the newest. */
const AgentLedgerEntry *agent_ledger_get(const AgentLedger *ledger, int i);
const AgentLedgerEntry *agent_ledger_find(const AgentLedger *ledger, const char *id);
/* Adds every parsable line of a JSON Lines text; returns lines skipped. */
int agent_ledger_load_text(AgentLedger *ledger, const char *text, size_t length);

/* "agent:claude state:denied risk:high tab:3 cwd:C:\src rm" */
void agent_ledger_query_parse(AgentLedgerQuery *q, const char *text);
bool agent_ledger_matches(const AgentLedgerQuery *q, const AgentLedgerEntry *e);

int agent_ledger_selftest(void);

#endif /* TERMICA_AGENT_LEDGER_H */
