#define TERMICA_UI_NEEDS_CLAY
#include "ui_render.h"
#include "ui_internal.h"
#include "app.h"
#include "glass.h"
#include "glyph.h"
#include "window.h"

#include <math.h>
#include <stddef.h>

enum {
    UI_CLIP_STACK_MAX = 16,
    UI_SURFACE_MAGIC  = 0x54554953u, /* 'TUIS' */
};

static SDL_Color from_clay_color(Clay_Color c)
{
    return (SDL_Color){
        .r = (Uint8)SDL_clamp((int)(c.r + 0.5f), 0, 255),
        .g = (Uint8)SDL_clamp((int)(c.g + 0.5f), 0, 255),
        .b = (Uint8)SDL_clamp((int)(c.b + 0.5f), 0, 255),
        .a = (Uint8)SDL_clamp((int)(c.a + 0.5f), 0, 255),
    };
}

static SDL_Rect intersect_rects(SDL_Rect a, SDL_Rect b)
{
    int x1 = SDL_max(a.x, b.x);
    int y1 = SDL_max(a.y, b.y);
    int x2 = SDL_min(a.x + a.w, b.x + b.w);
    int y2 = SDL_min(a.y + a.h, b.y + b.h);
    if (x2 <= x1 || y2 <= y1)
        return (SDL_Rect){ x1, y1, 0, 0 };
    return (SDL_Rect){ x1, y1, x2 - x1, y2 - y1 };
}

static void draw_filled_rounded_rect(SDL_Renderer *renderer,
                                     float x, float y, float w, float h,
                                     float r, SDL_Color c)
{
    if (w <= 0.0f || h <= 0.0f || c.a == 0)
        return;

    float max_r = 0.5f * SDL_min(w, h);
    if (r > max_r)
        r = max_r;
    if (r < 1.5f) {
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
        SDL_FRect fr = { x, y, w, h };
        SDL_RenderFillRect(renderer, &fr);
        return;
    }

    /* Core cross rects + 4 rounded corner fans rendered via SDL_RenderGeometry. */
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
    SDL_FRect body[3] = {
        { x + r, y, w - 2.0f * r, h },
        { x, y + r, r, h - 2.0f * r },
        { x + w - r, y + r, r, h - 2.0f * r },
    };
    SDL_RenderFillRects(renderer, body, 3);

    enum { SEG = 6 };
    SDL_FColor fc = { c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
    SDL_Vertex verts[4 * (SEG + 2)];
    int indices[4 * SEG * 3];
    const float cx[4] = { x + r, x + w - r, x + w - r, x + r };
    const float cy[4] = { y + r, y + r, y + h - r, y + h - r };
    const float a0[4] = { 3.14159265f, 4.71238898f, 0.0f, 1.57079633f };

    int vi = 0;
    int ii = 0;
    for (int corner = 0; corner < 4; corner++) {
        int center_idx = vi++;
        verts[center_idx] = (SDL_Vertex){
            .position = { cx[corner], cy[corner] },
            .color = fc,
        };
        for (int s = 0; s <= SEG; s++) {
            float ang = a0[corner] + (1.57079633f * (float)s) / (float)SEG;
            verts[vi++] = (SDL_Vertex){
                .position = { cx[corner] + cosf(ang) * r, cy[corner] + sinf(ang) * r },
                .color = fc,
            };
        }
        for (int s = 0; s < SEG; s++) {
            indices[ii++] = center_idx;
            indices[ii++] = center_idx + 1 + s;
            indices[ii++] = center_idx + 2 + s;
        }
    }
    SDL_RenderGeometry(renderer, NULL, verts, vi, indices, ii);
}

static void draw_border_command(SDL_Renderer *renderer,
                                SDL_FRect box,
                                const Clay_BorderRenderData *b)
{
    SDL_Color c = from_clay_color(b->color);
    if (c.a == 0)
        return;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);

    if (b->width.top > 0) {
        SDL_FRect r = { box.x, box.y, box.w, (float)b->width.top };
        SDL_RenderFillRect(renderer, &r);
    }
    if (b->width.bottom > 0) {
        float t = (float)b->width.bottom;
        SDL_FRect r = { box.x, box.y + box.h - t, box.w, t };
        SDL_RenderFillRect(renderer, &r);
    }
    if (b->width.left > 0) {
        SDL_FRect r = { box.x, box.y, (float)b->width.left, box.h };
        SDL_RenderFillRect(renderer, &r);
    }
    if (b->width.right > 0) {
        float t = (float)b->width.right;
        SDL_FRect r = { box.x + box.w - t, box.y, t, box.h };
        SDL_RenderFillRect(renderer, &r);
    }
}

