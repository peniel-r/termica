/*
 * termica - command blocks on screen (IP-102).
 *
 * The status gutter beside each command, the hover buttons (copy command,
 * copy output, copy all, rerun, fold), the folded view, and the block
 * actions (copy_last_command, rerun_last_command, fold_successful, ...).
 * The model lives in term/blocks.c.
 *
 * Strict C23.
 */
#ifndef TERMICA_BLOCKS_UI_H
#define TERMICA_BLOCKS_UI_H

#include "blocks.h"
#include "keys.h"

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct App App;
typedef struct Session Session;

typedef enum BlockButton : uint8_t {
    BLOCK_BUTTON_COMMAND = 0,
    BLOCK_BUTTON_OUTPUT,
    BLOCK_BUTTON_ALL,
    BLOCK_BUTTON_RERUN,
    BLOCK_BUTTON_FOLD,
    BLOCK_BUTTON_COUNT
} BlockButton;

typedef struct BlocksUiState {
    FoldView  view;                 /* the focused pane, as last drawn   */
    uint64_t  view_top;
    uint64_t  hover_id;             /* block under the pointer           */
    SDL_FRect buttons[BLOCK_BUTTON_COUNT];
    bool      buttons_shown;
    SDL_FRect summary[16];          /* summary rows on screen: unfold    */
    uint64_t  summary_id[16];
    int       summary_count;
} BlocksUiState;

/* Build the fold view for the focused session before the grid is drawn.
 * Returns the view when any block on or above the screen is folded. */
const FoldView *blocks_ui_prepare(App *app, Session *s, int rows);

/* Draw the gutter, the summary rows' text and the hover buttons. */
void blocks_ui_draw(App *app, Session *s, float grid_left, float grid_top, int columns,
                    int rows);

/* A click on a hover button or a summary row. */
bool blocks_ui_mouse_down(App *app, float x, float y);

/* A display row (what the user sees) to the viewport row underneath, or -1
 * when the row is not a live viewport row (history pulled down by a fold, a
 * summary). Without folds the rows are the same. */
int blocks_ui_viewport_row(const App *app, int display_row);

/* The block actions. False when `action` is not one of them. */
bool blocks_ui_action(App *app, KeyAction action);

/* Text helpers, also used by Lua and automation. malloc'd or nullptr. */
char *blocks_ui_output_text(Session *s, const Block *block);
char *blocks_ui_all_text(Session *s, const Block *block);

#endif /* TERMICA_BLOCKS_UI_H */
