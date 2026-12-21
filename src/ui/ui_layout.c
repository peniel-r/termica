#define TERMICA_UI_NEEDS_CLAY
#include "ui_internal.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    UI_STRING_ARENA_CAP = 64 * 1024,
    UI_MAX_SCROLL_IDS   = 64,
    UI_SURFACE_MAGIC    = 0x54554953u, /* 'TUIS' */
};

typedef struct UiInteractiveEntry {
    /* stringId.chars is arena-backed for the current solve. */
    Clay_ElementId clay_id;
    char           panel_id[UI_MAX_ID_LEN];
    int            z_index;
} UiInteractiveEntry;

struct UiLayoutState {
    UiPanelConfig panels[UI_MAX_PANELS];
    int           panel_count;

    /* Lazy Clay context & string arena (0 bytes when zero panels visible). */
    Clay_Context *clay_ctx;
    void         *clay_arena_mem;
    size_t        clay_arena_bytes;
    bool          clay_initialized;

    char         *string_buf;
    size_t        string_cap;
    size_t        string_used;

    UiSurfaceTag  surface_tags[UI_MAX_PANELS];

    Clay_RenderCommandArray last_cmds;
    UiViewport              viewport;

    /* Cached layout inputs for retained-mode solve skipping. */
    int    last_win_w;
    int    last_win_h;
    int    last_pad_left;
    int    last_pad_right;
    int    last_top;
    int    last_bottom;
    int    last_cell_w;
    int    last_cell_h;
    float  last_scale;
    float  panel_radius_px;
    float  cell_w;
    float  cell_h;
    float  status_w;
    float  status_h;
    bool   needs_resolve;
    bool   solving;

    /* Pointer, scroll & sash drag state. */
    float    pointer_x;
    float    pointer_y;
    bool     pointer_down;
    bool     pointer_over_ui;
    float    pending_wheel_x;
    float    pending_wheel_y;
    bool     has_pending_wheel;

    int      drag_panel_idx;
    float    drag_start_x;
    float    drag_start_y;
    float    drag_start_size;
    int      hover_sash_idx;
    bool     pending_pty_refit;
    uint64_t last_pty_refit_ns;

    /* Active panel build scope and hit-test registry. */
    int                open_depth;
    char               build_panel_id[UI_MAX_ID_LEN];
    uint32_t           build_panel_seed;
    int                build_panel_z;
    UiInteractiveEntry interactive[UI_MAX_INTERACTIVE];
    int                interactive_count;
    Clay_ElementId     scroll_ids[UI_MAX_SCROLL_IDS];
    int                scroll_count;

    char focused_panel[UI_MAX_ID_LEN];

    UiPanelBuildFn build_fn;
    void          *build_user;
    UiEventFn      event_fn;
    void          *event_user;

    uint64_t layout_solves;
    uint64_t layout_skips;
};

