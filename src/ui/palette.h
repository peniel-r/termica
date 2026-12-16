/*
 * termica - command palette model (IP-103).
 *
 * Pure: entries, fuzzy scoring with match positions, prefix filters and a
 * most-recently-used list. No SDL drawing and no App, so it is unit tested
 * and fast (filtering 1,000 entries is far under the 50 ms budget).
 *
 * Query prefixes: ">" actions and Lua commands, "#" themes, "@" tabs,
 * workspaces and shells, "/" folders. Without a prefix every kind matches.
 *
 * Strict C23.
 */
#ifndef TERMICA_PALETTE_H
#define TERMICA_PALETTE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PALETTE_LABEL_MAX   128
#define PALETTE_DETAIL_MAX  96
#define PALETTE_KEY_MAX     160
#define PALETTE_QUERY_MAX   256
#define PALETTE_MRU_MAX     32
#define PALETTE_MATCH_MAX   64   /* highlighted positions per label */
#define PALETTE_VISIBLE     12   /* result rows drawn at once        */

typedef enum PaletteKind : uint8_t {
    PALETTE_ACTION = 0,   /* a key action; value = KeyAction      */
    PALETTE_LUA,          /* termica.palette.register entry       */
    PALETTE_THEME,        /* key holds the theme id               */
    PALETTE_SHELL,        /* new tab running a shell; detail = exe */
    PALETTE_TAB,          /* value = tab id                       */
    PALETTE_WORKSPACE,    /* value = workspace index              */
    PALETTE_DIRECTORY,    /* key holds the path                   */
    PALETTE_TAB_COLOR,    /* value = colour index (IP-202)        */
    PALETTE_TAB_ICON,     /* value = icon index + 1, 0 = none     */
    PALETTE_LAYOUT,       /* key holds "layout:<name>"            */
    PALETTE_LAYOUT_DELETE,/* key holds "layout-delete:<name>"     */
    PALETTE_NOTIFICATION, /* value = inbox entry id (IP-203)      */
    PALETTE_APPROVAL,     /* value = request id, or -pane id (IP-306) */
    PALETTE_LEDGER,       /* key holds "ledger:<entry id>" (IP-306) */
    PALETTE_POLICY,       /* key holds "policy:<row>" (IP-307)    */
    PALETTE_SSH_HOST,     /* key holds "ssh:<alias>" (IP-304)     */
    PALETTE_KIND_COUNT
} PaletteKind;

typedef struct PaletteEntry {
    PaletteKind kind;
    int64_t     value;
    char        label[PALETTE_LABEL_MAX];
    char        detail[PALETTE_DETAIL_MAX];  /* chord, path, "theme", ... */
    char        key[PALETTE_KEY_MAX];        /* stable id, for MRU        */
} PaletteEntry;

typedef struct Palette {
    bool          open;
    PaletteEntry *entries;
    int           count;
    int           capacity;
    char          query[PALETTE_QUERY_MAX];
    size_t        length;
    size_t        cursor;           /* byte offset in query              */
    int          *results;          /* entry indexes, best first         */
    int           result_count;
    int           selected;         /* index into results                */
    int           scroll;           /* first visible result              */
    char          mru[PALETTE_MRU_MAX][PALETTE_KEY_MAX];
    int           mru_count;
    bool          keep_order;       /* list entries as added, unscored   */
} Palette;

void palette_free(Palette *p);

/* Drop all entries (the MRU list is kept). */
void palette_clear(Palette *p);

/* Add an entry; false when memory runs out. Strings are copied and cut. */
bool palette_add(Palette *p, PaletteKind kind, int64_t value, const char *label,
                 const char *detail, const char *key);

/* Fuzzy subsequence score of `pattern` in `text`, case-insensitive for
 * ASCII; -1 when not every pattern character appears in order. Word starts,
 * consecutive runs and an early first match score higher. Byte offsets of
 * the matched characters go to `positions` (up to max_positions). */
int palette_score(const char *pattern, const char *text, uint16_t *positions,
                  int max_positions, int *position_count);

/* Recompute results for the current query: the prefix picks the kinds, the
 * rest is matched against each label and detail. An empty pattern lists the
 * MRU entries first, then the rest in insertion order. */
void palette_filter(Palette *p);

/* Text editing on the query; each refilters. */
bool palette_insert(Palette *p, const char *text);
void palette_backspace(Palette *p);
void palette_set_query(Palette *p, const char *text);

/* Move the selection by delta (clamped) and keep it visible. */
void palette_move(Palette *p, int delta);

/* The selected entry, or nullptr when there are no results. */
const PaletteEntry *palette_selected(const Palette *p);

/* Remember `key` as most recently used. */
void palette_touch(Palette *p, const char *key);

/* The kinds a query prefix selects, as a bitmask of (1u << kind), and the
 * pattern after the prefix. */
uint32_t palette_prefix_kinds(const char *query, const char **pattern);

int palette_selftest(void);

#endif /* TERMICA_PALETTE_H */
