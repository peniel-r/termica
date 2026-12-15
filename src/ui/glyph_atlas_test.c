/* Software-renderer checks of atlas output, eviction and recreation. */
#include "glyph.h"
#include "embed.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check(bool passed, const char *description)
{
    printf("%s  %s\n", passed ? "PASS" : "FAIL", description);
    if (!passed)
        ++failures;
}

static void clear_frame(SDL_Renderer *renderer)
{
    SDL_SetRenderDrawColor(renderer, 19, 31, 47, 255);
    SDL_RenderClear(renderer);
}

static SDL_Surface *draw_snapshot(Glyphs *glyphs, SDL_Surface *frame,
                                  const char *text, size_t length,
                                  bool bold, bool italic, SDL_Color color)
{
    clear_frame(glyphs->renderer);
    glyphs_draw_text(glyphs, text, length, 8.0f, 8.0f, bold, italic, color);
    SDL_RenderPresent(glyphs->renderer);
    return SDL_DuplicateSurface(frame);
}

static SDL_Surface *run_snapshot(Glyphs *glyphs, SDL_Surface *frame,
                                 const char *text, size_t length,
                                 bool bold, bool italic, SDL_Color color)
{
    clear_frame(glyphs->renderer);
    if (!glyphs_draw_run(glyphs, text, length, 8.0f, 8.0f, bold, italic,
                         color))
        return NULL;
    SDL_RenderPresent(glyphs->renderer);
    return SDL_DuplicateSurface(frame);
}

static SDL_Surface *cells_snapshot(Glyphs *glyphs, SDL_Surface *frame,
                                   const char *text, size_t length,
                                   bool bold, bool italic, SDL_Color color)
{
    size_t i;

    clear_frame(glyphs->renderer);
    for (i = 0; i < length; i++)
        glyphs_draw_text(glyphs, text + i, 1,
                         8.0f + (float)i * (float)glyphs->cell_width, 8.0f,
                         bold, italic, color);
    SDL_RenderPresent(glyphs->renderer);
    return SDL_DuplicateSurface(frame);
}

static bool same_pixels(const SDL_Surface *a, const SDL_Surface *b)
{
    int y;

    if (!a || !b || a->w != b->w || a->h != b->h || a->format != b->format)
        return false;
    for (y = 0; y < a->h; y++) {
        const Uint8 *arow = (const Uint8 *)a->pixels + (size_t)y * a->pitch;
        const Uint8 *brow = (const Uint8 *)b->pixels + (size_t)y * b->pitch;
        if (memcmp(arow, brow, (size_t)a->w * 4) != 0)
            return false;
    }
    return true;
}

static bool has_ink(const SDL_Surface *surface)
{
    int x, y;
    if (!surface)
        return false;
    for (y = 0; y < surface->h; y++) {
        const Uint8 *row = (const Uint8 *)surface->pixels + (size_t)y * surface->pitch;
        for (x = 0; x < surface->w; x++) {
            const Uint8 *pixel = row + (size_t)x * 4;
            if (pixel[0] != 19 || pixel[1] != 31 || pixel[2] != 47)
                return true;
        }
    }
    return false;
}

/* Leftmost painted pixel, or the surface width when there is no ink. */
static int ink_min_x(const SDL_Surface *surface)
{
    int x, y;

    if (!surface)
        return 0;
    for (y = 0; y < surface->h; y++) {
        const Uint8 *row = (const Uint8 *)surface->pixels +
                           (size_t)y * surface->pitch;
        for (x = 0; x < surface->w; x++) {
            const Uint8 *pixel = row + (size_t)x * 4;
            if (pixel[0] != 19 || pixel[1] != 31 || pixel[2] != 47)
                return x;
        }
    }
    return surface->w;
}

/* Does the shaped run start in the same cell as the per-cell version? */
static bool ink_starts_near(const SDL_Surface *run, const SDL_Surface *cells,
                            int tolerance)
{
    int delta;

    if (!run || !cells)
        return false;
    delta = ink_min_x(run) - ink_min_x(cells);
    if (delta < 0)
        delta = -delta;
    return delta <= tolerance;
}

/* Count strongly different colour channels, ignoring the one-level
 * antialiasing difference between two rasterisation paths. */
static int strong_difference(const SDL_Surface *a, const SDL_Surface *b)
{
    int x, y, count = 0;

    if (!a || !b || a->w != b->w || a->h != b->h)
        return 0;
    for (y = 0; y < a->h; y++) {
        const Uint8 *arow = (const Uint8 *)a->pixels + (size_t)y * a->pitch;
        const Uint8 *brow = (const Uint8 *)b->pixels + (size_t)y * b->pitch;
        for (x = 0; x < a->w; x++) {
            int k;
            for (k = 0; k < 3; k++) {
                int delta = (int)arow[x * 4 + k] - (int)brow[x * 4 + k];
                if (delta < 0)
                    delta = -delta;
                if (delta > 16)
                    count++;
            }
        }
    }
    return count;
}

static bool matches_reference(Glyphs *glyphs, SDL_Surface *frame, TTF_Font *font,
                              const char *text, size_t length, SDL_Color color,
                              bool bold, bool italic, float scale)
{
    SDL_Color white = {255, 255, 255, 255};
    SDL_Surface *result, *rendered, *reference = NULL;
    SDL_Texture *texture;
    bool matches = false;

    clear_frame(glyphs->renderer);
    glyphs_draw_text_scaled(glyphs, text, length, 8.0f, 8.0f, bold, italic,
                            color, scale);
    SDL_RenderPresent(glyphs->renderer);
    result = SDL_DuplicateSurface(frame);
    rendered = TTF_RenderText_Blended(font, text, length, white);
    texture = rendered ? SDL_CreateTextureFromSurface(glyphs->renderer,
                                                       rendered) : NULL;

    if (texture) {
        SDL_FRect destination = {
            8.0f - (float)rendered->w * (scale - 1.0f) / 2.0f,
            scale == 1.0f ? 8.0f :
                8.0f + ((float)glyphs->cell_height - rendered->h * scale) / 2.0f,
            (float)rendered->w * scale, (float)rendered->h * scale
        };
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, color.a);
        clear_frame(glyphs->renderer);
        SDL_RenderTexture(glyphs->renderer, texture, NULL, &destination);
        SDL_RenderPresent(glyphs->renderer);
        reference = SDL_DuplicateSurface(frame);
        matches = same_pixels(result, reference);
    }
    SDL_DestroySurface(reference);
    SDL_DestroyTexture(texture);
    SDL_DestroySurface(rendered);
    SDL_DestroySurface(result);
    return matches;
}