static uint32_t fnv1a_32(const char *s)
{
    uint32_t h = 2166136261u;
    if (!s)
        return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

static const char *arena_strdup_len(UiLayoutState *state, const char *s, size_t len)
{
    if (!s || !state->string_buf)
        return "";
    if (len + 1 > state->string_cap - state->string_used)
        return "";
    char *dst = state->string_buf + state->string_used;
    if (len > 0)
        memcpy(dst, s, len);
    dst[len] = '\0';
    state->string_used += len + 1;
    return dst;
}

static Clay_String clay_str_arena(UiLayoutState *state, const char *s, size_t len)
{
    const char *copy = arena_strdup_len(state, s, len);
    return (Clay_String){
        .isStaticallyAllocated = false,
        .length = copy[0] || len == 0 ? (int32_t)len : 0,
        .chars = copy,
    };
}

static Clay_Color to_clay_color(SDL_Color c)
{
    return (Clay_Color){
        .r = (float)c.r,
        .g = (float)c.g,
        .b = (float)c.b,
        .a = (float)c.a,
    };
}

static Clay_Dimensions ui_measure_text(Clay_StringSlice text,
                                       Clay_TextElementConfig *config,
                                       void *user_data)
{
    UiLayoutState *state = (UiLayoutState *)user_data;
    if (!state || !text.chars || text.length <= 0)
        return (Clay_Dimensions){ 0.0f, state ? state->status_h : 16.0f };

    bool use_primary = config && ((config->fontId & 1u) != 0);
    float cw = use_primary && state->cell_w > 0.0f ? state->cell_w : state->status_w;
    float ch = use_primary && state->cell_h > 0.0f ? state->cell_h : state->status_h;
    if (cw <= 0.0f)
        cw = 8.0f;
    if (ch <= 0.0f)
        ch = 16.0f;

    /* Count UTF-8 codepoints in the slice without walking past text.length. */
    const char *p = text.chars;
    size_t rem = (size_t)text.length;
    int max_cols = 0;
    int cols = 0;
    int lines = 1;
    while (rem > 0) {
        Uint32 cp = SDL_StepUTF8(&p, &rem);
        if (cp == '\n') {
            if (cols > max_cols)
                max_cols = cols;
            cols = 0;
            lines++;
        } else {
            cols++;
        }
    }
    if (cols > max_cols)
        max_cols = cols;

    float letter = config ? (float)config->letterSpacing : 0.0f;
    float w = (float)max_cols * cw;
    if (max_cols > 1)
        w += (float)(max_cols - 1) * letter;
    float lh = (config && config->lineHeight > 0) ? (float)config->lineHeight : ch;
    return (Clay_Dimensions){ w, (float)lines * lh };
}

static void ui_clay_error(Clay_ErrorData err)
{
    (void)err;
}

static bool ensure_clay_initialized(UiLayoutState *state)
{
    if (state->clay_initialized)
        return true;

    uint32_t bytes = Clay_MinMemorySize();
    if (bytes == 0)
        bytes = 4 * 1024 * 1024;
    void *mem = calloc(1, bytes);
    char *sbuf = malloc(UI_STRING_ARENA_CAP);
    if (!mem || !sbuf) {
        free(mem);
        free(sbuf);
        return false;
    }

    state->clay_arena_mem = mem;
    state->clay_arena_bytes = bytes;
    state->string_buf = sbuf;
    state->string_cap = UI_STRING_ARENA_CAP;
    state->string_used = 0;

    Clay_Arena arena = Clay_CreateArenaWithCapacityAndMemory(bytes, mem);
    Clay_ErrorHandler handler = {
        .errorHandlerFunction = ui_clay_error,
        .userData = state,
    };
    state->clay_ctx = Clay_Initialize(arena, (Clay_Dimensions){ 800.0f, 600.0f }, handler);
    if (!state->clay_ctx) {
        free(mem);
        free(sbuf);
        state->clay_arena_mem = NULL;
        state->clay_arena_bytes = 0;
        state->string_buf = NULL;
        state->string_cap = 0;
        return false;
    }

    Clay_SetCurrentContext(state->clay_ctx);
    Clay_SetMeasureTextFunction(ui_measure_text, state);
    state->clay_initialized = true;
    state->needs_resolve = true;
    return true;
}

UiLayoutState *ui_layout_create(void)
{
    UiLayoutState *state = calloc(1, sizeof *state);
    if (!state)
        return NULL;
    state->drag_panel_idx = -1;
    state->hover_sash_idx = -1;
    state->needs_resolve = true;
    return state;
}

void ui_layout_destroy(UiLayoutState *state)
{
    if (!state)
        return;
    if (state->clay_ctx && Clay_GetCurrentContext() == state->clay_ctx)
        Clay_SetCurrentContext(NULL);
    free(state->clay_arena_mem);
    free(state->string_buf);
    free(state);
}

static int find_panel_index(const UiLayoutState *state, const char *id)
{
    if (!state || !id || !id[0])
        return -1;
    for (int i = 0; i < state->panel_count; i++) {
        if (strcmp(state->panels[i].id, id) == 0)
            return i;
    }
    return -1;
}

static float clamp_panel_dim(float v, float min_v, float max_v, float def_v)
{
    if (v <= 0.0f)
        v = def_v;
    if (min_v > 0.0f && v < min_v)
        v = min_v;
    if (max_v > 0.0f && v > max_v)
        v = max_v;
    return v;
}

static bool panel_displaces_terminal(const UiPanelConfig *p)
{
    return p->visible && p->dock != UI_DOCK_FLOATING;
}

static float panel_dock_size(const UiPanelConfig *p)
{
    return p->dock == UI_DOCK_LEFT || p->dock == UI_DOCK_RIGHT ? p->width : p->height;
}

/* The caller has already matched the panel ID. Compare fields, not padding. */
static bool panel_config_equal(const UiPanelConfig *a, const UiPanelConfig *b)
{
    return a->dock == b->dock && a->width == b->width && a->height == b->height &&
           a->min_width == b->min_width && a->max_width == b->max_width &&
           a->min_height == b->min_height && a->max_height == b->max_height &&
           a->x == b->x && a->y == b->y && a->z_index == b->z_index &&
           a->visible == b->visible && a->focusable == b->focusable &&
           a->resizable == b->resizable && a->glass == b->glass &&
           a->scrollable == b->scrollable && strcmp(a->title, b->title) == 0;
}

bool ui_layout_upsert_panel(UiLayoutState *state, const UiPanelConfig *cfg)
{
    if (!state || !cfg || !cfg->id[0])
        return false;
    int idx = find_panel_index(state, cfg->id);
    const UiPanelConfig *previous = idx >= 0 ? &state->panels[idx] : NULL;
    if (idx < 0) {
        if (state->panel_count >= UI_MAX_PANELS)
            return false;
        idx = state->panel_count++;
    }
    UiPanelConfig norm = *cfg;
    norm.width = clamp_panel_dim(norm.width, norm.min_width, norm.max_width, 260.0f);
    norm.height = clamp_panel_dim(norm.height, norm.min_height, norm.max_height, 200.0f);
    if (previous && panel_config_equal(previous, &norm))
        return true;
    bool was_docked = previous && panel_displaces_terminal(previous);
    bool will_dock = panel_displaces_terminal(&norm);
    if (was_docked != will_dock ||
        (was_docked && (previous->dock != norm.dock ||
                        previous->resizable != norm.resizable ||
                        panel_dock_size(previous) != panel_dock_size(&norm))))
        state->pending_pty_refit = true;
    state->panels[idx] = norm;
    state->needs_resolve = true;
    return true;
}

bool ui_layout_remove_panel(UiLayoutState *state, const char *id)
{
    int idx = find_panel_index(state, id);
    if (idx < 0)
        return false;
    if (panel_displaces_terminal(&state->panels[idx]))
        state->pending_pty_refit = true;
    if (strcmp(state->focused_panel, id) == 0)
        state->focused_panel[0] = '\0';
    if (state->drag_panel_idx == idx)
        state->drag_panel_idx = -1;
    else if (state->drag_panel_idx > idx)
        state->drag_panel_idx--;
    for (int i = idx; i + 1 < state->panel_count; i++)
        state->panels[i] = state->panels[i + 1];
    state->panel_count--;
    state->needs_resolve = true;
    return true;
}

bool ui_layout_set_visible(UiLayoutState *state, const char *id, bool visible)
{
    int idx = find_panel_index(state, id);
    if (idx < 0)
        return false;
    if (state->panels[idx].visible != visible) {
        state->panels[idx].visible = visible;
        if (!visible && strcmp(state->focused_panel, id) == 0)
            state->focused_panel[0] = '\0';
        state->needs_resolve = true;
        if (state->panels[idx].dock != UI_DOCK_FLOATING)
            state->pending_pty_refit = true;
    }
    return true;
}

bool ui_layout_is_visible(const UiLayoutState *state, const char *id)
{
    int idx = find_panel_index(state, id);
    return idx >= 0 && state->panels[idx].visible;
}

bool ui_layout_set_size(UiLayoutState *state, const char *id, float width, float height)
{
    int idx = find_panel_index(state, id);
    if (idx < 0)
        return false;
    UiPanelConfig *p = &state->panels[idx];
    float w = width > 0.0f ? clamp_panel_dim(width, p->min_width, p->max_width, p->width) : p->width;
    float h = height > 0.0f ? clamp_panel_dim(height, p->min_height, p->max_height, p->height) : p->height;
    if (w != p->width || h != p->height) {
        float previous_dock_size = panel_dock_size(p);
        p->width = w;
        p->height = h;
        if (p->visible)
            state->needs_resolve = true;
        if (panel_displaces_terminal(p) && panel_dock_size(p) != previous_dock_size)
            state->pending_pty_refit = true;
    }
    return true;
}

void ui_layout_clear_panels(UiLayoutState *state)
{
    if (!state)
        return;
    for (int i = 0; i < state->panel_count; i++) {
        if (panel_displaces_terminal(&state->panels[i])) {
            state->pending_pty_refit = true;
            break;
        }
    }
    state->panel_count = 0;
    state->focused_panel[0] = '\0';
    state->drag_panel_idx = -1;
    state->hover_sash_idx = -1;
    state->interactive_count = 0;
    state->scroll_count = 0;
    state->last_cmds.length = 0;
    state->last_cmds.internalArray = NULL;
    state->needs_resolve = true;
}

void ui_layout_mark_dirty(UiLayoutState *state, const char *panel_id_or_null)
{
    (void)panel_id_or_null;
    if (state)
        state->needs_resolve = true;
}

bool ui_layout_focus_panel(UiLayoutState *state, const char *id)
{
    if (!state)
        return false;
    if (!id || !id[0]) {
        bool had = state->focused_panel[0] != '\0';
        state->focused_panel[0] = '\0';
        if (had)
            state->needs_resolve = true;
        return had;
    }
    int idx = find_panel_index(state, id);
    if (idx < 0 || !state->panels[idx].visible || !state->panels[idx].focusable)
        return false;
    if (strcmp(state->focused_panel, id) != 0) {
        SDL_strlcpy(state->focused_panel, id, sizeof state->focused_panel);
        state->needs_resolve = true;
    }
    return true;
}

const char *ui_layout_focused_panel(const UiLayoutState *state)
{
    if (!state || !state->focused_panel[0])
        return NULL;
    return state->focused_panel;
}

bool ui_layout_has_visible_panels(const UiLayoutState *state)
{
    if (!state)
        return false;
    for (int i = 0; i < state->panel_count; i++) {
        if (state->panels[i].visible)
            return true;
    }
    return false;
}

bool ui_layout_is_solving(const UiLayoutState *state)
{
    return state && state->solving;
}

void ui_layout_request_pty_refit(UiLayoutState *state)
{
    if (state)
        state->pending_pty_refit = true;
}

bool ui_layout_has_pending_pty_refit(const UiLayoutState *state)
{
    return state && state->pending_pty_refit;
}

bool ui_layout_needs_frame(const UiLayoutState *state)
{
    return state && (state->pending_pty_refit ||
                     (state->needs_resolve &&
                      (state->last_cmds.length > 0 || ui_layout_has_visible_panels(state))));
}

void ui_layout_set_build_callback(UiLayoutState *state, UiPanelBuildFn fn, void *user_data)
{
    if (!state)
        return;
    state->build_fn = fn;
    state->build_user = user_data;
}

void ui_layout_set_event_callback(UiLayoutState *state, UiEventFn fn, void *user_data)
{
    if (!state)
        return;
    state->event_fn = fn;
    state->event_user = user_data;
}

static Clay_ElementId make_element_id(UiLayoutState *state, const char *id)
{
    if (!id || !id[0])
        return (Clay_ElementId){0};
    Clay_String key = clay_str_arena(state, id, strlen(id));
    if (!key.chars || key.length <= 0)
        return (Clay_ElementId){0};
    return Clay__HashString(key, 0, state->build_panel_seed);
}

static Clay_SizingAxis to_clay_axis(UiAxisSpec ax)
{
    switch (ax.kind) {
    case UI_SIZE_GROW:
        return (Clay_SizingAxis){
            .size = { .minMax = { ax.min_px, ax.max_px } },
            .type = CLAY__SIZING_TYPE_GROW,
        };
    case UI_SIZE_FIXED:
        return (Clay_SizingAxis){
            .size = { .minMax = { ax.value, ax.value } },
            .type = CLAY__SIZING_TYPE_FIXED,
        };
    case UI_SIZE_PERCENT: {
        float pct = SDL_clamp(ax.value, 0.0f, 1.0f);
        return (Clay_SizingAxis){
            .size = { .percent = pct },
            .type = CLAY__SIZING_TYPE_PERCENT,
        };
    }
    case UI_SIZE_FIT:
    default:
        return (Clay_SizingAxis){
            .size = { .minMax = { ax.min_px, ax.max_px } },
            .type = CLAY__SIZING_TYPE_FIT,
        };
    }
}

int ui_builder_depth(const UiLayoutState *state)
{
    return state ? state->open_depth : 0;
}

bool ui_builder_open(UiLayoutState *state, const UiElementSpec *spec)
{
    if (!state || !spec || !state->clay_initialized)
        return false;
    Clay_SetCurrentContext(state->clay_ctx);

    Clay_ElementDeclaration decl = {0};
    if (spec->id && spec->id[0])
        decl.id = make_element_id(state, spec->id);

    decl.layout.layoutDirection = (spec->dir == UI_DIR_COLUMN)
                                      ? CLAY_TOP_TO_BOTTOM
                                      : CLAY_LEFT_TO_RIGHT;
    decl.layout.sizing.width = to_clay_axis(spec->width);
    decl.layout.sizing.height = to_clay_axis(spec->height);
    decl.layout.padding = (Clay_Padding){
        .left = spec->pad_left,
        .right = spec->pad_right,
        .top = spec->pad_top,
        .bottom = spec->pad_bottom,
    };
    decl.layout.childGap = spec->gap;
    decl.layout.childAlignment.x = (spec->align_x == UI_ALIGN_X_CENTER)
                                       ? CLAY_ALIGN_X_CENTER
                                       : (spec->align_x == UI_ALIGN_X_RIGHT
                                              ? CLAY_ALIGN_X_RIGHT
                                              : CLAY_ALIGN_X_LEFT);
    decl.layout.childAlignment.y = (spec->align_y == UI_ALIGN_Y_CENTER)
                                       ? CLAY_ALIGN_Y_CENTER
                                       : (spec->align_y == UI_ALIGN_Y_BOTTOM
                                              ? CLAY_ALIGN_Y_BOTTOM
                                              : CLAY_ALIGN_Y_TOP);

    if (spec->has_bg)
        decl.backgroundColor = to_clay_color(spec->bg);

    if (spec->corner_radius > 0.0f) {
        decl.cornerRadius = (Clay_CornerRadius){
            spec->corner_radius,
            spec->corner_radius,
            spec->corner_radius,
            spec->corner_radius,
        };
    }

    if (spec->border_left || spec->border_right || spec->border_top || spec->border_bottom) {
        decl.border.color = to_clay_color(spec->border_color);
        decl.border.width = (Clay_BorderWidth){
            .left = spec->border_left,
            .right = spec->border_right,
            .top = spec->border_top,
            .bottom = spec->border_bottom,
        };
    }

    if (spec->clip_x || spec->clip_y) {
        decl.clip.horizontal = spec->clip_x;
        decl.clip.vertical = spec->clip_y;
        if (decl.id.id != 0) {
            Clay_ScrollContainerData sd = Clay_GetScrollContainerData(decl.id);
            if (sd.found && sd.scrollPosition)
                decl.clip.childOffset = *sd.scrollPosition;
        }
        if (decl.id.id != 0 && state->scroll_count < UI_MAX_SCROLL_IDS)
            state->scroll_ids[state->scroll_count++] = decl.id;
    }

    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&decl);
    state->open_depth++;

    if (spec->interactive && spec->id && spec->id[0] && decl.id.id != 0 &&
        state->interactive_count < UI_MAX_INTERACTIVE) {
        UiInteractiveEntry *ie = &state->interactive[state->interactive_count++];
        ie->clay_id = decl.id;
        SDL_strlcpy(ie->panel_id,
                    spec->panel_id && spec->panel_id[0] ? spec->panel_id : state->build_panel_id,
                    sizeof ie->panel_id);
        ie->z_index = state->build_panel_z + spec->z_index;
    }
    return true;
}

