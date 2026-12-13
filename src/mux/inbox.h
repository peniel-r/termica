/*
 * termica - notification inbox (IP-203).
 *
 * Keeps the notifications panes raise (OSC 9 / OSC 777, and a program that
 * reports it is blocked or failed) after their toast or desktop popup is
 * gone, with read/unread state and the pane each came from. Bounded: the
 * oldest entry goes when it is full. Pure model, unit tested.
 *
 * Strict C23.
 */
#ifndef TERMICA_INBOX_H
#define TERMICA_INBOX_H

#include <stdbool.h>
#include <stdint.h>

#define INBOX_MAX        100
#define INBOX_TITLE_MAX  96
#define INBOX_BODY_MAX   256

typedef enum InboxKind : uint8_t {
    INBOX_NOTIFICATION = 0,   /* OSC 9 / OSC 777            */
    INBOX_BLOCKED,            /* OSC 7501 blocked (IP-101)  */
    INBOX_FAILED,             /* OSC 7501 error             */
} InboxKind;

typedef struct InboxEntry {
    uint32_t  id;             /* never 0; grows             */
    uint32_t  pane_id;        /* the source pane            */
    uint32_t  tab_id;         /* its tab when it was raised */
    InboxKind kind;
    bool      read;
    int64_t   time;           /* SDL_Time (ns since epoch)  */
    char      title[INBOX_TITLE_MAX];
    char      body[INBOX_BODY_MAX];
} InboxEntry;

typedef struct Inbox {
    InboxEntry entries[INBOX_MAX];  /* oldest first */
    int        count;
    uint32_t   next_id;
} Inbox;

/* Adds an entry (dropping the oldest when full) and returns its id. Text is
 * cut at a UTF-8 boundary; control characters become spaces. */
uint32_t inbox_add(Inbox *inbox, uint32_t pane_id, uint32_t tab_id, InboxKind kind,
                   const char *title, const char *body, int64_t time, bool read);

InboxEntry *inbox_find(Inbox *inbox, uint32_t id);

/* Read state; each returns how many entries changed. */
int inbox_mark_read(Inbox *inbox, uint32_t id);
int inbox_mark_pane_read(Inbox *inbox, uint32_t pane_id);
int inbox_mark_all_read(Inbox *inbox);

bool inbox_remove(Inbox *inbox, uint32_t id);
void inbox_clear(Inbox *inbox);

int inbox_unread(const Inbox *inbox);
int inbox_unread_for_tab(const Inbox *inbox, uint32_t tab_id);

/* "notification", "blocked" or "failed". */
const char *inbox_kind_name(InboxKind kind);

int inbox_selftest(void);

#endif /* TERMICA_INBOX_H */
