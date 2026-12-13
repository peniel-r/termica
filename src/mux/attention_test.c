/*
 * termica - attention self tests (IP-006).
 */
#include "attention.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_attention(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

int attention_selftest(void)
{
    uint64_t clock = 0;
    Attention a = { 0 };
    Attention b = { 0 };
    Attention c = { 0 };

    failures = 0;

    check_attention(attention_top(0) == 0 && attention_name(0) == nullptr,
                    "attention: nothing pending has no badge");
    check_attention(attention_top(ATTENTION_DONE | ATTENTION_BELL) == ATTENTION_BELL &&
                        attention_top(ATTENTION_BELL | ATTENTION_NOTIFICATION) ==
                            ATTENTION_NOTIFICATION &&
                        attention_top(ATTENTION_NOTIFICATION | ATTENTION_FAILED |
                                      ATTENTION_DONE) == ATTENTION_FAILED &&
                        attention_top(ATTENTION_FAILED | ATTENTION_BLOCKED) ==
                            ATTENTION_BLOCKED &&
                        strcmp(attention_name(ATTENTION_BLOCKED | ATTENTION_DONE),
                               "blocked") == 0,
                    "attention: blocked > failed > notification > bell > done");
    check_attention(strcmp(attention_name(ATTENTION_FAILED | ATTENTION_DONE),
                           "failed") == 0 &&
                        strcmp(attention_name(ATTENTION_DONE), "done") == 0,
                    "attention: the badge name is the highest reason");

    check_attention(attention_for_command_end(true, 0) == ATTENTION_DONE &&
                        attention_for_command_end(true, 1) ==
                            (ATTENTION_DONE | ATTENTION_FAILED) &&
                        attention_for_command_end(true, -1) ==
                            (ATTENTION_DONE | ATTENTION_FAILED) &&
                        attention_for_command_end(false, 7) == ATTENTION_DONE,
                    "attention: a non-zero exit fails; an unknown one is done");

    attention_raise(&a, ATTENTION_DONE, &clock);
    attention_raise(&b, ATTENTION_BELL, &clock);
    attention_raise(&a, ATTENTION_FAILED, &clock);
    check_attention(a.reasons == (ATTENTION_DONE | ATTENTION_FAILED) &&
                        a.since == 1 && b.since == 2,
                    "attention: more reasons keep the first raise's order");
    attention_raise(&c, 0, &clock);
    check_attention(c.reasons == 0 && c.since == 0 && clock == 2,
                    "attention: raising nothing changes nothing");

    {
        const Attention *items[] = { &c, &b, nullptr, &a };

        check_attention(attention_oldest(items, 4) == 3,
                        "attention: next attention picks the longest wait");
        check_attention(attention_clear(&a) && !attention_clear(&a) &&
                            a.reasons == 0 && attention_oldest(items, 4) == 1,
                        "attention: clearing removes a pane from the queue");
        attention_raise(&a, ATTENTION_NOTIFICATION, &clock);
        check_attention(a.since == 3 && attention_oldest(items, 4) == 1,
                        "attention: a pane raised again waits from the new time");
        attention_clear(&a);
        attention_clear(&b);
        check_attention(attention_oldest(items, 4) == -1 &&
                            attention_oldest(nullptr, 3) == -1,
                        "attention: nothing pending gives no target");
    }
    return failures;
}
