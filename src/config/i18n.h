/*
 * termica - message catalog for chrome strings, dialogs and toasts (IP-302).
 *
 * The English text is the message id: call sites wrap a literal in TR()
 * and get the translation for the current language, or the English text
 * when there is none. N_() only marks a literal for the catalog tools,
 * for tables that are translated later with TR(table[i]).
 *
 * Catalogs: English is the source; Spanish ("es") is built in
 * (i18n_es.c). A user catalog <config>/locales/<language>.po (msgid /
 * msgstr pairs, 1 MiB at most) adds or overrides entries. A translation
 * whose printf conversions differ from its msgid in any way is dropped,
 * so a catalog can never change what a format string reads.
 *
 * Language selection: config.window.language ("auto" by default), the
 * TERMICA_LANGUAGE environment variable for tests, then the Windows user
 * interface language (LANG / LC_MESSAGES elsewhere). Only the primary
 * subtag is used: "es-MX" selects "es".
 *
 * All functions belong to the main thread, except i18n_tr, which any
 * thread may call: the table it reads is replaced only by
 * i18n_set_language, which runs before the IPC and worker threads start
 * and on a configuration reload, when the old table is kept alive until
 * exit.
 *
 * Strict C23.
 */
#ifndef TERMICA_I18N_H
#define TERMICA_I18N_H

#include <stdbool.h>
#include <stddef.h>

#if defined(__GNUC__) || defined(__clang__)
#define I18N_FORMAT_ARG __attribute__((format_arg(1)))
#else
#define I18N_FORMAT_ARG
#endif

/* A built-in catalog entry. */
typedef struct I18nEntry {
    const char *msgid;
    const char *msgstr;
} I18nEntry;

/* The translation of msgid, or msgid itself. Never NULL for a non-NULL
 * msgid. */
const char *i18n_tr(const char *msgid) I18N_FORMAT_ARG;

#define TR(s) i18n_tr(s)
#define N_(s) (s)
/* A message with a count: the singular for 1, otherwise the plural. Both
 * are separate catalog entries with the same conversions. */
#define TRN(n, singular, plural) ((n) == 1 ? i18n_tr(singular) : i18n_tr(plural))

/* Select a language: "auto", "en", "es", or a tag such as "es-MX". Loads
 * the built-in catalog and the user's .po file for it. Returns the
 * language in use ("en" when nothing matched). */
const char *i18n_set_language(const char *requested);

/* The language in use, e.g. "en" or "es". */
const char *i18n_language(void);

/* The languages with a built-in catalog, English first. */
int i18n_builtin_languages(const char **out, int cap);

/* The language "auto" resolves to on this system (without the
 * TERMICA_LANGUAGE override), as a primary subtag. */
void i18n_system_language(char *out, size_t cap);

/* Whether two printf formats take the same conversions in the same order
 * (flags and widths may differ; "%%" is ignored). Exposed for tests. */
bool i18n_same_conversions(const char *a, const char *b);

/* How many entries the active catalog has, and how many a user .po file
 * contributed and dropped at the last i18n_set_language. */
void i18n_stats(size_t *entries, size_t *user_loaded, size_t *user_dropped);

/* Parses .po text into the active catalog (for tests and user files).
 * Returns the number of entries added; *dropped counts the refused ones. */
size_t i18n_load_po_text(const char *text, size_t length, size_t *dropped);

int i18n_selftest(void);

#endif /* TERMICA_I18N_H */
