/*
 * termica - UI Automation bridge (IP-301).
 *
 * Exposes the window to screen readers as a document with a text pattern
 * (the active pane's visible text, caret and selection) and raises
 * notification events for new output, toasts and overlay focus. Windows
 * only; elsewhere every function does nothing.
 *
 * The provider may be called on any thread: it reads the published
 * snapshot under a lock and never touches the App.
 *
 * Strict C23.
 */
#ifndef TERMICA_UIA_H
#define TERMICA_UIA_H

#include <stdbool.h>

#include "a11y.h"

/* Answers WM_GETOBJECT for `hwnd` (the SDL window). */
bool uia_attach(void *hwnd);
void uia_detach(void);

/* Replaces the text model (taking ownership) and raises text-changed and
 * selection-changed events as needed. */
void uia_publish(A11yText *text);

/* Speaks `utf8` through a UIA notification. `activity` groups related
 * announcements ("output", "toast", "focus"); `interrupt` drops queued
 * ones of the same activity. */
void uia_announce(const char *utf8, const char *activity, bool interrupt);

/* True once a UI Automation client (a screen reader, Narrator, Inspect,
 * the verifier) asked for the window. Work is skipped until then. */
bool uia_active(void);
unsigned uia_request_count(void);

/* Windows accessibility settings, and whether they changed since the last
 * call (WM_SETTINGCHANGE, WM_SYSCOLORCHANGE). */
bool uia_take_system_change(void);
bool uia_system_high_contrast(A11ySystemColors *colors);
bool uia_system_reduced_motion(void);

#endif /* TERMICA_UIA_H */
