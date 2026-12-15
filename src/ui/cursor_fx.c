/*
 * termica - Neovide-style elastic cursor spring animation, smooth blink and
 * particle / highlight visual effects. See cursor_fx.h.
 *
 * Strict C23.
 */
#include "cursor_fx.h"

#include "chrome.h"

#include <math.h>
#include <string.h>

constexpr float CURSOR_PI      = 3.14159265358979323846f;
constexpr float CURSOR_HALF_PI = 1.57079632679489661923f;
constexpr uint64_t BLINK_WAIT_MS = 500;
constexpr uint64_t BLINK_ON_MS   = 500;
constexpr uint64_t BLINK_OFF_MS  = 500;
constexpr int SPRITE_SIZE        = 64;
constexpr int SPRITE_SAMPLES     = 4;

static const float STANDARD_CORNERS[4][2] = {
    { -0.5f, -0.5f }, /* top-left     */
    {  0.5f, -0.5f }, /* top-right    */
    {  0.5f,  0.5f }, /* bottom-right */
    { -0.5f,  0.5f }  /* bottom-left  */
};

/* ------------------------------------------------------------------------- */
/* PCG32 PRNG (matches Neovide's RngState)                                   */
/* ------------------------------------------------------------------------- */

static void pcg_init(CursorPcg *rng)
{
    rng->state = 0x853C49E6748FEA9Bull;
    rng->inc   = (0xDA3E39CB94B95BDBull << 1u) | 1ull;
}

static uint32_t pcg_next_u32(CursorPcg *rng)
{
    uint64_t old = rng->state;
    rng->state = old * 6364136223846793005ull + rng->inc;
    uint32_t xorshifted = (uint32_t)(((old >> 18u) ^ old) >> 27u);
    uint32_t rot = (uint32_t)(old >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((-rot) & 31u));
}

static float pcg_next_f32(CursorPcg *rng)
{
    return (float)(pcg_next_u32(rng) >> 8u) * (1.0f / 16777216.0f);
}

static void pcg_rand_dir_norm(CursorPcg *rng, float *out_x, float *out_y)
{
    float x = pcg_next_f32(rng) * 2.0f - 1.0f;
    float y = pcg_next_f32(rng) * 2.0f - 1.0f;
    float len = hypotf(x, y);
    if (len > 1e-6f) {
        *out_x = x / len;
        *out_y = y / len;
    } else {
        *out_x = 1.0f;
        *out_y = 0.0f;
    }
}

/* ------------------------------------------------------------------------- */
/* Critically-damped spring & corner kinematics                              */
/* ------------------------------------------------------------------------- */

static void spring_reset(CursorSpring *s)
{
    s->position = 0.0f;
    s->velocity = 0.0f;
}

static bool spring_update(CursorSpring *s, float dt, float anim_len)
{
    if (anim_len <= dt || s->position == 0.0f) {
        spring_reset(s);
        return false;
    }
    /* Critically-damped harmonic oscillator (zeta = 1.0); reaches 98% of
     * destination in anim_len seconds (omega = 4 / anim_len). */
    float omega = 4.0f / anim_len;
    float a = s->position;
    float b = s->position * omega + s->velocity;
    float c = expf(-omega * dt);

    s->position = (a + b * dt) * c;
    s->velocity = c * (-a * omega - b * dt * omega + b);

    if (fabsf(s->position) < 0.01f) {
        spring_reset(s);
        return false;
    }
    return true;
}

static void set_corner_shape(CursorFx *fx, GhosttyCursorStyle style,
                             float cell_w, float cell_h, float scale)
{
    float px = scale > 0.0f ? scale : 1.0f;
    float bar_frac = cell_w > 0.0f
        ? SDL_clamp((2.0f * px) / cell_w, 0.08f, 0.5f) : 0.125f;
    float ul_frac = cell_h > 0.0f
        ? SDL_clamp((2.0f * px) / cell_h, 0.08f, 0.5f) : 0.125f;

    for (int i = 0; i < 4; i++) {
        float x = STANDARD_CORNERS[i][0];
        float y = STANDARD_CORNERS[i][1];

        switch (style) {
        case GHOSTTY_CURSOR_STYLE_BAR:
            fx->corners[i].rel_x = (x + 0.5f) * bar_frac - 0.5f;
            fx->corners[i].rel_y = y;
            break;
        case GHOSTTY_CURSOR_STYLE_UNDERLINE:
            fx->corners[i].rel_x = x;
            fx->corners[i].rel_y = -((-y + 0.5f) * ul_frac - 0.5f);
            break;
        case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW:
        case GHOSTTY_CURSOR_STYLE_BLOCK:
        default:
            fx->corners[i].rel_x = x;
            fx->corners[i].rel_y = y;
            break;
        }
    }
}

static float corner_alignment(const CursorCorner *c, float cw, float ch,
                              float center_x, float center_y)
{
    float dest_x = center_x + c->rel_x * cw;
    float dest_y = center_y + c->rel_y * ch;
    float clen = hypotf(c->rel_x, c->rel_y);
    float dx = dest_x - c->prev_dest_x;
    float dy = dest_y - c->prev_dest_y;
    float tlen = hypotf(dx, dy);

    if (clen <= 1e-6f || tlen <= 1e-6f)
        return 1.0f;
    return (dx / tlen) * (c->rel_x / clen) + (dy / tlen) * (c->rel_y / clen);
}

static void corner_jump(CursorCorner *c, const Settings *s, float cw, float ch,
                        float center_x, float center_y, float alignment)
{
    float dest_x = center_x + c->rel_x * cw;
    float dest_y = center_y + c->rel_y * ch;
    float jx = cw > 0.0f ? (dest_x - c->prev_dest_x) / cw : 0.0f;
    float jy = ch > 0.0f ? (dest_y - c->prev_dest_y) / ch : 0.0f;

    if (fabsf(jx) <= 2.001f && fabsf(jy) <= 0.001f) {
        c->anim_len = SDL_min(s->cursor_animation_length,
                              s->cursor_short_animation_length);
    } else {
        float trail = SDL_clamp(s->cursor_trail_size, 0.0f, 1.0f);
        float leading = s->cursor_animation_length * (1.0f - trail);
        float trailing = s->cursor_animation_length;
        c->anim_len = trailing + (leading - trailing) * alignment;
    }
}

static bool corner_update(CursorCorner *c, float cw, float ch,
                          float center_x, float center_y, float dt,
                          bool immediate)
{
    float dest_x = center_x + c->rel_x * cw;
    float dest_y = center_y + c->rel_y * ch;

    if (dest_x != c->prev_dest_x || dest_y != c->prev_dest_y) {
        c->spring_x.position = dest_x - c->cur_x;
        c->spring_y.position = dest_y - c->cur_y;
        c->prev_dest_x = dest_x;
        c->prev_dest_y = dest_y;
    }

    if (immediate) {
        spring_reset(&c->spring_x);
        spring_reset(&c->spring_y);
        c->cur_x = dest_x;
        c->cur_y = dest_y;
        return false;
    }

    bool ax = spring_update(&c->spring_x, dt, c->anim_len);
    bool ay = spring_update(&c->spring_y, dt, c->anim_len);
    c->cur_x = dest_x - c->spring_x.position;
    c->cur_y = dest_y - c->spring_y.position;
    return ax || ay;
}

