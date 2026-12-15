/*
 * termica - fonts, the glyph cache and drawing text. See glyph.h.
 */

#include "glyph.h"

#include <SDL3_ttf/SDL_textengine.h>
#include <ghostty/vt/unicode.h>

#include "embed.h"
#include "font_lookup.h"

#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Where the bold and italic faces usually live, given the regular path
 * without its extension: Windows uses a single letter (consolab.ttf), Nerd
 * Fonts spell it out. */
static const char *const BOLD_SUFFIXES[] = {
    "b.ttf", " Bold.ttf", "-Bold.ttf", "bold.ttf",
    "b.otf", " Bold.otf", "-Bold.otf", "bold.otf", NULL
};
static const char *const ITALIC_SUFFIXES[] = {
    "i.ttf", " Italic.ttf", "-Italic.ttf", "italic.ttf",
    "i.otf", " Italic.otf", "-Italic.otf", "italic.otf", NULL
};
static const char *const BOLD_ITALIC_SUFFIXES[] = {
    "bi.ttf", " Bold Italic.ttf", " BoldItalic.ttf", "-BoldItalic.ttf", "z.ttf",
    "bi.otf", " Bold Italic.otf", " BoldItalic.otf", "-BoldItalic.otf", "z.otf", NULL
};

static void apply_family_hinting(Glyphs *glyphs)
{
    TTF_HintingFlags hinting = glyphs->render_mode == GLYPH_RENDER_HIDPI
                                   ? TTF_HINTING_NONE
                                   : TTF_HINTING_LIGHT;

    if (glyphs->regular)
        TTF_SetFontHinting(glyphs->regular, hinting);
    if (glyphs->bold)
        TTF_SetFontHinting(glyphs->bold, hinting);
    if (glyphs->italic)
        TTF_SetFontHinting(glyphs->italic, hinting);
    if (glyphs->bold_italic)
        TTF_SetFontHinting(glyphs->bold_italic, hinting);
}

static void build_gamma_lut(uint8_t lut[256], bool dark_bg)
{
    const double inv_gamma = 1.0 / 1.8;
    int a;

    lut[0] = 0;
    lut[255] = 255;
    for (a = 1; a < 255; a++) {
        double c = (double)a / 255.0;
        double v = dark_bg ? pow(c, inv_gamma)
                           : (1.0 - pow(1.0 - c, inv_gamma));
        int q = (int)(v * 255.0 + 0.5);

        if (q < 0)
            q = 0;
        if (q > 255)
            q = 255;
        lut[a] = (uint8_t)q;
    }
}

/* Which cache slot and face to use for a set of attributes. Falls back to
 * the regular face when a face is missing. */
static int style_slot(const Glyphs *glyphs, bool bold, bool italic)
{
    if (bold && italic) {
        if (glyphs->bold_italic) return GLYPH_STYLE_BOLD_ITALIC;
        if (glyphs->bold)        return GLYPH_STYLE_BOLD;
        if (glyphs->italic)      return GLYPH_STYLE_ITALIC;
        return GLYPH_STYLE_REGULAR;
    }
    if (bold)
        return glyphs->bold ? GLYPH_STYLE_BOLD : GLYPH_STYLE_REGULAR;
    if (italic)
        return glyphs->italic ? GLYPH_STYLE_ITALIC : GLYPH_STYLE_REGULAR;
    return GLYPH_STYLE_REGULAR;
}

static TTF_Font *font_for_slot(const Glyphs *glyphs, int slot)
{
    switch (slot) {
    case GLYPH_STYLE_BOLD:        return glyphs->bold;
    case GLYPH_STYLE_ITALIC:      return glyphs->italic;
    case GLYPH_STYLE_BOLD_ITALIC: return glyphs->bold_italic;
    default:                      return glyphs->regular;
    }
}

/* SDL_ttf lays a text object out even without a drawing engine, which is
 * exactly what shaping needs: the copy operations carry glyph indices and
 * positions, and glyph.c draws them into its own atlas. */
static void shaping_destroy(Glyphs *glyphs)
{
    if (glyphs->text_cluster)
        TTF_DestroyText(glyphs->text_cluster);
    if (glyphs->text_scratch)
        TTF_DestroyText(glyphs->text_scratch);
    glyphs->text_cluster = NULL;
    glyphs->text_scratch = NULL;
}

/* Shaping is an enhancement, so a failure here only disables ligatures; the
 * per-cell path keeps working. */
static bool shaping_create(Glyphs *glyphs)
{
    if (!glyphs->regular)
        return false;
    glyphs->text_scratch = TTF_CreateText(NULL, glyphs->regular, "", 0);
    glyphs->text_cluster = TTF_CreateText(NULL, glyphs->regular, "", 0);
    if (!glyphs->text_scratch || !glyphs->text_cluster) {
        shaping_destroy(glyphs);
        return false;
    }
    TTF_SetTextDirection(glyphs->text_scratch, TTF_DIRECTION_LTR);
    TTF_SetTextDirection(glyphs->text_cluster, TTF_DIRECTION_LTR);
    return true;
}

/* A one-pixel extruded gutter preserves texture-edge sampling when scaled
 * and prevents linear filtering from sampling a neighbouring glyph. Eviction
 * reuses a whole page; stale entries are rasterised again. */
static bool atlas_store(Glyphs *glyphs, SDL_Surface *surface,
                        const SDL_Rect *crop, Glyph *glyph)
{
    SDL_Surface *padded;
    SDL_Rect src_rect, destination, upload;
    GlyphAtlasPage *page = NULL;
    int width, height, x = 0, y = 0, row_height = 0;
    int i, chosen = -1;

    src_rect.x = crop ? crop->x : 0;
    src_rect.y = crop ? crop->y : 0;
    src_rect.w = crop ? crop->w : surface->w;
    src_rect.h = crop ? crop->h : surface->h;
    if (src_rect.w <= 0 || src_rect.h <= 0 || glyphs->atlas_size <= 2 ||
        src_rect.w > glyphs->atlas_size - 2 ||
        src_rect.h > glyphs->atlas_size - 2)
        return false;
    width = src_rect.w + 2;
    height = src_rect.h + 2;
    padded = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
    if (!padded)
        return false;
    /* The blit writes the interior; the gutter is filled from its edges. */
    SDL_SetSurfaceBlendMode(surface, SDL_BLENDMODE_NONE);
    destination.x = 1;
    destination.y = 1;
    destination.w = src_rect.w;
    destination.h = src_rect.h;
    if (!SDL_BlitSurface(surface, &src_rect, padded, &destination)) {
        SDL_DestroySurface(padded);
        return false;
    }
    if (glyphs->use_alpha_lut && !glyph->is_color) {
        for (i = 1; i <= src_rect.h; i++) {
            Uint8 *row = (Uint8 *)padded->pixels + (size_t)i * padded->pitch;
            int col;

            for (col = 1; col <= src_rect.w; col++)
                row[(size_t)col * 4 + 3] =
                    glyphs->alpha_lut[row[(size_t)col * 4 + 3]];
        }
    }
    for (i = 1; i <= src_rect.h; i++) {
        Uint8 *row = (Uint8 *)padded->pixels + (size_t)i * padded->pitch;
        memcpy(row, row + 4, 4);
        memcpy(row + (size_t)(width - 1) * 4,
               row + (size_t)(width - 2) * 4, 4);
    }
    memcpy(padded->pixels, (Uint8 *)padded->pixels + padded->pitch,
           (size_t)width * 4);
    memcpy((Uint8 *)padded->pixels + (size_t)(height - 1) * padded->pitch,
           (Uint8 *)padded->pixels + (size_t)(height - 2) * padded->pitch,
           (size_t)width * 4);

    for (i = 0; i < GLYPH_ATLAS_PAGES; i++) {
        page = &glyphs->atlas[i];
        if (!page->texture) {
            chosen = i;
            x = y = row_height = 0;
            break;
        }
        x = page->x;
        y = page->y;
        row_height = page->row_height;
        if (x + width > glyphs->atlas_size) {
            x = 0;
            y += row_height;
            row_height = 0;
        }
        if (y + height <= glyphs->atlas_size) {
            chosen = i;
            break;
        }
    }
    if (chosen < 0) {
        chosen = 0;
        for (i = 1; i < GLYPH_ATLAS_PAGES; i++)
            if (glyphs->atlas[i].last_used < glyphs->atlas[chosen].last_used)
                chosen = i;
        page = &glyphs->atlas[chosen];
        ++page->generation;
        page->x = page->y = page->row_height = 0;
        x = y = row_height = 0;
    }
    page = &glyphs->atlas[chosen];
    if (!page->texture) {
        page->texture = SDL_CreateTexture(glyphs->renderer,
                                          SDL_PIXELFORMAT_RGBA32,
                                          SDL_TEXTUREACCESS_STATIC,
                                          glyphs->atlas_size,
                                          glyphs->atlas_size);
        if (!page->texture) {
            SDL_DestroySurface(padded);
            return false;
        }
        page->generation = 1;
        SDL_SetTextureBlendMode(page->texture, SDL_BLENDMODE_BLEND);
    }
    upload.x = x;
    upload.y = y;
    upload.w = width;
    upload.h = height;
    if (!SDL_UpdateTexture(page->texture, &upload, padded->pixels,
                           padded->pitch)) {
        SDL_DestroySurface(padded);
        return false;
    }
    SDL_DestroySurface(padded);
    page->x = x + width;
    page->y = y;
    page->row_height = row_height > height ? row_height : height;
    page->last_used = ++glyphs->atlas_clock;
    glyph->source.x = (float)(x + 1);
    glyph->source.y = (float)(y + 1);
    glyph->source.w = (float)src_rect.w;
    glyph->source.h = (float)src_rect.h;
    glyph->page = (uint8_t)(chosen + 1);
    glyph->generation = page->generation;
    glyph->tried = true;
    return true;
}

/* Standard OS fallback families for colour emoji, symbols and CJK. */
static const char *const SYSTEM_FALLBACK_FAMILIES[] = {
#if defined(__APPLE__)
    "Apple Color Emoji",
    "Apple Symbols",
    "PingFang SC",
    "Hiragino Sans",
    "Apple SD Gothic Neo",
    "Songti SC",
#elif defined(__linux__)
    "Noto Color Emoji",
    "Noto Emoji",
    "Noto Sans Symbols 2",
    "Noto Sans CJK SC",
    "Noto Sans CJK JP",
    "Noto Sans CJK KR",
    "Noto Sans CJK TC",
    "DejaVu Sans",
#else
    "Segoe UI Emoji",
    "Segoe UI Symbol",
    "Microsoft YaHei",
    "Yu Gothic",
    "Malgun Gothic",
    "SimSun",
#endif
    NULL
};

static bool path_is_color_emoji(const char *path)
{
    if (!path)
        return false;
    return SDL_strcasestr(path, "emoji") != NULL ||
           SDL_strcasestr(path, "seguiemj") != NULL;
}