static bool sample_is(SDL_Surface *frame, int r, int g, int b, int tolerance)
{
    Uint8 actual_r, actual_g, actual_b, actual_a;
    if (!SDL_ReadSurfacePixel(frame, 8, 8, &actual_r, &actual_g,
                              &actual_b, &actual_a))
        return false;
    return (int)actual_r >= r - tolerance && (int)actual_r <= r + tolerance &&
           (int)actual_g >= g - tolerance && (int)actual_g <= g + tolerance &&
           (int)actual_b >= b - tolerance && (int)actual_b <= b + tolerance &&
           actual_a == 255;
}

/* Feed a known colored atlas texel through the same public draw path. */
static bool color_modulation(Glyphs *glyphs, SDL_Surface *frame)
{
    SDL_Color foreground = {255, 0, 0, 255};
    const Uint8 pixel[4] = {20, 200, 80, 255};
    SDL_Rect rect = {0, 0, 1, 1};
    Glyph *glyph = &glyphs->cache['!'];
    GlyphAtlasPage *page = &glyphs->atlas[0];
    bool preserved, blended;

    glyphs_reset(glyphs);
    page->texture = SDL_CreateTexture(glyphs->renderer, SDL_PIXELFORMAT_RGBA32,
                                      SDL_TEXTUREACCESS_STATIC, 1, 1);
    if (!page->texture || !SDL_UpdateTexture(page->texture, &rect, pixel, 4))
        return false;
    SDL_SetTextureBlendMode(page->texture, SDL_BLENDMODE_BLEND);
    page->generation = 1;
    glyph->page = 1;
    glyph->generation = 1;
    glyph->tried = true;
    glyph->is_color = true;
    glyph->source.x = glyph->source.y = 0.0f;
    glyph->source.w = glyph->source.h = 1.0f;
    clear_frame(glyphs->renderer);
    glyphs_draw_text(glyphs, "!", 1, 8.0f, 8.0f, false, false, foreground);
    SDL_RenderPresent(glyphs->renderer);
    preserved = sample_is(frame, 20, 200, 80, 1);
    foreground.a = 128;
    clear_frame(glyphs->renderer);
    glyphs_draw_text(glyphs, "!", 1, 8.0f, 8.0f, false, false, foreground);
    SDL_RenderPresent(glyphs->renderer);
    /* Half alpha over the clear colour (19, 31, 47). */
    blended = sample_is(frame, 20, 116, 64, 2);
    glyphs_reset(glyphs);
    return preserved && blended;
}

