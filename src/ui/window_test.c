#include "window.h"
#include "panel.h"

#include <SDL3/SDL_main.h>
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

static void check(bool ok, const char *description)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        ++failures;
}

static void settle(void)
{
    int i;
    for (i = 0; i < 12; ++i) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    DwmFlush();
}

static bool frame_rects(HWND handle, RECT *outer, RECT *client)
{
    POINT origin = { 0, 0 };
    if (!GetWindowRect(handle, outer) || !GetClientRect(handle, client) ||
        !ClientToScreen(handle, &origin))
        return false;
    OffsetRect(client, origin.x, origin.y);
    return true;
}

static bool captionless(HWND handle)
{
    RECT outer, client;
    return frame_rects(handle, &outer, &client) &&
           client.left == outer.left && client.top == outer.top &&
           outer.right == client.right && outer.bottom == client.bottom;
}
static void paint(SDL_Window *window, SDL_Renderer *renderer, const Panel *panel,
                  int radius)
{
    int width, height;
    SDL_Color fill = { 14, 18, 22, 178 };
    SDL_Color outline = { 90, 100, 112, PANEL_BORDER_ALPHA };
    SDL_GetWindowSizeInPixels(window, &width, &height);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    panel_draw(panel, renderer, width, height, radius, fill, outline);
    SDL_RenderPresent(renderer);
    settle();
}

int main(int argc, char **argv)
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    HWND handle, owner;
    Panel panel;
    RECT outer, client;
    int radius;
    (void)argc;
    (void)argv;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    /* An owned window is not tiled or recolored by a running window manager.
     * Ownership changes neither the SDL client nor the native frame. */
    owner = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Border test owner",
                            WS_POPUP, 0, 0, 0, 0, NULL, NULL, NULL, NULL);
    if (!owner) {
        SDL_Quit();
        return 1;
    }
    window = window_create("Termica window border test", 480, 240,
                            WINDOW_DECORATION_ROUNDED, false);
    handle = window ? (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                         SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL) : NULL;
    if (handle)
        SetWindowLongPtr(handle, GWLP_HWNDPARENT, (LONG_PTR)owner);
    renderer = window ? SDL_CreateRenderer(window, NULL) : NULL;
    if (!renderer || !panel_init(&panel, renderer, SDL_GetWindowDisplayScale(window))) {
        fprintf(stderr, "Window/renderer: %s\n", SDL_GetError());
        if (renderer) SDL_DestroyRenderer(renderer);
        if (window) SDL_DestroyWindow(window);
        DestroyWindow(owner);
        SDL_Quit();
        return 1;
    }
    SetWindowPos(handle, HWND_TOPMOST, 100, 100, 0, 0,
                  SWP_NOSIZE | SWP_SHOWWINDOW);
    radius = panel.radius;
    window_sync_chrome(window, WINDOW_BACKDROP_PANEL, WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    check(captionless(handle), "Rounded transparent window has no title bar or 1px DWM edge border");
    {
        LONG_PTR style = GetWindowLongPtr(handle, GWL_STYLE);
        const LONG_PTR snap_bits = WS_CAPTION | WS_THICKFRAME |
                                   WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU;
        check((style & snap_bits) == snap_bits,
              "Custom-framed window keeps Win32 snap/FancyZones style bits");
    }
    {
        /* DWMWA_TRANSITIONS_FORCEDISABLED (3). FALSE leaves the system
         * minimize/maximize/restore animation running. */
        BOOL transitions_disabled = TRUE;
        HRESULT result = DwmGetWindowAttribute(handle, 3, &transitions_disabled,
                                               sizeof transitions_disabled);
        check(FAILED(result) || !transitions_disabled,
              "Custom frame allows DWM minimize/maximize transitions");
    }

    window_sync_chrome(window, WINDOW_BACKDROP_MICA, WINDOW_DECORATION_ROUNDED, radius);
    SDL_SetWindowSize(window, 520, 280);
    settle();
    window_sync_chrome(window, WINDOW_BACKDROP_MICA, WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    check(captionless(handle), "Rounded window stays borderless after resizing");

    {
        static const struct {
            WindowBackdrop mode;
            const char *name;
        } backdrops[] = {
            { WINDOW_BACKDROP_PANEL,      "panel" },
            { WINDOW_BACKDROP_MICA,       "mica" },
            { WINDOW_BACKDROP_MICA_ALT,   "mica_alt" },
            { WINDOW_BACKDROP_ACRYLIC,    "acrylic" },
            { WINDOW_BACKDROP_GLASS,      "glass" },
            { WINDOW_BACKDROP_GLASS_DARK, "glass_dark" }
        };
        size_t i;

        for (i = 0; i < sizeof backdrops / sizeof backdrops[0]; i++) {
            char msg[128];

            window_sync_chrome(window, backdrops[i].mode,
                               WINDOW_DECORATION_ROUNDED, radius);
            paint(window, renderer, &panel, radius);
            snprintf(msg, sizeof msg,
                     "Backdrop '%s' stays cleanly borderless with no title bar",
                     backdrops[i].name);
            check(captionless(handle), msg);
        }
    }

    /* Minimize and restore must preserve the borderless custom frame. */
    SDL_MinimizeWindow(window);
    settle();
    SDL_RestoreWindow(window);
    settle();
    window_sync_chrome(window, WINDOW_BACKDROP_GLASS_DARK,
                       WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    check(captionless(handle), "Minimize and restore keeps borderless frame and no title bar");

    check(window_set_decoration(window, WINDOW_DECORATION_NATIVE, false), "Switch to native decoration");
    window_sync_chrome(window, WINDOW_BACKDROP_MICA, WINDOW_DECORATION_NATIVE, 0);
    settle();
    {
        BOOL nc_enabled = FALSE;
        HRGN probe = CreateRectRgn(0, 0, 0, 0);
        check(probe && GetWindowRgn(handle, probe) == ERROR,
              "Native decoration clears any window region");
        if (probe)
            DeleteObject(probe);
        DwmGetWindowAttribute(handle, DWMWA_NCRENDERING_ENABLED,
                              &nc_enabled, sizeof nc_enabled);
        check(nc_enabled != FALSE,
              "Native decoration preserves DWM non-client rendering (Win11 frame)");
    }
    check(frame_rects(handle, &outer, &client) && client.top - outer.top > 1,
          "Native decoration restores the system title bar");
    check(window_set_decoration(window, WINDOW_DECORATION_ROUNDED, false), "Switch back to rounded decoration");
    window_sync_chrome(window, WINDOW_BACKDROP_PANEL, WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    check(captionless(handle), "Returning to rounded removes the title bar and edge border again");
    panel_free(&panel);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    DestroyWindow(owner);
    SDL_Quit();
    return failures ? 1 : 0;
}