int glyphs_resolve_fallback_paths(const char *const *user_fallbacks,
                                  int user_count, char out[][256],
                                  int max_out)
{
    int written = 0;
    int i;

    if (!out || max_out <= 0)
        return 0;

    for (i = 0; i < user_count && written < max_out; i++) {
        char resolved[512];

        if (!user_fallbacks || !user_fallbacks[i] || !user_fallbacks[i][0])
            continue;
        if (font_lookup_path(user_fallbacks[i], resolved, sizeof resolved) &&
            strlen(resolved) < 256) {
            snprintf(out[written++], 256, "%s", resolved);
        }
    }

    for (i = 0; SYSTEM_FALLBACK_FAMILIES[i] && written < max_out; i++) {
        char resolved[512];
        int j;
        bool duplicate = false;

        if (!font_lookup_path(SYSTEM_FALLBACK_FAMILIES[i], resolved,
                              sizeof resolved) ||
            strlen(resolved) >= 256)
            continue;
        for (j = 0; j < written; j++) {
#ifdef _WIN32
            if (SDL_strcasecmp(out[j], resolved) == 0) {
#else
            if (strcmp(out[j], resolved) == 0) {
#endif
                duplicate = true;
                break;
            }
        }
        if (!duplicate)
            snprintf(out[written++], 256, "%s", resolved);
    }
    return written;
}

#if defined(__linux__) || defined(__APPLE__)
static TTF_Font *open_indexed_font(const char *path, int index, float point_size);
#endif

static bool is_pua_codepoint(Uint32 cp)
{
    return (cp >= 0xE000u && cp <= 0xF8FFu) || cp >= 0xF0000u;
}

/* Measure how many terminal columns a grapheme cluster occupies (1 or 2) and
 * whether OS fallback selection should try colour-emoji faces before text
 * symbol faces (default emoji presentation or explicit VS16, unless VS15
 * requests text presentation). */
static uint8_t cluster_cell_span(const char *text, size_t length,
                                 bool *out_prefer_emoji)
{
    uint32_t cps[32];
    size_t count = 0;
    const char *cursor = text;
    size_t remaining = length;
    uint8_t width = 1;
    bool has_vs15 = false;
    bool has_vs16 = false;

    while (remaining > 0 && count < SDL_arraysize(cps)) {
        Uint32 cp = SDL_StepUTF8(&cursor, &remaining);
        if (!cp)
            break;
        if (cp == 0xFE0Eu)
            has_vs15 = true;
        else if (cp == 0xFE0Fu)
            has_vs16 = true;
        cps[count++] = (uint32_t)cp;
    }
    if (count == 1)
        width = ghostty_unicode_codepoint_width(cps[0]);
    else if (count > 1)
        (void)ghostty_unicode_grapheme_width(cps, count, &width);
    if (width < 1)
        width = 1;
    if (width > 2)
        width = 2;
    if (out_prefer_emoji)
        *out_prefer_emoji = !has_vs15 && (has_vs16 || width >= 2);
    return width;
}

/* Preserve the fixed fallback order before asking the OS for another face.
 * Among automatic OS fallbacks, text-presentation (1-cell) characters try
 * monochrome symbol faces before colour-emoji faces so geometric shapes and
 * TUI icons keep their foreground tint and cell proportions. */
static TTF_Font *font_with_glyph(Glyphs *glyphs, int slot,
                                 Uint32 codepoint, bool prefer_emoji,
                                 bool *out_color_hint, bool *out_fit_cell)
{
    TTF_Font *font = font_for_slot(glyphs, slot);
    int i, pass;

    if (out_color_hint)
        *out_color_hint = false;
    if (out_fit_cell)
        *out_fit_cell = false;
    if (font && TTF_FontHasGlyph(font, codepoint))
        return font;
    if (glyphs->fallback && TTF_FontHasGlyph(glyphs->fallback, codepoint))
        return glyphs->fallback;
    for (i = 0; i < glyphs->user_fallback_count; i++) {
        if (glyphs->user_fallbacks[i] &&
            TTF_FontHasGlyph(glyphs->user_fallbacks[i], codepoint)) {
            if (out_color_hint)
                *out_color_hint = glyphs->user_fallback_color[i];
            if (out_fit_cell)
                *out_fit_cell = !is_pua_codepoint(codepoint);
            return glyphs->user_fallbacks[i];
        }
    }
    for (pass = 0; pass < 2; pass++) {
        bool want_color = pass == 0 ? prefer_emoji : !prefer_emoji;
        for (i = 0; i < glyphs->sys_fallback_count; i++) {
            if (glyphs->sys_fallbacks[i] &&
                glyphs->sys_fallback_color[i] == want_color &&
                TTF_FontHasGlyph(glyphs->sys_fallbacks[i], codepoint)) {
                if (out_color_hint)
                    *out_color_hint = glyphs->sys_fallback_color[i];
                if (out_fit_cell)
                    *out_fit_cell = !is_pua_codepoint(codepoint);
                return glyphs->sys_fallbacks[i];
            }
        }
    }
    if (glyphs->symbol_fallback &&
        TTF_FontHasGlyph(glyphs->symbol_fallback, codepoint))
        return glyphs->symbol_fallback;
#if defined(__linux__) || defined(__APPLE__)
    for (pass = 0; pass < 2; pass++) {
        bool want_color = pass == 0 ? prefer_emoji : !prefer_emoji;
        for (i = 0; i < glyphs->native_fallback_count; i++) {
            if (glyphs->native_fallback_color[i] == want_color &&
                TTF_FontHasGlyph(glyphs->native_fallbacks[i], codepoint)) {
                if (out_color_hint)
                    *out_color_hint = glyphs->native_fallback_color[i];
                if (out_fit_cell)
                    *out_fit_cell = !is_pua_codepoint(codepoint);
                return glyphs->native_fallbacks[i];
            }
        }
    }
    if (glyphs->native_fallback_count < GLYPH_MAX_NATIVE_FALLBACKS) {
        char path[512];
        int index;
        if (font_lookup_codepoint(codepoint, path, sizeof path, &index)) {
            font = open_indexed_font(path, index, TTF_GetFontSize(glyphs->regular));
            if (font && TTF_FontHasGlyph(font, codepoint)) {
                int native_slot = glyphs->native_fallback_count++;
                glyphs->native_fallbacks[native_slot] = font;
                glyphs->native_fallback_color[native_slot] = path_is_color_emoji(path);
                if (out_color_hint)
                    *out_color_hint = glyphs->native_fallback_color[native_slot];
                if (out_fit_cell)
                    *out_fit_cell = !is_pua_codepoint(codepoint);
                return font;
            }
            if (font) TTF_CloseFont(font);
        }
    }
#endif
    return NULL;
}

static void measure_surface_ink(const SDL_Surface *surface,
                                int *out_min_x, int *out_max_x,
                                int *out_min_y, int *out_max_y,
                                bool *out_has_color)
{
    const SDL_PixelFormatDetails *details;
    int min_x, max_x = -1, min_y, max_y = -1;
    bool has_color = false;
    int x, y;

    if (!surface || surface->w <= 0 || surface->h <= 0) {
        *out_min_x = 0;
        *out_max_x = -1;
        *out_min_y = 0;
        *out_max_y = -1;
        *out_has_color = false;
        return;
    }
    min_x = surface->w;
    min_y = surface->h;
    details = SDL_GetPixelFormatDetails(surface->format);
    if (details && details->bytes_per_pixel == 4) {
        for (y = 0; y < surface->h; y++) {
            const Uint32 *row =
                (const Uint32 *)((const Uint8 *)surface->pixels +
                                 (size_t)y * (size_t)surface->pitch);
            for (x = 0; x < surface->w; x++) {
                Uint8 r = 255, g = 255, b = 255, a = 0;
                SDL_GetRGBA(row[x], details, NULL, &r, &g, &b, &a);
                if (a == 0)
                    continue;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
                if (r != 255 || g != 255 || b != 255)
                    has_color = true;
            }
        }
    }
    *out_min_x = min_x;
    *out_max_x = max_x;
    *out_min_y = min_y;
    *out_max_y = max_y;
    *out_has_color = has_color;
}

/* A color face is not necessarily named "emoji", and a single face can
 * contain both monochrome and color glyphs. Query the actual glyph image on
 * cache misses, including each member of a combining/emoji cluster. */
static bool text_has_color_glyph(TTF_Font *font, const char *text, size_t length)
{
    const char *cursor = text;

    while (length) {
        Uint32 codepoint = SDL_StepUTF8(&cursor, &length);
        TTF_ImageType type = TTF_IMAGE_INVALID;
        SDL_Surface *image;

        if (!codepoint)
            break;
        image = TTF_GetGlyphImage(font, codepoint, &type);
        if (image)
            SDL_DestroySurface(image);
        if (type == TTF_IMAGE_COLOR)
            return true;
    }
    return false;
}

static Glyph *glyph_lookup(Glyphs *glyphs, int slot, Uint32 codepoint)
{
    uint32_t hash, mask, probe;
    GlyphExtraEntry *entry;

    if (codepoint < glyphs->cache_codepoints)
        return &glyphs->cache[(size_t)slot * glyphs->cache_codepoints + codepoint];

    hash = (codepoint * 2654435761u) ^ ((uint32_t)slot * 40503u);
    mask = GLYPH_EXTRA_BUCKETS - 1;
    for (probe = 0; probe < GLYPH_EXTRA_BUCKETS; probe++) {
        entry = &glyphs->extra_cache[(hash + probe) & mask];
        if (entry->codepoint == codepoint && entry->slot == (uint8_t)slot)
            return &entry->glyph;
        if (entry->codepoint == 0) {
            entry->codepoint = codepoint;
            entry->slot = (uint8_t)slot;
            return &entry->glyph;
        }
    }
    /* A full supplementary cache must not make new codepoints disappear. */
    entry = &glyphs->extra_cache[hash & mask];
    memset(entry, 0, sizeof *entry);
    entry->codepoint = codepoint;
    entry->slot = (uint8_t)slot;
    return &entry->glyph;
}

static Glyph *cluster_lookup(Glyphs *glyphs, int slot, const char *text,
                             size_t length, Glyph *temporary)
{
    uint32_t hash = 2166136261u ^ (uint32_t)slot;
    size_t i;
    GlyphClusterEntry *entry;

    if (length > GLYPH_CLUSTER_BYTES)
        return temporary;
    for (i = 0; i < length; i++)
        hash = (hash ^ (uint8_t)text[i]) * 16777619u;
    entry = &glyphs->clusters[hash % GLYPH_CLUSTER_BUCKETS];
    if (entry->length != length || entry->slot != (uint8_t)slot ||
        memcmp(entry->text, text, length) != 0) {
        memset(entry, 0, sizeof *entry);
        memcpy(entry->text, text, length);
        entry->length = length;
        entry->slot = (uint8_t)slot;
    }
    return &entry->glyph;
}

static void draw_texture(Glyphs *glyphs, SDL_Texture *texture,
                         const SDL_FRect *source, float x, float y,
                         float width, float height, SDL_Color color,
                         float scale, bool is_color, bool fit_cell,
                         uint8_t cell_span, float ink_center_y)
{
    SDL_FRect destination;
    float fit = 1.0f;
    float drawn_width;
    float drawn_height;
    bool tall = glyphs->cell_height > 0 &&
                height > (float)glyphs->cell_height * 1.15f;

    /* If a fallback font's glyph is taller than the grid cell (common with
     * CJK or emoji faces), scale it down to fit the row height cleanly. */
    if (tall)
        fit = (float)glyphs->cell_height / height;

    if (fit_cell && glyphs->cell_width > 0) {
        int span = cell_span >= 2 ? 2 : 1;
        float slot_width = (float)(glyphs->cell_width * span);

        if (width > slot_width) {
            float margin = (span == 1 && slot_width >= 8.0f) ? 2.0f :
                           ((span == 1 && slot_width >= 4.0f) ? 1.0f : 0.0f);
            float max_w = slot_width - margin;
            float fit_w = max_w / width;

            if (fit_w < fit)
                fit = fit_w;
        }
        drawn_width = width * fit * scale;
        drawn_height = height * fit * scale;
        destination.x = x + (slot_width - drawn_width) / 2.0f;
        if (scale == 1.0f && fit == 1.0f) {
            destination.y = y + (float)glyphs->glyph_offset_y;
        } else if (tall || (glyphs->cell_height > 0 &&
                            drawn_height > (float)glyphs->cell_height)) {
            destination.y = y + ((float)glyphs->cell_height - drawn_height) / 2.0f;
        } else {
            float cy = ink_center_y > 0.0f ? ink_center_y : height * 0.5f;
            destination.y = y + (float)glyphs->glyph_offset_y +
                            cy * (1.0f - fit * scale);
        }
    } else {
        drawn_width = width * fit * scale;
        drawn_height = height * fit * scale;

        /* Scaling happens about the texture's centre: the glyph stays on the
         * baseline and inside its cell's optical middle while the advance is
         * unchanged. */
        destination.x = x + (float)glyphs->glyph_offset_x -
                        (drawn_width - width * fit) / 2.0f;
        destination.y = y + ((float)glyphs->cell_height - drawn_height) / 2.0f;
        if (scale == 1.0f && fit == 1.0f) {
            destination.x = x + (float)glyphs->glyph_offset_x;
            destination.y = y + (float)glyphs->glyph_offset_y;
        }
    }
    destination.w = drawn_width;
    destination.h = drawn_height;
    if (is_color) {
        SDL_SetTextureColorMod(texture, 255, 255, 255);
        SDL_SetTextureAlphaMod(texture, color.a);
    } else {
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, color.a);
    }
    SDL_RenderTexture(glyphs->renderer, texture, source, &destination);
}