void ui_builder_close(UiLayoutState *state)
{
    if (!state || state->open_depth <= 0)
        return;
    Clay_SetCurrentContext(state->clay_ctx);
    Clay__CloseElement();
    state->open_depth--;
}

void ui_builder_unwind_to(UiLayoutState *state, int target_depth)
{
    if (!state)
        return;
    if (target_depth < 0)
        target_depth = 0;
    Clay_SetCurrentContext(state->clay_ctx);
    while (state->open_depth > target_depth) {
        Clay__CloseElement();
        state->open_depth--;
    }
}

bool ui_builder_text(UiLayoutState *state, const char *utf8, size_t len,
                     const UiTextSpec *spec)
{
    if (!state || !state->clay_initialized || !utf8)
        return false;
    Clay_SetCurrentContext(state->clay_ctx);
    Clay_String text = clay_str_arena(state, utf8, len);
    Clay_TextElementConfig cfg = {
        .textColor = to_clay_color(spec ? spec->color : (SDL_Color){220, 224, 232, 255}),
        .fontId = spec ? spec->font_id : 0,
        .fontSize = spec ? spec->font_size : 0,
        .lineHeight = spec ? spec->line_height : 0,
        .wrapMode = (spec && spec->wrap_words) ? CLAY_TEXT_WRAP_WORDS : CLAY_TEXT_WRAP_NONE,
        .textAlignment = (spec && spec->align == UI_ALIGN_X_CENTER)
                             ? CLAY_TEXT_ALIGN_CENTER
                             : ((spec && spec->align == UI_ALIGN_X_RIGHT)
                                    ? CLAY_TEXT_ALIGN_RIGHT
                                    : CLAY_TEXT_ALIGN_LEFT),
    };
    Clay__OpenTextElement(text, Clay__StoreTextElementConfig(cfg));
    return true;
}

