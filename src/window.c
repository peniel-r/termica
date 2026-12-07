/*
 * termica - the SDL window and its Windows chrome. See window.h.
 */

#include "window.h"

#include "geometry.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <commctrl.h>
#include <shellapi.h>
#endif

/* A few pixels at the window edge resize, the top strip drags the window.
 * These are SDL window coordinates, not pixels, so they do not scale. */
#define RESIZE_BORDER 8

/* Segments per corner when the squircle is turned into a window region. */
#define REGION_CORNER_STEPS 12

/* What the hit test needs to know. Only one window exists, so this is set
 * once by window_create and read by the callback. */
static bool hit_custom_frame;
static int hit_drag_strip;
static int hit_buttons_width;
static int hit_tabs_width;

void window_set_tabs_width(int logical_width)
{
    hit_tabs_width = logical_width > 0 ? logical_width : 0;
}

static SDL_HitTestResult SDLCALL hit_test(SDL_Window *window,
                                          const SDL_Point *point, void *data)
{
    int width;
    int height;
    bool left;
    bool right;
    bool top;
    bool bottom;

    (void)data;
    if (!hit_custom_frame)
        return SDL_HITTEST_NORMAL;

    SDL_GetWindowSize(window, &width, &height);
    left = point->x < RESIZE_BORDER;
    right = point->x >= width - RESIZE_BORDER;
    top = point->y < RESIZE_BORDER;
    bottom = point->y >= height - RESIZE_BORDER;

    if (top && left)     return SDL_HITTEST_RESIZE_TOPLEFT;
    if (top && right)    return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bottom && left)  return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (left)            return SDL_HITTEST_RESIZE_LEFT;
    if (right)           return SDL_HITTEST_RESIZE_RIGHT;
    if (top)             return SDL_HITTEST_RESIZE_TOP;
    if (bottom)          return SDL_HITTEST_RESIZE_BOTTOM;
    if (point->y < hit_drag_strip) {
        /* The title bar buttons and tab strip are ordinary clicks, not a
         * window drag. */
        if (hit_buttons_width > 0 && point->x >= width - hit_buttons_width)
            return SDL_HITTEST_NORMAL;
        if (hit_tabs_width > 0 && point->x < hit_tabs_width)
            return SDL_HITTEST_NORMAL;
        return SDL_HITTEST_DRAGGABLE;
    }
    return SDL_HITTEST_NORMAL;
}

#ifdef _WIN32
/* Written out here so older MinGW headers still compile. */
enum {
    TT_DWMWA_TRANSITIONS_FORCEDISABLED = 3,
    TT_DWMWA_USE_IMMERSIVE_DARK_MODE = 20,
    TT_DWMWA_WINDOW_CORNER_PREFERENCE = 33,
    TT_DWMWA_SYSTEMBACKDROP_TYPE = 38
};
enum { TT_DWMWCP_DONOTROUND = 1, TT_DWMWCP_ROUND = 2 };
enum {
    TT_DWMSBT_NONE = 1,
    TT_DWMSBT_MAINWINDOW = 2,      /* Mica                 */
    TT_DWMSBT_TRANSIENTWINDOW = 3, /* Acrylic              */
    TT_DWMSBT_TABBEDWINDOW = 4     /* Mica Alt             */
};

/* Live clear behind-window blur for Liquid Glass via user32's composition
 * policy: blurs live windows and wallpaper behind us without Acrylic's heavy
 * matte tint or grain, and stays translucent when unfocused. */
enum {
    TT_WCA_ACCENT_POLICY = 19,
    TT_ACCENT_DISABLED = 0,
    TT_ACCENT_ENABLE_BLURBEHIND = 3
};

typedef struct {
    int AccentState;
    int AccentFlags;
    DWORD GradientColor;
    int AnimationId;
} TtAccentPolicy;

typedef struct {
    DWORD Attrib;
    PVOID pvData;
    SIZE_T cbData;
} TtWindowCompositionAttribData;

typedef BOOL (WINAPI *TtSetWindowCompositionAttributeFn)(
    HWND, TtWindowCompositionAttribData *);

/* What is currently applied, so a resize does not redo the frame work. */
static WindowBackdrop applied_backdrop;
static bool applied_native;
static bool applied_backdrop_valid;
static bool applied_accent_blur;
static int region_radius;         /* 0 when the window has no region */
static int region_width;
static int region_height;

