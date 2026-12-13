#ifndef TERMICA_APPEARANCE_H
#define TERMICA_APPEARANCE_H

/* System light/dark appearance (IP-007). Readable before SDL starts, so the
 * configuration can pick a theme while it is parsed. */

#include <stdbool.h>

/* True when the system asks apps for a light appearance. Windows: the
 * "Choose your app mode" setting (AppsUseLightTheme). Elsewhere, and when
 * the setting cannot be read: false (dark). */
bool appearance_system_is_light(void);

/* Self tests only: force the answer (0 dark, 1 light) or, with -1, read the
 * system again. */
void appearance_set_test_override(int light);

#endif