static void emit_panel_sash(UiLayoutState *state, const char *panel_id,
                            bool active, int width)
{
    char sash_id[80];
    SDL_snprintf(sash_id, sizeof sash_id, "__sash_%s", panel_id);
    Clay_ElementDeclaration sash = {0};
    sash.id = make_element_id(state, sash_id);
    sash.layout.sizing.width = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_FIXED, .value = (float)width });
    sash.layout.sizing.height = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    if (active)
        sash.backgroundColor = (Clay_Color){ 130, 180, 255, 110 };
    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&sash);
    Clay__CloseElement();
}

static void emit_panel_node(App *app, UiLayoutState *state,
                            const UiPanelConfig *p, UiSurfaceTag *tag, bool sash_active,
                            float dock_w, float dock_h, int sash_px)
{
    bool is_floating = (p->dock == UI_DOCK_FLOATING);
    bool is_vertical_dock = (p->dock == UI_DOCK_LEFT || p->dock == UI_DOCK_RIGHT);
    bool focused = strcmp(state->focused_panel, p->id) == 0;

    Clay_ElementDeclaration container = {0};
    state->build_panel_seed = 0;
    SDL_strlcpy(state->build_panel_id, p->id, sizeof state->build_panel_id);
    state->build_panel_z = is_floating ? (100 + p->z_index) : 0;

    container.id = make_element_id(state, p->id);
    container.layout.layoutDirection = CLAY_TOP_TO_BOTTOM;
    container.layout.sizing.width = is_floating || is_vertical_dock
                                        ? to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_FIXED, .value = dock_w })
                                        : to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    container.layout.sizing.height = is_floating || !is_vertical_dock
                                         ? to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_FIXED, .value = dock_h })
                                         : to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    container.backgroundColor = p->glass
                                    ? (Clay_Color){ 20, 24, 34, 155 }
                                    : (Clay_Color){ 22, 24, 32, 232 };
    float radius = state->panel_radius_px;
    container.cornerRadius = (Clay_CornerRadius){ radius, radius, radius, radius };
    container.border.color = focused
                                 ? (Clay_Color){ 120, 175, 255, 210 }
                                 : (Clay_Color){ 255, 255, 255, 36 };
    container.border.width = (Clay_BorderWidth){ 1, 1, 1, 1, 0 };
    container.clip.horizontal = false;
    container.clip.vertical = p->scrollable;
    if (p->scrollable && container.id.id != 0) {
        Clay_ScrollContainerData sd = Clay_GetScrollContainerData(container.id);
        if (sd.found && sd.scrollPosition)
            container.clip.childOffset = *sd.scrollPosition;
    }

    *tag = (UiSurfaceTag){
        .magic = UI_SURFACE_MAGIC,
        .glass = p->glass,
    };
    container.userData = tag;

    if (is_floating) {
        container.floating.attachTo = CLAY_ATTACH_TO_ROOT;
        container.floating.offset = (Clay_Vector2){ p->x, p->y };
        container.floating.zIndex = (int16_t)(100 + p->z_index);
        container.floating.pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_CAPTURE;
    }

    if (p->dock == UI_DOCK_RIGHT && p->resizable && sash_px > 0)
        emit_panel_sash(state, p->id, sash_active, sash_px);

    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&container);
    state->open_depth++;

    int base_depth = state->open_depth;
    state->build_panel_seed = fnv1a_32(p->id);
    bool custom = false;
    if (state->build_fn)
        custom = state->build_fn(app, state, p, state->build_user);
    ui_builder_unwind_to(state, base_depth);

    if (!custom && p->title[0]) {
        UiElementSpec hdr = {
            .id = "__hdr",
            .dir = UI_DIR_ROW,
            .width = { .kind = UI_SIZE_GROW },
            .height = { .kind = UI_SIZE_FIT },
            .pad_left = 10,
            .pad_right = 10,
            .pad_top = 6,
            .pad_bottom = 6,
        };
        if (ui_builder_open(state, &hdr)) {
            UiTextSpec ts = { .color = { 215, 220, 232, 240 }, .font_id = 0 };
            ui_builder_text(state, p->title, strlen(p->title), &ts);
            ui_builder_close(state);
        }
    }

    Clay__CloseElement();
    state->open_depth--;
    state->build_panel_seed = 0;
    state->build_panel_id[0] = '\0';

    if (p->dock == UI_DOCK_LEFT && p->resizable && sash_px > 0)
        emit_panel_sash(state, p->id, sash_active, sash_px);
}

