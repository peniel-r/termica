/*
 * termica - session persistence and restoration. See session_store.h.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "session_store.h"

#include "session.h"
#include "term.h"
#include "tomlc17.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define SESSION_VT_MAX_BYTES (256u * 1024u)

static void sanitize_name(const char *name, char *out, size_t cap)
{
    size_t r, w = 0;

    if (!name || !name[0]) {
        snprintf(out, cap, "default");
        return;
    }
    for (r = 0; name[r] && w + 1 < cap; r++) {
        unsigned char c = (unsigned char)name[r];
        if (isalnum(c) || c == '_' || c == '-')
            out[w++] = (char)c;
        else
            out[w++] = '_';
    }
    out[w] = '\0';
    if (w == 0)
        snprintf(out, cap, "default");
}

bool session_store_dir(char *out, size_t capacity)
{
    const char *base;
    char dir[512];
    int written;

    if (!out || capacity == 0)
        return false;
#ifdef _WIN32
    base = SDL_getenv("APPDATA");
    if (!base || !base[0])
        return false;
    written = snprintf(dir, sizeof dir, "%s/termica/sessions", base);
#else
    base = SDL_getenv("XDG_CONFIG_HOME");
    if (base && base[0]) {
        written = snprintf(dir, sizeof dir, "%s/termica/sessions", base);
    } else {
        const char *home = SDL_getenv("HOME");
        if (!home || !home[0])
            return false;
        written = snprintf(dir, sizeof dir, "%s/.config/termica/sessions",
                           home);
    }
#endif
    if (written < 0 || (size_t)written >= sizeof dir ||
        (size_t)written + 1 > capacity)
        return false;
    SDL_CreateDirectory(dir);
    memcpy(out, dir, (size_t)written + 1);
    return true;
}

static bool append_fmt(char *out, size_t cap, size_t *used, const char *text,
                       size_t len)
{
    if (*used + len >= cap)
        return false;
    memcpy(out + *used, text, len);
    *used += len;
    out[*used] = '\0';
    return true;
}

static bool format_node(const SplitNode *node, char *out, size_t cap,
                        size_t *used)
{
    char tmp[64];

    if (!node)
        return false;
    if (node->kind == SPLIT_NODE_LEAF) {
        snprintf(tmp, sizeof tmp, "P%u", (unsigned)node->pane_id);
        return append_fmt(out, cap, used, tmp, strlen(tmp));
    }
    snprintf(tmp, sizeof tmp, "%s:%.4f(",
             node->dir == SPLIT_LEFT_RIGHT ? "LR" : "TB",
             (double)node->ratio);
    if (!append_fmt(out, cap, used, tmp, strlen(tmp)))
        return false;
    if (!format_node(node->first, out, cap, used))
        return false;
    if (!append_fmt(out, cap, used, ",", 1))
        return false;
    if (!format_node(node->second, out, cap, used))
        return false;
    return append_fmt(out, cap, used, ")", 1);
}

bool session_store_format_tree(const SplitNode *root, char *out,
                               size_t capacity)
{
    size_t used = 0;

    if (!out || capacity == 0)
        return false;
    out[0] = '\0';
    if (!root)
        return false;
    return format_node(root, out, capacity, &used);
}

static SplitNode *parse_node(const char **p, SplitNode *parent, int depth)
{
    SplitNode *node;
    const char *s;

    if (!p || !*p || depth > 64)
        return NULL;
    s = *p;
    while (*s == ' ' || *s == '\t')
        s++;

    if (*s == 'P') {
        char *end = NULL;
        unsigned long id;

        s++;
        if (!isdigit((unsigned char)*s))
            return NULL;
        id = strtoul(s, &end, 10);
        if (!end || end == s || id == 0 || id > 0xFFFFFFFFul)
            return NULL;
        node = (SplitNode *)calloc(1, sizeof *node);
        if (!node)
            return NULL;
        node->kind = SPLIT_NODE_LEAF;
        node->ratio = 0.5f;
        node->pane_id = (uint32_t)id;
        node->parent = parent;
        *p = end;
        return node;
    }

    if ((s[0] == 'L' && s[1] == 'R') || (s[0] == 'T' && s[1] == 'B')) {
        SplitDir dir = (s[0] == 'L') ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM;
        char *end = NULL;
        double ratio;

        s += 2;
        if (*s != ':')
            return NULL;
        s++;
        ratio = strtod(s, &end);
        if (!end || end == s || !isfinite(ratio) || *end != '(')
            return NULL;
        if (ratio < (double)LAYOUT_MIN_RATIO)
            ratio = (double)LAYOUT_MIN_RATIO;
        if (ratio > (double)LAYOUT_MAX_RATIO)
            ratio = (double)LAYOUT_MAX_RATIO;
        s = end + 1;

        node = (SplitNode *)calloc(1, sizeof *node);
        if (!node)
            return NULL;
        node->kind = SPLIT_NODE_BRANCH;
        node->dir = dir;
        node->ratio = (float)ratio;
        node->parent = parent;

        node->first = parse_node(&s, node, depth + 1);
        if (!node->first) {
            layout_free_tree(node);
            return NULL;
        }
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s != ',') {
            layout_free_tree(node);
            return NULL;
        }
        s++;
        node->second = parse_node(&s, node, depth + 1);
        if (!node->second) {
            layout_free_tree(node);
            return NULL;
        }
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s != ')') {
            layout_free_tree(node);
            return NULL;
        }
        *p = s + 1;
        return node;
    }

    return NULL;
}

SplitNode *session_store_parse_tree(const char *tree_str)
{
    const char *p = tree_str;
    SplitNode *root;

    if (!tree_str || !tree_str[0])
        return NULL;
    root = parse_node(&p, NULL, 0);
    if (!root)
        return NULL;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p != '\0') {
        layout_free_tree(root);
        return NULL;
    }
    return root;
}

static void write_toml_escaped(FILE *fp, const char *text)
{
    const unsigned char *p = (const unsigned char *)(text ? text : "");

    fputc('"', fp);
    for (; *p; p++) {
        switch (*p) {
        case '\\': fputs("\\\\", fp); break;
        case '"':  fputs("\\\"", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\r': fputs("\\r", fp); break;
        case '\t': fputs("\\t", fp); break;
        default:
            if (*p < 0x20 || *p == 0x7F)
                fprintf(fp, "\\u%04X", (unsigned)*p);
            else
                fputc(*p, fp);
            break;
        }
    }
    fputc('"', fp);
}

static bool write_bytes_file(const char *path, const void *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    bool ok;

    if (!fp)
        return false;
    ok = (len == 0) || (fwrite(data, 1, len, fp) == len);
    if (fclose(fp) != 0)
        ok = false;
    return ok;
}

static bool atomic_replace_file(const char *tmp_path, const char *dst_path)
{
#ifdef _WIN32
    wchar_t wtmp[MAX_PATH];
    wchar_t wdst[MAX_PATH];

    if (MultiByteToWideChar(CP_UTF8, 0, tmp_path, -1, wtmp, MAX_PATH) > 0 &&
        MultiByteToWideChar(CP_UTF8, 0, dst_path, -1, wdst, MAX_PATH) > 0) {
        return MoveFileExW(wtmp, wdst,
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    }
    return false;
#else
    return rename(tmp_path, dst_path) == 0;
#endif
}

bool session_store_save(const Layout *layout, const char *dir_override,
                        const char *name, bool save_scrollback,
                        int win_w, int win_h)
{
    char dir[512];
    char safe_name[64];
    char toml_path[600];
    char tmp_path[620];
    char data_dir[620];
    FILE *fp;
    int wi;
    int pi;

    if (!layout || layout->workspace_count <= 0)
        return false;
    if (dir_override && dir_override[0]) {
        SDL_strlcpy(dir, dir_override, sizeof dir);
        SDL_CreateDirectory(dir);
    } else if (!session_store_dir(dir, sizeof dir)) {
        return false;
    }
    sanitize_name(name, safe_name, sizeof safe_name);
    snprintf(toml_path, sizeof toml_path, "%s/%s.toml", dir, safe_name);
    snprintf(tmp_path, sizeof tmp_path, "%s/%s.toml.tmp", dir, safe_name);
    snprintf(data_dir, sizeof data_dir, "%s/%s.d", dir, safe_name);
    if (save_scrollback)
        SDL_CreateDirectory(data_dir);

    fp = fopen(tmp_path, "wb");
    if (!fp)
        return false;

    fprintf(fp, "# termica saved session\n");
    fprintf(fp, "version = 1\n");
    fprintf(fp, "active_workspace = %d\n", layout->active_workspace);
    fprintf(fp, "window_width = %d\n", win_w);
    fprintf(fp, "window_height = %d\n", win_h);

    for (wi = 0; wi < layout->workspace_count; wi++) {
        const Workspace *ws = layout->workspaces[wi];
        int ti;

        if (!ws)
            continue;
        fprintf(fp, "\n[[workspace]]\n");
        fprintf(fp, "name = ");
        write_toml_escaped(fp, ws->name);
        fprintf(fp, "\nactive_tab = %d\n", ws->active_tab);

        for (ti = 0; ti < ws->tab_count; ti++) {
            const Tab *tab = ws->tabs[ti];
            char tree[2048];

            if (!tab || !session_store_format_tree(tab->root, tree, sizeof tree))
                continue;
            fprintf(fp, "\n[[tab]]\n");
            fprintf(fp, "workspace = %d\n", wi);
            fprintf(fp, "title = ");
            write_toml_escaped(fp, tab->title);
            fprintf(fp, "\nactive_pane = %u\n", (unsigned)tab->active_pane_id);
            fprintf(fp, "zoomed_pane = %u\n", (unsigned)tab->zoomed_pane_id);
            fprintf(fp, "tree = ");
            write_toml_escaped(fp, tree);
            fprintf(fp, "\n");
        }
    }

    for (pi = 0; pi < layout->pane_count; pi++) {
        const Pane *p = layout->panes[pi];
        const char *cwd = "";
        const char *title = "";
        char sb_rel[128] = "";

        if (!p)
            continue;
        if (p->session) {
            const char *tpwd = term_pwd(&p->session->term);
            if (tpwd)
                cwd = tpwd;
            if (p->session->term.title[0])
                title = p->session->term.title;
        }
        if (p->title_override[0])
            title = p->title_override;

        if (save_scrollback && p->session && p->session->term.handle) {
            size_t vt_len = 0;
            char *vt = term_format_vt(&p->session->term, false,
                                      SESSION_VT_MAX_BYTES, &vt_len);
            if (vt) {
                char vt_file[700];
                snprintf(sb_rel, sizeof sb_rel, "%s.d/pane-%u.vt",
                         safe_name, (unsigned)p->id);
                snprintf(vt_file, sizeof vt_file, "%s/pane-%u.vt",
                         data_dir, (unsigned)p->id);
                if (!write_bytes_file(vt_file, vt, vt_len))
                    sb_rel[0] = '\0';
                free(vt);
            }
        }

        fprintf(fp, "\n[[pane]]\n");
        fprintf(fp, "id = %u\n", (unsigned)p->id);
        fprintf(fp, "cwd = ");
        write_toml_escaped(fp, cwd);
        fprintf(fp, "\ntitle = ");
        write_toml_escaped(fp, title);
        fprintf(fp, "\nscrollback = ");
        write_toml_escaped(fp, sb_rel);
        fprintf(fp, "\n");
    }

    if (fclose(fp) != 0) {
        remove(tmp_path);
        return false;
    }
    if (!atomic_replace_file(tmp_path, toml_path)) {
        remove(tmp_path);
        return false;
    }
    return true;
}

static bool datum_copy_str(toml_datum_t tab, const char *key,
                           char *out, size_t cap)
{
    toml_datum_t val = toml_get(tab, key);
    int len;

    if (val.type != TOML_STRING || !out || cap == 0)
        return false;
    len = val.u.str.len;
    if (len < 0)
        return false;
    if ((size_t)len >= cap)
        len = (int)(cap - 1);
    if (len > 0)
        memcpy(out, val.u.str.ptr, (size_t)len);
    out[len] = '\0';
    return true;
}

bool session_store_load(const char *dir_override, const char *name,
                        SavedSession *out)
{
    char dir[512];
    char safe_name[64];
    char toml_path[600];
    char *contents;
    size_t length = 0;
    toml_result_t doc;
    toml_datum_t val;
    toml_datum_t arr;
    int i;

    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (dir_override && dir_override[0]) {
        SDL_strlcpy(dir, dir_override, sizeof dir);
    } else if (!session_store_dir(dir, sizeof dir)) {
        return false;
    }
    sanitize_name(name, safe_name, sizeof safe_name);
    snprintf(toml_path, sizeof toml_path, "%s/%s.toml", dir, safe_name);

    contents = (char *)SDL_LoadFile(toml_path, &length);
    if (!contents)
        return false;
    doc = toml_parse(contents, (int)length);
    SDL_free(contents);
    if (!doc.ok || doc.toptab.type != TOML_TABLE) {
        toml_free(doc);
        return false;
    }

    val = toml_get(doc.toptab, "active_workspace");
    if (val.type == TOML_INT64 && val.u.int64 >= 0)
        out->active_workspace = (int)val.u.int64;
    val = toml_get(doc.toptab, "window_width");
    if (val.type == TOML_INT64 && val.u.int64 > 0)
        out->win_w = (int)val.u.int64;
    val = toml_get(doc.toptab, "window_height");
    if (val.type == TOML_INT64 && val.u.int64 > 0)
        out->win_h = (int)val.u.int64;

    arr = toml_get(doc.toptab, "workspace");
    if (arr.type == TOML_ARRAY) {
        for (i = 0; i < arr.u.arr.size &&
                    out->workspace_count < LAYOUT_MAX_WORKSPACES; i++) {
            toml_datum_t wt = arr.u.arr.elem[i];
            SavedWorkspace *ws = &out->workspaces[out->workspace_count];
            if (wt.type != TOML_TABLE)
                continue;
            datum_copy_str(wt, "name", ws->name, sizeof ws->name);
            val = toml_get(wt, "active_tab");
            ws->active_tab = (val.type == TOML_INT64 && val.u.int64 >= 0)
                                 ? (int)val.u.int64 : 0;
            out->workspace_count++;
        }
    }

    arr = toml_get(doc.toptab, "tab");
    if (arr.type == TOML_ARRAY) {
        int max_tabs = LAYOUT_MAX_WORKSPACES * LAYOUT_MAX_TABS;
        for (i = 0; i < arr.u.arr.size && out->tab_count < max_tabs; i++) {
            toml_datum_t tt = arr.u.arr.elem[i];
            SavedTab *tab = &out->tabs[out->tab_count];
            if (tt.type != TOML_TABLE)
                continue;
            datum_copy_str(tt, "title", tab->title, sizeof tab->title);
            datum_copy_str(tt, "tree", tab->tree, sizeof tab->tree);
            val = toml_get(tt, "workspace");
            tab->workspace_index = (val.type == TOML_INT64 && val.u.int64 >= 0)
                                       ? (int)val.u.int64 : 0;
            val = toml_get(tt, "active_pane");
            tab->active_pane_id = (val.type == TOML_INT64 && val.u.int64 > 0)
                                      ? (uint32_t)val.u.int64 : 0;
            val = toml_get(tt, "zoomed_pane");
            tab->zoomed_pane_id = (val.type == TOML_INT64 && val.u.int64 > 0)
                                      ? (uint32_t)val.u.int64 : 0;
            if (tab->tree[0])
                out->tab_count++;
        }
    }

    arr = toml_get(doc.toptab, "pane");
    if (arr.type == TOML_ARRAY) {
        for (i = 0; i < arr.u.arr.size &&
                    out->pane_count < LAYOUT_MAX_PANES; i++) {
            toml_datum_t pt = arr.u.arr.elem[i];
            SavedPane *p = &out->panes[out->pane_count];
            char sb_rel[256] = "";
            if (pt.type != TOML_TABLE)
                continue;
            val = toml_get(pt, "id");
            if (val.type != TOML_INT64 || val.u.int64 <= 0)
                continue;
            p->id = (uint32_t)val.u.int64;
            datum_copy_str(pt, "cwd", p->cwd, sizeof p->cwd);
            datum_copy_str(pt, "title", p->title, sizeof p->title);
            if (datum_copy_str(pt, "scrollback", sb_rel, sizeof sb_rel) &&
                sb_rel[0]) {
                snprintf(p->vt_path, sizeof p->vt_path, "%s/%s", dir, sb_rel);
            }
            out->pane_count++;
        }
    }

    toml_free(doc);
    return out->workspace_count > 0 && out->tab_count > 0 && out->pane_count > 0;
}