/* ------------------------------------------------------------------------- */
/* Particle trails & point highlights                                        */
/* ------------------------------------------------------------------------- */

static void add_particle(CursorFx *fx, float x, float y, float vx, float vy,
                         float rot_speed, float lifetime, SDL_Color color,
                         uint8_t mode)
{
    if (lifetime <= 0.0f)
        return;
    if (fx->particle_count >= CURSOR_FX_MAX_PARTICLES) {
        /* Evict the oldest/shortest-lived slot0 particle when saturated. */
        fx->particles[0] = fx->particles[fx->particle_count - 1];
        fx->particle_count--;
    }
    fx->particles[fx->particle_count++] = (CursorParticle){
        .x = x, .y = y, .vx = vx, .vy = vy,
        .rot_speed = rot_speed, .lifetime = lifetime,
        .r = color.r, .g = color.g, .b = color.b, .mode = mode
    };
}

static void spawn_trail_mode(CursorFx *fx, const Settings *s, uint8_t mode,
                             float *remainder, float prev_x, float prev_y,
                             float travel_x, float travel_y, float dist,
                             float cursor_h, float speed_scale, SDL_Color color)
{
    if (cursor_h <= 0.0f || s->cursor_vfx_particle_lifetime <= 0.0f ||
        s->cursor_vfx_particle_density <= 0.0f)
        return;

    float f_count = (dist / cursor_h) * s->cursor_vfx_particle_density + *remainder;
    int count = (int)f_count;
    if (count > CURSOR_FX_MAX_PARTICLES)
        count = CURSOR_FX_MAX_PARTICLES;
    *remainder = f_count - (float)count;
    if (*remainder > 4.0f)
        *remainder = 4.0f;

    float base_speed = s->cursor_vfx_particle_speed * speed_scale;

    for (int i = 0; i < count; i++) {
        float t = (float)(i + 1) / (float)count;
        float vx = 0.0f, vy = 0.0f;
        float px = prev_x, py = prev_y;
        float rot = 0.0f;

        if (mode == SETTINGS_CURSOR_VFX_RAILGUN) {
            float phase = (t / CURSOR_PI) * s->cursor_vfx_particle_phase *
                          (dist / cursor_h);
            vx = sinf(phase) * 2.0f * base_speed;
            vy = cosf(phase) * 2.0f * base_speed;
            px = prev_x + travel_x * t;
            py = prev_y + travel_y * t;
            rot = CURSOR_PI * s->cursor_vfx_particle_curl;
        } else if (mode == SETTINGS_CURSOR_VFX_TORPEDO) {
            float rx, ry;
            pcg_rand_dir_norm(&fx->rng, &rx, &ry);
            float tx = dist > 1e-5f ? travel_x / dist : 0.0f;
            float ty = dist > 1e-5f ? travel_y / dist : 0.0f;
            float dx = rx - tx * 1.5f;
            float dy = ry - ty * 1.5f;
            float dlen = hypotf(dx, dy);
            if (dlen > 1e-5f) {
                vx = (dx / dlen) * base_speed;
                vy = (dy / dlen) * base_speed;
            }
            float u = pcg_next_f32(&fx->rng);
            px = prev_x + travel_x * u;
            py = prev_y + travel_y * u + cursor_h * 0.5f;
            rot = (pcg_next_f32(&fx->rng) - 0.5f) * CURSOR_HALF_PI *
                  s->cursor_vfx_particle_curl;
        } else if (mode == SETTINGS_CURSOR_VFX_PIXIE_DUST) {
            float rx, ry;
            pcg_rand_dir_norm(&fx->rng, &rx, &ry);
            vx = (rx * 0.5f) * 3.0f * base_speed;
            vy = (0.4f + fabsf(ry)) * 3.0f * base_speed;
            float u = pcg_next_f32(&fx->rng);
            px = prev_x + travel_x * u;
            py = prev_y + travel_y * u + cursor_h * 0.5f;
            rot = (pcg_next_f32(&fx->rng) - 0.5f) * CURSOR_HALF_PI *
                  s->cursor_vfx_particle_curl;
        }

        add_particle(fx, px, py, vx, vy, rot,
                     t * s->cursor_vfx_particle_lifetime, color, mode);
    }
}

static bool update_particles(CursorFx *fx, const Settings *s,
                             float center_x, float center_y, float cursor_h,
                             float scale, SDL_Color color, bool immediate,
                             float dt)
{
    uint8_t trail_mask = s->cursor_vfx_mode &
        (SETTINGS_CURSOR_VFX_RAILGUN |
         SETTINGS_CURSOR_VFX_TORPEDO |
         SETTINGS_CURSOR_VFX_PIXIE_DUST);

    int i = 0;
    while (i < fx->particle_count) {
        CursorParticle *p = &fx->particles[i];
        p->lifetime -= dt;
        if (p->lifetime <= 0.0f || (p->mode & trail_mask) == 0) {
            fx->particles[i] = fx->particles[fx->particle_count - 1];
            fx->particle_count--;
        } else {
            i++;
        }
    }

    for (i = 0; i < fx->particle_count; i++) {
        CursorParticle *p = &fx->particles[i];
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        float ang = dt * p->rot_speed;
        float sn = sinf(ang);
        float cs = cosf(ang);
        float nvx = p->vx * cs - p->vy * sn;
        float nvy = p->vx * sn + p->vy * cs;
        p->vx = nvx;
        p->vy = nvy;
    }

    if (trail_mask != 0 &&
        (center_x != fx->vfx_prev_x || center_y != fx->vfx_prev_y)) {
        if (!immediate) {
            float tx = center_x - fx->vfx_prev_x;
            float ty = center_y - fx->vfx_prev_y;
            float dist = hypotf(tx, ty);
            float sp_scale = scale > 0.0f ? scale : 1.0f;

            if (trail_mask & SETTINGS_CURSOR_VFX_RAILGUN)
                spawn_trail_mode(fx, s, SETTINGS_CURSOR_VFX_RAILGUN,
                                 &fx->rem_railgun, fx->vfx_prev_x, fx->vfx_prev_y,
                                 tx, ty, dist, cursor_h, sp_scale, color);
            if (trail_mask & SETTINGS_CURSOR_VFX_TORPEDO)
                spawn_trail_mode(fx, s, SETTINGS_CURSOR_VFX_TORPEDO,
                                 &fx->rem_torpedo, fx->vfx_prev_x, fx->vfx_prev_y,
                                 tx, ty, dist, cursor_h, sp_scale, color);
            if (trail_mask & SETTINGS_CURSOR_VFX_PIXIE_DUST)
                spawn_trail_mode(fx, s, SETTINGS_CURSOR_VFX_PIXIE_DUST,
                                 &fx->rem_pixiedust, fx->vfx_prev_x, fx->vfx_prev_y,
                                 tx, ty, dist, cursor_h, sp_scale, color);
        }
        fx->vfx_prev_x = center_x;
        fx->vfx_prev_y = center_y;
    } else {
        fx->vfx_prev_x = center_x;
        fx->vfx_prev_y = center_y;
    }

    return fx->particle_count > 0;
}

