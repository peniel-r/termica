/* termica - message catalog (IP-302). See i18n.h. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* setenv/unsetenv under strict C23 */
#endif

#include "i18n.h"

#include "settings.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* Built-in catalogs. English is the msgid itself and has no table. */
extern const I18nEntry i18n_catalog_es[];
extern const size_t i18n_catalog_es_count;

typedef struct BuiltinCatalog {
    const char       *language;
    const I18nEntry  *entries;
    const size_t     *count;
} BuiltinCatalog;

static const BuiltinCatalog BUILTIN[] = {
    { "es", i18n_catalog_es, &i18n_catalog_es_count },
};

#define I18N_USER_MAX (1u << 20)  /* user .po size limit */

typedef struct Slot {
    const char *id;
    const char *str;
    uint32_t    hash;
} Slot;

/* One loaded language. Replaced tables stay allocated until exit so a
 * reader on another thread never sees freed memory. */
typedef struct Table {
    struct Table *previous;
    char          language[16];
    Slot         *slots;
    size_t        cap;          /* power of two, or 0 */
    size_t        count;
    char        **owned;        /* strings parsed from a user file */
    size_t        owned_count;
    size_t        owned_cap;
    size_t        user_loaded;
    size_t        user_dropped;
} Table;

static _Atomic(Table *) active;

static uint32_t hash_text(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h ^= (unsigned char)*s;
        h *= 16777619u;
    }
    return h ? h : 1;
}

static bool table_grow(Table *t)
{
    size_t cap = t->cap ? t->cap * 2 : 256;
    Slot *slots = calloc(cap, sizeof *slots);
    if (!slots)
        return false;
    for (size_t i = 0; i < t->cap; i++) {
        if (!t->slots[i].id)
            continue;
        size_t j = t->slots[i].hash & (cap - 1);
        while (slots[j].id)
            j = (j + 1) & (cap - 1);
        slots[j] = t->slots[i];
    }
    free(t->slots);
    t->slots = slots;
    t->cap = cap;
    return true;
}

/* Adds or replaces an entry; the strings must outlive the table. */
static bool table_put(Table *t, const char *id, const char *str)
{
    if ((t->count + 1) * 4 > t->cap * 3 && !table_grow(t))
        return false;
    uint32_t h = hash_text(id);
    size_t j = h & (t->cap - 1);
    while (t->slots[j].id) {
        if (t->slots[j].hash == h && strcmp(t->slots[j].id, id) == 0) {
            t->slots[j].str = str;
            return true;
        }
        j = (j + 1) & (t->cap - 1);
    }
    t->slots[j] = (Slot){ id, str, h };
    t->count++;
    return true;
}

static const char *table_get(const Table *t, const char *id)
{
    if (!t || !t->cap)
        return NULL;
    uint32_t h = hash_text(id);
    size_t j = h & (t->cap - 1);
    while (t->slots[j].id) {
        if (t->slots[j].hash == h && strcmp(t->slots[j].id, id) == 0)
            return t->slots[j].str;
        j = (j + 1) & (t->cap - 1);
    }
    return NULL;
}

static char *table_own(Table *t, char *s)
{
    if (!s)
        return NULL;
    if (t->owned_count == t->owned_cap) {
        size_t cap = t->owned_cap ? t->owned_cap * 2 : 64;
        char **owned = realloc(t->owned, cap * sizeof *owned);
        if (!owned) {
            free(s);
            return NULL;
        }
        t->owned = owned;
        t->owned_cap = cap;
    }
    t->owned[t->owned_count++] = s;
    return s;
}

const char *i18n_tr(const char *msgid)
{
    if (!msgid || !*msgid)
        return msgid;
    const char *str = table_get(atomic_load_explicit(&active, memory_order_acquire), msgid);
    return str && *str ? str : msgid;
}

const char *i18n_language(void)
{
    Table *t = atomic_load_explicit(&active, memory_order_acquire);
    return t ? t->language : "en";
}

int i18n_builtin_languages(const char **out, int cap)
{
    int n = 0;
    if (n < cap)
        out[n] = "en";
    n++;
    for (size_t i = 0; i < sizeof BUILTIN / sizeof BUILTIN[0]; i++) {
        if (n < cap)
            out[n] = BUILTIN[i].language;
        n++;
    }
    return n;
}

/* The primary subtag of a language tag, lowercased: "es-MX" -> "es",
 * "pt_BR.UTF-8" -> "pt". Empty when the tag has none. */