static bool set_accent_blur(HWND handle, bool enable)
{
    static TtSetWindowCompositionAttributeFn fn;
    static bool resolved;
    TtAccentPolicy policy;
    TtWindowCompositionAttribData data;

    if (!resolved) {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32) {
            union {
                FARPROC proc;
                TtSetWindowCompositionAttributeFn typed;
            } cast;
            cast.proc = GetProcAddress(user32, "SetWindowCompositionAttribute");
            fn = cast.typed;
        }
        resolved = true;
    }
    if (!fn)
        return false;

    ZeroMemory(&policy, sizeof policy);
    policy.AccentState = enable ? TT_ACCENT_ENABLE_BLURBEHIND
                                : TT_ACCENT_DISABLED;
    data.Attrib = TT_WCA_ACCENT_POLICY;
    data.pvData = &policy;
    data.cbData = sizeof policy;
    if (!fn(handle, &data))
        return false;

    /* Disabling the accent policy also clears the empty blur-behind region
     * SDL3 installed for per-pixel swapchain alpha; restore it so `panel`
     * mode keeps its transparent background. */
    if (!enable) {
        HRGN empty_rgn = CreateRectRgn(-1, -1, 0, 0);
        if (empty_rgn) {
            DWM_BLURBEHIND bb;
            ZeroMemory(&bb, sizeof bb);
            bb.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
            bb.fEnable = TRUE;
            bb.hRgnBlur = empty_rgn;
            DwmEnableBlurBehindWindow(handle, &bb);
            DeleteObject(empty_rgn);
        }
    }
    return true;
}