static TTF_Font *try_variant_suffixes(const char *base_path, float point_size,
                                     const char *const *suffixes)
{
    size_t suffix;

    for (suffix = 0; suffixes[suffix]; suffix++) {
        char candidate_path[600];
        SDL_IOStream *probe;
        TTF_Font *font;

        SDL_snprintf(candidate_path, sizeof candidate_path, "%s%s", base_path,
                     suffixes[suffix]);
        probe = SDL_IOFromFile(candidate_path, "rb");
        if (!probe)
            continue;
        SDL_CloseIO(probe);
        font = TTF_OpenFont(candidate_path, point_size);
        if (font)
            return font;
    }
    return NULL;
}

/* Look up a bold or italic face next to the regular one: strip the
 * extension and try the known spellings. Nerd Fonts name the regular face
 * "...-Regular", so retry once without that suffix to find "...-Bold". */
static TTF_Font *open_variant(const char *font_path, float point_size,
                              const char *const *suffixes)
{
    char base_path[512];
    const char *extension;
    size_t base_length;
    TTF_Font *font;

    extension = strrchr(font_path, '.');
    if (!extension || (size_t)(extension - font_path) >= sizeof base_path)
        return NULL;
    memcpy(base_path, font_path, (size_t)(extension - font_path));
    base_path[extension - font_path] = '\0';

    font = try_variant_suffixes(base_path, point_size, suffixes);
    if (font)
        return font;

    base_length = strlen(base_path);
    if (base_length >= 8 &&
        (SDL_strcasecmp(base_path + base_length - 8, "-Regular") == 0 ||
         SDL_strcasecmp(base_path + base_length - 8, " Regular") == 0)) {
        base_path[base_length - 8] = '\0';
        return try_variant_suffixes(base_path, point_size, suffixes);
    }
    return NULL;
}

#if defined(__linux__) || defined(__APPLE__)
/* A native family can select a nonzero face inside a font collection. */
static TTF_Font *open_indexed_font(const char *path, int index, float point_size)
{
    SDL_PropertiesID props;
    TTF_Font *font;

    if (index == 0)
        return TTF_OpenFont(path, point_size);
    props = SDL_CreateProperties();
    if (!props)
        return NULL;
    if (!SDL_SetStringProperty(props, TTF_PROP_FONT_CREATE_FILENAME_STRING, path) ||
        !SDL_SetFloatProperty(props, TTF_PROP_FONT_CREATE_SIZE_FLOAT, point_size) ||
        !SDL_SetNumberProperty(props, TTF_PROP_FONT_CREATE_FACE_NUMBER, index)) {
        SDL_DestroyProperties(props);
        return NULL;
    }
    font = TTF_OpenFontWithProperties(props);
    SDL_DestroyProperties(props);
    return font;
}

static TTF_Font *open_native_variant(const char *name, const char *regular_path,
                                     float point_size, bool bold, bool italic,
                                     const char *const *suffixes)
{
    SDL_PathInfo info;
    char path[512];
    int index;
    TTF_Font *font;
    bool explicit_path = SDL_GetPathInfo(name, &info) && info.type == SDL_PATHTYPE_FILE;

    /* A user-specified file's adjacent faces take precedence over a different
     * installed copy of the same family. */
    if (explicit_path) {
        font = open_variant(regular_path, point_size, suffixes);
        if (font) return font;
    }
    if (font_lookup_face(name, bold, italic, path, sizeof path, &index)) {
        font = open_indexed_font(path, index, point_size);
        if (font) return font;
    }
    return explicit_path ? NULL : open_variant(regular_path, point_size, suffixes);
}
#endif

/* Open one face from the executable's resources. Null when this build has
 * no embedded font or the resource is missing. */
static TTF_Font *open_embedded(EmbeddedFontFace face, float point_size)
{
    const void *data = NULL;
    size_t size = 0;
    SDL_IOStream *stream;

    if (!embedded_font(face, &data, &size) || !data || size == 0)
        return NULL;
    stream = SDL_IOFromConstMem(data, size);
    if (!stream)
        return NULL;
    /* TTF_OpenFontIO closes the stream itself when loading fails. */
    return TTF_OpenFontIO(stream, true, point_size);
}

/* The built-in family. False when the executable does not carry it. */
static bool open_embedded_family(Glyphs *glyphs, float point_size)
{
    glyphs->regular = open_embedded(EMBEDDED_FONT_REGULAR, point_size);
    if (!glyphs->regular)
        return false;
    glyphs->bold = open_embedded(EMBEDDED_FONT_BOLD, point_size);
    glyphs->italic = open_embedded(EMBEDDED_FONT_ITALIC, point_size);
    if (!glyphs->italic && glyphs->regular) {
        /* When the family lacks dedicated italic faces,
         * synthesize an oblique/slanted face from the regular font. */
        glyphs->italic = open_embedded(EMBEDDED_FONT_REGULAR, point_size);
        if (glyphs->italic)
            TTF_SetFontStyle(glyphs->italic, TTF_STYLE_ITALIC);
    }

    glyphs->bold_italic = open_embedded(EMBEDDED_FONT_BOLD_ITALIC, point_size);
    if (!glyphs->bold_italic) {
        /* Synthesize bold-italic from bold (or regular if bold is missing). */
        EmbeddedFontFace base = glyphs->bold ? EMBEDDED_FONT_BOLD : EMBEDDED_FONT_REGULAR;
        glyphs->bold_italic = open_embedded(base, point_size);
        if (glyphs->bold_italic)
            TTF_SetFontStyle(glyphs->bold_italic,
                             TTF_STYLE_BOLD | TTF_STYLE_ITALIC);
    }
    return true;
}

bool glyphs_open_ex(Glyphs *glyphs, SDL_Renderer *renderer,
                    const char *font_path,
                    const char *const *user_fallbacks, int user_fallback_count,
                    float point_size, float display_scale)
{
    float scaled_size = point_size * display_scale;
    int advance = 0;
    int height = 0;
    int i;

    memset(glyphs, 0, sizeof *glyphs);
    glyphs->renderer = renderer;
    glyphs->cache_codepoints = GLYPH_MAX_CODEPOINT;
    glyphs->atlas_size = GLYPH_ATLAS_SIZE;
    {
        Sint64 max_size = SDL_GetNumberProperty(
            SDL_GetRendererProperties(renderer),
            SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, GLYPH_ATLAS_SIZE);
        if (max_size > 0 && max_size < glyphs->atlas_size)
            glyphs->atlas_size = (int)max_size;
    }

    glyphs->cache = (Glyph *)calloc((size_t)GLYPH_STYLE_COUNT *
                                    glyphs->cache_codepoints, sizeof(Glyph));
    glyphs->extra_cache = (GlyphExtraEntry *)calloc(GLYPH_EXTRA_BUCKETS,
                                                    sizeof(GlyphExtraEntry));
    glyphs->clusters = (GlyphClusterEntry *)calloc(GLYPH_CLUSTER_BUCKETS,
                                                   sizeof(GlyphClusterEntry));
    glyphs->shaped_cache = (ShapedGlyphEntry *)calloc(GLYPH_SHAPED_BUCKETS,
                                                      sizeof(ShapedGlyphEntry));
    if (!glyphs->cache || !glyphs->extra_cache || !glyphs->clusters ||
        !glyphs->shaped_cache) {
        glyphs_close(glyphs);
        return false;
    }

    if (font_path) {
#if defined(__linux__) || defined(__APPLE__)
        char resolved[512];
        const char *regular_path = font_path;
        int index = 0;
        if (font_lookup_face(font_path, false, false, resolved, sizeof resolved, &index))
            regular_path = resolved;
        glyphs->regular = open_indexed_font(regular_path, index, scaled_size);
        if (glyphs->regular) {
            const char *variant_name = font_path;
            if (SDL_strcasecmp(font_path, "monospace") == 0 ||
                SDL_strcasecmp(font_path, "sans-serif") == 0 ||
                SDL_strcasecmp(font_path, "serif") == 0) {
                const char *family = TTF_GetFontFamilyName(glyphs->regular);
                if (family && family[0]) variant_name = family;
            }
            glyphs->bold = open_native_variant(variant_name, regular_path, scaled_size,
                                               true, false, BOLD_SUFFIXES);
            glyphs->italic = open_native_variant(variant_name, regular_path, scaled_size,
                                                 false, true, ITALIC_SUFFIXES);
            glyphs->bold_italic = open_native_variant(variant_name, regular_path, scaled_size,
                                                      true, true, BOLD_ITALIC_SUFFIXES);
        }
#else
        glyphs->regular = TTF_OpenFont(font_path, scaled_size);
        if (glyphs->regular) {
            glyphs->bold = open_variant(font_path, scaled_size, BOLD_SUFFIXES);
            glyphs->italic = open_variant(font_path, scaled_size,
                                          ITALIC_SUFFIXES);
            if (!glyphs->italic) {
                /* Synthesize italic/oblique when font file has no separate italic face */
                glyphs->italic = TTF_OpenFont(font_path, scaled_size);
                if (glyphs->italic)
                    TTF_SetFontStyle(glyphs->italic, TTF_STYLE_ITALIC);
            }
            glyphs->bold_italic = open_variant(font_path, scaled_size,
                                               BOLD_ITALIC_SUFFIXES);
            if (!glyphs->bold_italic) {
                /* Synthesize bold-italic from bold or regular */
                glyphs->bold_italic = glyphs->bold ? open_variant(font_path, scaled_size, BOLD_SUFFIXES)
                                                   : TTF_OpenFont(font_path, scaled_size);
                if (glyphs->bold_italic)
                    TTF_SetFontStyle(glyphs->bold_italic,
                                     TTF_STYLE_BOLD | TTF_STYLE_ITALIC);
            }
        }
#endif
    }

    if (!glyphs->regular) {
        /* No path, or the requested font could not be opened: the built-in
         * family is both the default and the fallback. */
        if (!open_embedded_family(glyphs, scaled_size)) {
            glyphs_close(glyphs);
            return false;
        }
        glyphs->built_in = true;
    } else {
        /* A font from disk may lack symbols in the output; its regular
         * built-in counterpart fills those codepoints in. */
        glyphs->fallback = open_embedded(EMBEDDED_FONT_REGULAR, scaled_size);
    }

    /* User-configured fallback chain from [font] fallback = [...]. */
    for (i = 0; i < user_fallback_count &&
                glyphs->user_fallback_count < GLYPH_MAX_USER_FALLBACKS; i++) {
        char resolved[512];
        const char *path;
        TTF_Font *face;

        if (!user_fallbacks || !user_fallbacks[i] || !user_fallbacks[i][0])
            continue;
#if defined(__linux__) || defined(__APPLE__)
        {
            int index = 0;
            path = font_lookup_face(user_fallbacks[i], false, false, resolved,
                                    sizeof resolved, &index) ? resolved : user_fallbacks[i];
            face = open_indexed_font(path, index, scaled_size);
        }
#else
        path = font_lookup_path(user_fallbacks[i], resolved, sizeof resolved)
                   ? resolved
                   : user_fallbacks[i];
        face = TTF_OpenFont(path, scaled_size);
#endif
        if (face) {
            int slot = glyphs->user_fallback_count++;
            glyphs->user_fallbacks[slot] = face;
            glyphs->user_fallback_color[slot] = path_is_color_emoji(path);
        }
    }

    /* System CJK and colour-emoji fallback fonts. */
    for (i = 0; SYSTEM_FALLBACK_FAMILIES[i] &&
                glyphs->sys_fallback_count < GLYPH_MAX_SYS_FALLBACKS; i++) {
        char resolved[512];
        TTF_Font *face;

#if defined(__linux__) || defined(__APPLE__)
        {
            int index;
            if (!font_lookup_face(SYSTEM_FALLBACK_FAMILIES[i], false, false,
                                  resolved, sizeof resolved, &index))
                continue;
            face = open_indexed_font(resolved, index, scaled_size);
        }
#else
        if (!font_lookup_path(SYSTEM_FALLBACK_FAMILIES[i], resolved,
                              sizeof resolved))
            continue;
        face = TTF_OpenFont(resolved, scaled_size);
#endif
        if (face) {
            int slot = glyphs->sys_fallback_count++;
            glyphs->sys_fallbacks[slot] = face;
            glyphs->sys_fallback_color[slot] = path_is_color_emoji(resolved);
        }
    }

    /* Symbols Nerd Font Mono, compiled in, as the last-resort face for
     * symbols. Opened whether the main font came from disk or is built-in. */
    glyphs->symbol_fallback =
        open_embedded(EMBEDDED_FONT_SYMBOLS_MONO, scaled_size);

    apply_family_hinting(glyphs);

    /* The cell is as wide as 'M' advances and as tall as the line. */
    if (!TTF_GetStringSize(glyphs->regular, "M", 0, &advance, &height) ||
        advance <= 0)
        advance = 10;
    glyphs->natural_cell_width = advance;
    glyphs->natural_cell_height = TTF_GetFontHeight(glyphs->regular);
    if (glyphs->natural_cell_height <= 0)
        glyphs->natural_cell_height = height > 0 ? height : 16;
    glyphs->cell_width = glyphs->natural_cell_width;
    glyphs->cell_height = glyphs->natural_cell_height;
    glyphs->glyph_offset_x = 0;
    glyphs->glyph_offset_y = 0;
    (void)shaping_create(glyphs);
    return true;
}