static void primary_subtag(const char *tag, char *out, size_t cap)
{
    size_t n = 0;
    if (cap == 0)
        return;
    while (tag && isalpha((unsigned char)tag[n]) && n + 1 < cap && n < 8) {
        out[n] = (char)tolower((unsigned char)tag[n]);
        n++;
    }
    out[n] = '\0';
    if (n < 2)
        out[0] = '\0';
}

void i18n_system_language(char *out, size_t cap)
{
    if (!out || cap == 0)
        return;
    out[0] = '\0';
#ifdef _WIN32
    LANGID lang = GetUserDefaultUILanguage();
    wchar_t name[LOCALE_NAME_MAX_LENGTH];
    if (LCIDToLocaleName(MAKELCID(lang, SORT_DEFAULT), name, LOCALE_NAME_MAX_LENGTH, 0) > 0) {
        char narrow[LOCALE_NAME_MAX_LENGTH];
        size_t i = 0;
        for (; name[i] && i + 1 < sizeof narrow; i++)
            narrow[i] = name[i] < 0x80 ? (char)name[i] : '?';
        narrow[i] = '\0';
        primary_subtag(narrow, out, cap);
    }
#else
    const char *names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
    for (size_t i = 0; i < 3 && !out[0]; i++) {
        const char *v = getenv(names[i]);
        if (v && *v && strcmp(v, "C") != 0 && strcmp(v, "POSIX") != 0)
            primary_subtag(v, out, cap);
    }
#endif
    if (!out[0])
        snprintf(out, cap, "en");
}

/* --- printf conversion comparison ------------------------------------ */

/* The next conversion in a format, written as its length modifier and
 * conversion letter (flags, widths and precisions are skipped, but a '*'
 * width or precision counts as an int argument). Returns false at the
 * end. */
static bool next_conversion(const char **p, char *out, size_t cap)
{
    const char *s = *p;
    for (;;) {
        s = strchr(s, '%');
        if (!s) {
            *p = s;
            return false;
        }
        s++;
        if (*s == '%') {
            s++;
            continue;
        }
        size_t n = 0;
        while (*s && strchr("-+ #0'", *s))
            s++;
        while (*s == '*' || isdigit((unsigned char)*s)) {
            if (*s == '*' && n + 1 < cap)
                out[n++] = '*';
            s++;
        }
        if (*s == '.') {
            s++;
            while (*s == '*' || isdigit((unsigned char)*s)) {
                if (*s == '*' && n + 1 < cap)
                    out[n++] = '*';
                s++;
            }
        }
        while (*s && strchr("hljztL", *s)) {
            if (n + 1 < cap)
                out[n++] = *s;
            s++;
        }
        if (!*s) {
            /* A lone '%' at the end reads nothing but is still a mismatch
             * hazard; report it as its own conversion. */
            if (n + 1 < cap)
                out[n++] = '!';
            out[n] = '\0';
            *p = s;
            return true;
        }
        if (n + 1 < cap)
            out[n++] = *s;
        out[n] = '\0';
        *p = s + 1;
        return true;
    }
}

bool i18n_same_conversions(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    const char *pa = a;
    const char *pb = b;
    for (;;) {
        char ca[16];
        char cb[16];
        bool ha = next_conversion(&pa, ca, sizeof ca);
        bool hb = next_conversion(&pb, cb, sizeof cb);
        if (ha != hb)
            return false;
        if (!ha)
            return true;
        /* %n writes through a pointer: never acceptable in a catalog. */
        if (strcmp(ca, cb) != 0 || strchr(ca, 'n'))
            return false;
    }
}

/* --- .po parsing ------------------------------------------------------ */

/* Appends the C-escaped string literal starting at *p (after the opening
 * quote) to buf. Returns false on a malformed literal. */
static bool po_append(const char **p, const char *end, char **buf, size_t *len, size_t *cap)
{
    const char *s = *p;
    while (s < end && *s != '"') {
        char c = *s++;
        if (c == '\\') {
            if (s >= end)
                return false;
            char e = *s++;
            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            default: return false;
            }
        } else if ((unsigned char)c < 0x20) {
            return false;
        }
        if (*len + 2 > *cap) {
            size_t ncap = *cap ? *cap * 2 : 64;
            char *nb = realloc(*buf, ncap);
            if (!nb)
                return false;
            *buf = nb;
            *cap = ncap;
        }
        (*buf)[(*len)++] = c;
        (*buf)[*len] = '\0';
    }
    if (s >= end)
        return false;
    *p = s + 1;
    return true;
}