static void emit_horizontal_sash(UiLayoutState *state, const UiPanelConfig *p,
                                 bool sash_active, int sash_px)
{
    if (!p->resizable || sash_px <= 0)
        return;
    char sash_id[80];
    SDL_snprintf(sash_id, sizeof sash_id, "__sash_%s", p->id);
    state->build_panel_seed = 0;
    Clay_ElementDeclaration sash = {0};
    sash.id = make_element_id(state, sash_id);
    sash.layout.sizing.width = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    sash.layout.sizing.height = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_FIXED, .value = (float)sash_px });
    if (sash_active)
        sash.backgroundColor = (Clay_Color){ 130, 180, 255, 110 };
    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&sash);
    Clay__CloseElement();
}

UiViewport ui_layout_solve_insets(App *app, UiLayoutState *state,
                                  int pixel_width, int pixel_height,
                                  int pad_left, int pad_right,
                                  int top, int bottom,
                                  int cell_w, int cell_h, float display_scale,
                                  float status_cell_w, float status_cell_h)
{
    int full_x = pad_left;
    int full_y = top;
    int full_w = SDL_max(1, pixel_width - pad_left - pad_right);
    int full_h = SDL_max(1, pixel_height - top - bottom);
    UiViewport full = { full_x, full_y, full_w, full_h, true };

    if (!state)
        return full;
    if (state->solving)
        return state->viewport;

    int vis = 0;
    for (int i = 0; i < state->panel_count; i++) {
        if (state->panels[i].visible)
            vis++;
    }
    if (vis == 0) {
        state->last_cmds.length = 0;
        state->last_cmds.internalArray = NULL;
        state->needs_resolve = false;
        state->viewport = full;
        return full;
    }

    if (!ensure_clay_initialized(state)) {
        state->viewport = full;
        return full;
    }

    Clay_SetCurrentContext(state->clay_ctx);
    state->cell_w = (float)SDL_max(1, cell_w);
    state->cell_h = (float)SDL_max(1, cell_h);
    state->status_w = status_cell_w > 0.0f ? status_cell_w : state->cell_w;
    state->status_h = status_cell_h > 0.0f ? status_cell_h : state->cell_h;

    float panel_radius_px = (app ? app->settings.panel_radius : 10) *
                            (display_scale > 0.0f ? display_scale : 1.0f);
    if (pixel_width != state->last_win_w || pixel_height != state->last_win_h ||
        pad_left != state->last_pad_left || pad_right != state->last_pad_right ||
        top != state->last_top || bottom != state->last_bottom ||
        cell_w != state->last_cell_w || cell_h != state->last_cell_h ||
        display_scale != state->last_scale || panel_radius_px != state->panel_radius_px) {
        state->needs_resolve = true;
    }

    if (!state->needs_resolve && !state->has_pending_wheel && state->last_cmds.length > 0 &&
        state->viewport.valid) {
        state->layout_skips++;
        return state->viewport;
    }

    state->last_win_w = pixel_width;
    state->last_win_h = pixel_height;
    state->last_pad_left = pad_left;
    state->last_pad_right = pad_right;
    state->last_top = top;
    state->last_bottom = bottom;
    state->last_cell_w = cell_w;
    state->last_cell_h = cell_h;
    state->last_scale = display_scale;
    state->panel_radius_px = panel_radius_px;
    state->needs_resolve = false;
    state->layout_solves++;
    state->solving = true;

    state->string_used = 0;
    state->interactive_count = 0;
    state->scroll_count = 0;
    state->open_depth = 0;

    Clay_SetLayoutDimensions((Clay_Dimensions){
        (float)SDL_max(1, pixel_width),
        (float)SDL_max(1, pixel_height),
    });
    Clay_SetPointerState((Clay_Vector2){ state->pointer_x, state->pointer_y },
                         state->pointer_down);

    Clay_Vector2 wheel = { 0.0f, 0.0f };
    if (state->has_pending_wheel) {
        wheel.x = state->pending_wheel_x * 36.0f;
        wheel.y = state->pending_wheel_y * 36.0f;
        state->pending_wheel_x = 0.0f;
        state->pending_wheel_y = 0.0f;
        state->has_pending_wheel = false;
    }
    Clay_UpdateScrollContainers(false, wheel, 1.0f / 60.0f);

    /* Callbacks may change the registry, but this solve must keep its dock
     * budget and emission order based on one set of panel configurations. */
    int panel_count = state->panel_count;
    UiPanelConfig panels[UI_MAX_PANELS];
    memcpy(panels, state->panels, (size_t)panel_count * sizeof panels[0]);
    int hover_sash_idx = state->hover_sash_idx;
    int drag_panel_idx = state->drag_panel_idx;

    /* Compute dock budget so terminal viewport never shrinks below minimum. */
    int sash_px = SDL_max(4, (int)(6.0f * (display_scale > 0.0f ? display_scale : 1.0f)));
    float min_vp_w = SDL_max(64.0f, (float)SDL_max(1, cell_w) * 4.0f);
    float min_vp_h = SDL_max(48.0f, (float)SDL_max(1, cell_h) * 2.0f);
    float eff_w[UI_MAX_PANELS];
    float eff_h[UI_MAX_PANELS];

    float used_x = 0.0f, used_y = 0.0f;
    float max_dock_w = SDL_max(48.0f, (float)full_w - min_vp_w);
    float max_dock_h = SDL_max(48.0f, (float)full_h - min_vp_h);
    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        eff_w[i] = p->width;
        eff_h[i] = p->height;
        if (!p->visible || p->dock == UI_DOCK_FLOATING)
            continue;
        if (p->dock == UI_DOCK_LEFT || p->dock == UI_DOCK_RIGHT) {
            float avail = SDL_max(0.0f, max_dock_w - used_x - (p->resizable ? (float)sash_px : 0.0f));
            if (eff_w[i] > avail)
                eff_w[i] = avail;
            used_x += eff_w[i] + (p->resizable ? (float)sash_px : 0.0f);
        } else {
            float avail = SDL_max(0.0f, max_dock_h - used_y - (p->resizable ? (float)sash_px : 0.0f));
            if (eff_h[i] > avail)
                eff_h[i] = avail;
            used_y += eff_h[i] + (p->resizable ? (float)sash_px : 0.0f);
        }
    }

    Clay_BeginLayout();

    /* Root container covering [pad_left..w-pad_right] x [top..h-bottom]. */
    Clay_ElementDeclaration root = {0};
    root.id = Clay__HashString(clay_str_arena(state, "__ui_root", 9), 0, 0);
    root.layout.layoutDirection = CLAY_TOP_TO_BOTTOM;
    root.layout.sizing.width = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    root.layout.sizing.height = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    root.layout.padding = (Clay_Padding){
        .left = (uint16_t)SDL_max(0, pad_left),
        .right = (uint16_t)SDL_max(0, pad_right),
        .top = (uint16_t)SDL_max(0, top),
        .bottom = (uint16_t)SDL_max(0, bottom),
    };
    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&root);
    state->open_depth++;

    /* Top docks */
    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        if (p->visible && p->dock == UI_DOCK_TOP) {
            bool active = i == hover_sash_idx || i == drag_panel_idx;
            emit_panel_node(app, state, p, &state->surface_tags[i], active, eff_w[i], eff_h[i], sash_px);
            emit_horizontal_sash(state, p, active, sash_px);
        }
    }

    /* Center horizontal band: LEFT docks + terminal-viewport + RIGHT docks */
    Clay_ElementDeclaration mid = {0};
    mid.id = Clay__HashString(clay_str_arena(state, "__ui_middle", 11), 0, 0);
    mid.layout.layoutDirection = CLAY_LEFT_TO_RIGHT;
    mid.layout.sizing.width = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    mid.layout.sizing.height = to_clay_axis((UiAxisSpec){ .kind = UI_SIZE_GROW });
    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&mid);
    state->open_depth++;

    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        if (p->visible && p->dock == UI_DOCK_LEFT)
            emit_panel_node(app, state, p, &state->surface_tags[i], i == hover_sash_idx || i == drag_panel_idx,
                            eff_w[i], eff_h[i], sash_px);
    }

    Clay_ElementId vp_id = Clay__HashString(
        clay_str_arena(state, "terminal-viewport", 17), 0, 0);
    Clay_ElementDeclaration vp = {0};
    vp.id = vp_id;
    vp.layout.sizing.width = to_clay_axis((UiAxisSpec){
        .kind = UI_SIZE_GROW,
        .min_px = min_vp_w,
    });
    vp.layout.sizing.height = to_clay_axis((UiAxisSpec){
        .kind = UI_SIZE_GROW,
        .min_px = min_vp_h,
    });
    Clay__OpenElement();
    Clay__ConfigureOpenElementPtr(&vp);
    Clay__CloseElement();

    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        if (p->visible && p->dock == UI_DOCK_RIGHT)
            emit_panel_node(app, state, p, &state->surface_tags[i], i == hover_sash_idx || i == drag_panel_idx,
                            eff_w[i], eff_h[i], sash_px);
    }

    Clay__CloseElement(); /* __ui_middle */
    state->open_depth--;

    /* Bottom docks */
    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        if (p->visible && p->dock == UI_DOCK_BOTTOM) {
            bool active = i == hover_sash_idx || i == drag_panel_idx;
            emit_horizontal_sash(state, p, active, sash_px);
            emit_panel_node(app, state, p, &state->surface_tags[i], active, eff_w[i], eff_h[i], sash_px);
        }
    }

    /* Floating overlays attached to root (non-layout-displacing) */
    for (int i = 0; i < panel_count; i++) {
        const UiPanelConfig *p = &panels[i];
        if (p->visible && p->dock == UI_DOCK_FLOATING)
            emit_panel_node(app, state, p, &state->surface_tags[i], false, eff_w[i], eff_h[i], 0);
    }

    Clay__CloseElement(); /* __ui_root */
    state->open_depth--;

    /* Clay 0.14 culls offscreen scissor starts but still emits their ends.
     * Keep both commands; ui_render_frame culls the offscreen draws instead. */
    Clay_SetCullingEnabled(false);
    state->last_cmds = Clay_EndLayout();
    Clay_SetCullingEnabled(true);
    state->solving = false;

    Clay_ElementData vp_data = Clay_GetElementData(vp_id);
    if (vp_data.found && vp_data.boundingBox.width > 0.0f && vp_data.boundingBox.height > 0.0f) {
        state->viewport = (UiViewport){
            .x = (int)vp_data.boundingBox.x,
            .y = (int)vp_data.boundingBox.y,
            .width = SDL_max(1, (int)vp_data.boundingBox.width),
            .height = SDL_max(1, (int)vp_data.boundingBox.height),
            .valid = true,
        };
    } else {
        state->viewport = full;
    }
    return state->viewport;
}

