/*
 * termica - accessibility in the app (IP-301): feeds the UI Automation
 * bridge from the active pane and overlays, announces new output, toasts
 * and overlay focus, and applies high contrast and reduced motion.
 *
 * Strict C23.
 */
#ifndef TERMICA_A11Y_APP_H
#define TERMICA_A11Y_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "a11y.h"

typedef struct App App;
typedef struct Settings Settings;
struct JsonBuf;

typedef struct AppA11y {
    bool             attached;         /* the UIA provider answers         */
    bool             system_contrast;  /* Windows high contrast is on      */
    bool             system_motion;    /* Windows "show animations" is off */
    A11ySystemColors system_colors;
    bool             high_contrast;    /* effective                        */
    bool             reduced_motion;   /* effective                        */
    bool             reapply;          /* recompute settings next tick     */
    bool             quiet_reload;     /* ...without "Configuration reloaded" */
    uint64_t         last_update_ms;
    uint64_t         last_key_ms;
    uint32_t         last_pane;
    char            *last_text;        /* visible text last announced from */
    char             focus[256];       /* overlay focus last announced     */
    char             last_announcement[512];
    unsigned         announcements;
    unsigned         publishes;
} AppA11y;

void a11y_app_init(App *app);       /* after the window exists */
void a11y_app_shutdown(App *app);
void a11y_app_tick(App *app);
void a11y_app_key(App *app);        /* a key or text input arrived */

/* Applies the effective high contrast and reduced motion to `settings`
 * (the base settings with UI overrides applied) and records them. */
void a11y_app_apply(App *app, Settings *settings);

/* Flips the effective state, saving it as a UI override. */
void a11y_app_toggle(App *app, bool contrast);

void a11y_app_state_json(App *app, struct JsonBuf *out);

#endif /* TERMICA_A11Y_APP_H */