void glyphs_set_cell_scale(Glyphs *glyphs, float width_scale,
                           float height_scale)
{
    int scaled_w, scaled_h;

    if (!glyphs || glyphs->natural_cell_width <= 0 ||
        glyphs->natural_cell_height <= 0)
        return;
    if (width_scale < 0.5f)
        width_scale = 0.5f;
    if (width_scale > 3.0f)
        width_scale = 3.0f;
    if (height_scale < 0.5f)
        height_scale = 0.5f;
    if (height_scale > 3.0f)
        height_scale = 3.0f;

    scaled_w = (int)((float)glyphs->natural_cell_width * width_scale + 0.5f);
    scaled_h = (int)((float)glyphs->natural_cell_height * height_scale + 0.5f);
    if (scaled_w < 1)
        scaled_w = 1;
    if (scaled_h < 1)
        scaled_h = 1;
    glyphs->cell_width = scaled_w;
    glyphs->cell_height = scaled_h;
    glyphs->glyph_offset_x = (scaled_w - glyphs->natural_cell_width) / 2;
    glyphs->glyph_offset_y = (scaled_h - glyphs->natural_cell_height) / 2;
}

void glyphs_set_rendering(Glyphs *glyphs, GlyphRenderMode mode, bool dark_bg)
{
    if (!glyphs)
        return;
    if (mode != GLYPH_RENDER_STANDARD && mode != GLYPH_RENDER_GAMMA &&
        mode != GLYPH_RENDER_HIDPI)
        mode = GLYPH_RENDER_STANDARD;
    if (glyphs->render_mode == mode && glyphs->dark_bg == dark_bg &&
        glyphs->use_alpha_lut == (mode == GLYPH_RENDER_GAMMA))
        return;

    glyphs->render_mode = mode;
    glyphs->dark_bg = dark_bg;
    if (mode == GLYPH_RENDER_GAMMA) {
        build_gamma_lut(glyphs->alpha_lut, dark_bg);
        glyphs->use_alpha_lut = true;
    } else {
        glyphs->use_alpha_lut = false;
    }
    apply_family_hinting(glyphs);
    glyphs_reset(glyphs);
}

bool glyphs_open(Glyphs *glyphs, SDL_Renderer *renderer, const char *font_path,
                 float point_size, float display_scale)
{
    return glyphs_open_ex(glyphs, renderer, font_path, NULL, 0, point_size,
                          display_scale);
}

bool glyphs_open_statusbar(Glyphs *glyphs, SDL_Renderer *renderer,
                           const char *font_path, float point_size,
                           float display_scale)
{
    float scaled_size = point_size * display_scale;
    int advance = 0;
    int height = 0;
    int i;

    memset(glyphs, 0, sizeof *glyphs);
    glyphs->renderer = renderer;
    glyphs->cache_codepoints = GLYPH_STATUSBAR_CODEPOINTS;
    glyphs->atlas_size = GLYPH_STATUSBAR_ATLAS_SIZE;
    {
        Sint64 max_size = SDL_GetNumberProperty(
            SDL_GetRendererProperties(renderer),
            SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, GLYPH_STATUSBAR_ATLAS_SIZE);
        if (max_size > 0 && max_size < glyphs->atlas_size)
            glyphs->atlas_size = (int)max_size;
    }

    glyphs->cache = (Glyph *)calloc((size_t)GLYPH_STYLE_COUNT *
                                    glyphs->cache_codepoints, sizeof(Glyph));
    glyphs->extra_cache = (GlyphExtraEntry *)calloc(GLYPH_EXTRA_BUCKETS,
                                                    sizeof(GlyphExtraEntry));
    glyphs->clusters = (GlyphClusterEntry *)calloc(GLYPH_CLUSTER_BUCKETS,
                                                   sizeof(GlyphClusterEntry));
    glyphs->shaped_cache = (ShapedGlyphEntry *)calloc(GLYPH_SHAPED_BUCKETS,
                                                      sizeof(ShapedGlyphEntry));
    if (!glyphs->cache || !glyphs->extra_cache || !glyphs->clusters ||
        !glyphs->shaped_cache) {
        glyphs_close(glyphs);
        return false;
    }

    if (font_path) {
#if defined(__linux__) || defined(__APPLE__)
        char resolved[512];
        const char *regular_path = font_path;
        int index = 0;
        if (font_lookup_face(font_path, false, false, resolved, sizeof resolved, &index))
            regular_path = resolved;
        glyphs->regular = open_indexed_font(regular_path, index, scaled_size);
        if (glyphs->regular) {
            const char *variant_name = font_path;
            if (SDL_strcasecmp(font_path, "monospace") == 0 ||
                SDL_strcasecmp(font_path, "sans-serif") == 0 ||
                SDL_strcasecmp(font_path, "serif") == 0) {
                const char *family = TTF_GetFontFamilyName(glyphs->regular);
                if (family && family[0]) variant_name = family;
            }
            glyphs->bold = open_native_variant(variant_name, regular_path, scaled_size,
                                               true, false, BOLD_SUFFIXES);
            glyphs->italic = open_native_variant(variant_name, regular_path, scaled_size,
                                                 false, true, ITALIC_SUFFIXES);
            glyphs->bold_italic = open_native_variant(variant_name, regular_path, scaled_size,
                                                      true, true, BOLD_ITALIC_SUFFIXES);
        }
#else
        glyphs->regular = TTF_OpenFont(font_path, scaled_size);
        if (glyphs->regular) {
            glyphs->bold = open_variant(font_path, scaled_size, BOLD_SUFFIXES);
            glyphs->italic = open_variant(font_path, scaled_size,
                                          ITALIC_SUFFIXES);
            if (!glyphs->italic) {
                /* Synthesize italic/oblique when font file has no separate italic face */
                glyphs->italic = TTF_OpenFont(font_path, scaled_size);
                if (glyphs->italic)
                    TTF_SetFontStyle(glyphs->italic, TTF_STYLE_ITALIC);
            }
            glyphs->bold_italic = open_variant(font_path, scaled_size,
                                               BOLD_ITALIC_SUFFIXES);
            if (!glyphs->bold_italic) {
                /* Synthesize bold-italic from bold or regular */
                glyphs->bold_italic = glyphs->bold ? open_variant(font_path, scaled_size, BOLD_SUFFIXES)
                                                   : TTF_OpenFont(font_path, scaled_size);
                if (glyphs->bold_italic)
                    TTF_SetFontStyle(glyphs->bold_italic,
                                     TTF_STYLE_BOLD | TTF_STYLE_ITALIC);
            }
        }
#endif
    }

    if (!glyphs->regular) {
        if (!open_embedded_family(glyphs, scaled_size)) {
            glyphs_close(glyphs);
            return false;
        }
        glyphs->built_in = true;
    } else {
        glyphs->fallback = open_embedded(EMBEDDED_FONT_REGULAR, scaled_size);
    }

    /* System CJK and colour-emoji fallback fonts. */
    for (i = 0; SYSTEM_FALLBACK_FAMILIES[i] &&
                glyphs->sys_fallback_count < GLYPH_MAX_SYS_FALLBACKS; i++) {
        char resolved[512];
        TTF_Font *face;

#if defined(__linux__) || defined(__APPLE__)
        {
            int index;
            if (!font_lookup_face(SYSTEM_FALLBACK_FAMILIES[i], false, false,
                                  resolved, sizeof resolved, &index))
                continue;
            face = open_indexed_font(resolved, index, scaled_size);
        }
#else
        if (!font_lookup_path(SYSTEM_FALLBACK_FAMILIES[i], resolved,
                              sizeof resolved))
            continue;
        face = TTF_OpenFont(resolved, scaled_size);
#endif
        if (face) {
            int slot = glyphs->sys_fallback_count++;
            glyphs->sys_fallbacks[slot] = face;
            glyphs->sys_fallback_color[slot] = path_is_color_emoji(resolved);
        }
    }

    /* Symbols Nerd Font Mono, compiled in, as the last-resort face for
     * symbols. Opened whether the main font came from disk or is built-in. */
    glyphs->symbol_fallback =
        open_embedded(EMBEDDED_FONT_SYMBOLS_MONO, scaled_size);

    apply_family_hinting(glyphs);

    if (!TTF_GetStringSize(glyphs->regular, "M", 0, &advance, &height) ||
        advance <= 0)
        advance = 10;
    glyphs->natural_cell_width = advance;
    glyphs->natural_cell_height = TTF_GetFontHeight(glyphs->regular);
    if (glyphs->natural_cell_height <= 0)
        glyphs->natural_cell_height = height > 0 ? height : 16;
    glyphs->cell_width = glyphs->natural_cell_width;
    glyphs->cell_height = glyphs->natural_cell_height;
    glyphs->glyph_offset_x = 0;
    glyphs->glyph_offset_y = 0;
    (void)shaping_create(glyphs);
    return true;
}