UiViewport ui_layout_solve(App *app, UiLayoutState *state,
                           int pixel_width, int pixel_height,
                           int padding, int top, int bottom_h,
                           int cell_w, int cell_h, float display_scale,
                           float status_cell_w, float status_cell_h)
{
    int bottom = bottom_h > 0 ? bottom_h : padding;
    return ui_layout_solve_insets(app, state, pixel_width, pixel_height,
                                  padding, padding, top, bottom,
                                  cell_w, cell_h, display_scale,
                                  status_cell_w, status_cell_h);
}

bool ui_layout_get_rect(const UiLayoutState *state, const char *id, SDL_FRect *out_rect)
{
    if (!state || !state->clay_initialized || !id || !id[0] || !out_rect)
        return false;
    Clay_SetCurrentContext(state->clay_ctx);
    Clay_String key = { .isStaticallyAllocated = false, .length = (int32_t)strlen(id), .chars = id };
    Clay_ElementId cid = Clay__HashString(key, 0, 0);
    Clay_ElementData data = Clay_GetElementData(cid);
    if (!data.found)
        return false;
    *out_rect = (SDL_FRect){
        data.boundingBox.x,
        data.boundingBox.y,
        data.boundingBox.width,
        data.boundingBox.height,
    };
    return true;
}

static Clay_ScrollContainerData find_scroll_container(const UiLayoutState *state,
                                                      const char *element_id)
{
    if (!state || !state->clay_initialized || !element_id || !element_id[0])
        return (Clay_ScrollContainerData){0};
    Clay_SetCurrentContext(state->clay_ctx);
    for (int i = 0; i < state->scroll_count; i++) {
        Clay_ElementId cid = state->scroll_ids[i];
        if (strcmp(cid.stringId.chars, element_id) == 0) {
            if (cid.id != 0)
                return Clay_GetScrollContainerData(cid);
            break;
        }
    }
    Clay_String key = { .isStaticallyAllocated = false, .length = (int32_t)strlen(element_id), .chars = element_id };
    return Clay_GetScrollContainerData(Clay__HashString(key, 0, 0));
}