static size_t load_po(Table *t, const char *text, size_t length, size_t *dropped)
{
    enum { NONE, ID, STR } field = NONE;
    char *id = NULL, *str = NULL;
    size_t id_len = 0, id_cap = 0, str_len = 0, str_cap = 0;
    bool skip = false;
    bool have_str = false;
    size_t added = 0;
    const char *p = text;
    const char *end = text + length;

    /* Notepad and Windows PowerShell write a UTF-8 byte order mark. */
    if (length >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0)
        p += 3;

    /* Commits the entry built so far. */
#define FLUSH()                                                             \
    do {                                                                    \
        if (id && have_str && !skip && id_len > 0) {                       \
            if (str_len > 0 && i18n_same_conversions(id, str ? str : "")) { \
                char *oid = table_own(t, id);                               \
                char *ostr = table_own(t, str);                             \
                id = NULL;                                                  \
                str = NULL;                                                 \
                if (oid && ostr && table_put(t, oid, ostr))                 \
                    added++;                                                \
            } else if (str_len > 0) {                                       \
                (*dropped)++;                                               \
            }                                                               \
        }                                                                   \
        free(id);                                                           \
        free(str);                                                          \
        id = str = NULL;                                                    \
        id_len = id_cap = str_len = str_cap = 0;                            \
        skip = have_str = false;                                            \
        field = NONE;                                                       \
    } while (0)

    while (p < end) {
        const char *line_end = memchr(p, '\n', (size_t)(end - p));
        if (!line_end)
            line_end = end;
        const char *s = p;
        while (s < line_end && (*s == ' ' || *s == '\t' || *s == '\r'))
            s++;
        const char *e = line_end;
        while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
            e--;
        if (s == e || *s == '#') {
            /* blank or comment */
        } else if (strncmp(s, "msgid_plural", 12) == 0 || strncmp(s, "msgctxt", 7) == 0 ||
                   strncmp(s, "msgstr[", 7) == 0) {
            skip = true;   /* plural forms and contexts are not supported */
            field = NONE;
        } else if (strncmp(s, "msgid", 5) == 0) {
            FLUSH();
            s += 5;
            while (s < e && *s == ' ')
                s++;
            if (s < e && *s == '"') {
                s++;
                if (!po_append(&s, e, &id, &id_len, &id_cap))
                    skip = true;
                if (!id) {
                    id = calloc(1, 1);
                    id_cap = id ? 1 : 0;
                }
                field = ID;
            } else {
                skip = true;
            }
        } else if (strncmp(s, "msgstr", 6) == 0) {
            s += 6;
            while (s < e && *s == ' ')
                s++;
            if (s < e && *s == '"' && field == ID) {
                s++;
                if (!po_append(&s, e, &str, &str_len, &str_cap))
                    skip = true;
                if (!str) {
                    str = calloc(1, 1);
                    str_cap = str ? 1 : 0;
                }
                have_str = true;
                field = STR;
            } else {
                skip = true;
            }
        } else if (*s == '"') {
            s++;
            if (field == ID) {
                if (!po_append(&s, e, &id, &id_len, &id_cap))
                    skip = true;
            } else if (field == STR) {
                if (!po_append(&s, e, &str, &str_len, &str_cap))
                    skip = true;
            }
        } else {
            skip = true;
        }
        p = line_end < end ? line_end + 1 : end;
    }
    FLUSH();
#undef FLUSH
    return added;
}

size_t i18n_load_po_text(const char *text, size_t length, size_t *dropped)
{
    size_t local = 0;
    Table *t = atomic_load_explicit(&active, memory_order_acquire);
    if (!t || !text)
        return 0;
    size_t added = load_po(t, text, length, dropped ? dropped : &local);
    return added;
}

static void load_user_file(Table *t, const char *language)
{
    char dir[512];
    char path[640];
    if (!config_directory(dir, sizeof dir))
        return;
    snprintf(path, sizeof path, "%s/locales/%s.po", dir, language);
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    char *buf = malloc(I18N_USER_MAX + 1);
    size_t n = buf ? fread(buf, 1, I18N_USER_MAX + 1, f) : 0;
    fclose(f);
    if (!buf)
        return;
    if (n <= I18N_USER_MAX) {
        buf[n] = '\0';
        t->user_loaded = load_po(t, buf, n, &t->user_dropped);
    } else {
        fprintf(stderr, "termica: %s is larger than 1 MiB; not loaded\n", path);
    }
    free(buf);
}