static void atlas_destroy(Glyphs *glyphs)
{
    int i;

    for (i = 0; i < GLYPH_ATLAS_PAGES; i++) {
        if (glyphs->atlas[i].texture)
            SDL_DestroyTexture(glyphs->atlas[i].texture);
    }
    memset(glyphs->atlas, 0, sizeof glyphs->atlas);
    glyphs->atlas_clock = 0;
}

void glyphs_reset(Glyphs *glyphs)
{
    shaping_destroy(glyphs);
    atlas_destroy(glyphs);
    if (glyphs->cache)
        memset(glyphs->cache, 0, (size_t)GLYPH_STYLE_COUNT *
               glyphs->cache_codepoints * sizeof *glyphs->cache);
    if (glyphs->extra_cache)
        memset(glyphs->extra_cache, 0,
               GLYPH_EXTRA_BUCKETS * sizeof *glyphs->extra_cache);
    if (glyphs->clusters)
        memset(glyphs->clusters, 0,
               GLYPH_CLUSTER_BUCKETS * sizeof *glyphs->clusters);
    if (glyphs->shaped_cache)
        memset(glyphs->shaped_cache, 0,
               GLYPH_SHAPED_BUCKETS * sizeof *glyphs->shaped_cache);
    (void)shaping_create(glyphs);
}

void glyphs_close(Glyphs *glyphs)
{
    int i;

    shaping_destroy(glyphs);
    atlas_destroy(glyphs);
    free(glyphs->cache);
    free(glyphs->extra_cache);
    free(glyphs->clusters);
    free(glyphs->shaped_cache);
    for (i = 0; i < glyphs->user_fallback_count; i++) {
        if (glyphs->user_fallbacks[i])
            TTF_CloseFont(glyphs->user_fallbacks[i]);
    }
    for (i = 0; i < glyphs->sys_fallback_count; i++) {
        if (glyphs->sys_fallbacks[i])
            TTF_CloseFont(glyphs->sys_fallbacks[i]);
    }
#if defined(__linux__) || defined(__APPLE__)
    for (i = 0; i < glyphs->native_fallback_count; i++) {
        if (glyphs->native_fallbacks[i])
            TTF_CloseFont(glyphs->native_fallbacks[i]);
    }
#endif
    if (glyphs->fallback)
        TTF_CloseFont(glyphs->fallback);
    if (glyphs->symbol_fallback)
        TTF_CloseFont(glyphs->symbol_fallback);
    if (glyphs->bold_italic)
        TTF_CloseFont(glyphs->bold_italic);
    if (glyphs->italic)
        TTF_CloseFont(glyphs->italic);
    if (glyphs->bold)
        TTF_CloseFont(glyphs->bold);
    if (glyphs->regular)
        TTF_CloseFont(glyphs->regular);
    memset(glyphs, 0, sizeof *glyphs);
}

static inline int div_round(int n, int d)
{
    return (n + d / 2) / d;
}

static void fill_block_rect(SDL_Renderer *renderer, float x, float y,
                            float w, float h, SDL_Color color)
{
    SDL_FRect r;
    if (w <= 0.0f || h <= 0.0f)
        return;
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    SDL_RenderFillRect(renderer, &r);
}

/* Procedural rendering for Unicode Block Elements (U+2580 - U+259F).
 * Solid, fractional and quadrant blocks fill the entire cell geometry without
 * font-glyph or hinting gaps across adjacent rows and columns. */
static bool draw_block_element(Glyphs *glyphs, Uint32 codepoint, float x,
                               float y, SDL_Color color, float scale)
{
    int cell_w, cell_h;
    float w, h;

    if (codepoint < 0x2580 || codepoint > 0x259F)
        return false;
    if (codepoint >= 0x2591 && codepoint <= 0x2593)
        return false; /* Shade characters are handled by font glyphs / stipples */

    cell_w = glyphs->cell_width > 0 ? glyphs->cell_width : 10;
    cell_h = glyphs->cell_height > 0 ? glyphs->cell_height : 16;
    w = (float)cell_w * scale;
    h = (float)cell_h * scale;

    /* Center the block if scale != 1.0 */
    if (scale != 1.0f) {
        x -= (w - (float)cell_w) / 2.0f;
        y -= (h - (float)cell_h) / 2.0f;
    }

    /* Full block */
    if (codepoint == 0x2588) {
        fill_block_rect(glyphs->renderer, x, y, w, h, color);
        return true;
    }

    /* Upper half block (U+2580) and Upper 1/8 block (U+2594) */
    if (codepoint == 0x2580 || codepoint == 0x2594) {
        int fraction = codepoint == 0x2580 ? 4 : 1;
        int bh = div_round(fraction * cell_h, 8);
        fill_block_rect(glyphs->renderer, x, y, w, (float)bh * scale, color);
        return true;
    }

    /* Lower 1/8 through 7/8 blocks (U+2581 .. U+2587) */
    if (codepoint >= 0x2581 && codepoint <= 0x2587) {
        int fraction = (int)(codepoint - 0x2580);
        int y_off = div_round((8 - fraction) * cell_h, 8);
        int bh = cell_h - y_off;
        fill_block_rect(glyphs->renderer, x, y + (float)y_off * scale, w,
                        (float)bh * scale, color);
        return true;
    }

    /* Left 7/8 down to 1/8 blocks (U+2589 .. U+258F) */
    if (codepoint >= 0x2589 && codepoint <= 0x258F) {
        int fraction = 8 - (int)(codepoint - 0x2588);
        int bw = div_round(fraction * cell_w, 8);
        fill_block_rect(glyphs->renderer, x, y, (float)bw * scale, h, color);
        return true;
    }

    /* Right half block (U+2590) and Right 1/8 block (U+2595) */
    if (codepoint == 0x2590 || codepoint == 0x2595) {
        int fraction = codepoint == 0x2590 ? 4 : 1;
        int x_off = div_round((8 - fraction) * cell_w, 8);
        int bw = cell_w - x_off;
        fill_block_rect(glyphs->renderer, x + (float)x_off * scale, y,
                        (float)bw * scale, h, color);
        return true;
    }

    /* Quadrants (U+2596 .. U+259F) */
    if (codepoint >= 0x2596 && codepoint <= 0x259F) {
        int w2 = div_round(cell_w, 2);
        int h2 = div_round(cell_h, 2);
        int w_rem = cell_w - w2;
        int h_rem = cell_h - h2;
        float fx_left = x;
        float fx_right = x + (float)w2 * scale;
        float fy_top = y;
        float fy_bottom = y + (float)h2 * scale;
        float fw_left = (float)w2 * scale;
        float fw_right = (float)w_rem * scale;
        float fh_top = (float)h2 * scale;
        float fh_bottom = (float)h_rem * scale;
        bool tl = false, tr = false, bl = false, br = false;

        switch (codepoint) {
        case 0x2596: bl = true; break;
        case 0x2597: br = true; break;
        case 0x2598: tl = true; break;
        case 0x2599: tl = bl = br = true; break;
        case 0x259A: tl = br = true; break;
        case 0x259B: tl = tr = bl = true; break;
        case 0x259C: tl = tr = br = true; break;
        case 0x259D: tr = true; break;
        case 0x259E: tr = bl = true; break;
        case 0x259F: tr = bl = br = true; break;
        default: break;
        }

        if (tl) fill_block_rect(glyphs->renderer, fx_left, fy_top, fw_left, fh_top, color);
        if (tr) fill_block_rect(glyphs->renderer, fx_right, fy_top, fw_right, fh_top, color);
        if (bl) fill_block_rect(glyphs->renderer, fx_left, fy_bottom, fw_left, fh_bottom, color);
        if (br) fill_block_rect(glyphs->renderer, fx_right, fy_bottom, fw_right, fh_bottom, color);
        return true;
    }

    return false;
}

/* Procedural rendering for Box Drawing characters (U+2500 - U+257B except the
 * mixed-weight half-lines U+257C - U+257F). The font rasterizes each form into
 * its own hinted bitmap whose height and bearings differ slightly from the
 * cell, so a border that repeats a vertical or joins it to a tee shows seams
 * and a shifting stem. Drawing the strokes on the cell grid keeps every stem
 * in the same column, every arm meeting at a cell edge, and adjacent rows
 * connected. Single, heavy, doubled and mixed single/double forms all use
 * the same grid so a plain stroke, a junction and a doubled junction share
 * one stem column and one pair of rails. */
#define BOX_UP    1u
#define BOX_DOWN  2u
#define BOX_LEFT  4u
#define BOX_RIGHT 8u

#define BOX_LIGHT  1u
#define BOX_HEAVY  2u
#define BOX_DOUBLE 3u

typedef struct BoxShape {
    Uint32 codepoint;
    Uint8  sides;
    Uint8  h;      /* horizontal style: BOX_LIGHT/HEAVY/DOUBLE or 0 */
    Uint8  v;      /* vertical style: BOX_LIGHT/HEAVY/DOUBLE or 0 */
    Uint8  dashes; /* 0 = solid, otherwise dashes per cell */
} BoxShape;

