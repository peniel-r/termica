/*
 * termica - what an agent-proposed command could do (IP-306).
 *
 * A plain classifier, no shell parser: it reads the command the way a
 * reviewer would and names what deserves a second look, for PowerShell,
 * cmd and POSIX shells. The level and flags are shown on the approval card
 * and stored in the run ledger. It only explains; it never approves.
 *
 *   high    hidden or multi-line text (paste_guard_inspect), recursive or
 *           forced deletes, disk formatting, force pushes, hard resets,
 *           git clean -fdx, a download piped into a shell, elevation
 *   review  a secret in the command (redact), registry or service
 *           changes, chained or redirected commands, a cwd outside the
 *           pane's folder or the project, anything it cannot parse
 *   low     everything else
 *
 * Pure and unit tested.
 *
 * Strict C23.
 */
#ifndef TERMICA_COMMAND_RISK_H
#define TERMICA_COMMAND_RISK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum CommandRiskLevel : uint8_t {
    COMMAND_RISK_LOW = 0,
    COMMAND_RISK_REVIEW,
    COMMAND_RISK_HIGH,
} CommandRiskLevel;

/* One bit per finding; command_risk_flag_name gives each its ledger name. */
enum {
    COMMAND_RISK_LINE_BREAK     = 1u << 0,   /* high   */
    COMMAND_RISK_CONTROL        = 1u << 1,   /* high   */
    COMMAND_RISK_BIDI           = 1u << 2,   /* high   */
    COMMAND_RISK_INVALID_UTF8   = 1u << 3,   /* high   */
    COMMAND_RISK_SECRET         = 1u << 4,   /* review */
    COMMAND_RISK_RECURSIVE_DELETE = 1u << 5, /* high   */
    COMMAND_RISK_FORCED_DELETE  = 1u << 6,   /* high   */
    COMMAND_RISK_DISK           = 1u << 7,   /* high   */
    COMMAND_RISK_FORCE_PUSH     = 1u << 8,   /* high   */
    COMMAND_RISK_HARD_RESET     = 1u << 9,   /* high   */
    COMMAND_RISK_GIT_CLEAN      = 1u << 10,  /* high   */
    COMMAND_RISK_DOWNLOAD_EXEC  = 1u << 11,  /* high   */
    COMMAND_RISK_ELEVATION      = 1u << 12,  /* high   */
    COMMAND_RISK_REGISTRY       = 1u << 13,  /* review */
    COMMAND_RISK_SERVICE        = 1u << 14,  /* review */
    COMMAND_RISK_COMPOUND       = 1u << 15,  /* review */
    COMMAND_RISK_CWD_OUTSIDE    = 1u << 16,  /* review */
    COMMAND_RISK_UNPARSED       = 1u << 17,  /* review */
    COMMAND_RISK_EMPTY          = 1u << 18,  /* review */
};
#define COMMAND_RISK_FLAG_COUNT 19

typedef struct CommandRisk {
    CommandRiskLevel level;
    uint32_t         flags;
} CommandRisk;

/* Where the command would run, for the cwd check. `cwd` is the request's
 * folder; it is checked against `pane_cwd` and each of `roots` (project
 * workspace folders). When cwd is empty or nothing is known to compare
 * against, the check is skipped. */
typedef struct CommandRiskContext {
    const char        *cwd;
    const char        *pane_cwd;
    const char *const *roots;
    int                root_count;
} CommandRiskContext;

void command_risk_classify(const char *command, size_t length,
                           const CommandRiskContext *context, CommandRisk *out);

/* "low", "review", "high". */
const char *command_risk_level_name(CommandRiskLevel level);
/* Parses a level name; false when unknown. */
bool command_risk_level_parse(const char *name, CommandRiskLevel *out);

/* Ledger name of one flag bit ("line_break", "recursive_delete", ...), or
 * nullptr when the bit is not a flag. */
const char *command_risk_flag_name(uint32_t flag);
/* A short phrase for the card ("deletes recursively"). */
const char *command_risk_flag_label(uint32_t flag);
/* The flag a ledger name stands for, or 0. */
uint32_t command_risk_flag_parse(const char *name);

/* True when `child` is `parent` or inside it. Separators '/' and '\\' are
 * the same; `fold_case` compares ASCII letters case-insensitively (Windows
 * paths). A trailing separator on either is ignored. */
bool command_risk_path_inside(const char *child, const char *parent, bool fold_case);

/* True when the command is one line with no ; & | ` $( < or > outside
 * quotes: the only kind a project rule's prefix may match (IP-306). */
bool command_risk_is_simple(const char *command, size_t length);

int command_risk_selftest(void);

#endif /* TERMICA_COMMAND_RISK_H */