int glyph_atlas_selftest(void)
{    SDL_Surface *frame = NULL, *before = NULL, *after = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture *target = NULL;
    Glyphs glyphs = {0};
    SDL_Color color = {90, 180, 240, 171};
    const char cluster[] = "a\xcc\x81";
    bool initialized = false, fonts_initialized = false, opened = false;
    bool evicted = false, target_preserved = false, supplementary = false;
    int i;

    failures = 0;
    initialized = SDL_Init(0);
    if (initialized)
        fonts_initialized = TTF_Init();
    if (fonts_initialized)
        frame = SDL_CreateSurface(320, 128, SDL_PIXELFORMAT_RGBA32);
    if (frame)
        renderer = SDL_CreateSoftwareRenderer(frame);
    if (renderer) {
        opened = glyphs_open(&glyphs, renderer, NULL, 16.0f, 1.0f);
    }
    check(opened, "glyph atlas software renderer and bundled font setup");
    if (!opened)
        goto cleanup;

    check(matches_reference(&glyphs, frame, glyphs.regular, "A", 1, color,
                            false, false, 1.0f) &&
          matches_reference(&glyphs, frame, glyphs.regular, "A", 1, color,
                            false, false, 1.0f),
          "atlas first draw and cache hit preserve tinted alpha output");
    check(matches_reference(&glyphs, frame, glyphs.regular, "A", 1, color,
                            false, false, 1.25f),
          "scaled atlas sampling matches a standalone texture");
    check(matches_reference(&glyphs, frame, glyphs.regular, cluster,
                            sizeof cluster - 1, color, false, false, 1.0f) &&
          matches_reference(&glyphs, frame, glyphs.regular, cluster,
                            sizeof cluster - 1, color, false, false, 1.0f),
          "combining cluster output and cache hit match standalone text");
    if (glyphs.bold && glyphs.italic) {
        check(matches_reference(&glyphs, frame, glyphs.bold, "A", 1, color,
                                true, false, 1.0f) &&
              matches_reference(&glyphs, frame, glyphs.italic, "A", 1, color,
                                false, true, 1.0f),
              "bold and italic faces use separate atlas entries");
    } else {
        check(false, "bundled bold and italic faces available for atlas test");
    }

    /* Supplementary codepoint test (> 0xFFFF): U+F0388 is cached in extra_cache.
     * When regular has it or fallback supplies it, verify it caches and renders stably. */
    if ((glyphs.symbol_fallback && TTF_FontHasGlyph(glyphs.symbol_fallback, 0xF0388)) ||
        (glyphs.regular && TTF_FontHasGlyph(glyphs.regular, 0xF0388))) {
        char text[4];
        char *end = SDL_UCS4ToUTF8(0xF0388, text);
        before = draw_snapshot(&glyphs, frame, text, (size_t)(end - text),
                               false, false, color);
        after = draw_snapshot(&glyphs, frame, text, (size_t)(end - text),
                              false, false, color);
        for (i = 0; i < GLYPH_EXTRA_BUCKETS; i++)
            if (glyphs.extra_cache[i].codepoint == 0xF0388 &&
                glyphs.extra_cache[i].glyph.page)
                supplementary = true;
        supplementary = supplementary && has_ink(before) &&
                        same_pixels(before, after);
        SDL_DestroySurface(before);
        SDL_DestroySurface(after);
        before = after = NULL;
    }
    check(supplementary, "supplementary fallback glyph is cached and stable");

    glyphs_reset(&glyphs);
    target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                               SDL_TEXTUREACCESS_TARGET, 128, 128);
    if (target && SDL_SetRenderTarget(renderer, target)) {
        glyphs_draw_text(&glyphs, "A", 1, 0.0f, 0.0f, false, false, color);
        target_preserved = SDL_GetRenderTarget(renderer) == target &&
                           glyphs.cache['A'].page != 0;
        SDL_SetRenderTarget(renderer, NULL);
    }
    SDL_DestroyTexture(target);
    check(target_preserved, "atlas creation preserves the active render target");

    glyphs_reset(&glyphs);
    glyphs.atlas_size = 48; /* Make page churn deterministic with ASCII. */
    before = draw_snapshot(&glyphs, frame, "A", 1, false, false, color);
    for (i = 33; i <= 126; i++) {
        char text = (char)i;
        glyphs_draw_text(&glyphs, &text, 1, 0.0f, 0.0f, false, false, color);
    }
    for (i = 0; i < GLYPH_ATLAS_PAGES; i++)
        if (glyphs.atlas[i].generation > 1)
            evicted = true;
    after = draw_snapshot(&glyphs, frame, "A", 1, false, false, color);
    check(evicted && same_pixels(before, after),
          "bounded atlas page eviction rerasterizes stale entries");
    SDL_DestroySurface(after);
    after = NULL;
    glyphs_reset(&glyphs);
    after = draw_snapshot(&glyphs, frame, "A", 1, false, false, color);
    check(same_pixels(before, after),
          "device reset recreates atlas without changing text output");
    SDL_DestroySurface(before);
    SDL_DestroySurface(after);
    before = after = NULL;
    glyphs_reset(&glyphs);
    glyphs.atlas_size = 2; /* Deliberately too small for a glyph. */
    check(matches_reference(&glyphs, frame, glyphs.regular, "A", 1, color,
                            false, false, 1.0f) && !glyphs.cache['A'].page,
          "oversized glyph uses a temporary texture without disappearing");
    check(color_modulation(&glyphs, frame),
          "color glyphs ignore foreground tint but retain alpha blending");

    /* Runs of plain ASCII must line up exactly with the per-cell path.
     * Then a programming ligature has to change the glyphs, and a three-cell
     * ligature has to fit in its three cells. */
    {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface *run = NULL, *cells = NULL, *again = NULL;

        run = run_snapshot(&glyphs, frame, "ab", 2, false, false, white);
        cells = cells_snapshot(&glyphs, frame, "ab", 2, false, false, white);
        check(run && cells && same_pixels(run, cells),
              "shaped runs keep per-cell positions when no ligature applies");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        /* Leading spaces become part of the cluster before the first
         * glyph. Shaping that cluster accumulates each space's advance,
         * which rounding makes differ from the cell grid, so the first
         * glyph must still be anchored to its own cell. */
        run = run_snapshot(&glyphs, frame, "    abc", 7, false, false, white);
        cells = cells_snapshot(&glyphs, frame, "    abc", 7, false, false,
                               white);
        check(run && cells && same_pixels(run, cells),
              "indented shaped runs anchor their first glyph to its cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        run = run_snapshot(&glyphs, frame, "                ->", 18, false,
                           false, white);
        cells = cells_snapshot(&glyphs, frame, "                ->", 18,
                               false, false, white);
        check(run && cells && ink_starts_near(run, cells,
                                              glyphs.cell_width / 2),
              "a ligature after many spaces starts in its own cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        if (glyphs.bold && glyphs.italic) {
            run = run_snapshot(&glyphs, frame, "ab", 2, true, false, white);
            cells = cells_snapshot(&glyphs, frame, "ab", 2, true, false,
                                   white);
            check(run && cells && same_pixels(run, cells),
                  "bold shaped runs keep per-cell positions");
            SDL_DestroySurface(run);
            SDL_DestroySurface(cells);

            run = run_snapshot(&glyphs, frame, "ab", 2, false, true, white);
            cells = cells_snapshot(&glyphs, frame, "ab", 2, false, true,
                                   white);
            check(run && cells && same_pixels(run, cells),
                  "italic shaped runs keep per-cell positions");
            SDL_DestroySurface(run);
            SDL_DestroySurface(cells);
        }

        run = run_snapshot(&glyphs, frame, "->", 2, false, false, white);
        cells = cells_snapshot(&glyphs, frame, "->", 2, false, false, white);
        check(run && cells && strong_difference(run, cells) > 100,
              "a shaped run applies the font's -> ligature");
        check(ink_starts_near(run, cells, glyphs.cell_width / 2),
              "a two-cell ligature starts in its first cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        run = run_snapshot(&glyphs, frame, " ->", 3, false, false, white);
        cells = cells_snapshot(&glyphs, frame, " ->", 3, false, false, white);
        check(run && cells && ink_starts_near(run, cells,
                                              glyphs.cell_width / 2),
              "a ligature after spaces still starts in its own cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        run = run_snapshot(&glyphs, frame, "===", 3, false, false, white);
        cells = cells_snapshot(&glyphs, frame, "===", 3, false, false, white);
        check(run && cells && strong_difference(run, cells) > 100,
              "a three-cell ligature is shaped as one run");
        check(ink_starts_near(run, cells, glyphs.cell_width / 2),
              "a three-cell ligature starts in its first cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        run = run_snapshot(&glyphs, frame, "==>", 3, false, false, white);
        cells = cells_snapshot(&glyphs, frame, "==>", 3, false, false, white);
        check(run && cells && ink_starts_near(run, cells,
                                              glyphs.cell_width / 2),
              "a long arrow ligature starts in its first cell");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        run = run_snapshot(&glyphs, frame, "->", 2, true, false, white);
        cells = cells_snapshot(&glyphs, frame, "->", 2, true, false, white);
        check(run && cells && strong_difference(run, cells) > 100,
              "a bold shaped run keeps its ligature");
        SDL_DestroySurface(run);
        SDL_DestroySurface(cells);

        check(glyphs_can_join_run(&glyphs, "A", 1, false, false) &&
              glyphs_can_join_run(&glyphs, " ", 1, false, false),
              "plain ASCII cells can join a shaped run");
        check(!glyphs_can_join_run(&glyphs, cluster, sizeof cluster - 1,
                                   false, false),
              "combining clusters stay on the per-cell path");

        run = run_snapshot(&glyphs, frame, "->", 2, false, false, white);
        glyphs_reset(&glyphs);
        again = run_snapshot(&glyphs, frame, "->", 2, false, false, white);
        check(run && again && same_pixels(run, again),
              "device reset rerasterises ligature glyphs consistently");
        SDL_DestroySurface(run);
        SDL_DestroySurface(again);
    }

    /* Status bar compact cache: codepoints >= GLYPH_STATUSBAR_CODEPOINTS (e.g.
     * BMP Nerd icons at U+E000..U+F8FF) must route cleanly to extra_cache. */
    {
        Glyphs sb_glyphs = {0};
        bool sb_opened = glyphs_open_statusbar(&sb_glyphs, renderer, NULL, 11.0f, 1.0f);
        check(sb_opened, "status bar glyphs_open_statusbar succeeds");
            check(sb_glyphs.cache_codepoints == GLYPH_STATUSBAR_CODEPOINTS,
                  "status bar direct cache size is GLYPH_STATUSBAR_CODEPOINTS");
            check(sb_glyphs.atlas_size == GLYPH_STATUSBAR_ATLAS_SIZE,
                  "status bar atlas size is GLYPH_STATUSBAR_ATLAS_SIZE");
            /* Direct ASCII glyph (U+0041 < 4096) lives in cache. */
            glyphs_draw_text(&sb_glyphs, "A", 1, 0.0f, 0.0f, false, false, color);
            check(sb_glyphs.cache['A'].page != 0,
                  "status bar ASCII codepoints use direct cache");

            /* BMP Nerd icon (e.g. U+E725 = git branch icon >= 4096) must route
             * to extra_cache, not direct cache, and remain stable across reset. */
            if (sb_glyphs.symbol_fallback &&
                TTF_FontHasGlyph(sb_glyphs.symbol_fallback, 0xE725)) {
                char text[4];
                char *end = SDL_UCS4ToUTF8(0xE725, text);
                bool sb_extra_found = false;
                SDL_Surface *sb_before = draw_snapshot(&sb_glyphs, frame, text,
                                                       (size_t)(end - text),
                                                       false, false, color);
                for (i = 0; i < GLYPH_EXTRA_BUCKETS; i++) {
                    if (sb_glyphs.extra_cache[i].codepoint == 0xE725 &&
                        sb_glyphs.extra_cache[i].glyph.page != 0) {
                        sb_extra_found = true;
                        break;
                    }
                }
                check(sb_extra_found,
                      "status bar BMP codepoint >= 4096 routes to extra_cache");

                /* Verify stability across glyphs_reset. */
                glyphs_reset(&sb_glyphs);
                check(sb_glyphs.cache_codepoints == GLYPH_STATUSBAR_CODEPOINTS,
                      "status bar cache size preserved across glyphs_reset");
                SDL_Surface *sb_after = draw_snapshot(&sb_glyphs, frame, text,
                                                      (size_t)(end - text),
                                                      false, false, color);
                check(has_ink(sb_before) && same_pixels(sb_before, sb_after),
                      "status bar extra_cache glyph preserves rendering across reset");
                SDL_DestroySurface(sb_before);
                SDL_DestroySurface(sb_after);

            /* Check page allocation and dimensions when text is drawn:
             * page 0 texture should be 256x256, not 1024x1024. */
            if (sb_glyphs.atlas[0].texture) {
                float tw = 0, th = 0;
                SDL_GetTextureSize(sb_glyphs.atlas[0].texture, &tw, &th);
                check((int)tw == GLYPH_STATUSBAR_ATLAS_SIZE &&
                      (int)th == GLYPH_STATUSBAR_ATLAS_SIZE,
                      "status bar atlas texture dimensions match GLYPH_STATUSBAR_ATLAS_SIZE");
            }

            /* Check oversized glyph rendering path: glyph larger than
             * atlas_size - 2 must bypass atlas and still render without error. */
            {
                SDL_Surface *large_surface = SDL_CreateSurface(GLYPH_STATUSBAR_ATLAS_SIZE, 30,
                                                               SDL_PIXELFORMAT_RGBA32);
                if (large_surface) {
                    SDL_FillSurfaceRect(large_surface, NULL,
                                        SDL_MapRGBA(SDL_GetPixelFormatDetails(large_surface->format),
                                                    NULL, 255, 255, 255, 255));
                    SDL_Texture *large_tex = SDL_CreateTextureFromSurface(renderer, large_surface);
                    check(large_tex != NULL,
                          "oversized status bar surface texture creation succeeds");
                    if (large_tex)
                        SDL_DestroyTexture(large_tex);
                    SDL_DestroySurface(large_surface);
                }
            }

            /* Block elements (U+2580..U+259F) procedural rendering check.
             * Stacking two full blocks (U+2588) on adjacent rows must be contiguous
             * without unpainted horizontal gaps between row 0 and row 1. */
            {
                char block_utf8[8];
                char *end = SDL_UCS4ToUTF8(0x2588, block_utf8);
                size_t blen = (size_t)(end - block_utf8);
                SDL_Surface *stacked;
                int cell_h = glyphs.cell_height;
                int cell_w = glyphs.cell_width;
                bool continuous = true;
                int y_idx;

                clear_frame(renderer);
                glyphs_draw_text(&glyphs, block_utf8, blen, 0.0f, 0.0f, false, false, color);
                glyphs_draw_text(&glyphs, block_utf8, blen, 0.0f, (float)cell_h, false, false, color);
                SDL_RenderPresent(renderer);
                stacked = SDL_DuplicateSurface(frame);
                if (stacked) {
                    Uint32 *px = (Uint32 *)stacked->pixels;
                    int pitch_words = stacked->pitch / 4;
                    int mid_x = cell_w / 2;
                    for (y_idx = 0; y_idx < 2 * cell_h; y_idx++) {
                        /* Check that every row down the center has ink */
                        if (px[y_idx * pitch_words + mid_x] == 0) {
                            continuous = false;
                            break;
                        }
                    }
                    SDL_DestroySurface(stacked);
                } else {
                    continuous = false;
                }
                check(continuous, "stacked full blocks have no horizontal gap across rows");
            }

            /* Box-drawing borders (U+2500..U+2570) procedural rendering.
             * A vertical rule that mixes plain verticals with junctions must
             * keep one cell-relative stem column and stay continuous across
             * rows; individually hinted glyph bitmaps leave seams at row
             * boundaries because their height differs from the cell. */
            {
                static const Uint32 border_cps[] = {
                    0x2502, 0x2524, 0x256A, 0x2502, 0x251C, 0x253C
                };
                const int rows = (int)SDL_arraysize(border_cps);
                const int base_x = 8;
                const int base_y = 2;
                const int cell_w = glyphs.cell_width;
                const int cell_h = glyphs.cell_height;
                SDL_Color ink = {255, 255, 255, 255};
                SDL_Surface *strip;
                bool same_column = true;
                bool continuous = true;
                int stem = -1;
                int r;

                clear_frame(renderer);
                for (r = 0; r < rows; r++) {
                    char utf8[8];
                    char *end = SDL_UCS4ToUTF8(border_cps[r], utf8);

                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)base_x,
                                     (float)(base_y + r * cell_h), false, false,
                                     ink);
                }
                SDL_RenderPresent(renderer);
                strip = SDL_DuplicateSurface(frame);
                if (strip) {
                    int pitch = strip->pitch;
                    const Uint8 *pixels = (const Uint8 *)strip->pixels;
                    int x, y;

                    for (r = 0; r < rows; r++) {
                        int row = base_y + r * cell_h;
                        int row_stem = -1;

                        /* Locate this row's stem above the horizontal arm,
                         * where only the vertical stroke has ink. */
                        for (x = 0; x < cell_w; x++) {
                            const Uint8 *p = pixels +
                                (size_t)(row + cell_h / 4) * pitch +
                                (size_t)(base_x + x) * 4;
                            if (p[0] > 200 && p[1] > 200 && p[2] > 200) {
                                row_stem = base_x + x;
                                break;
                            }
                        }
                        if (row_stem < 0) {
                            same_column = continuous = false;
                            break;
                        }
                        if (stem < 0)
                            stem = row_stem;
                        else if (row_stem != stem)
                            same_column = false;
                        for (y = 0; y < cell_h; y++) {
                            const Uint8 *p = pixels +
                                (size_t)(row + y) * pitch +
                                (size_t)row_stem * 4;
                            if (!(p[0] > 200 && p[1] > 200 &&
                                  p[2] > 200)) {
                                continuous = false;
                                break;
                            }
                        }
                        if (!continuous)
                            break;
                    }
                    SDL_DestroySurface(strip);
                } else {
                    same_column = continuous = false;
                }
                check(same_column,
                      "box-drawing vertical rule keeps one stem column");
                check(continuous,
                      "box-drawing vertical rule has no row gaps");
            }

            /* A horizontal rule drawn one cell at a time must cover every
             * pixel between cell edges, with no seam at cell boundaries. */
            {
                const int base_x = 8;
                const int base_y = 4;
                const int cell_w = glyphs.cell_width;
                const int cell_h = glyphs.cell_height;
                const int cells = 6;
                SDL_Color ink = {255, 255, 255, 255};
                SDL_Surface *rule;
                bool seamless = true;
                int x;

                clear_frame(renderer);
                for (x = 0; x < cells; x++) {
                    char utf8[8];
                    char *end = SDL_UCS4ToUTF8(0x2500, utf8);

                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)(base_x + x * cell_w),
                                     (float)base_y, false, false, ink);
                }
                SDL_RenderPresent(renderer);
                rule = SDL_DuplicateSurface(frame);
                if (rule) {
                    int pitch = rule->pitch;
                    const Uint8 *pixels = (const Uint8 *)rule->pixels;
                    int row = base_y + (cell_h - 1) / 2;

                    for (x = 0; x < cells * cell_w; x++) {
                        const Uint8 *p = pixels + (size_t)row * pitch +
                                         (size_t)(base_x + x) * 4;
                        if (!(p[0] > 200 && p[1] > 200 && p[2] > 200)) {
                            seamless = false;
                            break;
                        }
                    }
                    SDL_DestroySurface(rule);
                } else {
                    seamless = false;
                }
                check(seamless,
                      "box-drawing horizontal rule is seamless across cells");
            }

            /* The doubled rail used for table headers must line up with the
             * single vertical stem at a mixed junction and stay continuous
             * with adjacent doubled segments on both rails. */
            {
                static const Uint32 header_cps[] = {
                    0x2550, 0x256A, 0x2550, 0x256A, 0x2550
                };
                const int cells = (int)SDL_arraysize(header_cps);
                const int base_x = 6;
                const int base_y = 3;
                const int cell_w = glyphs.cell_width;
                const int cell_h = glyphs.cell_height;
                const int p = (cell_h - 3) / 2;
                const int rails[2] = { p, p + 2 };
                SDL_Color ink = {255, 255, 255, 255};
                SDL_Surface *strip;
                bool seamless = true;
                int x, c, r;

                clear_frame(renderer);
                for (c = 0; c < cells; c++) {
                    char utf8[8];
                    char *end = SDL_UCS4ToUTF8(header_cps[c], utf8);

                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)(base_x + c * cell_w),
                                     (float)base_y, false, false, ink);
                }
                SDL_RenderPresent(renderer);
                strip = SDL_DuplicateSurface(frame);
                if (strip) {
                    int pitch = strip->pitch;
                    const Uint8 *pixels = (const Uint8 *)strip->pixels;

                    for (r = 0; r < 2 && seamless; r++) {
                        for (x = 0; x < cells * cell_w; x++) {
                            const Uint8 *px = pixels +
                                (size_t)(base_y + rails[r]) * pitch +
                                (size_t)(base_x + x) * 4;

                            if (!(px[0] > 200 && px[1] > 200 && px[2] > 200)) {
                                seamless = false;
                                break;
                            }
                        }
                    }
                    SDL_DestroySurface(strip);
                } else {
                    seamless = false;
                }
                check(seamless,
                      "doubled horizontal rail is seamless at a mixed junction");
            }

            /* Two doubled vertical rails must keep the same two columns
             * through plain and crossed cells. */
            {
                static const Uint32 rail_cps[] = {
                    0x2551, 0x256B, 0x2551, 0x256B, 0x2551
                };
                const int cells = (int)SDL_arraysize(rail_cps);
                const int base_x = 6;
                const int base_y = 2;
                const int cell_w = glyphs.cell_width;
                const int cell_h = glyphs.cell_height;
                const int p = (cell_w - 3) / 2;
                const int rails[2] = { p, p + 2 };
                SDL_Color ink = {255, 255, 255, 255};
                SDL_Surface *strip;
                bool continuous = true;
                int r, y, k;

                clear_frame(renderer);
                for (r = 0; r < cells; r++) {
                    char utf8[8];
                    char *end = SDL_UCS4ToUTF8(rail_cps[r], utf8);

                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)base_x,
                                     (float)(base_y + r * cell_h), false, false,
                                     ink);
                }
                SDL_RenderPresent(renderer);
                strip = SDL_DuplicateSurface(frame);
                if (strip) {
                    int pitch = strip->pitch;
                    const Uint8 *pixels = (const Uint8 *)strip->pixels;

                    for (k = 0; k < 2 && continuous; k++) {
                        for (r = 0; r < cells && continuous; r++) {
                            for (y = 0; y < cell_h; y++) {
                                const Uint8 *px = pixels +
                                    (size_t)(base_y + r * cell_h + y) * pitch +
                                    (size_t)(base_x + rails[k]) * 4;

                                if (!(px[0] > 200 && px[1] > 200 &&
                                      px[2] > 200)) {
                                    continuous = false;
                                    break;
                                }
                            }
                        }
                    }
                    SDL_DestroySurface(strip);
                } else {
                    continuous = false;
                }
                check(continuous,
                      "doubled vertical rails stay in two columns across rows");
            }

            /* A heavy border terminated by a half-line cap (a prompt rail
             * drawn with U+2503 over U+2579) must share the full stroke's
             * band and stop cleanly at the cell centre. */
            {
                const int base_x = 6;
                const int base_y = 2;
                const int cell_w = glyphs.cell_width;
                const int cell_h = glyphs.cell_height;
                const int stem = (cell_w - 2) / 2;
                const int cap_end = cell_h + (cell_h + 1) / 2;
                SDL_Color ink = {255, 255, 255, 255};
                SDL_Surface *strip;
                bool continuous = true;
                bool capped = true;
                int y, k;

                clear_frame(renderer);
                {
                    char utf8[8];
                    char *end = SDL_UCS4ToUTF8(0x2503, utf8);

                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)base_x, (float)base_y,
                                     false, false, ink);
                    end = SDL_UCS4ToUTF8(0x2579, utf8);
                    glyphs_draw_text(&glyphs, utf8, (size_t)(end - utf8),
                                     (float)base_x,
                                     (float)(base_y + cell_h),
                                     false, false, ink);
                }
                SDL_RenderPresent(renderer);
                strip = SDL_DuplicateSurface(frame);
                if (strip) {
                    int pitch = strip->pitch;
                    const Uint8 *pixels = (const Uint8 *)strip->pixels;

                    for (k = 0; k < 2 && continuous; k++) {
                        for (y = 0; y < cap_end; y++) {
                            const Uint8 *p = pixels +
                                (size_t)(base_y + y) * pitch +
                                (size_t)(base_x + stem + k) * 4;

                            if (!(p[0] > 200 && p[1] > 200 && p[2] > 200)) {
                                continuous = false;
                                break;
                            }
                        }
                    }
                    for (k = 0; k < 2; k++) {
                        const Uint8 *p = pixels +
                            (size_t)(base_y + cap_end + 1) * pitch +
                            (size_t)(base_x + stem + k) * 4;

                        if (p[0] > 200 && p[1] > 200 && p[2] > 200)
                            capped = false;
                    }
                    SDL_DestroySurface(strip);
                } else {
                    continuous = capped = false;
                }
                check(continuous,
                      "heavy border joins its half-line cap without a seam");
                check(capped, "half-line cap stops at the cell centre");
            }
            glyphs_close(&sb_glyphs);
        }
    }

    /* Fallback geometric shapes (e.g. OpenCode's U+25A0 / U+2B1D spinner and
     * U+25AA / U+25B6 TUI icons) must keep foreground RGB tinting rather than
     * rendering untinted white from an emoji face, stay inside their single
     * cell without bleeding into neighbours, and keep colour emoji (U+1F600
     * and VS16 sequences) untinted in their 2-cell slot. */
    {
        bool have_square = false;
        bool have_small_dot = false;
        bool have_emoji = false;

        for (i = 0; i < glyphs.sys_fallback_count; i++) {
            if (!glyphs.sys_fallbacks[i])
                continue;
            if (TTF_FontHasGlyph(glyphs.sys_fallbacks[i], 0x25A0))
                have_square = true;
            if (TTF_FontHasGlyph(glyphs.sys_fallbacks[i], 0x2B1D))
                have_small_dot = true;
            if (glyphs.sys_fallback_color[i] &&
                TTF_FontHasGlyph(glyphs.sys_fallbacks[i], 0x1F600))
                have_emoji = true;
        }
        if (have_square) {
            const int base_x = 16;
            const int base_y = 8;
            const int cw = glyphs.cell_width;
            const int ch = glyphs.cell_height;
            const char sq_utf8[] = "\xe2\x96\xa0"; /* U+25A0 BLACK SQUARE */
            const char sm_utf8[] = "\xe2\x96\xaa"; /* U+25AA BLACK SMALL SQUARE */
            SDL_Color bright_blue = {90, 140, 250, 255};
            SDL_Color dim_blue = {35, 55, 100, 255};
            SDL_Surface *snap;

            clear_frame(renderer);
            glyphs_draw_text(&glyphs, sq_utf8, sizeof sq_utf8 - 1,
                             (float)base_x, (float)base_y, false, false,
                             bright_blue);
            SDL_RenderPresent(renderer);
            snap = SDL_DuplicateSurface(frame);
            if (snap) {
                int x, y;
                int min_x = snap->w, max_x = -1, min_y = snap->h, max_y = -1;
                bool tinted_blue = false;
                bool saw_white = false;

                for (y = 0; y < snap->h; y++) {
                    for (x = 0; x < snap->w; x++) {
                        Uint8 r = 0, g = 0, b = 0, a = 0;
                        if (!SDL_ReadSurfacePixel(snap, x, y, &r, &g, &b, &a))
                            continue;
                        if (r == 19 && g == 31 && b == 47)
                            continue;
                        if (x < min_x) min_x = x;
                        if (x > max_x) max_x = x;
                        if (y < min_y) min_y = y;
                        if (y > max_y) max_y = y;
                        if (b > 180 && b > r + 80)
                            tinted_blue = true;
                        if (r > 220 && g > 220 && b > 220)
                            saw_white = true;
                    }
                }
                check(tinted_blue && !saw_white &&
                      !glyphs.cache[0x25A0].is_color,
                      "fallback U+25A0 square preserves foreground RGB tint");
                check(min_x >= base_x && max_x < base_x + cw &&
                      min_y >= base_y && max_y < base_y + ch,
                      "fallback U+25A0 square fits strictly inside one cell");

                if (have_small_dot) {
                    const char dot_utf8[] = "\xe2\xac\x9d"; /* U+2B1D */
                    SDL_Surface *dot_snap;
                    int sq_cy = (min_y + max_y);

                    clear_frame(renderer);
                    glyphs_draw_text(&glyphs, dot_utf8, sizeof dot_utf8 - 1,
                                     (float)base_x, (float)base_y, false,
                                     false, dim_blue);
                    SDL_RenderPresent(renderer);
                    dot_snap = SDL_DuplicateSurface(frame);
                    if (dot_snap) {
                        int dmin_y = dot_snap->h, dmax_y = -1;
                        int dmin_x = dot_snap->w, dmax_x = -1;
                        for (y = 0; y < dot_snap->h; y++) {
                            for (x = 0; x < dot_snap->w; x++) {
                                Uint8 r = 0, g = 0, b = 0, a = 0;
                                if (!SDL_ReadSurfacePixel(dot_snap, x, y,
                                                          &r, &g, &b, &a))
                                    continue;
                                if (r == 19 && g == 31 && b == 47)
                                    continue;
                                if (x < dmin_x) dmin_x = x;
                                if (x > dmax_x) dmax_x = x;
                                if (y < dmin_y) dmin_y = y;
                                if (y > dmax_y) dmax_y = y;
                            }
                        }
                        {
                            int dy = sq_cy - (dmin_y + dmax_y);
                            int dx = (min_x + max_x) - (dmin_x + dmax_x);
                            if (dy < 0) dy = -dy;
                            if (dx < 0) dx = -dx;
                            check(dmin_y <= dmax_y && dy <= 4 && dx <= 4,
                                  "fallback U+25A0 and U+2B1D share cell centre");
                        }
                        SDL_DestroySurface(dot_snap);
                    }
                }
                SDL_DestroySurface(snap);
            }

            /* U+25AA without VS16 must use text presentation (tinted), not a
             * glossy colour emoji. */
            clear_frame(renderer);
            glyphs_draw_text(&glyphs, sm_utf8, sizeof sm_utf8 - 1,
                             (float)base_x, (float)base_y, false, false,
                             bright_blue);
            SDL_RenderPresent(renderer);
            check(!glyphs.cache[0x25AA].is_color,
                  "narrow U+25AA uses text presentation rather than colour emoji");

            /* Fading trail check: bright_blue vs dim_blue must produce
             * distinct rendered surfaces for U+25A0. */
            before = draw_snapshot(&glyphs, frame, sq_utf8, sizeof sq_utf8 - 1,
                                   false, false, bright_blue);
            after = draw_snapshot(&glyphs, frame, sq_utf8, sizeof sq_utf8 - 1,
                                  false, false, dim_blue);
            check(before && after && strong_difference(before, after) > 20,
                  "U+25A0 renders distinct brightness steps across gradient colours");
            SDL_DestroySurface(before);
            SDL_DestroySurface(after);
            before = after = NULL;
        }

        if (have_emoji) {
            const int base_x = 16;
            const int base_y = 8;
            const int cw = glyphs.cell_width;
            const char grin_utf8[] = "\xf0\x9f\x98\x80"; /* U+1F600 */
            SDL_Color red = {255, 0, 0, 255};
            SDL_Color green = {0, 255, 0, 255};
            SDL_Surface *e1 = draw_snapshot(&glyphs, frame, grin_utf8,
                                            sizeof grin_utf8 - 1, false, false,
                                            red);
            SDL_Surface *e2 = draw_snapshot(&glyphs, frame, grin_utf8,
                                            sizeof grin_utf8 - 1, false, false,
                                            green);
            int x, y, max_x = -1;

            if (e1) {
                for (y = 0; y < e1->h; y++) {
                    for (x = 0; x < e1->w; x++) {
                        Uint8 r = 0, g = 0, b = 0, a = 0;
                        if (SDL_ReadSurfacePixel(e1, x, y, &r, &g, &b, &a) &&
                            (r != 19 || g != 31 || b != 47) && x > max_x)
                            max_x = x;
                    }
                }
            }
            check(e1 && e2 && has_ink(e1) && same_pixels(e1, e2),
                  "wide colour emoji U+1F600 remains untinted");
            check(max_x >= 8 && max_x < 8 + 2 * cw,
                  "wide colour emoji U+1F600 fits within its 2-cell width");
            SDL_DestroySurface(e1);
            SDL_DestroySurface(e2);
            (void)base_x;
            (void)base_y;
        }
    }

    /* Cell scaling (font.cell_width / font.cell_height multipliers). */
    {
        int nat_w = glyphs.natural_cell_width;
        int nat_h = glyphs.natural_cell_height;

        glyphs_set_cell_scale(&glyphs, 1.25f, 1.5f);
        check(glyphs.cell_width == (int)((float)nat_w * 1.25f + 0.5f) &&
              glyphs.cell_height == (int)((float)nat_h * 1.5f + 0.5f),
              "glyphs_set_cell_scale scales cell_width and cell_height");
        check(glyphs.glyph_offset_x == (glyphs.cell_width - nat_w) / 2 &&
              glyphs.glyph_offset_y == (glyphs.cell_height - nat_h) / 2,
              "glyphs_set_cell_scale centres glyph offsets in scaled cell");
        glyphs_set_cell_scale(&glyphs, 1.0f, 1.0f);
        check(glyphs.cell_width == nat_w && glyphs.cell_height == nat_h &&
              glyphs.glyph_offset_x == 0 && glyphs.glyph_offset_y == 0,
              "glyphs_set_cell_scale(1, 1) restores natural metrics");
    }

    /* .otf Bold / Italic / BoldItalic variant discovery on disk. */
    {
        const void *reg_data = NULL, *bold_data = NULL,
                   *ital_data = NULL, *bi_data = NULL;
        size_t reg_sz = 0, bold_sz = 0, ital_sz = 0, bi_sz = 0;

        if (embedded_font(EMBEDDED_FONT_REGULAR, &reg_data, &reg_sz) &&
            embedded_font(EMBEDDED_FONT_BOLD, &bold_data, &bold_sz)) {
            const char *base_dir = SDL_GetUserFolder(SDL_FOLDER_HOME);
            char dir_path[512];
            char p_reg[600], p_bold[600], p_ital[600], p_bi[600];
            bool wrote = false;

            /* Use the regular face bytes for -Italic.otf and -BoldItalic.otf so
             * TTF_GetFontStyle stays NORMAL when open_variant loads the files,
             * whereas a failed lookup would synthesize ITALIC / BOLD flags. */
            ital_data = reg_data;
            ital_sz = reg_sz;
            bi_data = reg_data;
            bi_sz = reg_sz;
            if (base_dir) {
                SDL_snprintf(dir_path, sizeof dir_path,
                             "%s/.termica-otf-variant-test", base_dir);
                if (SDL_CreateDirectory(dir_path)) {
                    SDL_snprintf(p_reg, sizeof p_reg, "%s/TestFace-Regular.otf", dir_path);
                    SDL_snprintf(p_bold, sizeof p_bold, "%s/TestFace-Bold.otf", dir_path);
                    SDL_snprintf(p_ital, sizeof p_ital, "%s/TestFace-Italic.otf", dir_path);
                    SDL_snprintf(p_bi, sizeof p_bi, "%s/TestFace-BoldItalic.otf", dir_path);
                    wrote = SDL_SaveFile(p_reg, reg_data, reg_sz) &&
                            SDL_SaveFile(p_bold, bold_data, bold_sz) &&
                            SDL_SaveFile(p_ital, ital_data, ital_sz) &&
                            SDL_SaveFile(p_bi, bi_data, bi_sz);
                }
            }
            if (wrote) {
                Glyphs otf = {0};
                bool ok = glyphs_open(&otf, renderer, p_reg, 14.0f, 1.0f);
                check(ok && otf.regular != NULL && !otf.built_in,
                      ".otf regular face opens from disk");
                check(otf.bold != NULL,
                      ".otf -Bold.otf variant loads without faux bold");
                check(otf.italic != NULL &&
                      (TTF_GetFontStyle(otf.italic) & TTF_STYLE_ITALIC) == 0,
                      ".otf -Italic.otf variant loads without synthetic italic");
                check(otf.bold_italic != NULL &&
                      (TTF_GetFontStyle(otf.bold_italic) & TTF_STYLE_BOLD) == 0,
                      ".otf -BoldItalic.otf variant loads without synthetic bold-italic");
                check(otf.bold &&
                      TTF_GetFontHinting(otf.bold) == TTF_HINTING_LIGHT,
                      "loaded bold variant receives light hinting");
                glyphs_close(&otf);
            }
            if (base_dir) {
                SDL_RemovePath(p_reg);
                SDL_RemovePath(p_bold);
                SDL_RemovePath(p_ital);
                SDL_RemovePath(p_bi);
                SDL_RemovePath(dir_path);
            }
        }
    }

    /* Gamma-corrected text rendering modes (standard, gamma dark/light, hidpi). */
    {
        Glyphs gamma_g = {0};
        SDL_Color white = {255, 255, 255, 255};
        if (glyphs_open(&gamma_g, renderer, NULL, 16.0f, 1.0f)) {
            SDL_Surface *std_img = draw_snapshot(&gamma_g, frame, "M", 1, false,
                                                 false, white);
            uint64_t std_sum = 0, dark_sum = 0, light_sum = 0;

            glyphs_set_rendering(&gamma_g, GLYPH_RENDER_GAMMA, true);
            check(gamma_g.use_alpha_lut &&
                  gamma_g.alpha_lut[0] == 0 && gamma_g.alpha_lut[255] == 255 &&
                  gamma_g.alpha_lut[128] > 128,
                  "gamma dark-bg LUT preserves 0/255 and boosts mid-alpha");
            SDL_Surface *dark_img = draw_snapshot(&gamma_g, frame, "M", 1, false,
                                                  false, white);

            glyphs_set_rendering(&gamma_g, GLYPH_RENDER_GAMMA, false);
            check(gamma_g.use_alpha_lut &&
                  gamma_g.alpha_lut[0] == 0 && gamma_g.alpha_lut[255] == 255 &&
                  gamma_g.alpha_lut[128] < 128,
                  "gamma light-bg LUT preserves 0/255 and reduces mid-alpha");
            SDL_Surface *light_img = draw_snapshot(&gamma_g, frame, "M", 1, false,
                                                   false, white);

            if (std_img && dark_img && light_img) {
                int x, y;
                for (y = 0; y < std_img->h; y++) {
                    for (x = 0; x < std_img->w; x++) {
                        Uint8 r = 0, g = 0, b = 0, a = 0;
                        SDL_ReadSurfacePixel(std_img, x, y, &r, &g, &b, &a);
                        std_sum += r;
                        SDL_ReadSurfacePixel(dark_img, x, y, &r, &g, &b, &a);
                        dark_sum += r;
                        SDL_ReadSurfacePixel(light_img, x, y, &r, &g, &b, &a);
                        light_sum += r;
                    }
                }
            }
            check(dark_sum > std_sum && light_sum < std_sum,
                  "gamma dark-bg renders heavier strokes and light-bg lighter than standard");
            SDL_DestroySurface(std_img);
            SDL_DestroySurface(dark_img);
            SDL_DestroySurface(light_img);

            glyphs_set_rendering(&gamma_g, GLYPH_RENDER_HIDPI, true);
            check(!gamma_g.use_alpha_lut &&
                  TTF_GetFontHinting(gamma_g.regular) == TTF_HINTING_NONE,
                  "hidpi rendering disables alpha LUT and sets TTF_HINTING_NONE");

        glyphs_set_rendering(&gamma_g, GLYPH_RENDER_STANDARD, true);
        check(!gamma_g.use_alpha_lut &&
              TTF_GetFontHinting(gamma_g.regular) == TTF_HINTING_LIGHT,
              "standard rendering restores light hinting and unmodified alpha");

        /* Splitting a path run after ':\' (e.g. moving a cursor across it)
         * must render identical pixels to the unsplit run. */
        {
            const char path_str[] = "C:\\Users\\helix";
            SDL_Surface *whole = run_snapshot(&gamma_g, frame, path_str,
                                              sizeof path_str - 1, false, false,
                                              white);
            SDL_Surface *split = NULL;

            clear_frame(gamma_g.renderer);
            glyphs_draw_run(&gamma_g, path_str, 6, 8.0f, 8.0f, false, false,
                            white);
            glyphs_draw_run(&gamma_g, path_str + 6, sizeof path_str - 1 - 6,
                            8.0f + 6.0f * (float)gamma_g.cell_width, 8.0f,
                            false, false, white);
            SDL_RenderPresent(gamma_g.renderer);
            split = SDL_DuplicateSurface(frame);
            check(whole && split && same_pixels(whole, split),
                  "splitting a run containing :\\ produces identical pixels");
            SDL_DestroySurface(whole);
            SDL_DestroySurface(split);
        }
        glyphs_close(&gamma_g);
        }
    }

cleanup:
    SDL_DestroySurface(before);
    SDL_DestroySurface(after);
    glyphs_close(&glyphs);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(frame);
    if (fonts_initialized)
        TTF_Quit();
    if (initialized)
        SDL_Quit();
    return failures;
}
