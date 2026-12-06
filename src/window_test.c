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
           client.left - outer.left == 1 && client.top - outer.top == 1 &&
           outer.right - client.right == 1 && outer.bottom - client.bottom == 1;
}

/* DWM blends the border with the desktop. Allow that blend, but keep the
 * tolerance below the difference between the red and gray test colors. */
static bool matches_color(COLORREF pixel, COLORREF color)
{
    return pixel != CLR_INVALID &&
           abs((int)GetRValue(pixel) - (int)GetRValue(color)) <= 40 &&
           abs((int)GetGValue(pixel) - (int)GetGValue(color)) <= 40 &&
           abs((int)GetBValue(pixel) - (int)GetBValue(color)) <= 40;
}

/* Inspect the composed desktop, not the renderer: DWM paints outside the
 * client surface, and a successful attribute call alone proves nothing. */
static bool border_pixels(HWND handle, COLORREF color)
{
    RECT outer;
    HDC screen;
    bool ok;
    if (!GetWindowRect(handle, &outer))
        return false;
    screen = GetDC(NULL);
    if (!screen)
        return false;
    ok = matches_color(GetPixel(screen, (outer.left + outer.right) / 2, outer.top), color) &&
         matches_color(GetPixel(screen, outer.left, (outer.top + outer.bottom) / 2), color) &&
         matches_color(GetPixel(screen, outer.right - 1, (outer.top + outer.bottom) / 2), color) &&
         matches_color(GetPixel(screen, (outer.left + outer.right) / 2, outer.bottom - 1), color);
    ReleaseDC(NULL, screen);
    return ok;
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
    RECT outer, client, region_bounds;
    HRGN region;
    COLORREF focused = RGB(248, 64, 24), unfocused = RGB(105, 105, 105);
    bool border_api;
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
    check(captionless(handle), "Rounded transparent window has a thin frame and no title bar");

    border_api = SUCCEEDED(DwmSetWindowAttribute(handle, 34, &focused, sizeof focused));
    if (border_api) {
        settle();
        check(border_pixels(handle, focused), "Focused color paints all four native border edges");
        DwmSetWindowAttribute(handle, 34, &unfocused, sizeof unfocused);
        settle();
        check(border_pixels(handle, unfocused), "Unfocused color replaces the native border without a client redraw");
    } else {
        printf("SKIP  DWM border colors require Windows 11\n");
    }

    window_sync_chrome(window, WINDOW_BACKDROP_MICA, WINDOW_DECORATION_ROUNDED, radius);
    SDL_SetWindowSize(window, 520, 280);
    settle();
    window_sync_chrome(window, WINDOW_BACKDROP_MICA, WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    region = CreateRectRgn(0, 0, 0, 0);
    if (GetWindowRgn(handle, region) != ERROR && frame_rects(handle, &outer, &client)) {
        GetRgnBox(region, &region_bounds);
        check(region_bounds.right == outer.right - outer.left &&
              region_bounds.bottom == outer.bottom - outer.top,
              "Rounded backdrop region includes the native border after resizing");
        check(!PtInRegion(region, 0, 0) && PtInRegion(region, (outer.right - outer.left) / 2, 0),
              "Backdrop region retains rounded corners and the top border");
    } else {
        printf("SKIP  Mica region requires a supported Windows backdrop\n");
    }
    DeleteObject(region);
    if (border_api) {
        static const struct {
            WindowBackdrop mode;
            const char *name;
        } backdrops[] = {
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
                     "Backdrop '%s' keeps thin 1px frame and no title bar",
                     backdrops[i].name);
            check(captionless(handle), msg);
            DwmSetWindowAttribute(handle, 34, &focused, sizeof focused);
            settle();
            snprintf(msg, sizeof msg,
                     "Backdrop '%s' does not clip any native border edge",
                     backdrops[i].name);
            check(border_pixels(handle, focused), msg);
        }
    }

    /* Minimize and restore must preserve the captionless 1px frame. */
    SDL_MinimizeWindow(window);
    settle();
    SDL_RestoreWindow(window);
    settle();
    window_sync_chrome(window, WINDOW_BACKDROP_GLASS_DARK,
                       WINDOW_DECORATION_ROUNDED, radius);
    paint(window, renderer, &panel, radius);
    check(captionless(handle), "Minimize and restore keeps thin frame and no title bar");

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
    check(captionless(handle), "Returning to rounded removes the title bar again");
    if (border_api) {
        DwmSetWindowAttribute(handle, 34, &focused, sizeof focused);
        settle();
        check(border_pixels(handle, focused), "Border survives native-to-rounded decoration changes");
    }

    panel_free(&panel);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    DestroyWindow(owner);
    SDL_Quit();
    return failures ? 1 : 0;
}
