/*
 * termica - Neovide-style elastic cursor spring animation, smooth blink and
 * particle / highlight visual effects.
 *
 * Strict C23.
 */
#ifndef TERMICA_CURSOR_FX_H
#define TERMICA_CURSOR_FX_H

#include <SDL3/SDL.h>
#include <ghostty/vt.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "glyph.h"
#include "settings.h"

constexpr int CURSOR_FX_MAX_PARTICLES = 512;

typedef struct CursorSpring {
    float position;
    float velocity;
} CursorSpring;

typedef struct CursorCorner {
    float        cur_x, cur_y;
    float        rel_x, rel_y;
    float        prev_dest_x, prev_dest_y;
    CursorSpring spring_x, spring_y;
    float        anim_len;
} CursorCorner;

typedef enum CursorBlinkPhase : uint8_t {
    CURSOR_BLINK_WAITING = 0,
    CURSOR_BLINK_ON,
    CURSOR_BLINK_OFF
} CursorBlinkPhase;

typedef struct CursorParticle {
    float   x, y;
    float   vx, vy;
    float   rot_speed;
    float   lifetime;
    Uint8   r, g, b;
    uint8_t mode; /* single SETTINGS_CURSOR_VFX_* trail bit */
} CursorParticle;

typedef struct CursorPcg {
    uint64_t state;
    uint64_t inc;
} CursorPcg;

typedef struct CursorTarget {
    bool                    visible;        /* DECTCEM cursor enabled              */
    bool                    in_viewport;    /* on a visible, unfolded viewport row */
    bool                    blinking;       /* terminal requested cursor blink     */
    bool                    basic_lit;      /* binary blink timer phase            */
    bool                    window_focused; /* OS window has input focus           */
    bool                    wide;           /* double-width cell                   */
    GhosttyCursorStyle      style;          /* effective cursor shape              */
    uint32_t                pane_id;
    const void             *session;
    GhosttyRenderStateRowId row_id;
    bool                    row_id_valid;
    float                   x, y;           /* pixel top-left of destination cell  */
    float                   cell_w, cell_h;
    float                   display_scale;
    float                   scroll_dy;      /* pixel shift of previous cursor row  */
    SDL_Color               cursor_color;
    SDL_Color               text_cover_color;
    const char             *glyph_utf8;
    size_t                  glyph_len;
    bool                    glyph_bold;
    bool                    glyph_italic;
    bool                    glyph_hidden;
} CursorTarget;

typedef struct CursorFx {
    CursorCorner            corners[4];
    bool                    initialized;
    bool                    has_shape;
    bool                    was_animating;
    bool                    corners_animating;
    bool                    was_offscreen;
    bool                    was_hidden;
    bool                    should_draw_cursor;
    uint64_t                hidden_since_ms;
    uint64_t                last_step_ns;

    uint32_t                pane_id;
    const void             *session;
    float                   cell_w, cell_h;
    GhosttyCursorStyle      prev_style;
    float                   dest_x, dest_y;
    float                   cursor_w, cursor_h;

    /* Previous frame's row identity for scroll/fold delta compensation. */
    GhosttyRenderStateRowId prev_row_id;
    bool                    prev_row_id_valid;
    float                   prev_row_y;

    /* Blink state (used when cursor.smooth_blink = true). */
    CursorBlinkPhase        blink_phase;
    uint64_t                blink_transition_ms;
    float                   opacity;

    /* Point highlight VFX (sonicboom, ripple, wireframe). */
    float                   highlight_t;
    float                   highlight_x, highlight_y;

    /* Particle trail VFX (railgun, torpedo, pixiedust). */
    CursorParticle          particles[CURSOR_FX_MAX_PARTICLES];
    int                     particle_count;
    float                   vfx_prev_x, vfx_prev_y;
    float                   rem_railgun;
    float                   rem_torpedo;
    float                   rem_pixiedust;
    uint8_t                 prev_vfx_mode;
    CursorPcg               rng;

    /* Cached supersampled AA circle & ring textures for VFX rendering. */
    SDL_Renderer           *tex_renderer;
    SDL_Texture            *disc_tex;
    SDL_Texture            *ring_tex;
} CursorFx;

void cursor_fx_init(CursorFx *fx);
void cursor_fx_invalidate_textures(CursorFx *fx);
void cursor_fx_free(CursorFx *fx);

/* Reset blink to solid waiting phase on user input or cursor jump. */
void cursor_fx_note_activity(CursorFx *fx, uint64_t now_ms);

/* Advance springs, smooth blink, and VFX for this frame.
 * Returns true if continuous animation frames are needed; sets *out_wake_ms
 * to a future SDL_GetTicks() deadline when waiting on smooth-blink onset. */
bool cursor_fx_step(CursorFx *fx, const Settings *settings,
                    const CursorTarget *target, uint64_t now_ns,
                    uint64_t now_ms, bool *out_jumped, uint64_t *out_wake_ms);

/* Draw cursor polygon / hollow outline, clipped covered glyph, and VFX. */
void cursor_fx_draw(CursorFx *fx, SDL_Renderer *renderer, Glyphs *glyphs,
                    const Settings *settings, const CursorTarget *target);

int cursor_fx_selftest(void);

#endif /* TERMICA_CURSOR_FX_H */
