/*
 * termica - per-pane attention (IP-006).
 *
 * A pane that is not being watched collects reasons to look at it: a failed
 * or finished command, a notification, a bell. Tabs show the highest reason
 * among their panes, and "next attention" jumps to the pane that has waited
 * longest. Pure model with no SDL or terminal state, so it is unit tested
 * and later items (IP-101 program status, IP-108, IP-203) extend it.
 *
 * Strict C23.
 */
#ifndef TERMICA_ATTENTION_H
#define TERMICA_ATTENTION_H

#include <stdbool.h>
#include <stdint.h>

/* Reasons, as bits. Higher bits win when a badge shows only one. */
enum {
    ATTENTION_DONE         = 1u << 0,  /* a command finished             */
    ATTENTION_BELL         = 1u << 1,  /* BEL                            */
    ATTENTION_NOTIFICATION = 1u << 2,  /* OSC 9 / OSC 777                */
    ATTENTION_FAILED       = 1u << 3,  /* non-zero exit or progress error */
    ATTENTION_BLOCKED      = 1u << 4,  /* OSC 7501 blocked (IP-101)      */
};

typedef struct Attention {
    uint8_t  reasons;   /* ATTENTION_* bits; 0 when nothing is pending    */
    uint64_t since;     /* order the first pending reason was raised      */
} Attention;

/* Add `reasons`. The first reason after a clear takes the next value of
 * `*clock`, so older attention sorts first. */
void attention_raise(Attention *a, uint8_t reasons, uint64_t *clock);

/* Drop everything; true when something was pending. */
bool attention_clear(Attention *a);

/* The single reason a badge shows (the highest bit set), or 0. */
uint8_t attention_top(uint8_t reasons);

/* "blocked", "failed", "notification", "bell", "done", or nullptr. */
const char *attention_name(uint8_t reasons);

/* Reasons for a command that just finished: DONE, plus FAILED when the
 * shell reported a non-zero exit status. */
uint8_t attention_for_command_end(bool exit_known, int32_t exit_code);

/* Index of the record that has waited longest, or -1 when none is
 * pending. NULL entries are skipped. */
int attention_oldest(const Attention *const *items, int count);

/* IP-108: the record next_attention visits: the most urgent reason first
 * (blocked, failed, notification, bell, done), then the longest wait. -1
 * when none is pending. NULL entries are skipped. */
int attention_next(const Attention *const *items, int count);

/* IP-108: the first index after `current` (wrapping, `current` itself
 * last) whose `pending` flag is set, or -1. Used to cycle through panes a
 * program is still blocked on once their attention has been seen. */
int attention_cycle(const bool *pending, int count, int current);

/* Self tests; returns the failure count. */
int attention_selftest(void);

#endif /* TERMICA_ATTENTION_H */