/* ------------------------------------------------------------------------- */
/* Lifecycle & step                                                          */
/* ------------------------------------------------------------------------- */

void cursor_fx_init(CursorFx *fx)
{
    if (!fx)
        return;
    memset(fx, 0, sizeof *fx);
    for (int i = 0; i < 4; i++) {
        fx->corners[i].prev_dest_x = -1000.0f;
        fx->corners[i].prev_dest_y = -1000.0f;
    }
    fx->opacity = 1.0f;
    fx->highlight_t = 1.0f;
    pcg_init(&fx->rng);
}

void cursor_fx_invalidate_textures(CursorFx *fx)
{
    cursor_fx_free(fx);
}

void cursor_fx_free(CursorFx *fx)
{
    if (!fx)
        return;
    if (fx->disc_tex)
        SDL_DestroyTexture(fx->disc_tex);
    if (fx->ring_tex)
        SDL_DestroyTexture(fx->ring_tex);
    fx->disc_tex = nullptr;
    fx->ring_tex = nullptr;
    fx->tex_renderer = nullptr;
}

void cursor_fx_note_activity(CursorFx *fx, uint64_t now_ms)
{
    if (!fx)
        return;
    fx->blink_phase = CURSOR_BLINK_WAITING;
    fx->blink_transition_ms = now_ms + BLINK_WAIT_MS;
    fx->opacity = 1.0f;
}

bool cursor_fx_step(CursorFx *fx, const Settings *settings,
                    const CursorTarget *target, uint64_t now_ns,
                    uint64_t now_ms, bool *out_jumped, uint64_t *out_wake_ms)
{
    if (out_jumped)
        *out_jumped = false;
    if (out_wake_ms)
        *out_wake_ms = 0;
    if (!fx || !settings || !target)
        return false;

    uint8_t highlight_mask = settings->cursor_vfx_mode &
        (SETTINGS_CURSOR_VFX_SONIC_BOOM |
         SETTINGS_CURSOR_VFX_RIPPLE |
         SETTINGS_CURSOR_VFX_WIREFRAME);

    if (settings->cursor_vfx_mode != fx->prev_vfx_mode) {
        if ((settings->cursor_vfx_mode & ~fx->prev_vfx_mode) == 0 &&
            settings->cursor_vfx_mode == 0) {
            fx->particle_count = 0;
            fx->highlight_t = 1.0f;
        }
        fx->rem_railgun = 0.0f;
        fx->rem_torpedo = 0.0f;
        fx->rem_pixiedust = 0.0f;
        fx->prev_vfx_mode = settings->cursor_vfx_mode;
    }

    bool context_changed = !fx->initialized ||
                           fx->pane_id != target->pane_id ||
                           fx->session != target->session ||
                           fx->cell_w != target->cell_w ||
                           fx->cell_h != target->cell_h;
    if (context_changed) {
        fx->pane_id = target->pane_id;
        fx->session = target->session;
        fx->cell_w = target->cell_w;
        fx->cell_h = target->cell_h;
        fx->particle_count = 0;
        fx->highlight_t = 1.0f;
        fx->has_shape = false;
        fx->prev_row_id_valid = false;
    }

    float dt;
    if (!fx->was_animating || fx->last_step_ns == 0 || now_ns <= fx->last_step_ns) {
        dt = 0.004f;
    } else {
        dt = (float)(now_ns - fx->last_step_ns) * 1e-9f;
        if (dt > 0.05f)
            dt = 0.05f;
        if (dt < 0.0001f)
            dt = 0.0001f;
    }
    fx->last_step_ns = now_ns;

    if (!target->in_viewport) {
        fx->was_offscreen = true;
        fx->prev_row_id_valid = false;
        fx->should_draw_cursor = false;
        fx->was_animating = false;
        return false;
    }

    if (!target->visible) {
        if (!fx->was_hidden) {
            fx->was_hidden = true;
            fx->hidden_since_ms = now_ms;
        }
        fx->should_draw_cursor = false;
        bool vfx_alive = false;
        if (settings->cursor_fx && settings->cursor_vfx_mode != 0) {
            if (fx->highlight_t < 1.0f) {
                if (settings->cursor_vfx_highlight_lifetime > 0.0f)
                    fx->highlight_t = SDL_min(1.0f, fx->highlight_t +
                        dt / settings->cursor_vfx_highlight_lifetime);
                else
                    fx->highlight_t = 1.0f;
                vfx_alive = fx->highlight_t < 1.0f;
            }
            if (fx->particle_count > 0) {
                vfx_alive = update_particles(fx, settings, fx->vfx_prev_x,
                                             fx->vfx_prev_y, target->cell_h,
                                             target->display_scale,
                                             target->cursor_color, true, dt) ||
                            vfx_alive;
            }
        }
        fx->was_animating = vfx_alive;
        return vfx_alive;
    }

    /* Apply vertical scroll/fold shift before computing cursor travel. */
    if (fx->initialized && !context_changed && target->scroll_dy != 0.0f) {
        for (int i = 0; i < 4; i++) {
            fx->corners[i].cur_y += target->scroll_dy;
            fx->corners[i].prev_dest_y += target->scroll_dy;
        }
        fx->dest_y += target->scroll_dy;
        fx->vfx_prev_y += target->scroll_dy;
        fx->highlight_y += target->scroll_dy;
        for (int i = 0; i < fx->particle_count; i++)
            fx->particles[i].y += target->scroll_dy;
    }

    bool wide_shape = target->wide &&
                      target->style != GHOSTTY_CURSOR_STYLE_BAR;
    float cw = target->cell_w * (wide_shape ? 2.0f : 1.0f);
    float ch = target->cell_h;
    float center_x = target->x + cw * 0.5f;
    float center_y = target->y + ch * 0.5f;

    fx->cursor_w = cw;
    fx->cursor_h = ch;

    bool immediate = context_changed ||
                     fx->was_offscreen ||
                     (fx->was_hidden && (now_ms - fx->hidden_since_ms >= 500)) ||
                     !settings->cursor_fx ||
                     settings->cursor_animation_length <= 0.0f ||
                     (!settings->cursor_animate_in_insert_mode &&
                      target->style == GHOSTTY_CURSOR_STYLE_BAR);

    fx->was_offscreen = false;
    fx->was_hidden = false;

    bool shape_changed = fx->has_shape && fx->prev_style != target->style;
    if (!fx->has_shape || shape_changed) {
        set_corner_shape(fx, target->style, target->cell_w, target->cell_h,
                         target->display_scale);
        fx->rem_railgun = 0.0f;
        fx->rem_torpedo = 0.0f;
        fx->rem_pixiedust = 0.0f;
        if (shape_changed && !immediate) {
            for (int i = 0; i < 4; i++)
                fx->corners[i].anim_len = settings->cursor_short_animation_length;
            if (highlight_mask != 0) {
                fx->highlight_t = 0.0f;
                fx->highlight_x = center_x;
                fx->highlight_y = center_y;
            }
        }
        fx->has_shape = true;
        fx->prev_style = target->style;
    }

    float mx = target->x - fx->dest_x;
    float my = target->y - fx->dest_y;
    bool jumped = !context_changed && (fabsf(mx) > 0.01f || fabsf(my) > 0.01f);
    fx->dest_x = target->x;
    fx->dest_y = target->y;
    fx->prev_row_id = target->row_id;
    fx->prev_row_id_valid = target->row_id_valid;
    fx->prev_row_y = target->y;

    if (jumped) {
        if (out_jumped)
            *out_jumped = true;
        cursor_fx_note_activity(fx, now_ms);
        if (!immediate && highlight_mask != 0) {
            fx->highlight_t = 0.0f;
            fx->highlight_x = center_x;
            fx->highlight_y = center_y;
        }
    }

    if (jumped && !immediate) {
        float aligns[4];
        float min_a = 1e9f, max_a = -1e9f;
        for (int i = 0; i < 4; i++) {
            aligns[i] = corner_alignment(&fx->corners[i], cw, ch,
                                         center_x, center_y);
            if (aligns[i] < min_a) min_a = aligns[i];
            if (aligns[i] > max_a) max_a = aligns[i];
        }
        float range = max_a - min_a;
        for (int i = 0; i < 4; i++) {
            float norm = range > 1e-5f
                ? SDL_clamp((aligns[i] - min_a) / range, 0.0f, 1.0f) : 1.0f;
            corner_jump(&fx->corners[i], settings, cw, ch,
                        center_x, center_y, norm);
        }
    }

    bool corners_anim = false;
    for (int i = 0; i < 4; i++) {
        if (corner_update(&fx->corners[i], cw, ch, center_x, center_y,
                          dt, immediate))
            corners_anim = true;
    }
    fx->corners_animating = corners_anim;

    bool vfx_anim = false;
    if (!settings->cursor_fx || settings->cursor_vfx_mode == 0) {
        fx->particle_count = 0;
        fx->highlight_t = 1.0f;
        fx->vfx_prev_x = center_x;
        fx->vfx_prev_y = center_y;
    } else {
        if (highlight_mask != 0 && fx->highlight_t < 1.0f) {
            fx->highlight_x = center_x;
            fx->highlight_y = center_y;
            if (settings->cursor_vfx_highlight_lifetime > 0.0f)
                fx->highlight_t = SDL_min(1.0f, fx->highlight_t +
                    dt / settings->cursor_vfx_highlight_lifetime);
            else
                fx->highlight_t = 1.0f;
            if (fx->highlight_t < 1.0f)
                vfx_anim = true;
        } else {
            fx->highlight_t = 1.0f;
        }
        if (update_particles(fx, settings, center_x, center_y, ch,
                             target->display_scale, target->cursor_color,
                             immediate, dt))
            vfx_anim = true;
    }

    /* Blink state machine. */
    bool blink_anim = false;
    if (!target->blinking) {
        fx->opacity = 1.0f;
        fx->blink_phase = CURSOR_BLINK_WAITING;
        fx->should_draw_cursor = true;
    } else if (settings->cursor_fx && settings->cursor_smooth_blink) {
        if (fx->blink_transition_ms == 0)
            fx->blink_transition_ms = now_ms + BLINK_WAIT_MS;
        while (now_ms >= fx->blink_transition_ms) {
            uint64_t dur;
            if (fx->blink_phase == CURSOR_BLINK_WAITING) {
                fx->blink_phase = CURSOR_BLINK_ON;
                dur = BLINK_ON_MS;
            } else if (fx->blink_phase == CURSOR_BLINK_ON) {
                fx->blink_phase = CURSOR_BLINK_OFF;
                dur = BLINK_OFF_MS;
            } else {
                fx->blink_phase = CURSOR_BLINK_ON;
                dur = BLINK_ON_MS;
            }
            fx->blink_transition_ms += dur;
            if (fx->blink_transition_ms <= now_ms)
                fx->blink_transition_ms = now_ms + dur;
        }
        if (fx->blink_phase == CURSOR_BLINK_WAITING) {
            fx->opacity = 1.0f;
            if (out_wake_ms)
                *out_wake_ms = fx->blink_transition_ms;
        } else {
            uint64_t total = fx->blink_phase == CURSOR_BLINK_ON
                ? BLINK_ON_MS : BLINK_OFF_MS;
            float rem = (float)(fx->blink_transition_ms - now_ms) / (float)total;
            rem = SDL_clamp(rem, 0.0f, 1.0f);
            float lin = fx->blink_phase == CURSOR_BLINK_ON ? rem : (1.0f - rem);
            fx->opacity = 0.5f - 0.5f * cosf(CURSOR_PI * lin);
            blink_anim = true;
        }
        fx->should_draw_cursor = fx->opacity > (1.0f / 255.0f);
    } else {
        fx->opacity = (target->basic_lit || corners_anim) ? 1.0f : 0.0f;
        fx->should_draw_cursor = fx->opacity > 0.0f;
    }

    fx->initialized = true;
    fx->was_animating = corners_anim || vfx_anim || blink_anim;
    return fx->was_animating;
}

