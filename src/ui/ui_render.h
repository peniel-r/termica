#ifndef TERMICA_UI_RENDER_H
#define TERMICA_UI_RENDER_H

/* Executes Clay_RenderCommandArray emitted by ui_layout_solve through Termica's
 * SDL3 renderer, Liquid Glass capsules, and Glyphs atlas. */

#include <SDL3/SDL.h>

typedef struct App App;
typedef struct UiLayoutState UiLayoutState;

void ui_render_frame(App *app, UiLayoutState *state, SDL_Renderer *renderer);

/* Antialiased rounded rectangle fill shared by Clay panels and pane cards. */
void ui_render_fill_rounded_rect(SDL_Renderer *renderer,
                                 float x, float y, float w, float h,
                                 float r, SDL_Color color);

/* Rounded rectangle outline, used for the thin pane focus frame. */
void ui_render_stroke_rounded_rect(SDL_Renderer *renderer,
                                   float x, float y, float w, float h,
                                   float r, float thickness, SDL_Color color);

#endif /* TERMICA_UI_RENDER_H */