static HWND window_handle(SDL_Window *window)
{
    return (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                        SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
}

static bool is_maximized_or_iconic(HWND handle)
{
    WINDOWPLACEMENT placement;

    if (IsZoomed(handle) || IsIconic(handle))
        return true;
    ZeroMemory(&placement, sizeof placement);
    placement.length = sizeof placement;
    return GetWindowPlacement(handle, &placement) &&
           placement.showCmd == SW_MAXIMIZE;
}

/* SDL removes the entire non-client area of borderless windows. Leave one
 * physical pixel for DWM to paint instead: window managers can then color
 * the native border without a caption or any change to our hit test.
 * Suppress undocumented NC theme draws (0xAE/0xAF), but let WM_NCPAINT reach
 * DefSubclassProc so Windows does not permanently disable DWM non-client
 * rendering (which would break the Windows 11 frame when switching to native). */
static LRESULT CALLBACK custom_frame_proc(HWND handle, UINT message,
                                          WPARAM wparam, LPARAM lparam,
                                          UINT_PTR id, DWORD_PTR data)
{
    SDL_Window *window = (SDL_Window *)data;
    SDL_WindowFlags flags = SDL_GetWindowFlags(window);

    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(handle, custom_frame_proc, id);
    if ((message == 0x00AE || message == 0x00AF) &&
        (flags & SDL_WINDOW_BORDERLESS) && !(flags & SDL_WINDOW_FULLSCREEN))
        return 0;
    if (message == WM_NCCALCSIZE && (flags & SDL_WINDOW_BORDERLESS) &&
        !(flags & SDL_WINDOW_FULLSCREEN)) {
        RECT *rect;
        LRESULT result = 0;

        if (wparam) {
            /* Keep SDL's monitor work-area calculation when maximized. */
            result = DefSubclassProc(handle, message, wparam, lparam);
            rect = &((NCCALCSIZE_PARAMS *)lparam)->rgrc[0];
        } else {
            rect = (RECT *)lparam;
        }
        if (!is_maximized_or_iconic(handle))
            InflateRect(rect, -1, -1);
        return result;
    }
    return DefSubclassProc(handle, message, wparam, lparam);
}

static bool install_custom_frame(SDL_Window *window)
{
    HWND handle = window_handle(window);
    SDL_WindowFlags flags = SDL_GetWindowFlags(window);

    if (!handle || !SetWindowSubclass(handle, custom_frame_proc, 1,
                                      (DWORD_PTR)window))
        return SDL_SetError("Unable to install the custom window frame");
    if (!(flags & SDL_WINDOW_BORDERLESS))
        return true;
    return SetWindowPos(handle, NULL, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                         SWP_NOZORDER | SWP_NOACTIVATE) != 0;
}

/* Match the DWM border corners to the selected panel decoration, and disable
 * DWM's minimize/restore transition snapshot on custom borderless windows so
 * Windows never flashes an unstyled white frame over the discarded swapchain. */
static void apply_dark_frame(SDL_Window *window, WindowDecoration decoration)
{
    HWND handle = window_handle(window);
    int corner = decoration == WINDOW_DECORATION_SQUARE
                     ? TT_DWMWCP_DONOTROUND : TT_DWMWCP_ROUND;
    BOOL dark = TRUE;
    BOOL disable_transitions = decoration != WINDOW_DECORATION_NATIVE
                                   ? TRUE : FALSE;

    if (!handle)
        return;
    DwmSetWindowAttribute(handle, TT_DWMWA_WINDOW_CORNER_PREFERENCE,
                          &corner, sizeof corner);
    DwmSetWindowAttribute(handle, TT_DWMWA_USE_IMMERSIVE_DARK_MODE,
                          &dark, sizeof dark);
    DwmSetWindowAttribute(handle, TT_DWMWA_TRANSITIONS_FORCEDISABLED,
                          &disable_transitions, sizeof disable_transitions);
}

/* Drop the caption and caption-button styles while custom-framed so Windows
 * never flashes a classic title bar on focus changes or minimize/restore.
 * Keeping WS_THICKFRAME preserves the 1px DWM border for window managers. */
static void set_caption_styles(HWND handle, WindowBackdrop backdrop,
                               bool native)
{
    LONG_PTR style = GetWindowLongPtr(handle, GWL_STYLE);
    LONG_PTR next = style;

    (void)backdrop;
    if (!native)
        next &= ~(LONG_PTR)(WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
                            WS_MAXIMIZEBOX);
    else
        next |= WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    if (next == style)
        return;
    SetWindowLongPtr(handle, GWL_STYLE, next);
    SetWindowPos(handle, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                 SWP_NOACTIVATE);
}

/* Pick the DWM system backdrop. Mica and Mica Alt only cover the frame, so
 * the frame is extended over the client area; Acrylic needs no extension.
 * False when the OS does not know the material (before Windows 11 22H2). */
static bool apply_backdrop(SDL_Window *window, WindowBackdrop backdrop,
                           bool native)
{
    HWND handle = window_handle(window);
    MARGINS margins;
    HRESULT result;
    int type;

    if (!handle)
        return false;
    if (applied_backdrop_valid && applied_backdrop == backdrop &&
        applied_native == native) {
        /* SDL may restore caption style bits when leaving maximized state;
         * re-enforce them cheaply (no-op if unchanged). */
        set_caption_styles(handle, backdrop, native);
        return true;
    }

    if (applied_accent_blur && !window_backdrop_is_glass(backdrop)) {
        set_accent_blur(handle, false);
        applied_accent_blur = false;
    }

    if (window_backdrop_is_glass(backdrop)) {
        MARGINS no_margins = { 0, 0, 0, 0 };
        int none = TT_DWMSBT_NONE;

        if (!applied_accent_blur) {
            DwmExtendFrameIntoClientArea(handle, &no_margins);
            DwmSetWindowAttribute(handle, TT_DWMWA_SYSTEMBACKDROP_TYPE,
                                  &none, sizeof none);
            applied_accent_blur = set_accent_blur(handle, true);
            if (!applied_accent_blur) {
                int transient = TT_DWMSBT_TRANSIENTWINDOW;
                DwmSetWindowAttribute(handle, TT_DWMWA_SYSTEMBACKDROP_TYPE,
                                      &transient, sizeof transient);
            }
        }
        applied_backdrop = backdrop;
        applied_backdrop_valid = true;
        applied_native = native;
        set_caption_styles(handle, backdrop, native);
        return true;
    }

    switch (backdrop) {
    case WINDOW_BACKDROP_MICA:
        type = TT_DWMSBT_MAINWINDOW;
        break;
    case WINDOW_BACKDROP_MICA_ALT:
        type = TT_DWMSBT_TABBEDWINDOW;
        break;
    case WINDOW_BACKDROP_ACRYLIC:
        type = TT_DWMSBT_TRANSIENTWINDOW;
        break;
    default:
        type = TT_DWMSBT_NONE;
        break;
    }

    margins.cxLeftWidth = 0;
    margins.cxRightWidth = 0;
    margins.cyTopHeight = 0;
    margins.cyBottomHeight = 0;
    if (backdrop == WINDOW_BACKDROP_MICA ||
        backdrop == WINDOW_BACKDROP_MICA_ALT) {
        margins.cxLeftWidth = -1;
        margins.cxRightWidth = -1;
        margins.cyTopHeight = -1;
        margins.cyBottomHeight = -1;
    }
    DwmExtendFrameIntoClientArea(handle, &margins);
    result = DwmSetWindowAttribute(handle, TT_DWMWA_SYSTEMBACKDROP_TYPE,
                                   &type, sizeof type);
    if (FAILED(result) && backdrop != WINDOW_BACKDROP_PANEL) {
        MARGINS no_margins = { 0, 0, 0, 0 };
        int none = TT_DWMSBT_NONE;

        DwmExtendFrameIntoClientArea(handle, &no_margins);
        DwmSetWindowAttribute(handle, TT_DWMWA_SYSTEMBACKDROP_TYPE,
                              &none, sizeof none);
        applied_backdrop = WINDOW_BACKDROP_PANEL;
        applied_backdrop_valid = true;
        applied_native = native;
        return false;
    }
    applied_backdrop = backdrop;
    applied_backdrop_valid = true;
    applied_native = native;

    set_caption_styles(handle, backdrop, native);
    return true;
}

static int append_corner(POINT *points, int count, float centre_x,
                         float centre_y, float radius, float from_angle,
                         float to_angle)
{
    float xs[REGION_CORNER_STEPS + 1];
    float ys[REGION_CORNER_STEPS + 1];
    int written = geometry_squircle_arc(centre_x, centre_y, radius, from_angle,
                                        to_angle, REGION_CORNER_STEPS, xs, ys);
    int point;

    for (point = 0; point < written; point++) {
        points[count].x = (LONG)(xs[point] + 0.5f);
        points[count].y = (LONG)(ys[point] + 0.5f);
        count++;
    }
    return count;
}

/* Shape the window itself: the squircle as a polygon region. */
static void apply_region(SDL_Window *window, int corner_radius)
{
    HWND handle = window_handle(window);
    POINT points[4 * (REGION_CORNER_STEPS + 1)];
    HRGN region;
    int width;
    int height;
    int count = 0;
    RECT bounds;
    POINT origin = { 0, 0 };
    float radius;

    if (!handle)
        return;
    if (corner_radius <= 0) {
        HRGN existing = CreateRectRgn(0, 0, 0, 0);
        bool has_region = existing && GetWindowRgn(handle, existing) != ERROR;
        if (existing)
            DeleteObject(existing);
        if (region_radius > 0 || has_region) {
            SetWindowRgn(handle, NULL, TRUE);
            region_radius = 0;
            SetWindowPos(handle, NULL, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return;
    }

    if (!GetWindowRect(handle, &bounds) || !ClientToScreen(handle, &origin))
        return;
    width = bounds.right - bounds.left;
    height = bounds.bottom - bounds.top;
    corner_radius += origin.x - bounds.left;
    radius = (float)corner_radius;
    if (radius * 2.0f > (float)width || radius * 2.0f > (float)height) {
        SetWindowRgn(handle, NULL, TRUE);
        region_radius = 0;
        return;
    }
    if (corner_radius == region_radius && width == region_width &&
        height == region_height)
        return;

    /* Clockwise from the top-left corner: an arc, then a straight run to
     * the next one. */
    count = append_corner(points, count, radius, radius, radius,
                          -SDL_PI_F / 2.0f, -SDL_PI_F);
    count = append_corner(points, count, radius, (float)height - radius, radius,
                          SDL_PI_F, SDL_PI_F / 2.0f);
    count = append_corner(points, count, (float)width - radius,
                          (float)height - radius, radius,
                          SDL_PI_F / 2.0f, 0.0f);
    count = append_corner(points, count, (float)width - radius, radius, radius,
                          0.0f, -SDL_PI_F / 2.0f);

    region = CreatePolygonRgn(points, count, WINDING);
    if (!region)
        return;
    SetWindowRgn(handle, region, TRUE);  /* the system owns the region now */
    region_radius = corner_radius;
    region_width = width;
    region_height = height;
}

void window_flash_taskbar(SDL_Window *window)
{
    HWND hwnd = window_handle(window);
    FLASHWINFO info;

    if (!hwnd)
        return;
    ZeroMemory(&info, sizeof info);
    info.cbSize = sizeof info;
    info.hwnd = hwnd;
    info.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
    info.uCount = 3;
    info.dwTimeout = 0;
    FlashWindowEx(&info);
}

/* A process started from an unelevated shell cannot attach an elevated
 * child to its pseudoconsole. Restarting the whole app is the only way to
 * give admin-only programs a pane, and the new process must inherit the
 * same session so the layout survives. */
WindowElevateResult window_restart_elevated(const char *session_name,
                                            char *error, size_t error_size)
{
    wchar_t exe[MAX_PATH];
    wchar_t params[256];
    SHELLEXECUTEINFOW info;
    HANDLE token = NULL;
    TOKEN_ELEVATION elevation;
    DWORD size = 0;
    DWORD code;
    size_t w = 0;

    if (error && error_size)
        error[0] = '\0';

    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        bool elevated = false;

        if (GetTokenInformation(token, TokenElevation, &elevation,
                                sizeof elevation, &size))
            elevated = elevation.TokenIsElevated != 0;
        CloseHandle(token);
        if (elevated)
            return WINDOW_ELEVATE_ALREADY;
    }

    if (GetModuleFileNameW(NULL, exe, MAX_PATH) == 0) {
        if (error && error_size)
            SDL_snprintf(error, error_size,
                         "GetModuleFileNameW failed (%lu)",
                         (unsigned long)GetLastError());
        return WINDOW_ELEVATE_FAILED;
    }

    /* Session names are sanitized ASCII (mux_ipc.c), so widening each byte
     * is exact. "default" is the store's own default and needs no flag. */
    params[0] = L'\0';
    if (session_name && session_name[0] &&
        strcmp(session_name, "default") != 0) {
        static const wchar_t prefix[] = L"--session ";
        size_t i;

        for (i = 0; prefix[i]; i++)
            params[w++] = prefix[i];
        for (i = 0; session_name[i]; i++) {
            if (w + 1 >= sizeof params / sizeof params[0]) {
                if (error && error_size)
                    SDL_snprintf(error, error_size,
                                 "session name is too long");
                return WINDOW_ELEVATE_FAILED;
            }
            params[w++] = (wchar_t)(unsigned char)session_name[i];
        }
        params[w] = L'\0';
    }

    ZeroMemory(&info, sizeof info);
    info.cbSize = sizeof info;
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    info.lpFile = exe;
    info.lpParameters = params[0] ? params : NULL;
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) {
        code = GetLastError();
        if (code == ERROR_CANCELLED)
            return WINDOW_ELEVATE_CANCELLED;
        if (error && error_size)
            SDL_snprintf(error, error_size,
                         "ShellExecuteExW failed (%lu)", (unsigned long)code);
        return WINDOW_ELEVATE_FAILED;
    }
    if (info.hProcess)
        CloseHandle(info.hProcess);
    return WINDOW_ELEVATE_STARTED;
}
#else
static void apply_dark_frame(SDL_Window *window, WindowDecoration decoration)
{
    (void)window;
    (void)decoration;
}
static bool install_custom_frame(SDL_Window *window) { (void)window; return true; }
static bool apply_backdrop(SDL_Window *window, WindowBackdrop backdrop,
                           bool native)
{
    (void)window;
    (void)native;
    /* DWM and Windows wallpaper refraction are not available here. Do not
     * claim a backdrop was installed when the platform cannot supply it. */
    return backdrop == WINDOW_BACKDROP_PANEL;
}
static void apply_region(SDL_Window *window, int corner_radius)
{
    (void)window;
    (void)corner_radius;
}
void window_flash_taskbar(SDL_Window *window)
{
    if (window)
        (void)SDL_FlashWindow(window, SDL_FLASH_UNTIL_FOCUSED);
}

WindowElevateResult window_restart_elevated(const char *session_name,
                                            char *error, size_t error_size)
{
    (void)session_name;
    if (error && error_size)
        SDL_snprintf(error, error_size,
                     "administrator restart is only available on Windows");
    return WINDOW_ELEVATE_FAILED;
}
#endif

SDL_Window *window_create(const char *title, int width, int height,
                          WindowDecoration decoration, bool title_bar)
{
    SDL_Window *window;
    SDL_WindowFlags flags = SDL_WINDOW_TRANSPARENT | SDL_WINDOW_RESIZABLE |
                            SDL_WINDOW_HIGH_PIXEL_DENSITY;
    bool native = decoration == WINDOW_DECORATION_NATIVE;

    hit_custom_frame = !native;
    title_bar = title_bar && !native;
    if (native) {
        hit_drag_strip = 0;
        hit_buttons_width = 0;
    } else {
        flags |= SDL_WINDOW_BORDERLESS;
        hit_drag_strip = title_bar ? WINDOW_TITLE_BAR_HEIGHT
                                   : (decoration == WINDOW_DECORATION_COMPACT
                                          ? WINDOW_COMPACT_DRAG_STRIP
                                          : WINDOW_DRAG_STRIP);
        hit_buttons_width = title_bar
                                ? WINDOW_TITLE_BAR_BUTTONS *
                                      WINDOW_TITLE_BAR_BUTTON_WIDTH
                                : 0;
    }

    window = SDL_CreateWindow(title, width, height, flags);
    if (!window)
        return NULL;
    if (!install_custom_frame(window)) {
        SDL_DestroyWindow(window);
        return NULL;
    }
    if (!native)
        SDL_SetWindowHitTest(window, hit_test, NULL);
    apply_dark_frame(window, decoration);
    return window;
}

bool window_set_decoration(SDL_Window *window, WindowDecoration decoration,
                           bool title_bar)
{
    bool native = decoration == WINDOW_DECORATION_NATIVE;
    bool old_native = !hit_custom_frame;

    if (!window)
        return false;
    /* Clear any polygon window region and accent blur before restoring the
     * native frame so DWM re-enables Windows 11 non-client rendering instead
     * of falling back to a legacy classic frame. */
    if (native) {
#ifdef _WIN32
        HWND handle = window_handle(window);
        if (handle && applied_accent_blur) {
            set_accent_blur(handle, false);
            applied_accent_blur = false;
            applied_backdrop_valid = false;
        }
#endif
        apply_region(window, 0);
    }
    if (!SDL_SetWindowBordered(window, native))
        return false;
    if (native)
        apply_region(window, 0);
    if (!SDL_SetWindowHitTest(window, native ? NULL : hit_test, NULL)) {
        SDL_SetWindowBordered(window, old_native);
        return false;
    }
    hit_custom_frame = !native;
    title_bar = title_bar && !native;
    hit_drag_strip = native ? 0 : (title_bar ? WINDOW_TITLE_BAR_HEIGHT :
                     (decoration == WINDOW_DECORATION_COMPACT ?
                      WINDOW_COMPACT_DRAG_STRIP : WINDOW_DRAG_STRIP));
    hit_buttons_width = title_bar ? WINDOW_TITLE_BAR_BUTTONS *
                                   WINDOW_TITLE_BAR_BUTTON_WIDTH : 0;
    apply_dark_frame(window, decoration);
    return true;
}

WindowBackdrop window_sync_chrome(SDL_Window *window, WindowBackdrop backdrop,
                                  WindowDecoration decoration,
                                  int corner_radius)
{
    bool native = decoration == WINDOW_DECORATION_NATIVE;
    bool rounded_by_backdrop = !native &&
                               (backdrop == WINDOW_BACKDROP_MICA ||
                                backdrop == WINDOW_BACKDROP_MICA_ALT ||
                                window_backdrop_is_glass(backdrop));

    if (decoration == WINDOW_DECORATION_SQUARE || native ||
        (SDL_GetWindowFlags(window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)))
        corner_radius = 0;
    if (!apply_backdrop(window, backdrop, native))
        return WINDOW_BACKDROP_PANEL;
    /* The drawn panel rounds itself; only a DWM backdrop needs a region. */
    apply_region(window, rounded_by_backdrop ? corner_radius : 0);
    return backdrop;
}