/* ------------------------------------------------------------------------- */
/* Rendering helpers (AA sprites, convex quads, hollow border, VFX)          */
/* ------------------------------------------------------------------------- */

static SDL_Texture *build_radial_sprite(SDL_Renderer *renderer, bool ring)
{
    SDL_Surface *surf = SDL_CreateSurface(SPRITE_SIZE, SPRITE_SIZE,
                                          SDL_PIXELFORMAT_RGBA32);
    if (!surf)
        return nullptr;

    Uint8 *pixels = (Uint8 *)surf->pixels;
    float half = (float)SPRITE_SIZE * 0.5f;
    /* Neovide stroke_width = 0.2 * height, particle radius = 0.5 * width;
     * inner radius fraction ~ 0.60 produces crisp visible rings. */
    float inner_r = ring ? (half * 0.56f) : 0.0f;

    for (int y = 0; y < SPRITE_SIZE; y++) {
        for (int x = 0; x < SPRITE_SIZE; x++) {
            int hits = 0;
            for (int sy = 0; sy < SPRITE_SAMPLES; sy++) {
                for (int sx = 0; sx < SPRITE_SAMPLES; sx++) {
                    float px = (float)x + ((float)sx + 0.5f) / SPRITE_SAMPLES - half;
                    float py = (float)y + ((float)sy + 0.5f) / SPRITE_SAMPLES - half;
                    float d2 = px * px + py * py;
                    if (d2 <= half * half && (!ring || d2 >= inner_r * inner_r))
                        hits++;
                }
            }
            Uint8 *p = pixels + (size_t)y * (size_t)surf->pitch + (size_t)x * 4u;
            p[0] = 255;
            p[1] = 255;
            p[2] = 255;
            p[3] = (Uint8)((hits * 255) / (SPRITE_SAMPLES * SPRITE_SAMPLES));
        }
    }

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_DestroySurface(surf);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    }
    return tex;
}