bool ui_layout_get_scroll(const UiLayoutState *state, const char *element_id,
                          float *out_x, float *out_y,
                          float *out_content_w, float *out_content_h,
                          float *out_view_w, float *out_view_h)
{
    Clay_ScrollContainerData sd = find_scroll_container(state, element_id);
    if (!sd.found)
        return false;
    if (out_x && sd.scrollPosition)
        *out_x = sd.scrollPosition->x;
    if (out_y && sd.scrollPosition)
        *out_y = sd.scrollPosition->y;
    if (out_content_w)
        *out_content_w = sd.contentDimensions.width;
    if (out_content_h)
        *out_content_h = sd.contentDimensions.height;
    if (out_view_w)
        *out_view_w = sd.scrollContainerDimensions.width;
    if (out_view_h)
        *out_view_h = sd.scrollContainerDimensions.height;
    return true;
}

bool ui_layout_set_scroll(UiLayoutState *state, const char *element_id, float x, float y)
{
    Clay_ScrollContainerData sd = find_scroll_container(state, element_id);
    if (!sd.found || !sd.scrollPosition)
        return false;
    /* Match Clay's bounds so requesting an offset beyond an edge doesn't
     * continuously dirty a layout already at that edge. */
    x = SDL_clamp(x, -SDL_max(0.0f, sd.contentDimensions.width - sd.scrollContainerDimensions.width), 0.0f);
    y = SDL_clamp(y, -SDL_max(0.0f, sd.contentDimensions.height - sd.scrollContainerDimensions.height), 0.0f);
    if (x != sd.scrollPosition->x || y != sd.scrollPosition->y) {
        *sd.scrollPosition = (Clay_Vector2){ x, y };
        state->needs_resolve = true;
    }
    return true;
}

static bool point_in_bbox(Clay_BoundingBox b, float x, float y)
{
    return x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
}

static int hit_test_sash(const UiLayoutState *state, float x, float y)
{
    if (!state || !state->clay_initialized)
        return -1;
    Clay_SetCurrentContext(state->clay_ctx);
    for (int i = 0; i < state->panel_count; i++) {
        const UiPanelConfig *p = &state->panels[i];
        if (!p->visible || !p->resizable || p->dock == UI_DOCK_FLOATING)
            continue;
        char sash_id[80];
        SDL_snprintf(sash_id, sizeof sash_id, "__sash_%s", p->id);
        Clay_String key = { .isStaticallyAllocated = false, .length = (int32_t)strlen(sash_id), .chars = sash_id };
        Clay_ElementData d = Clay_GetElementData(Clay__HashString(key, 0, 0));
        if (d.found && point_in_bbox(d.boundingBox, x, y))
            return i;
    }
    return -1;
}

static int hit_test_panel(const UiLayoutState *state, float x, float y)
{
    if (!state || !state->clay_initialized)
        return -1;
    Clay_SetCurrentContext(state->clay_ctx);
    int best = -1;
    int best_z = -32768;
    for (int i = 0; i < state->panel_count; i++) {
        const UiPanelConfig *p = &state->panels[i];
        if (!p->visible)
            continue;
        Clay_String key = { .isStaticallyAllocated = false, .length = (int32_t)strlen(p->id), .chars = p->id };
        Clay_ElementData d = Clay_GetElementData(Clay__HashString(key, 0, 0));
        if (d.found && point_in_bbox(d.boundingBox, x, y)) {
            int z = (p->dock == UI_DOCK_FLOATING) ? (100 + p->z_index) : 0;
            if (z >= best_z) {
                best_z = z;
                best = i;
            }
        }
    }
    return best;
}

static const UiInteractiveEntry *hit_test_interactive(const UiLayoutState *state,
                                                      int panel_idx,
                                                      float x, float y)
{
    if (!state || panel_idx < 0 || !state->clay_initialized)
        return NULL;
    Clay_SetCurrentContext(state->clay_ctx);
    const char *panel_id = state->panels[panel_idx].id;
    for (int i = state->interactive_count - 1; i >= 0; i--) {
        const UiInteractiveEntry *ie = &state->interactive[i];
        if (strcmp(ie->panel_id, panel_id) != 0)
            continue;
        Clay_ElementData d = Clay_GetElementData(ie->clay_id);
        if (d.found && point_in_bbox(d.boundingBox, x, y))
            return ie;
    }
    return NULL;
}

bool ui_layout_consume_pending_pty_refit(UiLayoutState *state)
{
    if (!state || !state->pending_pty_refit)
        return false;
    state->pending_pty_refit = false;
    state->last_pty_refit_ns = SDL_GetTicksNS();
    return true;
}

bool ui_layout_handle_mouse_button(App *app, UiLayoutState *state,
                                   float x, float y, bool down,
                                   int button, int clicks, uint16_t mods)
{
    if (!state || !ui_layout_has_visible_panels(state))
        return false;
    state->pointer_x = x;
    state->pointer_y = y;
    state->pointer_down = down && (button == SDL_BUTTON_LEFT);

    if (!down) {
        if (state->drag_panel_idx >= 0) {
            state->drag_panel_idx = -1;
            state->pending_pty_refit = true;
            state->needs_resolve = true;
            return true;
        }
        return hit_test_panel(state, x, y) >= 0;
    }

    if (button == SDL_BUTTON_LEFT) {
        int sash = hit_test_sash(state, x, y);
        if (sash >= 0) {
            state->drag_panel_idx = sash;
            state->drag_start_x = x;
            state->drag_start_y = y;
            const UiPanelConfig *p = &state->panels[sash];
            state->drag_start_size = (p->dock == UI_DOCK_LEFT || p->dock == UI_DOCK_RIGHT)
                                         ? p->width
                                         : p->height;
            state->needs_resolve = true;
            return true;
        }
    }

    int panel_idx = hit_test_panel(state, x, y);
    if (panel_idx < 0) {
        if (state->focused_panel[0]) {
            if (state->event_fn) {
                UiEvent blur = { .panel_id = state->focused_panel, .type = "blur" };
                state->event_fn(app, &blur, state->event_user);
            }
            state->focused_panel[0] = '\0';
            state->needs_resolve = true;
        }
        return false;
    }

    const UiPanelConfig *p = &state->panels[panel_idx];
    if (p->focusable && strcmp(state->focused_panel, p->id) != 0) {
        if (state->focused_panel[0] && state->event_fn) {
            UiEvent blur = { .panel_id = state->focused_panel, .type = "blur" };
            state->event_fn(app, &blur, state->event_user);
        }
        SDL_strlcpy(state->focused_panel, p->id, sizeof state->focused_panel);
        if (state->event_fn) {
            UiEvent foc = { .panel_id = p->id, .type = "focus" };
            state->event_fn(app, &foc, state->event_user);
        }
        state->needs_resolve = true;
    }

    const UiInteractiveEntry *ie = hit_test_interactive(state, panel_idx, x, y);
    if (state->event_fn) {
        UiEvent ev = {
            .panel_id = p->id,
            .element_id = ie ? ie->clay_id.stringId.chars : "",
            .type = "click",
            .button = button,
            .clicks = clicks,
            .x = x,
            .y = y,
            .mods = mods,
        };
        state->event_fn(app, &ev, state->event_user);
    }
    state->needs_resolve = true;
    return true;
}