static const BoxShape box_shapes[] = {
    { 0x2500, BOX_LEFT | BOX_RIGHT, BOX_LIGHT, 0, 0 },
    { 0x2501, BOX_LEFT | BOX_RIGHT, BOX_HEAVY, 0, 0 },
    { 0x2502, BOX_UP | BOX_DOWN, 0, BOX_LIGHT, 0 },
    { 0x2503, BOX_UP | BOX_DOWN, 0, BOX_HEAVY, 0 },
    { 0x2504, BOX_LEFT | BOX_RIGHT, BOX_LIGHT, 0, 3 },
    { 0x2505, BOX_LEFT | BOX_RIGHT, BOX_HEAVY, 0, 3 },
    { 0x2506, BOX_UP | BOX_DOWN, 0, BOX_LIGHT, 3 },
    { 0x2507, BOX_UP | BOX_DOWN, 0, BOX_HEAVY, 3 },
    { 0x2508, BOX_LEFT | BOX_RIGHT, BOX_LIGHT, 0, 4 },
    { 0x2509, BOX_LEFT | BOX_RIGHT, BOX_HEAVY, 0, 4 },
    { 0x250A, BOX_UP | BOX_DOWN, 0, BOX_LIGHT, 4 },
    { 0x250B, BOX_UP | BOX_DOWN, 0, BOX_HEAVY, 4 },
    { 0x250C, BOX_DOWN | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x250F, BOX_DOWN | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2510, BOX_DOWN | BOX_LEFT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2513, BOX_DOWN | BOX_LEFT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2514, BOX_UP | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2517, BOX_UP | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2518, BOX_UP | BOX_LEFT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x251B, BOX_UP | BOX_LEFT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x251C, BOX_UP | BOX_DOWN | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2523, BOX_UP | BOX_DOWN | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2524, BOX_UP | BOX_DOWN | BOX_LEFT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x252B, BOX_UP | BOX_DOWN | BOX_LEFT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x252C, BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2533, BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2534, BOX_UP | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x253B, BOX_UP | BOX_LEFT | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x253C, BOX_UP | BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x254B, BOX_UP | BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_HEAVY, BOX_HEAVY, 0 },
    { 0x2550, BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, 0, 0 },
    { 0x2551, BOX_UP | BOX_DOWN, 0, BOX_DOUBLE, 0 },
    { 0x2552, BOX_DOWN | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2553, BOX_DOWN | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2554, BOX_DOWN | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x2555, BOX_DOWN | BOX_LEFT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2556, BOX_DOWN | BOX_LEFT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2557, BOX_DOWN | BOX_LEFT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x2558, BOX_UP | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2559, BOX_UP | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x255A, BOX_UP | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x255B, BOX_UP | BOX_LEFT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x255C, BOX_UP | BOX_LEFT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x255D, BOX_UP | BOX_LEFT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x255E, BOX_UP | BOX_DOWN | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x255F, BOX_UP | BOX_DOWN | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2560, BOX_UP | BOX_DOWN | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x2561, BOX_UP | BOX_DOWN | BOX_LEFT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2562, BOX_UP | BOX_DOWN | BOX_LEFT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2563, BOX_UP | BOX_DOWN | BOX_LEFT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x2564, BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2565, BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2566, BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x2567, BOX_UP | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x2568, BOX_UP | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x2569, BOX_UP | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x256A, BOX_UP | BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_LIGHT, 0 },
    { 0x256B, BOX_UP | BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_LIGHT, BOX_DOUBLE, 0 },
    { 0x256C, BOX_UP | BOX_DOWN | BOX_LEFT | BOX_RIGHT, BOX_DOUBLE, BOX_DOUBLE, 0 },
    { 0x256D, BOX_DOWN | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x256E, BOX_DOWN | BOX_LEFT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x256F, BOX_UP | BOX_LEFT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2570, BOX_UP | BOX_RIGHT, BOX_LIGHT, BOX_LIGHT, 0 },
    { 0x2574, BOX_LEFT, BOX_LIGHT, 0, 0 },
    { 0x2575, BOX_UP, 0, BOX_LIGHT, 0 },
    { 0x2576, BOX_RIGHT, BOX_LIGHT, 0, 0 },
    { 0x2577, BOX_DOWN, 0, BOX_LIGHT, 0 },
    { 0x2578, BOX_LEFT, BOX_HEAVY, 0, 0 },
    { 0x2579, BOX_UP, 0, BOX_HEAVY, 0 },
    { 0x257A, BOX_RIGHT, BOX_HEAVY, 0, 0 },
    { 0x257B, BOX_DOWN, 0, BOX_HEAVY, 0 },
};

/* The strokes for one axis. A light/heavy axis is a single band; a doubled
 * axis is two thin bands straddling the same centre, so a doubled rail lines
 * up with a plain one and both sides of a mixed junction keep one grid. */
typedef struct BoxBand {
    int pos[2];
    int thick[2];
    int count;
} BoxBand;

static BoxBand box_band(int length, unsigned style)
{
    BoxBand band = { { 0, 0 }, { 1, 1 }, 1 };
    int thickness;

    if (style == BOX_DOUBLE) {
        int p = (length - 3) / 2;

        if (p < 0)
            p = 0;
        band.count = 2;
        band.pos[0] = p;
        band.pos[1] = p + 2;
        if (band.pos[1] >= length && length > 0)
            band.pos[1] = length - 1;
    } else {
        thickness = style == BOX_HEAVY ? 2 : 1;
        if (thickness > length)
            thickness = length > 0 ? length : 1;
        band.pos[0] = (length - thickness) / 2;
        if (band.pos[0] < 0)
            band.pos[0] = 0;
        band.thick[0] = thickness;
    }
    return band;
}

static bool draw_box_drawing(Glyphs *glyphs, Uint32 codepoint, float x,
                             float y, SDL_Color color, float scale)
{
    int cell_w, cell_h;
    unsigned sides = 0, dashes = 0, h_style = 0, v_style = 0;
    bool up, down, left, right, rounded, corner;
    int side_count, h_outer, h_inner, v_outer, v_inner;
    BoxBand hb, vb;
    int i, j;
    size_t k;

    for (k = 0; k < SDL_arraysize(box_shapes); k++) {
        if (box_shapes[k].codepoint == codepoint) {
            sides = box_shapes[k].sides;
            h_style = box_shapes[k].h;
            v_style = box_shapes[k].v;
            dashes = box_shapes[k].dashes;
            break;
        }
    }
    if (!sides)
        return false;

    cell_w = glyphs->cell_width > 0 ? glyphs->cell_width : 10;
    cell_h = glyphs->cell_height > 0 ? glyphs->cell_height : 16;
    if (scale != 1.0f) {
        x -= ((float)cell_w * scale - (float)cell_w) / 2.0f;
        y -= ((float)cell_h * scale - (float)cell_h) / 2.0f;
    }
    up = (sides & BOX_UP) != 0;
    down = (sides & BOX_DOWN) != 0;
    left = (sides & BOX_LEFT) != 0;
    right = (sides & BOX_RIGHT) != 0;
    rounded = codepoint >= 0x256D && codepoint <= 0x2570;
    side_count = (up ? 1 : 0) + (down ? 1 : 0) +
                 (left ? 1 : 0) + (right ? 1 : 0);
    corner = !rounded && side_count == 2 && !(up && down) && !(left && right);

    hb = box_band(cell_h, h_style);
    vb = box_band(cell_w, v_style);

    if (rounded) {
        int cx = vb.pos[0], cy = hb.pos[0];
        int thickness = hb.thick[0];
        int radius = 2;
        int sx = right ? 1 : -1;
        int sy = down ? 1 : -1;
        int hx, vy, step;

        if (cx + radius >= cell_w || cy + radius >= cell_h)
            radius = 1;
        hx = cx + sx * radius;
        vy = cy + sy * radius;
        if (right)
            fill_block_rect(glyphs->renderer, x + (float)hx * scale,
                            y + (float)cy * scale,
                            (float)(cell_w - hx) * scale,
                            (float)thickness * scale, color);
        else
            fill_block_rect(glyphs->renderer, x,
                            y + (float)cy * scale,
                            (float)(hx + thickness) * scale,
                            (float)thickness * scale, color);
        if (down)
            fill_block_rect(glyphs->renderer, x + (float)cx * scale,
                            y + (float)vy * scale,
                            (float)thickness * scale,
                            (float)(cell_h - vy) * scale, color);
        else
            fill_block_rect(glyphs->renderer, x + (float)cx * scale,
                            y, (float)thickness * scale,
                            (float)(vy + thickness) * scale, color);
        for (step = 0; step <= radius; step++) {
            int px = cx + sx * (radius - step);
            int py = cy + sy * step;

            fill_block_rect(glyphs->renderer, x + (float)px * scale,
                            y + (float)py * scale, scale, scale, color);
        }
        return true;
    }

    if (dashes) {
        bool vertical = v_style != 0 && h_style == 0;
        int span = vertical ? cell_h : cell_w;
        int center = vertical ? vb.pos[0] : hb.pos[0];
        int thickness = vertical ? vb.thick[0] : hb.thick[0];
        int period = span / (int)dashes;
        int on = period > 1 ? period - 1 : 1;
        int dash;

        if (period < 1)
            period = 1;
        for (dash = 0; dash < (int)dashes; dash++) {
            int start = dash * period;
            int length = on;

            if (start >= span)
                break;
            if (start + length > span)
                length = span - start;
            if (!vertical)
                fill_block_rect(glyphs->renderer,
                                x + (float)start * scale,
                                y + (float)center * scale,
                                (float)length * scale,
                                (float)thickness * scale, color);
            else
                fill_block_rect(glyphs->renderer,
                                x + (float)center * scale,
                                y + (float)start * scale,
                                (float)thickness * scale,
                                (float)length * scale, color);
        }
        return true;
    }

    /* Half-lines (U+2574..U+257B) stop at the cell centre. They are the
     * terminal cap of a border, so they must share the full stroke's band
     * exactly; otherwise the last row shows a seam and a 1px width change. */
    if (side_count == 1) {
        if (h_style) {
            int x0 = left ? 0 : cell_w / 2;
            int x1 = right ? cell_w : (cell_w + 1) / 2;

            for (i = 0; i < hb.count; i++)
                fill_block_rect(glyphs->renderer,
                                x + (float)x0 * scale,
                                y + (float)hb.pos[i] * scale,
                                (float)(x1 - x0) * scale,
                                (float)hb.thick[i] * scale, color);
            return true;
        }
        if (v_style) {
            int y0 = up ? 0 : cell_h / 2;
            int y1 = down ? cell_h : (cell_h + 1) / 2;

            for (j = 0; j < vb.count; j++)
                fill_block_rect(glyphs->renderer,
                                x + (float)vb.pos[j] * scale,
                                y + (float)y0 * scale,
                                (float)vb.thick[j] * scale,
                                (float)(y1 - y0) * scale, color);
            return true;
        }
    }

    /* A doubled axis is two rails around the same centre as a plain stroke.
     * The outer rail of a corner joins the outer rail of the other axis and
     * the inner rail joins the inner, so mixed corners nest cleanly. */
    h_outer = down ? 0 : hb.count - 1;
    h_inner = down ? hb.count - 1 : 0;
    v_outer = right ? 0 : vb.count - 1;
    v_inner = right ? vb.count - 1 : 0;

    if (h_style) {
        for (i = 0; i < hb.count; i++) {
            int x0, x1;

            if (left && right) {
                x0 = 0;
                x1 = cell_w;
            } else if (corner) {
                bool outer = hb.count == 1 || i == h_outer;
                int vidx = outer ? v_outer : v_inner;

                if (left) {
                    x0 = 0;
                    x1 = vb.pos[vidx] + vb.thick[vidx];
                } else {
                    x0 = vb.pos[vidx];
                    x1 = cell_w;
                }
            } else if (left) {
                x0 = 0;
                x1 = vb.pos[0] + vb.thick[0];
            } else {
                x0 = vb.pos[vb.count - 1];
                x1 = cell_w;
            }
            fill_block_rect(glyphs->renderer,
                            x + (float)x0 * scale,
                            y + (float)hb.pos[i] * scale,
                            (float)(x1 - x0) * scale,
                            (float)hb.thick[i] * scale, color);
        }
    }
    if (v_style) {
        for (j = 0; j < vb.count; j++) {
            int y0, y1;

            if (up && down) {
                y0 = 0;
                y1 = cell_h;
            } else if (corner) {
                bool outer = vb.count == 1 || j == v_outer;
                int hidx = outer ? h_outer : h_inner;

                if (up) {
                    y0 = 0;
                    y1 = hb.pos[hidx] + hb.thick[hidx];
                } else {
                    y0 = hb.pos[hidx];
                    y1 = cell_h;
                }
            } else if (up) {
                y0 = 0;
                y1 = hb.pos[0] + hb.thick[0];
            } else {
                y0 = hb.pos[hb.count - 1];
                y1 = cell_h;
            }
            fill_block_rect(glyphs->renderer,
                            x + (float)vb.pos[j] * scale,
                            y + (float)y0 * scale,
                            (float)vb.thick[j] * scale,
                            (float)(y1 - y0) * scale, color);
        }
    }
    return true;
}