static void ensure_sprites(CursorFx *fx, SDL_Renderer *renderer)
{
    if (fx->tex_renderer != renderer) {
        if (fx->tex_renderer) {
            if (fx->disc_tex) SDL_DestroyTexture(fx->disc_tex);
            if (fx->ring_tex) SDL_DestroyTexture(fx->ring_tex);
        }
        fx->disc_tex = nullptr;
        fx->ring_tex = nullptr;
        fx->tex_renderer = renderer;
    }
    if (!fx->disc_tex)
        fx->disc_tex = build_radial_sprite(renderer, false);
    if (!fx->ring_tex)
        fx->ring_tex = build_radial_sprite(renderer, true);
}

/* Compute outward miter vectors at each vertex of clockwise quad p[0..3]. */
static void compute_quad_miters(const SDL_FPoint p[4], SDL_FPoint miters[4])
{
    SDL_FPoint edge_n[4];

    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        float dx = p[j].x - p[i].x;
        float dy = p[j].y - p[i].y;
        float len = hypotf(dx, dy);
        if (len > 1e-4f) {
            edge_n[i].x = dy / len;
            edge_n[i].y = -dx / len;
        } else {
            edge_n[i] = (SDL_FPoint){ 0.0f, 0.0f };
        }
    }
    for (int i = 0; i < 4; i++) {
        int prev = (i + 3) & 3;
        float mx = edge_n[prev].x + edge_n[i].x;
        float my = edge_n[prev].y + edge_n[i].y;
        float mlen = hypotf(mx, my);
        if (mlen > 1e-4f) {
            mx /= mlen;
            my /= mlen;
            float dot = mx * edge_n[i].x + my * edge_n[i].y;
            float scale = dot > 0.35f ? (1.0f / dot) : 1.5f;
            if (scale > 1.5f)
                scale = 1.5f;
            miters[i] = (SDL_FPoint){ mx * scale, my * scale };
        } else {
            miters[i] = edge_n[i];
        }
    }
}

static void draw_cursor_quad(SDL_Renderer *renderer, const SDL_FPoint p[4],
                             SDL_FColor fc, bool feather_aa)
{
    float d02 = hypotf(p[2].x - p[0].x, p[2].y - p[0].y);
    float d13 = hypotf(p[3].x - p[1].x, p[3].y - p[1].y);

    if (!feather_aa) {
        SDL_Vertex verts[4];
        for (int i = 0; i < 4; i++)
            verts[i] = (SDL_Vertex){ .position = p[i], .color = fc };
        int indices[6];
        if (d02 <= d13) {
            indices[0] = 0; indices[1] = 1; indices[2] = 2;
            indices[3] = 0; indices[4] = 2; indices[5] = 3;
        } else {
            indices[0] = 0; indices[1] = 1; indices[2] = 3;
            indices[3] = 1; indices[4] = 2; indices[5] = 3;
        }
        SDL_RenderGeometry(renderer, nullptr, verts, 4, indices, 6);
        return;
    }

    SDL_FPoint miters[4];
    compute_quad_miters(p, miters);

    /* Ensure quad is wide enough for a 0.5px inward feather without inversion. */
    float min_edge = SDL_min(hypotf(p[1].x - p[0].x, p[1].y - p[0].y),
                             hypotf(p[3].x - p[0].x, p[3].y - p[0].y));
    float in_off = min_edge > 2.5f ? 0.5f : 0.0f;
    float out_off = 0.6f;

    SDL_FColor zero_fc = { fc.r, fc.g, fc.b, 0.0f };
    SDL_Vertex verts[8];
    for (int i = 0; i < 4; i++) {
        verts[i] = (SDL_Vertex){
            .position = { p[i].x - miters[i].x * in_off,
                          p[i].y - miters[i].y * in_off },
            .color = fc
        };
        verts[4 + i] = (SDL_Vertex){
            .position = { p[i].x + miters[i].x * out_off,
                          p[i].y + miters[i].y * out_off },
            .color = zero_fc
        };
    }

    int indices[30];
    if (d02 <= d13) {
        indices[0] = 0; indices[1] = 1; indices[2] = 2;
        indices[3] = 0; indices[4] = 2; indices[5] = 3;
    } else {
        indices[0] = 0; indices[1] = 1; indices[2] = 3;
        indices[3] = 1; indices[4] = 2; indices[5] = 3;
    }
    int k = 6;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        indices[k++] = i;
        indices[k++] = j;
        indices[k++] = 4 + j;
        indices[k++] = i;
        indices[k++] = 4 + j;
        indices[k++] = 4 + i;
    }
    SDL_RenderGeometry(renderer, nullptr, verts, 8, indices, 30);
}

static void draw_cursor_outline(SDL_Renderer *renderer, const SDL_FPoint p[4],
                                float thickness, SDL_FColor fc)
{
    SDL_FPoint miters[4];
    compute_quad_miters(p, miters);

    float min_edge = SDL_min(hypotf(p[1].x - p[0].x, p[1].y - p[0].y),
                             hypotf(p[3].x - p[0].x, p[3].y - p[0].y));
    float t = SDL_clamp(thickness, 1.0f, SDL_max(1.0f, min_edge * 0.45f));

    SDL_Vertex verts[8];
    for (int i = 0; i < 4; i++) {
        verts[i] = (SDL_Vertex){ .position = p[i], .color = fc };
        verts[4 + i] = (SDL_Vertex){
            .position = { p[i].x - miters[i].x * t,
                          p[i].y - miters[i].y * t },
            .color = fc
        };
    }

    int indices[24];
    int k = 0;
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) & 3;
        indices[k++] = i;
        indices[k++] = j;
        indices[k++] = 4 + j;
        indices[k++] = i;
        indices[k++] = 4 + j;
        indices[k++] = 4 + i;
    }
    SDL_RenderGeometry(renderer, nullptr, verts, 8, indices, 24);
}

static void draw_stroked_oval_ring(SDL_Renderer *renderer, float cx, float cy,
                                   float radius, float stroke_w, SDL_FColor fc)
{
    if (radius <= 0.5f || stroke_w <= 0.0f)
        return;

    constexpr int SEGS = 32;
    float r_out = radius * 0.5f + stroke_w * 0.5f;
    float r_in  = SDL_max(0.0f, radius * 0.5f - stroke_w * 0.5f);

    SDL_Vertex verts[(SEGS + 1) * 2];
    int indices[SEGS * 6];

    for (int i = 0; i <= SEGS; i++) {
        float ang = ((float)i / (float)SEGS) * (2.0f * CURSOR_PI);
        float cs = cosf(ang);
        float sn = sinf(ang);
        verts[i * 2 + 0] = (SDL_Vertex){
            .position = { cx + cs * r_out, cy + sn * r_out },
            .color = fc
        };
        verts[i * 2 + 1] = (SDL_Vertex){
            .position = { cx + cs * r_in, cy + sn * r_in },
            .color = fc
        };
    }
    for (int i = 0; i < SEGS; i++) {
        int b = i * 2;
        indices[i * 6 + 0] = b + 0;
        indices[i * 6 + 1] = b + 2;
        indices[i * 6 + 2] = b + 1;
        indices[i * 6 + 3] = b + 1;
        indices[i * 6 + 4] = b + 2;
        indices[i * 6 + 5] = b + 3;
    }
    SDL_RenderGeometry(renderer, nullptr, verts, (SEGS + 1) * 2,
                       indices, SEGS * 6);
}