static bool has_user_file(const char *language)
{
    char dir[512];
    char path[640];
    if (!config_directory(dir, sizeof dir))
        return false;
    snprintf(path, sizeof path, "%s/locales/%s.po", dir, language);
    FILE *f = fopen(path, "rb");
    if (f)
        fclose(f);
    return f != NULL;
}

const char *i18n_set_language(const char *requested)
{
    char tag[16] = "";
    const char *env = getenv("TERMICA_LANGUAGE");
    if (env && *env)
        primary_subtag(env, tag, sizeof tag);
    if (!tag[0] && requested && *requested && strcmp(requested, "auto") != 0)
        primary_subtag(requested, tag, sizeof tag);
    if (!tag[0])
        i18n_system_language(tag, sizeof tag);
    if (!tag[0])
        snprintf(tag, sizeof tag, "en");

    const BuiltinCatalog *builtin = NULL;
    for (size_t i = 0; i < sizeof BUILTIN / sizeof BUILTIN[0]; i++)
        if (strcmp(BUILTIN[i].language, tag) == 0)
            builtin = &BUILTIN[i];
    bool user = has_user_file(tag);
    if (!builtin && !user && strcmp(tag, "en") != 0)
        snprintf(tag, sizeof tag, "en");   /* nothing to show in that language */

    Table *t = calloc(1, sizeof *t);
    if (!t)
        return i18n_language();
    snprintf(t->language, sizeof t->language, "%s", tag);
    if (builtin)
        for (size_t i = 0; i < *builtin->count; i++)
            if (builtin->entries[i].msgid && builtin->entries[i].msgstr)
                table_put(t, builtin->entries[i].msgid, builtin->entries[i].msgstr);
    if (user || strcmp(tag, "en") == 0)
        load_user_file(t, tag);
    if (t->user_dropped)
        fprintf(stderr, "termica: locales/%s.po: %zu entries dropped (their %% conversions differ "
                "from the English text)\n", tag, t->user_dropped);
    t->previous = atomic_load_explicit(&active, memory_order_acquire);
    atomic_store_explicit(&active, t, memory_order_release);
    return t->language;
}

void i18n_stats(size_t *entries, size_t *user_loaded, size_t *user_dropped)
{
    Table *t = atomic_load_explicit(&active, memory_order_acquire);
    if (entries)
        *entries = t ? t->count : 0;
    if (user_loaded)
        *user_loaded = t ? t->user_loaded : 0;
    if (user_dropped)
        *user_dropped = t ? t->user_dropped : 0;
}

/* --- self test -------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  i18n: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

int i18n_selftest(void)
{
    failures = 0;
    check(i18n_same_conversions("Saved %s (%d lines)", "Guardado %s (%d líneas)"),
          "same conversions match");
    check(!i18n_same_conversions("Saved %s", "Guardado %d"), "a different conversion is refused");
    check(!i18n_same_conversions("Saved %s", "Guardado %s %s"), "an extra conversion is refused");
    check(!i18n_same_conversions("Saved %s %d", "Guardado %d %s"), "reordered conversions are refused");
    check(i18n_same_conversions("100%% of %zu", "el 100%% de %zu"), "%% is ignored, %zu compared");
    check(!i18n_same_conversions("%zu", "%u"), "length modifiers are compared");
    check(!i18n_same_conversions("%n", "%n"), "%n is never accepted");
    check(i18n_same_conversions("%-12s|%.*s", "%s|%.*s"), "flags may differ, * counts");
    check(!i18n_same_conversions("%.*s", "%s"), "a * precision is an argument");

    /* Every built-in translation keeps its conversions and is unique. */
    for (size_t c = 0; c < sizeof BUILTIN / sizeof BUILTIN[0]; c++) {
        size_t bad = 0;
        size_t empty = 0;
        size_t dup = 0;
        const I18nEntry *e = BUILTIN[c].entries;
        size_t n = *BUILTIN[c].count;
        for (size_t i = 0; i < n; i++) {
            if (!e[i].msgstr || !*e[i].msgstr)
                empty++;
            else if (!i18n_same_conversions(e[i].msgid, e[i].msgstr)) {
                bad++;
                printf("  %s: conversions differ: \"%s\"\n", BUILTIN[c].language, e[i].msgid);
            }
            for (size_t j = i + 1; j < n; j++)
                if (strcmp(e[i].msgid, e[j].msgid) == 0) {
                    dup++;
                    printf("  %s: duplicate msgid \"%s\"\n", BUILTIN[c].language, e[i].msgid);
                }
        }
        char what[96];
        snprintf(what, sizeof what, "built-in %s catalog: %zu entries, conversions match", BUILTIN[c].language, n);
        check(bad == 0 && n > 100, what);
        snprintf(what, sizeof what, "built-in %s catalog has no empty or duplicate entries", BUILTIN[c].language);
        check(empty == 0 && dup == 0, what);
    }

    /* Lookups, fallback and .po overrides on a private table. */
    Table *saved = atomic_load_explicit(&active, memory_order_acquire);
    char saved_env[64] = "";
    const char *env = getenv("TERMICA_LANGUAGE");
    if (env)
        snprintf(saved_env, sizeof saved_env, "%s", env);
