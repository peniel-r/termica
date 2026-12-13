/*
 * termica - file path links (IP-104).
 *
 * Pure: finds the file paths a click could mean in one logical line of
 * terminal text, resolves them against the pane's folder, refuses paths
 * that must not be opened and builds the editor command line. Which
 * candidate exists is decided off the main thread by the caller.
 *
 * Forms: path, path:line, path:line:col, path:line:col: (grep, compilers),
 * path(line), path(line,col) (MSVC), "path", line N (Python tracebacks).
 * Paths may contain spaces when they start like a path (C:\, /, ~/, ./).
 *
 * Strict C23.
 */
#ifndef TERMICA_PATHLINK_H
#define TERMICA_PATHLINK_H

#include <stdbool.h>
#include <stddef.h>

#define PATHLINK_PATH_MAX   1024
#define PATHLINK_CANDIDATES 16

typedef struct PathLinkCandidate {
    size_t begin, end;              /* bytes of the whole match in the line */
    char   path[PATHLINK_PATH_MAX]; /* as printed, without line/column     */
    int    line, column;            /* 0 when the text has none            */
} PathLinkCandidate;

/* Candidates whose match covers byte `hover`, longest path first. */
int pathlink_candidates(const char *text, size_t length, size_t hover,
                        PathLinkCandidate *out, int max);

typedef enum PathLinkVerdict {
    PATHLINK_OK = 0,
    PATHLINK_DENY_EMPTY,     /* nothing usable                          */
    PATHLINK_DENY_CONTROL,   /* control characters in the path          */
    PATHLINK_DENY_NETWORK,   /* UNC (\\server\share) or device (\\.\, \\?\) */
} PathLinkVerdict;

PathLinkVerdict pathlink_check(const char *path);

/* Absolute path: `~` expands to home, a relative path joins `cwd`. On
 * Windows "/" becomes "\". False when it cannot be resolved (relative with
 * no cwd, too long) or the result is refused by pathlink_check. */
bool pathlink_resolve(const char *path, const char *cwd, const char *home,
                      char *out, size_t cap);

/* True for programs and scripts by extension (.exe .bat .cmd .ps1 ...),
 * which are never handed to the default app. */
bool pathlink_is_executable(const char *path);

/* Fill argv from a template, replacing {path}, {line} and {column} (line
 * and column become "1" when unknown). Returns the count, 0 on overflow. */
int pathlink_expand_argv(const char (*tmpl)[256], int count, const char *path,
                         int line, int column, char (*out)[PATHLINK_PATH_MAX + 64],
                         int max);

int pathlink_selftest(void);

#endif /* TERMICA_PATHLINK_H */