static void draw_vfx(CursorFx *fx, SDL_Renderer *renderer,
                     const Settings *s, const CursorTarget *target)
{
    if (!s->cursor_fx || s->cursor_vfx_mode == 0)
        return;

    ensure_sprites(fx, renderer);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    float vfx_opacity = SDL_clamp(s->cursor_vfx_opacity, 0.0f, 1.0f);

    /* 1. Point highlights (sonicboom, ripple, wireframe). */
    uint8_t hl_mask = s->cursor_vfx_mode &
        (SETTINGS_CURSOR_VFX_SONIC_BOOM |
         SETTINGS_CURSOR_VFX_RIPPLE |
         SETTINGS_CURSOR_VFX_WIREFRAME);
    if (hl_mask != 0 && fx->highlight_t < 1.0f) {
        float alpha = (1.0f - fx->highlight_t * fx->highlight_t) * vfx_opacity;
        if (alpha > (1.0f / 255.0f)) {
            SDL_FColor fc = {
                (float)target->cursor_color.r / 255.0f,
                (float)target->cursor_color.g / 255.0f,
                (float)target->cursor_color.b / 255.0f,
                alpha
            };
            float diam = fx->highlight_t * (3.0f * target->cell_h);
            float hr = diam * 0.5f;
            float stroke_w = SDL_max(1.0f, target->cell_h * 0.2f);

            if ((hl_mask & SETTINGS_CURSOR_VFX_SONIC_BOOM) && diam > 0.5f) {
                if (fx->disc_tex) {
                    SDL_Vertex v[4] = {
                        { { fx->highlight_x - hr, fx->highlight_y - hr }, fc, { 0.0f, 0.0f } },
                        { { fx->highlight_x + hr, fx->highlight_y - hr }, fc, { 1.0f, 0.0f } },
                        { { fx->highlight_x + hr, fx->highlight_y + hr }, fc, { 1.0f, 1.0f } },
                        { { fx->highlight_x - hr, fx->highlight_y + hr }, fc, { 0.0f, 1.0f } },
                    };
                    int idx[6] = { 0, 1, 2, 0, 2, 3 };
                    SDL_RenderGeometry(renderer, fx->disc_tex, v, 4, idx, 6);
                } else {
                    draw_stroked_oval_ring(renderer, fx->highlight_x,
                                           fx->highlight_y, hr, diam, fc);
                }
            }
            if (hl_mask & SETTINGS_CURSOR_VFX_RIPPLE) {
                draw_stroked_oval_ring(renderer, fx->highlight_x,
                                       fx->highlight_y, diam, stroke_w, fc);
            }
            if ((hl_mask & SETTINGS_CURSOR_VFX_WIREFRAME) && diam > 0.5f) {
                SDL_FPoint box[4] = {
                    { fx->highlight_x - hr, fx->highlight_y - hr },
                    { fx->highlight_x + hr, fx->highlight_y - hr },
                    { fx->highlight_x + hr, fx->highlight_y + hr },
                    { fx->highlight_x - hr, fx->highlight_y + hr },
                };
                draw_cursor_outline(renderer, box, stroke_w, fc);
            }
        }
    }

    /* 2. Batched particle trails (railgun, torpedo, pixiedust). */
    if (fx->particle_count <= 0 || s->cursor_vfx_particle_lifetime <= 0.0f)
        return;

    SDL_Vertex ring_verts[CURSOR_FX_MAX_PARTICLES * 4];
    int ring_idx[CURSOR_FX_MAX_PARTICLES * 6];
    int ring_v = 0, ring_i = 0;

    SDL_Vertex dust_verts[CURSOR_FX_MAX_PARTICLES * 4];
    int dust_idx[CURSOR_FX_MAX_PARTICLES * 6];
    int dust_v = 0, dust_i = 0;

    for (int i = 0; i < fx->particle_count; i++) {
        const CursorParticle *p = &fx->particles[i];
        float life = SDL_clamp(p->lifetime / s->cursor_vfx_particle_lifetime,
                               0.0f, 1.0f);
        float alpha = life * vfx_opacity;
        if (alpha <= (1.0f / 255.0f))
            continue;

        SDL_FColor fc = {
            (float)p->r / 255.0f,
            (float)p->g / 255.0f,
            (float)p->b / 255.0f,
            alpha
        };

        if (p->mode == SETTINGS_CURSOR_VFX_PIXIE_DUST) {
            float sz = SDL_max(1.5f, target->cell_w * 0.2f);
            float hs = sz * 0.5f;
            int base = dust_v;
            dust_verts[dust_v++] = (SDL_Vertex){ { p->x - hs, p->y - hs }, fc, { 0, 0 } };
            dust_verts[dust_v++] = (SDL_Vertex){ { p->x + hs, p->y - hs }, fc, { 0, 0 } };
            dust_verts[dust_v++] = (SDL_Vertex){ { p->x + hs, p->y + hs }, fc, { 0, 0 } };
            dust_verts[dust_v++] = (SDL_Vertex){ { p->x - hs, p->y + hs }, fc, { 0, 0 } };
            dust_idx[dust_i++] = base + 0;
            dust_idx[dust_i++] = base + 1;
            dust_idx[dust_i++] = base + 2;
            dust_idx[dust_i++] = base + 0;
            dust_idx[dust_i++] = base + 2;
            dust_idx[dust_i++] = base + 3;
        } else {
            float diam = target->cell_w * 0.5f * life;
            if (diam < 1.0f)
                continue;
            float hr = diam * 0.5f;
            if (fx->ring_tex) {
                int base = ring_v;
                ring_verts[ring_v++] = (SDL_Vertex){ { p->x - hr, p->y - hr }, fc, { 0.0f, 0.0f } };
                ring_verts[ring_v++] = (SDL_Vertex){ { p->x + hr, p->y - hr }, fc, { 1.0f, 0.0f } };
                ring_verts[ring_v++] = (SDL_Vertex){ { p->x + hr, p->y + hr }, fc, { 1.0f, 1.0f } };
                ring_verts[ring_v++] = (SDL_Vertex){ { p->x - hr, p->y + hr }, fc, { 0.0f, 1.0f } };
                ring_idx[ring_i++] = base + 0;
                ring_idx[ring_i++] = base + 1;
                ring_idx[ring_i++] = base + 2;
                ring_idx[ring_i++] = base + 0;
                ring_idx[ring_i++] = base + 2;
                ring_idx[ring_i++] = base + 3;
            } else {
                draw_stroked_oval_ring(renderer, p->x, p->y, diam,
                                       SDL_max(1.0f, diam * 0.22f), fc);
            }
        }
    }

    if (ring_i > 0 && fx->ring_tex)
        SDL_RenderGeometry(renderer, fx->ring_tex, ring_verts, ring_v,
                           ring_idx, ring_i);
    if (dust_i > 0)
        SDL_RenderGeometry(renderer, nullptr, dust_verts, dust_v,
                           dust_idx, dust_i);
}