void glyphs_draw_text_scaled(Glyphs *glyphs, const char *text, size_t length,
                             float x, float y, bool bold, bool italic,
                             SDL_Color color, float scale)
{
    const char *cursor = text;
    size_t remaining = length;
    Uint32 first_codepoint;
    int slot;
    bool single, is_color = false, color_hint = false, fit_cell = false;
    bool prefer_emoji = false;
    uint8_t cell_span = 1;
    float ink_center_y = 0.0f;
    SDL_Rect crop;
    const SDL_Rect *crop_ptr = NULL;
    Glyph temporary = {0};
    Glyph *glyph;
    GlyphAtlasPage *page;
    TTF_Font *font;
    SDL_Surface *surface;
    SDL_Texture *texture;
    SDL_Color white = {255, 255, 255, 255};

    if (!text || length == 0)
        return;
    if (scale <= 0.0f)
        scale = 1.0f;
    first_codepoint = SDL_StepUTF8(&cursor, &remaining);
    if (first_codepoint == 0)
        return;
    single = remaining == 0;
    if (single && (draw_block_element(glyphs, first_codepoint, x, y, color,
                                      scale) ||
                   draw_box_drawing(glyphs, first_codepoint, x, y, color,
                                    scale)))
        return;
    slot = style_slot(glyphs, bold, italic);
    glyph = single ? glyph_lookup(glyphs, slot, first_codepoint) :
                     cluster_lookup(glyphs, slot, text, length, &temporary);

    if (glyph->tried && glyph->page == 0)
        return; /* No face has the base codepoint. */
    if (glyph->page) {
        page = &glyphs->atlas[glyph->page - 1];
        if (page->texture && page->generation == glyph->generation)
            goto draw_atlas;
    }
    glyph->page = 0;
    glyph->tried = false;
    cell_span = cluster_cell_span(text, length, &prefer_emoji);
    font = font_with_glyph(glyphs, slot, first_codepoint, prefer_emoji,
                           &color_hint, &fit_cell);
    if (!font) {
        glyph->tried = true;
        return;
    }
    surface = TTF_RenderText_Blended(font, text, length, white);
    if (!surface)
        return;
    /* Always inspect the actual glyph image rather than trusting the font's
     * filename alone: hybrid faces such as Segoe UI Emoji contain monochrome
     * geometric shapes alongside COLR glyphs, and forcing white modulation on
     * monochrome glyphs discards foreground colours. */
    is_color = text_has_color_glyph(font, text, length);
    crop.x = 0;
    crop.y = 0;
    crop.w = surface->w;
    crop.h = surface->h;
    ink_center_y = (float)surface->h * 0.5f;
    if (fit_cell || (!is_color && !single && color_hint)) {
        int min_x, max_x, min_y, max_y;
        bool has_color_pixels = false;
        int slot_width = glyphs->cell_width * (cell_span >= 2 ? 2 : 1);

        measure_surface_ink(surface, &min_x, &max_x, &min_y, &max_y,
                            &has_color_pixels);
        if (!is_color && !single && color_hint && has_color_pixels)
            is_color = true;
        if (min_y <= max_y)
            ink_center_y = (float)(min_y + max_y + 1) * 0.5f;
        if (fit_cell && slot_width > 0 && surface->w > slot_width &&
            min_x <= max_x) {
            int left_pad = min_x;
            int right_pad = surface->w - 1 - max_x;
            int trim = left_pad < right_pad ? left_pad : right_pad;

            if (trim > 0 && surface->w - 2 * trim > 0) {
                crop.x = trim;
                crop.w = surface->w - 2 * trim;
                crop_ptr = &crop;
            }
        }
    }
    glyph->is_color = is_color;
    glyph->fit_cell = fit_cell;
    glyph->cell_span = cell_span;
    {
        float q2 = ink_center_y * 4.0f + 0.5f;
        if (q2 < 0.0f)
            q2 = 0.0f;
        if (q2 > 65535.0f)
            q2 = 65535.0f;
        glyph->ink_center_y_q2 = (uint16_t)q2;
    }
    if (atlas_store(glyphs, surface, crop_ptr, glyph)) {
        SDL_DestroySurface(surface);
        page = &glyphs->atlas[glyph->page - 1];
        goto draw_atlas;
    }

    /* A glyph can be larger than an atlas page, or an upload may fail.
     * Draw it transiently and retry the atlas next time rather than dropping
     * it or retaining an unbounded dedicated texture. */
    if (glyphs->use_alpha_lut && !is_color) {
        SDL_Surface *mapped = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
        if (mapped) {
            int row_i, col_i;
            for (row_i = 0; row_i < mapped->h; row_i++) {
                Uint8 *row = (Uint8 *)mapped->pixels +
                             (size_t)row_i * mapped->pitch;
                for (col_i = 0; col_i < mapped->w; col_i++)
                    row[(size_t)col_i * 4 + 3] =
                        glyphs->alpha_lut[row[(size_t)col_i * 4 + 3]];
            }
            texture = SDL_CreateTextureFromSurface(glyphs->renderer, mapped);
            SDL_DestroySurface(mapped);
        } else {
            texture = SDL_CreateTextureFromSurface(glyphs->renderer, surface);
        }
    } else {
        texture = SDL_CreateTextureFromSurface(glyphs->renderer, surface);
    }
    if (texture) {
        SDL_FRect transient_src = {
            (float)crop.x, (float)crop.y, (float)crop.w, (float)crop.h
        };
        const SDL_FRect *src_arg = crop_ptr ? &transient_src : NULL;
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        draw_texture(glyphs, texture, src_arg, x, y, (float)crop.w,
                     (float)crop.h, color, scale, is_color, fit_cell,
                     cell_span, ink_center_y);
        if (single && bold && !glyphs->bold && !is_color)
            draw_texture(glyphs, texture, src_arg, x + 1.0f, y,
                         (float)crop.w, (float)crop.h, color, scale, false,
                         fit_cell, cell_span, ink_center_y);
        SDL_DestroyTexture(texture);
    }
    SDL_DestroySurface(surface);
    return;

draw_atlas:
    page->last_used = ++glyphs->atlas_clock;
    ink_center_y = (float)glyph->ink_center_y_q2 * 0.25f;
    draw_texture(glyphs, page->texture, &glyph->source, x, y,
                 glyph->source.w, glyph->source.h, color, scale,
                 glyph->is_color, glyph->fit_cell, glyph->cell_span,
                 ink_center_y);
    if (single && bold && !glyphs->bold && !glyph->is_color)
        draw_texture(glyphs, page->texture, &glyph->source, x + 1.0f, y,
                     glyph->source.w, glyph->source.h, color, scale, false,
                     glyph->fit_cell, glyph->cell_span, ink_center_y);
}

void glyphs_draw_text(Glyphs *glyphs, const char *text, size_t length,
                      float x, float y, bool bold, bool italic,
                      SDL_Color color)
{
    glyphs_draw_text_scaled(glyphs, text, length, x, y, bold, italic, color,
                            1.0f);
}

/* Runs are already positioned in glyph pixels, so they bypass the per-cell
 * texture fit/centre rules. */
static void draw_shaped_texture(Glyphs *glyphs, SDL_Texture *texture,
                                const SDL_FRect *source, float x, float y,
                                float width, float height, SDL_Color color,
                                bool is_color)
{
    SDL_FRect destination;

    destination.x = x;
    destination.y = y;
    destination.w = width;
    destination.h = height;
    if (is_color) {
        SDL_SetTextureColorMod(texture, 255, 255, 255);
        SDL_SetTextureAlphaMod(texture, color.a);
    } else {
        SDL_SetTextureColorMod(texture, color.r, color.g, color.b);
        SDL_SetTextureAlphaMod(texture, color.a);
    }
    (void)SDL_RenderTexture(glyphs->renderer, texture, source, &destination);
}

/* Shaped runs produce glyph indices, not codepoints, so ligature and
 * contextual-alternate glyphs get their own face/index cache. */
static Glyph *shaped_lookup(Glyphs *glyphs, TTF_Font *font,
                            uint32_t glyph_index)
{
    uint32_t hash, mask, probe;
    ShapedGlyphEntry *entry;

    if (!glyphs->shaped_cache || !font || glyph_index == 0)
        return NULL;
    hash = (glyph_index * 2654435761u) ^
           (uint32_t)(((uintptr_t)font >> 4) & 0xFFFFFFFFu);
    mask = GLYPH_SHAPED_BUCKETS - 1;
    for (probe = 0; probe < GLYPH_SHAPED_BUCKETS; probe++) {
        entry = &glyphs->shaped_cache[(hash + probe) & mask];
        if (entry->font == font && entry->glyph_index == glyph_index)
            return &entry->glyph;
        if (!entry->font) {
            memset(&entry->glyph, 0, sizeof entry->glyph);
            entry->font = font;
            entry->glyph_index = glyph_index;
            return &entry->glyph;
        }
    }
    entry = &glyphs->shaped_cache[hash & mask];
    memset(entry, 0, sizeof *entry);
    entry->font = font;
    entry->glyph_index = glyph_index;
    return &entry->glyph;
}

static void draw_shaped_glyph(Glyphs *glyphs, TTF_Font *font,
                              uint32_t glyph_index,
                              const SDL_Rect *source_rect, float x, float y,
                              SDL_Color color, bool bold)
{
    Glyph *glyph;
    GlyphAtlasPage *page;
    TTF_ImageType type = TTF_IMAGE_INVALID;
    SDL_Surface *surface;
    SDL_Texture *texture;
    SDL_FRect source;
    bool is_color;
    float width;
    float height;

    if (!source_rect || source_rect->w <= 0 || source_rect->h <= 0)
        return;
    glyph = shaped_lookup(glyphs, font, glyph_index);
    if (!glyph)
        return;
    if (glyph->tried && glyph->page == 0)
        return;
    width = (float)source_rect->w;
    height = (float)source_rect->h;

    if (glyph->page) {
        page = &glyphs->atlas[glyph->page - 1];
        if (page->texture && page->generation == glyph->generation) {
            source.x = glyph->source.x + (float)source_rect->x;
            source.y = glyph->source.y + (float)source_rect->y;
            source.w = width;
            source.h = height;
            page->last_used = ++glyphs->atlas_clock;
            draw_shaped_texture(glyphs, page->texture, &source, x, y, width,
                                height, color, glyph->is_color);
            if (bold && !glyphs->bold && !glyph->is_color)
                draw_shaped_texture(glyphs, page->texture, &source, x + 1.0f,
                                    y, width, height, color, false);
            return;
        }
    }

    glyph->page = 0;
    glyph->tried = false;
    surface = TTF_GetGlyphImageForIndex(font, glyph_index, &type);
    if (!surface) {
        glyph->tried = true;
        return;
    }
    is_color = type == TTF_IMAGE_COLOR;
    glyph->is_color = is_color;
    source.x = (float)source_rect->x;
    source.y = (float)source_rect->y;
    source.w = width;
    source.h = height;

    if (atlas_store(glyphs, surface, NULL, glyph)) {
        SDL_DestroySurface(surface);
        page = &glyphs->atlas[glyph->page - 1];
        page->last_used = ++glyphs->atlas_clock;
        source.x = glyph->source.x + (float)source_rect->x;
        source.y = glyph->source.y + (float)source_rect->y;
        draw_shaped_texture(glyphs, page->texture, &source, x, y, width,
                            height, color, is_color);
        if (bold && !glyphs->bold && !is_color)
            draw_shaped_texture(glyphs, page->texture, &source, x + 1.0f, y,
                                width, height, color, false);
        return;
    }

    /* Oversized or atlas-hostile glyphs still draw, just without caching. */
    texture = SDL_CreateTextureFromSurface(glyphs->renderer, surface);
    if (texture) {
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        draw_shaped_texture(glyphs, texture, &source, x, y, width, height,
                            color, is_color);
        if (bold && !glyphs->bold && !is_color)
            draw_shaped_texture(glyphs, texture, &source, x + 1.0f, y, width,
                                height, color, false);
        SDL_DestroyTexture(texture);
    }
    SDL_DestroySurface(surface);
}

