#ifndef TERMICA_UI_RENDER_H
#define TERMICA_UI_RENDER_H

/* Executes Clay_RenderCommandArray emitted by ui_layout_solve through Termica's
 * SDL3 renderer, Liquid Glass capsules, and Glyphs atlas. */

#include <SDL3/SDL.h>

typedef struct App App;
typedef struct UiLayoutState UiLayoutState;

void ui_render_frame(App *app, UiLayoutState *state, SDL_Renderer *renderer);

#endif /* TERMICA_UI_RENDER_H */