void cursor_fx_draw(CursorFx *fx, SDL_Renderer *renderer, Glyphs *glyphs,
                    const Settings *settings, const CursorTarget *target)
{
    if (!fx || !renderer || !settings || !target)
        return;

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    if (target->in_viewport && fx->should_draw_cursor && target->visible) {
        SDL_FPoint pts[4];
        bool snap = !fx->corners_animating || !settings->cursor_fx ||
                    !settings->cursor_antialiasing;
        float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;

        for (int i = 0; i < 4; i++) {
            float x = fx->corners[i].cur_x;
            float y = fx->corners[i].cur_y;
            if (snap) {
                x = roundf(x);
                y = roundf(y);
            }
            pts[i] = (SDL_FPoint){ x, y };
            if (x < min_x) min_x = x;
            if (y < min_y) min_y = y;
            if (x > max_x) max_x = x;
            if (y > max_y) max_y = y;
        }

        float alpha = ((float)target->cursor_color.a / 255.0f) * fx->opacity;
        SDL_FColor fc = {
            (float)target->cursor_color.r / 255.0f,
            (float)target->cursor_color.g / 255.0f,
            (float)target->cursor_color.b / 255.0f,
            SDL_clamp(alpha, 0.0f, 1.0f)
        };

        bool hollow = target->style == GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW ||
                      (!target->window_focused &&
                       target->style == GHOSTTY_CURSOR_STYLE_BLOCK);

        if (hollow) {
            float outline_px = settings->cursor_fx
                ? roundf(settings->cursor_unfocused_outline_width * target->cell_h)
                : 1.0f;
            if (outline_px < 1.0f)
                outline_px = 1.0f;
            draw_cursor_outline(renderer, pts, outline_px, fc);
        } else {
            bool feather = fx->corners_animating &&
                           settings->cursor_fx &&
                           settings->cursor_antialiasing;
            draw_cursor_quad(renderer, pts, fc, feather);

            /* Draw inverse glyph clipped to the arriving block polygon AABB. */
            if (glyphs && target->style == GHOSTTY_CURSOR_STYLE_BLOCK &&
                !target->glyph_hidden && target->glyph_utf8 &&
                target->glyph_len > 0) {
                SDL_Rect prev_clip;
                bool had_clip = SDL_RenderClipEnabled(renderer);
                if (had_clip)
                    SDL_GetRenderClipRect(renderer, &prev_clip);

                SDL_Rect poly_box = {
                    (int)floorf(min_x),
                    (int)floorf(min_y),
                    (int)ceilf(max_x) - (int)floorf(min_x),
                    (int)ceilf(max_y) - (int)floorf(min_y)
                };
                SDL_Rect eff_clip = poly_box;
                bool clip_nonempty = poly_box.w > 0 && poly_box.h > 0;
                if (had_clip && clip_nonempty)
                    clip_nonempty = SDL_GetRectIntersection(&prev_clip,
                                                            &poly_box,
                                                            &eff_clip);
                if (clip_nonempty) {
                    SDL_SetRenderClipRect(renderer, &eff_clip);
                    SDL_Color cover = target->text_cover_color;
                    cover.a = (Uint8)roundf((float)cover.a * fx->opacity);
                    glyphs_draw_text(glyphs, target->glyph_utf8,
                                     target->glyph_len, target->x, target->y,
                                     target->glyph_bold, target->glyph_italic,
                                     cover);
                    SDL_SetRenderClipRect(renderer,
                                          had_clip ? &prev_clip : nullptr);
                }
            }
        }
    }

    draw_vfx(fx, renderer, settings, target);
}

static void check_cursor_fx(bool cond, const char *desc, int *failures)
{
    if (!cond) {
        fprintf(stderr, "[FAIL cursor_fx_selftest]: %s\n", desc);
        (*failures)++;
    }
}