static void draw_text_command(App *app,
                              SDL_FRect box,
                              const Clay_TextRenderData *tr)
{
    if (!app || !tr->stringContents.chars || tr->stringContents.length <= 0)
        return;

    bool use_primary = (tr->fontId & 1u) != 0;
    bool bold = (tr->fontId & 2u) != 0;
    bool italic = (tr->fontId & 4u) != 0;
    Glyphs *g = (use_primary || !app->statusbar_glyphs.regular)
                    ? &app->glyphs
                    : &app->statusbar_glyphs;
    if (g->cell_width <= 0 || g->cell_height <= 0)
        return;

    SDL_Color fg = from_clay_color(tr->textColor);
    const char *p = tr->stringContents.chars;
    size_t rem = (size_t)tr->stringContents.length;
    float x = box.x;
    float y = box.y;
    float cw = (float)g->cell_width;
    float letter = (float)tr->letterSpacing;

    while (rem > 0) {
        char utf8[8];
        Uint32 cp = SDL_StepUTF8(&p, &rem);
        if (cp == '\n') {
            x = box.x;
            y += (float)g->cell_height;
            continue;
        }
        char *end = SDL_UCS4ToUTF8(cp, utf8);
        *end = '\0';
        glyphs_draw_text(g, utf8, (size_t)(end - utf8), x, y, bold, italic, fg);
        x += cw + letter;
    }
}

void ui_render_frame(App *app, UiLayoutState *state, SDL_Renderer *renderer)
{
    if (!app || !state || !renderer)
        return;

    Clay_RenderCommandArray cmds = ui_layout_render_commands(state);
    if (cmds.length <= 0 || !cmds.internalArray)
        return;

    SDL_Rect clip_stack[UI_CLIP_STACK_MAX];
    int clip_depth = 0;

    bool light_bg = ((int)app->settings.colors.background.r +
                     (int)app->settings.colors.background.g +
                     (int)app->settings.colors.background.b) > 384;
    bool glass_mode = app->window != NULL && window_backdrop_is_glass(app->backdrop);

    for (int32_t i = 0; i < cmds.length; i++) {
        Clay_RenderCommand *cmd = Clay_RenderCommandArray_Get(&cmds, i);
        if (!cmd)
            continue;

        SDL_FRect box = {
            cmd->boundingBox.x,
            cmd->boundingBox.y,
            cmd->boundingBox.width,
            cmd->boundingBox.height,
        };

        switch (cmd->commandType) {
        case CLAY_RENDER_COMMAND_TYPE_RECTANGLE: {
            SDL_Color fill = from_clay_color(cmd->renderData.rectangle.backgroundColor);
            float rad = cmd->renderData.rectangle.cornerRadius.topLeft;
            const UiSurfaceTag *tag = (const UiSurfaceTag *)cmd->userData;
            if (tag && tag->magic == UI_SURFACE_MAGIC && tag->glass && glass_mode) {
                glass_draw_capsule(&app->glass, renderer,
                                   box.x, box.y, box.w, box.h,
                                   rad, fill, light_bg, 0.85f);
            } else {
                draw_filled_rounded_rect(renderer, box.x, box.y, box.w, box.h, rad, fill);
            }
            break;
        }
        case CLAY_RENDER_COMMAND_TYPE_BORDER:
            draw_border_command(renderer, box, &cmd->renderData.border);
            break;

        case CLAY_RENDER_COMMAND_TYPE_TEXT:
            draw_text_command(app, box, &cmd->renderData.text);
            break;

        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START: {
            SDL_Rect r = {
                (int)box.x,
                (int)box.y,
                SDL_max(0, (int)(box.w + 0.5f)),
                SDL_max(0, (int)(box.h + 0.5f)),
            };
            if (clip_depth > 0)
                r = intersect_rects(clip_stack[clip_depth - 1], r);
            if (clip_depth < UI_CLIP_STACK_MAX)
                clip_stack[clip_depth++] = r;
            SDL_SetRenderClipRect(renderer, &r);
            break;
        }
        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:
            if (clip_depth > 0)
                clip_depth--;
            SDL_SetRenderClipRect(renderer, clip_depth > 0 ? &clip_stack[clip_depth - 1] : NULL);
            break;

        case CLAY_RENDER_COMMAND_TYPE_NONE:
        case CLAY_RENDER_COMMAND_TYPE_IMAGE:
        case CLAY_RENDER_COMMAND_TYPE_CUSTOM:
        default:
            break;
        }
    }

    if (clip_depth > 0)
        SDL_SetRenderClipRect(renderer, NULL);
}
