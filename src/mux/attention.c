/*
 * termica - per-pane attention (IP-006). See attention.h.
 */
#include "attention.h"

void attention_raise(Attention *a, uint8_t reasons, uint64_t *clock)
{
    if (!a || reasons == 0)
        return;
    if (a->reasons == 0 && clock)
        a->since = ++*clock;
    a->reasons |= reasons;
}

bool attention_clear(Attention *a)
{
    bool had;

    if (!a)
        return false;
    had = a->reasons != 0;
    a->reasons = 0;
    a->since = 0;
    return had;
}

uint8_t attention_top(uint8_t reasons)
{
    static const uint8_t order[] = {
        ATTENTION_BLOCKED, ATTENTION_FAILED, ATTENTION_NOTIFICATION, ATTENTION_BELL,
        ATTENTION_DONE,
    };

    for (unsigned i = 0; i < sizeof order; i++)
        if (reasons & order[i])
            return order[i];
    return 0;
}

const char *attention_name(uint8_t reasons)
{
    switch (attention_top(reasons)) {
    case ATTENTION_BLOCKED:      return "blocked";
    case ATTENTION_FAILED:       return "failed";
    case ATTENTION_NOTIFICATION: return "notification";
    case ATTENTION_BELL:         return "bell";
    case ATTENTION_DONE:         return "done";
    default:                     return nullptr;
    }
}

uint8_t attention_for_command_end(bool exit_known, int32_t exit_code)
{
    return (uint8_t)(ATTENTION_DONE |
                     (exit_known && exit_code != 0 ? ATTENTION_FAILED : 0));
}

int attention_next(const Attention *const *items, int count)
{
    int best = -1;

    for (int i = 0; items && i < count; i++) {
        uint8_t top;

        if (!items[i] || items[i]->reasons == 0)
            continue;
        top = attention_top(items[i]->reasons);
        if (best < 0 || top > attention_top(items[best]->reasons) ||
            (top == attention_top(items[best]->reasons) &&
             items[i]->since < items[best]->since))
            best = i;
    }
    return best;
}

int attention_cycle(const bool *pending, int count, int current)
{
    if (!pending || count <= 0)
        return -1;
    if (current < 0 || current >= count)
        current = count - 1;
    for (int step = 1; step <= count; step++) {
        int i = (current + step) % count;
        if (pending[i])
            return i;
    }
    return -1;
}

int attention_oldest(const Attention *const *items, int count)
{
    int best = -1;

    for (int i = 0; items && i < count; i++) {
        if (!items[i] || items[i]->reasons == 0)
            continue;
        if (best < 0 || items[i]->since < items[best]->since)
            best = i;
    }
    return best;
}