int cursor_fx_selftest(void)
{
    int failures = 0;
    Settings settings;
    settings_default(&settings);

    /* 1. Critically-damped spring convergence. */
    {
        CursorSpring sp = { .position = 100.0f, .velocity = 0.0f };
        bool moving = spring_update(&sp, 0.016f, 0.15f);
        check_cursor_fx(moving && sp.position > 0.0f && sp.position < 100.0f,
                        "spring advances smoothly toward target", &failures);
        for (int i = 0; i < 30; i++)
            moving = spring_update(&sp, 0.016f, 0.15f);
        check_cursor_fx(!moving && sp.position == 0.0f && sp.velocity == 0.0f,
                        "spring settles cleanly to zero", &failures);
    }

    /* 2. Initial snap, elastic smear on jump, and scroll compensation. */
    {
        CursorFx fx;
        cursor_fx_init(&fx);

        CursorTarget t = {
            .visible = true,
            .in_viewport = true,
            .window_focused = true,
            .pane_id = 1,
            .x = 20.0f,
            .y = 40.0f,
            .cell_w = 10.0f,
            .cell_h = 20.0f,
            .display_scale = 1.0f,
            .style = GHOSTTY_CURSOR_STYLE_BLOCK,
            .cursor_color = { 136, 192, 208, 255 },
            .text_cover_color = { 20, 22, 28, 255 },
            .blinking = false,
            .basic_lit = true,
        };

        uint64_t ns = 1'000'000'000ULL;
        bool jumped = false;
        uint64_t wake_ms = 0;
        bool anim = cursor_fx_step(&fx, &settings, &t, ns, 1000, &jumped, &wake_ms);
        check_cursor_fx(!anim && !jumped &&
                        fabsf(fx.corners[0].cur_x - 20.0f) < 0.01f &&
                        fabsf(fx.corners[2].cur_x - 30.0f) < 0.01f,
                        "first cursor_fx_step snaps immediately to cell", &failures);

        /* Long jump diagonally: leading corners jump ahead, trailing lag. */
        t.x = 140.0f;
        t.y = 120.0f;
        ns += 16'000'000ULL;
        anim = cursor_fx_step(&fx, &settings, &t, ns, 1016, &jumped, &wake_ms);
        check_cursor_fx(anim && jumped,
                        "diagonal jump starts elastic smear animation", &failures);
        /* STANDARD_CORNERS[2] = (+0.5, +0.5) is most aligned with (+120, +80)
         * so with trail_size=1.0 its anim_len=0 -> already at (150, 140), while
         * STANDARD_CORNERS[0] = (-0.5, -0.5) lags behind near origin. */
        check_cursor_fx(fabsf(fx.corners[2].cur_x - 150.0f) < 0.1f &&
                        fx.corners[0].cur_x < 100.0f,
                        "leading corner leads while trailing corner stretches smear", &failures);

        /* Settle animation completely. */
        for (int i = 0; i < 30; i++) {
            ns += 16'000'000ULL;
            anim = cursor_fx_step(&fx, &settings, &t, ns, 1032 + (uint64_t)i * 16,
                                  &jumped, &wake_ms);
        }
        check_cursor_fx(!anim &&
                        fabsf(fx.corners[0].cur_x - 140.0f) < 0.05f &&
                        fabsf(fx.corners[0].cur_y - 120.0f) < 0.05f,
                        "smear animation settles all 4 corners to target cell", &failures);

        /* Viewport scroll shifts cursor without triggering a smear jump. */
        t.y = 100.0f;
        t.scroll_dy = -20.0f;
        ns += 16'000'000ULL;
        anim = cursor_fx_step(&fx, &settings, &t, ns, 1600, &jumped, &wake_ms);
        check_cursor_fx(!anim && !jumped &&
                        fabsf(fx.corners[0].cur_y - 100.0f) < 0.05f,
                        "scroll_dy shifts stationary cursor without smear", &failures);
        t.scroll_dy = 0.0f;

        /* Insert-mode bar with animate_in_insert_mode = false snaps immediately. */
        settings.cursor_animate_in_insert_mode = false;
        t.style = GHOSTTY_CURSOR_STYLE_BAR;
        t.x = 200.0f;
        ns += 16'000'000ULL;
        anim = cursor_fx_step(&fx, &settings, &t, ns, 1616, &jumped, &wake_ms);
        check_cursor_fx(!anim && fabsf(fx.corners[0].cur_x - 200.0f) < 0.05f,
                        "animate_in_insert_mode=false snaps bar cursor immediately", &failures);
        settings.cursor_animate_in_insert_mode = true;
    }

    /* 3. Smooth blink state machine (wait -> fade out -> fade in -> activity reset). */
    {
        CursorFx fx;
        cursor_fx_init(&fx);
        settings.cursor_smooth_blink = true;

        CursorTarget t = {
            .visible = true, .in_viewport = true, .window_focused = true,
            .pane_id = 1, .x = 10.0f, .y = 10.0f, .cell_w = 10.0f, .cell_h = 20.0f,
            .display_scale = 1.0f, .style = GHOSTTY_CURSOR_STYLE_BLOCK,
            .cursor_color = { 255, 255, 255, 255 },
            .text_cover_color = { 0, 0, 0, 255 },
            .blinking = true, .basic_lit = true,
        };
        uint64_t ns = 2'000'000'000ULL;
        uint64_t wake_ms = 0;
        bool anim = cursor_fx_step(&fx, &settings, &t, ns, 2000, nullptr, &wake_ms);
        check_cursor_fx(!anim && fx.opacity == 1.0f && wake_ms == 2500,
                        "smooth blink starts in 500ms waiting hold with wake scheduled", &failures);

        /* Advance past waiting into BLINK_ON fade-out midpoint. */
        ns += 750'000'000ULL;
        anim = cursor_fx_step(&fx, &settings, &t, ns, 2750, nullptr, &wake_ms);
        check_cursor_fx(anim && fx.opacity > 0.1f && fx.opacity < 0.9f,
                        "smooth blink fades opacity smoothly after wait expires", &failures);

        /* Input activity resets smooth blink back to full opacity waiting state. */
        cursor_fx_note_activity(&fx, 2800);
        ns += 50'000'000ULL;
        anim = cursor_fx_step(&fx, &settings, &t, ns, 2800, nullptr, &wake_ms);
        check_cursor_fx(!anim && fx.opacity == 1.0f && wake_ms == 3300,
                        "activity resets smooth blink immediately to full opacity", &failures);
        settings.cursor_smooth_blink = false;
    }

    /* 4. All 6 VFX modes + software SDL_Renderer polygon/particle rasterization. */
    {
        SDL_Surface *surf = SDL_CreateSurface(160, 80, SDL_PIXELFORMAT_RGBA8888);
        SDL_Renderer *sw = surf ? SDL_CreateSoftwareRenderer(surf) : nullptr;
        check_cursor_fx(sw != nullptr, "create software renderer for cursor_fx", &failures);
        if (sw) {
            CursorFx fx;
            cursor_fx_init(&fx);
            settings.cursor_vfx_mode = SETTINGS_CURSOR_VFX_RAILGUN |
                                       SETTINGS_CURSOR_VFX_TORPEDO |
                                       SETTINGS_CURSOR_VFX_PIXIE_DUST |
                                       SETTINGS_CURSOR_VFX_SONIC_BOOM |
                                       SETTINGS_CURSOR_VFX_RIPPLE |
                                       SETTINGS_CURSOR_VFX_WIREFRAME;
            settings.cursor_vfx_particle_density = 4.0f;

            CursorTarget t = {
                .visible = true, .in_viewport = true, .window_focused = true,
                .pane_id = 1, .x = 12.0f, .y = 20.0f, .cell_w = 10.0f, .cell_h = 20.0f,
                .display_scale = 1.0f, .style = GHOSTTY_CURSOR_STYLE_BLOCK,
                .cursor_color = { 255, 120, 60, 255 },
                .text_cover_color = { 16, 16, 20, 255 },
                .blinking = false, .basic_lit = true,
            };
            uint64_t ns = 5'000'000'000ULL;
            (void)cursor_fx_step(&fx, &settings, &t, ns, 5000, nullptr, nullptr);

            t.x = 112.0f;
            t.y = 40.0f;
            ns += 16'000'000ULL;
            bool anim = cursor_fx_step(&fx, &settings, &t, ns, 5016, nullptr, nullptr);
            check_cursor_fx(anim && fx.particle_count > 0 && fx.highlight_t < 1.0f,
                            "jump spawns trail particles and activates point highlights", &failures);

            SDL_SetRenderDrawColor(sw, 0, 0, 0, 255);
            SDL_RenderClear(sw);
            cursor_fx_draw(&fx, sw, nullptr, &settings, &t);

            /* Also exercise unfocused hollow outline rendering. */
            t.window_focused = false;
            cursor_fx_draw(&fx, sw, nullptr, &settings, &t);
            SDL_RenderPresent(sw);

            const uint32_t *px = (const uint32_t *)surf->pixels;
            int lit_pixels = 0;
            int total = (surf->pitch / 4) * surf->h;
            for (int i = 0; i < total; i++) {
                if ((px[i] & 0xFFFFFF00u) != 0)
                    lit_pixels++;
            }
            check_cursor_fx(lit_pixels > 20,
                            "software renderer draws non-empty cursor polygon and VFX", &failures);

            /* Step past particle & highlight lifetimes; verify pool empties. */
            t.window_focused = true;
            for (int i = 0; i < 60; i++) {
                ns += 20'000'000ULL;
                anim = cursor_fx_step(&fx, &settings, &t, ns,
                                      5036 + (uint64_t)i * 20, nullptr, nullptr);
            }
            check_cursor_fx(!anim && fx.particle_count == 0 && fx.highlight_t >= 1.0f,
                            "particles and highlights expire cleanly to idle", &failures);

            cursor_fx_free(&fx);
            SDL_DestroyRenderer(sw);
        }
        if (surf)
            SDL_DestroySurface(surf);
    }

    return failures;
}