#ifdef _WIN32
    _putenv_s("TERMICA_LANGUAGE", "");
#else
    unsetenv("TERMICA_LANGUAGE");
#endif
    const char *lang = i18n_set_language("es-MX");
    check(strcmp(lang, "es") == 0, "es-MX selects the es catalog");
    check(strcmp(i18n_tr("Copied to clipboard"), "Copiado al portapapeles") == 0,
          "a Spanish chrome string is translated");
    check(strcmp(i18n_tr("no such message 1234"), "no such message 1234") == 0,
          "an unknown message falls back to English");
    static const char po[] =
        "# test catalog\n"
        "msgid \"Copied to clipboard\"\n"
        "msgstr \"Copiado\"\n"
        "\n"
        "msgid \"Saved %s\"\n"
        "msgstr \"\"\n"
        "\"Guardado \"\n"
        "\"%s\\n\"\n"
        "\n"
        "msgid \"Bad %s\"\n"
        "msgstr \"Malo %d\"\n"
        "\n"
        "msgid \"Evil %s\"\n"
        "msgstr \"Malo %s %n\"\n"
        "\n"
        "msgid \"One\"\n"
        "msgid_plural \"Many\"\n"
        "msgstr[0] \"Uno\"\n";
    size_t dropped = 0;
    size_t added = i18n_load_po_text(po, sizeof po - 1, &dropped);
    check(added == 2 && dropped == 2, ".po: two entries kept, two with other conversions dropped");
    check(strcmp(i18n_tr("Copied to clipboard"), "Copiado") == 0, ".po overrides a built-in entry");
    check(strcmp(i18n_tr("Saved %s"), "Guardado %s\n") == 0, ".po continuation lines and escapes");
    check(strcmp(i18n_tr("Bad %s"), "Bad %s") == 0, "a dropped entry falls back to English");
    check(strcmp(i18n_tr("One"), "One") == 0, "plural entries are ignored");
    {
        static const char bom[] = "\xEF\xBB\xBFmsgid \"Tab menu\"\nmsgstr \"Menu BOM\"\n";
        dropped = 0;
        check(i18n_load_po_text(bom, sizeof bom - 1, &dropped) == 1 &&
              strcmp(i18n_tr("Tab menu"), "Menu BOM") == 0,
              ".po: a UTF-8 byte order mark is skipped");
    }
    lang = i18n_set_language("xx");
    check(strcmp(lang, "en") == 0 && strcmp(i18n_tr("Copied to clipboard"), "Copied to clipboard") == 0,
          "an unknown language falls back to English");
    lang = i18n_set_language("en");
    check(strcmp(lang, "en") == 0, "English is always available");
    char sys[16];
    i18n_system_language(sys, sizeof sys);
    check(strlen(sys) >= 2, "the system language resolves to a subtag");
#ifdef _WIN32
    _putenv_s("TERMICA_LANGUAGE", "es");
#else
    setenv("TERMICA_LANGUAGE", "es", 1);
#endif
    lang = i18n_set_language("en");
    check(strcmp(lang, "es") == 0, "TERMICA_LANGUAGE overrides the configured language");
#ifdef _WIN32
    _putenv_s("TERMICA_LANGUAGE", saved_env);
#else
    if (saved_env[0])
        setenv("TERMICA_LANGUAGE", saved_env, 1);
    else
        unsetenv("TERMICA_LANGUAGE");
#endif
    /* Restore the table the process was using. */
    if (saved)
        atomic_store_explicit(&active, saved, memory_order_release);
    else
        i18n_set_language("en");
    return failures;
}