bool ui_layout_handle_mouse_motion(App *app, UiLayoutState *state,
                                   float x, float y, bool left_down,
                                   bool *out_need_refit)
{
    (void)app;
    if (out_need_refit)
        *out_need_refit = false;
    if (!state || !ui_layout_has_visible_panels(state))
        return false;

    state->pointer_x = x;
    state->pointer_y = y;
    state->pointer_down = left_down;

    if (state->drag_panel_idx >= 0) {
        if (!left_down) {
            state->drag_panel_idx = -1;
            state->pending_pty_refit = true;
            state->needs_resolve = true;
            if (out_need_refit)
                *out_need_refit = true;
            return true;
        }
        UiPanelConfig *p = &state->panels[state->drag_panel_idx];
        float delta = 0.0f;
        if (p->dock == UI_DOCK_LEFT) {
            delta = x - state->drag_start_x;
            p->width = clamp_panel_dim(state->drag_start_size + delta,
                                       p->min_width > 0.0f ? p->min_width : 120.0f,
                                       p->max_width, p->width);
        } else if (p->dock == UI_DOCK_RIGHT) {
            delta = state->drag_start_x - x;
            p->width = clamp_panel_dim(state->drag_start_size + delta,
                                       p->min_width > 0.0f ? p->min_width : 120.0f,
                                       p->max_width, p->width);
        } else if (p->dock == UI_DOCK_TOP) {
            delta = y - state->drag_start_y;
            p->height = clamp_panel_dim(state->drag_start_size + delta,
                                        p->min_height > 0.0f ? p->min_height : 80.0f,
                                        p->max_height, p->height);
        } else if (p->dock == UI_DOCK_BOTTOM) {
            delta = state->drag_start_y - y;
            p->height = clamp_panel_dim(state->drag_start_size + delta,
                                        p->min_height > 0.0f ? p->min_height : 80.0f,
                                        p->max_height, p->height);
        }
        state->needs_resolve = true;
        uint64_t now = SDL_GetTicksNS();
        if (now - state->last_pty_refit_ns >= 16000000ULL) {
            state->pending_pty_refit = true;
            if (out_need_refit)
                *out_need_refit = true;
        }
        return true;
    }

    int old_sash = state->hover_sash_idx;
    state->hover_sash_idx = hit_test_sash(state, x, y);
    bool over = (state->hover_sash_idx >= 0) || (hit_test_panel(state, x, y) >= 0);
    if (old_sash != state->hover_sash_idx || state->pointer_over_ui != over) {
        state->pointer_over_ui = over;
        state->needs_resolve = true;
    } else if (over) {
        state->needs_resolve = true;
    }
    return state->hover_sash_idx >= 0;
}

bool ui_layout_handle_mouse_wheel(App *app, UiLayoutState *state,
                                  float x, float y, float dx, float dy)
{
    if (!state || !ui_layout_has_visible_panels(state))
        return false;
    int panel_idx = hit_test_panel(state, x, y);
    if (panel_idx < 0)
        return false;

    state->pointer_x = x;
    state->pointer_y = y;
    state->pending_wheel_x += dx;
    state->pending_wheel_y += dy;
    state->has_pending_wheel = true;
    state->needs_resolve = true;

    if (state->event_fn) {
        UiEvent ev = {
            .panel_id = state->panels[panel_idx].id,
            .type = "scroll",
            .x = x,
            .y = y,
            .wheel_x = dx,
            .wheel_y = dy,
        };
        state->event_fn(app, &ev, state->event_user);
    }
    return true;
}

bool ui_layout_handle_key_down(App *app, UiLayoutState *state,
                               uint32_t sdl_key, uint16_t sdl_mods)
{
    if (!state || !state->focused_panel[0])
        return false;
    int idx = find_panel_index(state, state->focused_panel);
    if (idx < 0 || !state->panels[idx].visible) {
        state->focused_panel[0] = '\0';
        return false;
    }
    if (sdl_key == SDLK_ESCAPE) {
        if (state->event_fn) {
            UiEvent ev = {
                .panel_id = state->focused_panel,
                .type = "key",
                .key = sdl_key,
                .mods = sdl_mods,
            };
            if (state->event_fn(app, &ev, state->event_user)) {
                state->needs_resolve = true;
                return true;
            }
            UiEvent blur = { .panel_id = state->focused_panel, .type = "blur" };
            state->event_fn(app, &blur, state->event_user);
        }
        state->focused_panel[0] = '\0';
        state->needs_resolve = true;
        return true;
    }
    if (state->event_fn) {
        UiEvent ev = {
            .panel_id = state->focused_panel,
            .type = "key",
            .key = sdl_key,
            .mods = sdl_mods,
        };
        bool consumed = state->event_fn(app, &ev, state->event_user);
        if (consumed)
            state->needs_resolve = true;
        return consumed;
    }
    return false;
}

SDL_SystemCursor ui_layout_cursor(const UiLayoutState *state, bool *out_override)
{
    int idx = -1;
    if (state)
        idx = state->drag_panel_idx >= 0 ? state->drag_panel_idx : state->hover_sash_idx;
    if (idx < 0 || idx >= state->panel_count) {
        if (out_override)
            *out_override = false;
        return SDL_SYSTEM_CURSOR_DEFAULT;
    }
    if (out_override)
        *out_override = true;
    UiDock d = state->panels[idx].dock;
    return (d == UI_DOCK_LEFT || d == UI_DOCK_RIGHT)
               ? SDL_SYSTEM_CURSOR_EW_RESIZE
               : SDL_SYSTEM_CURSOR_NS_RESIZE;
}

UiMetrics ui_layout_metrics(const UiLayoutState *state)
{
    UiMetrics m = {0};
    if (!state)
        return m;
    m.panel_count = (uint32_t)state->panel_count;
    for (int i = 0; i < state->panel_count; i++) {
        if (state->panels[i].visible)
            m.visible_count++;
    }
    m.clay_arena_bytes = state->clay_arena_bytes;
    m.string_arena_used = state->string_used;
    m.string_arena_capacity = state->string_cap;
    m.layout_solves = state->layout_solves;
    m.layout_skips = state->layout_skips;
    return m;
}

Clay_RenderCommandArray ui_layout_render_commands(const UiLayoutState *state)
{
    if (!state || !state->clay_initialized)
        return (Clay_RenderCommandArray){0};
    return state->last_cmds;
}