bool glyphs_can_join_run(const Glyphs *glyphs, const char *text, size_t length,
                         bool bold, bool italic)
{
    TTF_Font *font;
    unsigned char codepoint;

    if (!glyphs || !glyphs->text_scratch || !glyphs->text_cluster || !text ||
        length != 1)
        return false;
    codepoint = (unsigned char)text[0];
    /* Printable ASCII only. Control characters, wide characters, emoji and
     * combining clusters keep the per-cell path and its fallback chain. */
    if (codepoint < 0x20 || codepoint > 0x7E)
        return false;
    font = font_for_slot(glyphs, style_slot(glyphs, bold, italic));
    return font && TTF_FontHasGlyph(font, (Uint32)codepoint);
}

static bool is_ligature_punct(unsigned char c)
{
    return c > 0x20 && c < 0x7f &&
           !((c >= '0' && c <= '9') ||
             (c >= 'A' && c <= 'Z') ||
             (c >= 'a' && c <= 'z'));
}

/* Shape one ligature-eligible span through HarfBuzz and draw its glyphs
 * anchored to the terminal cell grid. */
static bool shape_span(Glyphs *glyphs, TTF_Font *font, const char *text,
                       size_t length, float x, float y, bool bold,
                       SDL_Color color)
{
    TTF_TextData *data;
    int i;

    if (!TTF_SetTextFont(glyphs->text_scratch, font) ||
        !TTF_SetTextString(glyphs->text_scratch, text, length) ||
        !TTF_UpdateText(glyphs->text_scratch))
        return false;
    data = glyphs->text_scratch->internal;
    if (!data)
        return false;

    {
        int previous_offset = -1;

        for (i = 0; i < data->num_ops; i++) {
            const TTF_CopyOperation *op;
            size_t start, end;
            int next, same;

            if (data->ops[i].cmd != TTF_DRAW_COMMAND_COPY)
                continue;
            op = &data->ops[i].copy;
            if (op->text_offset < 0 || (size_t)op->text_offset >= length)
                continue;

            /* HarfBuzz reports a ligature's cluster as the offset of its
             * last input character. The bytes between the previous glyph's
             * offset and this one are the cluster, including spaces that
             * produced no glyph operation of their own. */
            start = (size_t)(previous_offset + 1);
            end = (size_t)op->text_offset + 1;
            if (end > length)
                end = length;
            if (start >= end)
                start = (size_t)op->text_offset;

            /* Several glyphs can share one cluster. */
            next = i + 1;
            same = 1;
            while (next < data->num_ops) {
                if (data->ops[next].cmd == TTF_DRAW_COMMAND_COPY &&
                    data->ops[next].copy.text_offset != op->text_offset)
                    break;
                if (data->ops[next].cmd == TTF_DRAW_COMMAND_COPY)
                    same++;
                next++;
            }

            if (end - start == 1 && same == 1) {
                TTF_Font *glyph_font = op->glyph_font ? op->glyph_font : font;
                int minx, maxx, miny, maxy, advance;

                /* One cell: place the glyph from its own bearing, not from
                 * the run's accumulated font advances, so cells never
                 * drift. */
                if (TTF_GetGlyphMetrics(glyph_font,
                        (Uint32)(unsigned char)text[start], &minx, &maxx,
                        &miny, &maxy, &advance)) {
                    draw_shaped_glyph(glyphs, glyph_font, op->glyph_index,
                                      &op->src,
                                      x + (float)start *
                                            (float)glyphs->cell_width
                                        + (float)glyphs->glyph_offset_x
                                        + (float)minx,
                                      y + (float)glyphs->glyph_offset_y +
                                            (float)op->dst.y,
                                      color, bold);
                }
            } else {
                /* A ligature or other multi-cell cluster: shape just this
                 * substring so its operations are relative to the cluster's
                 * own origin, then put every glyph back on the cell grid
                 * from its own text offset. Anchoring the cluster once and
                 * trusting the shaped x advances would drift by the rounding
                 * error of every space the cluster spans - a whole cell on
                 * long indents. */
                float cluster_x = x + (float)start *
                                      (float)glyphs->cell_width;

                if (TTF_SetTextFont(glyphs->text_cluster, font) &&
                    TTF_SetTextString(glyphs->text_cluster, text + start,
                                      end - start) &&
                    TTF_UpdateText(glyphs->text_cluster)) {
                    TTF_TextData *cluster = glyphs->text_cluster->internal;
                    int k;
                    int cluster_prev = -1;

                    for (k = 0; cluster && k < cluster->num_ops; k++) {
                        const TTF_CopyOperation *cluster_op;
                        TTF_Font *cluster_font;
                        int offset, first, next_op, m;
                        int minx, maxx, miny, maxy, advance;
                        float base;

                        if (cluster->ops[k].cmd != TTF_DRAW_COMMAND_COPY)
                            continue;
                        cluster_op = &cluster->ops[k].copy;
                        offset = cluster_op->text_offset;
                        if (offset < 0 || (size_t)offset >= end - start)
                            continue;

                        /* Several glyphs can share one cluster. */
                        next_op = k + 1;
                        while (next_op < cluster->num_ops) {
                            if (cluster->ops[next_op].cmd ==
                                    TTF_DRAW_COMMAND_COPY &&
                                cluster->ops[next_op].copy.text_offset !=
                                    offset)
                                break;
                            next_op++;
                        }

                        /* A shaped cluster reports a ligature against the
                         * last character it covers, like the run does, so
                         * the covered cells reach back to the previous
                         * glyph; spaces in that gap are not part of it and
                         * a plain glyph covers only its own cell. */
                        first = cluster_prev + 1;
                        while (first < offset && text[start + first] == ' ')
                            first++;

                        cluster_font = cluster_op->glyph_font
                                           ? cluster_op->glyph_font : font;
                        if (!TTF_GetGlyphMetrics(cluster_font,
                                (Uint32)(unsigned char)text[start + first],
                                &minx, &maxx, &miny, &maxy, &advance)) {
                            k = next_op - 1;
                            cluster_prev = offset;
                            continue;
                        }
                        /* A ligature glyph starts in the cell of the first
                         * character it covers, exactly like the single-cell
                         * path; its image is as wide as the ligature. */
                        base = cluster_x +
                               (float)first * (float)glyphs->cell_width +
                               (float)glyphs->glyph_offset_x +
                               (float)minx;
                        draw_shaped_glyph(glyphs, cluster_font,
                                          cluster_op->glyph_index,
                                          &cluster_op->src, base,
                                          y + (float)glyphs->glyph_offset_y +
                                              (float)cluster_op->dst.y,
                                          color, bold);
                        /* Extra glyphs of the same cluster (a base plus its
                         * combining marks) keep their shaped offset from the
                         * cluster's first glyph. */
                        for (m = k + 1; m < next_op; m++) {
                            const TTF_CopyOperation *mark;

                            if (cluster->ops[m].cmd != TTF_DRAW_COMMAND_COPY)
                                continue;
                            mark = &cluster->ops[m].copy;
                            draw_shaped_glyph(glyphs,
                                              mark->glyph_font
                                                  ? mark->glyph_font : font,
                                              mark->glyph_index, &mark->src,
                                              base + (float)(mark->dst.x -
                                                             cluster_op->dst.x),
                                              y + (float)glyphs->glyph_offset_y +
                                                  (float)mark->dst.y,
                                              color, bold);
                        }
                        k = next_op - 1;
                        cluster_prev = offset;
                    }
                }
            }

            previous_offset = op->text_offset;
            i = next - 1;
        }
    }
    return true;
}

/* Programming font ligatures require adjacent operator/punctuation pairs
 * (e.g. ->, !=, ===, <=, //, ::) or a few known sequences like 0x / www.
 * Shape only those contiguous spans through HarfBuzz and draw all surrounding
 * plain cells via glyphs_draw_text so alphanumeric text never shifts when a
 * cursor or style change splits a run. */
bool glyphs_draw_run(Glyphs *glyphs, const char *text, size_t length,
                     float x, float y, bool bold, bool italic,
                     SDL_Color color)
{
    TTF_Font *font;
    size_t pos = 0;

    if (!glyphs || !glyphs->text_scratch || !glyphs->text_cluster || !text ||
        length == 0)
        return false;
    font = font_for_slot(glyphs, style_slot(glyphs, bold, italic));
    if (!font)
        return false;

    while (pos < length) {
        size_t span_end = pos;

        if (is_ligature_punct((unsigned char)text[pos])) {
            while (span_end < length &&
                   is_ligature_punct((unsigned char)text[span_end]))
                span_end++;
            if (span_end - pos >= 2) {
                if (!shape_span(glyphs, font, text + pos, span_end - pos,
                                x + (float)pos * (float)glyphs->cell_width, y,
                                bold, color)) {
                    size_t j;
                    for (j = pos; j < span_end; j++)
                        glyphs_draw_text(glyphs, &text[j], 1,
                                         x + (float)j * (float)glyphs->cell_width,
                                         y, bold, italic, color);
                }
                pos = span_end;
                continue;
            }
        } else if (text[pos] == '0' && pos + 1 < length &&
                   (text[pos + 1] == 'x' || text[pos + 1] == 'X')) {
            if (!shape_span(glyphs, font, text + pos, 2,
                            x + (float)pos * (float)glyphs->cell_width, y,
                            bold, color)) {
                glyphs_draw_text(glyphs, &text[pos], 1,
                                 x + (float)pos * (float)glyphs->cell_width,
                                 y, bold, italic, color);
                glyphs_draw_text(glyphs, &text[pos + 1], 1,
                                 x + (float)(pos + 1) * (float)glyphs->cell_width,
                                 y, bold, italic, color);
            }
            pos += 2;
            continue;
        } else if (text[pos] == 'w' && pos + 1 < length &&
                   text[pos + 1] == 'w') {
            while (span_end < length && text[span_end] == 'w')
                span_end++;
            if (!shape_span(glyphs, font, text + pos, span_end - pos,
                            x + (float)pos * (float)glyphs->cell_width, y,
                            bold, color)) {
                size_t j;
                for (j = pos; j < span_end; j++)
                    glyphs_draw_text(glyphs, &text[j], 1,
                                     x + (float)j * (float)glyphs->cell_width,
                                     y, bold, italic, color);
            }
            pos = span_end;
            continue;
        }

        if (text[pos] != ' ')
            glyphs_draw_text(glyphs, &text[pos], 1,
                             x + (float)pos * (float)glyphs->cell_width, y,
                             bold, italic, color);
        pos++;
    }
    return true;
}
