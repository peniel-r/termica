/* termica - notification inbox. See inbox.h. */
#include "inbox.h"

#include <stdio.h>
#include <string.h>

/* Copies at most cap-1 bytes without splitting a UTF-8 sequence; control
 * characters (newlines from a multi-line body) become spaces. */
static void copy_text(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    if (!in)
        in = "";
    while (in[n] && n + 1 < cap)
        n++;
    while (n > 0 && in[n] && ((unsigned char)in[n] & 0xC0) == 0x80)
        n--;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)in[i];
        out[i] = c < 0x20 || c == 0x7F ? ' ' : (char)c;
    }
    out[n] = '\0';
}

uint32_t inbox_add(Inbox *inbox, uint32_t pane_id, uint32_t tab_id, InboxKind kind,
                   const char *title, const char *body, int64_t time, bool read)
{
    if (inbox->count == INBOX_MAX) {
        memmove(&inbox->entries[0], &inbox->entries[1],
                (INBOX_MAX - 1) * sizeof inbox->entries[0]);
        inbox->count--;
    }
    if (++inbox->next_id == 0)
        inbox->next_id = 1;
    InboxEntry *e = &inbox->entries[inbox->count++];
    memset(e, 0, sizeof *e);
    e->id = inbox->next_id;
    e->pane_id = pane_id;
    e->tab_id = tab_id;
    e->kind = kind;
    e->read = read;
    e->time = time;
    copy_text(e->title, sizeof e->title, title);
    copy_text(e->body, sizeof e->body, body);
    return e->id;
}

InboxEntry *inbox_find(Inbox *inbox, uint32_t id)
{
    for (int i = 0; i < inbox->count; i++)
        if (inbox->entries[i].id == id)
            return &inbox->entries[i];
    return nullptr;
}

int inbox_mark_read(Inbox *inbox, uint32_t id)
{
    InboxEntry *e = inbox_find(inbox, id);
    if (!e || e->read)
        return 0;
    e->read = true;
    return 1;
}

int inbox_mark_pane_read(Inbox *inbox, uint32_t pane_id)
{
    int changed = 0;
    for (int i = 0; i < inbox->count; i++) {
        InboxEntry *e = &inbox->entries[i];
        if (e->pane_id == pane_id && !e->read) {
            e->read = true;
            changed++;
        }
    }
    return changed;
}

int inbox_mark_all_read(Inbox *inbox)
{
    int changed = 0;
    for (int i = 0; i < inbox->count; i++) {
        if (!inbox->entries[i].read) {
            inbox->entries[i].read = true;
            changed++;
        }
    }
    return changed;
}

bool inbox_remove(Inbox *inbox, uint32_t id)
{
    for (int i = 0; i < inbox->count; i++) {
        if (inbox->entries[i].id == id) {
            memmove(&inbox->entries[i], &inbox->entries[i + 1],
                    (size_t)(inbox->count - i - 1) * sizeof inbox->entries[0]);
            inbox->count--;
            return true;
        }
    }
    return false;
}

void inbox_clear(Inbox *inbox)
{
    inbox->count = 0;
}

int inbox_unread(const Inbox *inbox)
{
    int n = 0;
    for (int i = 0; i < inbox->count; i++)
        n += !inbox->entries[i].read;
    return n;
}

int inbox_unread_for_tab(const Inbox *inbox, uint32_t tab_id)
{
    int n = 0;
    for (int i = 0; i < inbox->count; i++)
        n += !inbox->entries[i].read && inbox->entries[i].tab_id == tab_id;
    return n;
}

const char *inbox_kind_name(InboxKind kind)
{
    switch (kind) {
    case INBOX_BLOCKED: return "blocked";
    case INBOX_FAILED:  return "failed";
    default:            return "notification";
    }
}

static int check(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}

int inbox_selftest(void)
{
    static Inbox inbox;
    int failures = 0;
    memset(&inbox, 0, sizeof inbox);

    uint32_t a = inbox_add(&inbox, 7, 3, INBOX_NOTIFICATION, "Build", "line1\nline2", 1, false);
    uint32_t b = inbox_add(&inbox, 8, 4, INBOX_BLOCKED, "agent", "needs approval", 2, false);
    failures += check(a && b && b != a && inbox.count == 2 && inbox_unread(&inbox) == 2 &&
                      strcmp(inbox_find(&inbox, a)->body, "line1 line2") == 0,
                      "inbox: entries are kept with unread state; newlines become spaces");
    failures += check(inbox_unread_for_tab(&inbox, 3) == 1 && inbox_unread_for_tab(&inbox, 4) == 1 &&
                      inbox_mark_pane_read(&inbox, 7) == 1 && inbox_unread_for_tab(&inbox, 3) == 0 &&
                      inbox_find(&inbox, a)->read && inbox_mark_read(&inbox, a) == 0,
                      "inbox: viewing the source pane marks its entries read, per tab");
    failures += check(inbox_remove(&inbox, a) && !inbox_find(&inbox, a) && inbox.count == 1 &&
                      !inbox_remove(&inbox, a),
                      "inbox: an entry can be dismissed");
    failures += check(inbox_mark_all_read(&inbox) == 1 && inbox_unread(&inbox) == 0,
                      "inbox: mark all read");
    for (int i = 0; i < INBOX_MAX + 5; i++)
        inbox_add(&inbox, 9, 5, INBOX_FAILED, "x", "y", 10 + i, false);
    failures += check(inbox.count == INBOX_MAX && !inbox_find(&inbox, b) &&
                      inbox.entries[0].time == 15 && inbox.entries[INBOX_MAX - 1].time == 10 + INBOX_MAX + 4,
                      "inbox: bounded; the oldest entries go first");
    char long_title[300];
    memset(long_title, 'a', sizeof long_title);
    memcpy(long_title + INBOX_TITLE_MAX - 3, "\xE2\x82\xAC", 3);  /* a euro sign across the cut */
    long_title[sizeof long_title - 1] = '\0';
    uint32_t c = inbox_add(&inbox, 1, 1, INBOX_NOTIFICATION, long_title, nullptr, 0, true);
    InboxEntry *e = inbox_find(&inbox, c);
    failures += check(e && strlen(e->title) == INBOX_TITLE_MAX - 3 && e->body[0] == '\0' && e->read,
                      "inbox: long text is cut on a UTF-8 boundary");
    inbox_clear(&inbox);
    failures += check(inbox.count == 0 && inbox_unread(&inbox) == 0, "inbox: clear");
    return failures;
}
