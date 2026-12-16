/* Brief in-window feedback for reload and configuration errors. */
#include "toast.h"
#include "chrome.h"

#include <string.h>

static char toast_message[256];
static ToastKind toast_kind = TOAST_INFO;
static Uint64 toast_until;
static bool toast_was_visible;
static char history_text[TOAST_HISTORY][256];
static ToastKind history_kind[TOAST_HISTORY];
static int history_head, history_count;

static Uint64 toast_duration_ms(ToastKind kind)
{
    switch (kind) {
    case TOAST_INFO:    return 2000;
    case TOAST_WARNING: return 3500;
    case TOAST_ERROR:
    default:            return 5000;
    }
}

static SDL_Color toast_border_color(ToastKind kind)
{
    switch (kind) {
    case TOAST_INFO:    return (SDL_Color){  80, 160, 240, 255 };
    case TOAST_WARNING: return (SDL_Color){ 230, 185,  65, 255 };
    case TOAST_ERROR:
    default:            return (SDL_Color){ 210,  80,  80, 255 };
    }
}

static ToastListener toast_listener;

void toast_show(ToastKind kind, const char *message)
{
    toast_kind = kind;
    SDL_strlcpy(toast_message, message ? message : "Configuration error",
                sizeof toast_message);
    toast_until = SDL_GetTicks() + toast_duration_ms(kind);
    history_head = (history_head + 1) % TOAST_HISTORY;
    SDL_strlcpy(history_text[history_head], toast_message, sizeof history_text[0]);
    history_kind[history_head] = kind;
    if (history_count < TOAST_HISTORY)
        history_count++;
    if (toast_listener)
        toast_listener(kind, toast_message);
}

void toast_set_listener(ToastListener listener)
{
    toast_listener = listener;
}

bool toast_history(int index, ToastKind *kind, const char **message)
{
    int slot;

    if (index < 0 || index >= history_count)
        return false;
    slot = (history_head - index + TOAST_HISTORY) % TOAST_HISTORY;
    if (kind)
        *kind = history_kind[slot];
    if (message)
        *message = history_text[slot];
    return true;
}

bool toast_tick(void)
{
    bool visible = toast_until && SDL_GetTicks() < toast_until;
    bool redraw = visible || toast_was_visible;
    toast_was_visible = visible;
    return redraw;
}

void toast_render(App *app)
{
    int width, height;
    int count = 0;
    const char *p = toast_message;
    const char *end = p + strlen(p);
    float x, y, box_width, box_height;
    SDL_Color bg = { 35, 35, 35, 255 };
    SDL_Color border = toast_border_color(toast_kind);
    SDL_Color fg = { 255, 255, 255, 255 };

    if (!app || !toast_until || SDL_GetTicks() >= toast_until ||
        app->glyphs.cell_width <= 0 || app->glyphs.cell_height <= 0)
        return;
    SDL_GetWindowSizeInPixels(app->window, &width, &height);
    while (p < end && count < (width - 24) / app->glyphs.cell_width) {
        if (!SDL_StepUTF8(&p, NULL))
            break;
        count++;
    }
    if (count <= 0)
        return;
    box_width = (float)(count * app->glyphs.cell_width + 16);
    box_height = (float)app->glyphs.cell_height + 12.0f;
    x = (float)width - box_width - 8;
    y = (float)(height - chrome_statusbar_bottom_height(app) - app->glyphs.cell_height - 18);
    if (y < app->grid_top)
        y = (float)app->grid_top;
    if (window_backdrop_is_glass(app->backdrop)) {
        bool light_bg = ((int)app->settings.colors.background.r +
                         (int)app->settings.colors.background.g +
                         (int)app->settings.colors.background.b) > 384;
        bg = light_bg ? (SDL_Color){ 245, 240, 242, 220 }
                      : (SDL_Color){  30,  28,  34, 216 };
        if (light_bg)
            fg = (SDL_Color){ 28, 24, 26, 255 };
    }
    chrome_fill_rect(app->renderer, x, y, box_width, box_height, border);
    chrome_fill_rect(app->renderer, x + 1, y + 1, box_width - 2,
                     box_height - 2, bg);
    p = toast_message;
    x += 8;
    for (int i = 0; i < count && p < end; i++) {
        const char *start = p;
        if (!SDL_StepUTF8(&p, NULL))
            break;
        glyphs_draw_text(&app->glyphs, start, (size_t)(p - start), x, y + 6,
                         false, false, fg);
        x += app->glyphs.cell_width;
    }
}
