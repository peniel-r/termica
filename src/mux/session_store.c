/* termica - named local layout snapshots. See session_store.h. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "session_store.h"

#include "session.h"
#include "settings.h"

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define STORE_VERSION 2u   /* 2: tab colour, pin and icon (IP-202) */
#define STORE_DIR_CAP 512
#define STORE_PATH_CAP (STORE_DIR_CAP + SESSION_STORE_NAME_MAX + 64)
#define STORE_CWD_CAP 4096
#define STORE_TITLE_CAP 128

static const char store_magic[] = "TERMICA-S";

/* Wire integers are little-endian u32s, independent of struct padding or
 * locale. Strings are length-prefixed bytes without a NUL. The header is the
 * magic, version, next ID, workspace count, active workspace index, and pane
 * count. Pane records precede ordered workspaces and their ordered tabs. A
 * tab's full binary tree is encoded in preorder with leaf / LR / TB tags. */
enum { STORE_LEAF, STORE_LEFT_RIGHT, STORE_TOP_BOTTOM };

/* Split ratios are fixed point with 27 fractional bits. Every binary32
 * value in the supported range [0.10f, 0.90f] is exactly representable. */
#define STORE_RATIO_SCALE 0x1p27f
static_assert(FLT_RADIX == 2 && FLT_MANT_DIG == 24);
static_assert(LAYOUT_MAX_PANES <= 64);

/* A valid snapshot has no empty tabs, so there are at most as many tabs as
 * panes, and at most 2*pane_count-1 nodes across all trees. */
typedef struct Topology {
    const Layout *layout;
    uint32_t ids[LAYOUT_MAX_WORKSPACES + 2 * LAYOUT_MAX_PANES];
    size_t   id_count;
    uint64_t panes_seen;
    unsigned remaining_nodes;
} Topology;

static bool take_id(Topology *topology, uint32_t id)
{
    if (id == 0 || id >= topology->layout->next_id ||
        topology->id_count == sizeof topology->ids / sizeof topology->ids[0])
        return false;
    for (size_t i = 0; i < topology->id_count; i++) {
        if (topology->ids[i] == id)
            return false;
    }
    topology->ids[topology->id_count++] = id;
    return true;
}

static uint64_t pane_bit(const Layout *layout, uint32_t id)
{
    if (id != 0) {
        for (int i = 0; i < layout->pane_count; i++) {
            if (layout->panes[i]->id == id)
                return UINT64_C(1) << i;
        }
    }
    return 0;
}

static bool take_leaf(Topology *topology, uint32_t pane_id)
{
    uint64_t bit = pane_bit(topology->layout, pane_id);
    if (bit == 0 || (topology->panes_seen & bit) != 0)
        return false;
    topology->panes_seen |= bit;
    return true;
}

static bool all_panes_seen(const Topology *topology)
{
    /* The layout header guarantees at least one pane. */
    return topology->panes_seen == UINT64_MAX >> (64 - topology->layout->pane_count);
}

static bool valid_tab_selection(const Layout *layout, const Tab *tab, uint64_t panes)
{
    return (panes & pane_bit(layout, tab->active_pane_id)) != 0 &&
           (tab->zoomed_pane_id == 0 ||
            (tab->root->kind == SPLIT_NODE_BRANCH &&
             (panes & pane_bit(layout, tab->zoomed_pane_id)) != 0));
}

static bool valid_header(uint32_t next_id, uint32_t workspaces,
                         uint32_t active_workspace, uint32_t panes)
{
    return next_id != 0 && next_id != UINT32_MAX &&
           panes > 0 && panes <= LAYOUT_MAX_PANES &&
           workspaces > 0 && workspaces <= LAYOUT_MAX_WORKSPACES &&
           workspaces <= panes && active_workspace < workspaces;
}

static bool valid_tab_count(uint32_t count, uint32_t active_tab)
{
    return count > 0 && count <= LAYOUT_MAX_TABS && active_tab < count;
}

/* Writes go to a file, or into an FNV-1a hash when there is no file (IP-204:
 * autosave only rewrites the snapshot when its bytes would change). */
typedef struct Sink {
    FILE    *file;
    uint64_t hash;
} Sink;

static bool put(Sink *sink, const void *data, size_t length)
{
    if (sink->file)
        return fwrite(data, 1, length, sink->file) == length;
    const unsigned char *bytes = data;
    for (size_t i = 0; i < length; i++)
        sink->hash = (sink->hash ^ bytes[i]) * UINT64_C(0x100000001b3);
    return true;
}

static bool write_u32(Sink *file, uint32_t value)
{
    unsigned char bytes[] = {
        (unsigned char)value, (unsigned char)(value >> 8),
        (unsigned char)(value >> 16), (unsigned char)(value >> 24),
    };
    return put(file, bytes, sizeof bytes);
}

static bool read_u32(FILE *file, uint32_t *value)
{
    unsigned char bytes[4];
    if (fread(bytes, 1, sizeof bytes, file) != sizeof bytes)
        return false;
    *value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
             ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
    return true;
}

static bool write_string(Sink *file, const char *text, size_t capacity)
{
    size_t length = 0;
    while (text && length < capacity && text[length])
        length++;
    return length < capacity && write_u32(file, (uint32_t)length) &&
           (length == 0 || put(file, text, length));
}

static bool read_string_bytes(FILE *file, char *text, uint32_t length)
{
    if (fread(text, 1, length, file) != length || memchr(text, '\0', length))
        return false;
    text[length] = '\0';
    return true;
}

static bool read_string(FILE *file, char *text, size_t capacity)
{
    uint32_t length;
    return read_u32(file, &length) && length < capacity &&
           read_string_bytes(file, text, length);
}

static bool read_optional_string(FILE *file, char **text, size_t capacity)
{
    uint32_t length;
    if (!read_u32(file, &length) || length >= capacity)
        return false;
    if (length == 0)
        return true;
    *text = malloc(length + 1u);
    return *text && read_string_bytes(file, *text, length);
}

static bool write_tree(Sink *file, Topology *topology, const SplitNode *node,
                       const SplitNode *parent, unsigned depth)
{
    if (!node || node->parent != parent || depth >= LAYOUT_MAX_PANES ||
        topology->remaining_nodes == 0)
        return false;
    topology->remaining_nodes--;
    if (node->kind == SPLIT_NODE_LEAF) {
        return !node->first && !node->second && take_leaf(topology, node->pane_id) &&
               write_u32(file, STORE_LEAF) && write_u32(file, node->pane_id);
    }
    if (node->kind != SPLIT_NODE_BRANCH || node->pane_id != 0 ||
        (node->dir != SPLIT_LEFT_RIGHT && node->dir != SPLIT_TOP_BOTTOM) ||
        !(node->ratio >= LAYOUT_MIN_RATIO && node->ratio <= LAYOUT_MAX_RATIO))
        return false;
    return write_u32(file, node->dir == SPLIT_LEFT_RIGHT ? STORE_LEFT_RIGHT : STORE_TOP_BOTTOM) &&
           write_u32(file, (uint32_t)(node->ratio * STORE_RATIO_SCALE)) &&
           write_tree(file, topology, node->first, node, depth + 1) &&
           write_tree(file, topology, node->second, node, depth + 1);
}

static bool read_tree(FILE *file, Topology *topology, SplitNode **link,
                      SplitNode *parent, unsigned depth)
{
    uint32_t tag, data;
    if (depth >= LAYOUT_MAX_PANES || topology->remaining_nodes == 0 ||
        !read_u32(file, &tag) || !read_u32(file, &data))
        return false;
    topology->remaining_nodes--;
    switch (tag) {
    case STORE_LEAF:
        if (!take_leaf(topology, data))
            return false;
        break;
    case STORE_LEFT_RIGHT:
    case STORE_TOP_BOTTOM:
        if (data < (uint32_t)(LAYOUT_MIN_RATIO * STORE_RATIO_SCALE) ||
            data > (uint32_t)(LAYOUT_MAX_RATIO * STORE_RATIO_SCALE))
            return false;
        break;
    default:
        return false;
    }

    SplitNode *node = calloc(1, sizeof *node);
    if (!node)
        return false;
    *link = node;  /* Partial trees are cleaned up by layout_free on failure. */
    node->parent = parent;
    if (tag == STORE_LEAF) {
        node->kind = SPLIT_NODE_LEAF;
        node->ratio = 0.5f;
        node->pane_id = data;
        return true;
    }
    node->kind = SPLIT_NODE_BRANCH;
    node->dir = tag == STORE_LEFT_RIGHT ? SPLIT_LEFT_RIGHT : SPLIT_TOP_BOTTOM;
    node->ratio = (float)data / STORE_RATIO_SCALE;
    return read_tree(file, topology, &node->first, node, depth + 1) &&
           read_tree(file, topology, &node->second, node, depth + 1);
}

static bool write_snapshot(Sink *file, const Layout *layout)
{
    if (!layout || !valid_header(layout->next_id, (uint32_t)layout->workspace_count,
                                 (uint32_t)layout->active_workspace, (uint32_t)layout->pane_count))
        return false;
    Topology topology = { .layout = layout, .remaining_nodes = 2u * (unsigned)layout->pane_count - 1u };
    if (!put(file, store_magic, sizeof store_magic - 1) ||
        !write_u32(file, STORE_VERSION) || !write_u32(file, layout->next_id) ||
        !write_u32(file, (uint32_t)layout->workspace_count) ||
        !write_u32(file, (uint32_t)layout->active_workspace) ||
        !write_u32(file, (uint32_t)layout->pane_count))
        return false;
    for (int i = 0; i < layout->pane_count; i++) {
        const Pane *pane = layout->panes[i];
        if (!pane || !take_id(&topology, pane->id))
            return false;
        const Term *term = pane->session ? &pane->session->term : nullptr;
        if (!write_u32(file, pane->id) ||
            !write_string(file, pane->title_override, sizeof pane->title_override) ||
            !write_string(file, term_pwd(term), STORE_CWD_CAP) ||
            !write_string(file, term ? term->title : nullptr, STORE_TITLE_CAP))
            return false;
    }
    for (int w = 0; w < layout->workspace_count; w++) {
        const Workspace *ws = layout->workspaces[w];
        if (!ws || !take_id(&topology, ws->id) ||
            !valid_tab_count((uint32_t)ws->tab_count, (uint32_t)ws->active_tab) ||
            !write_u32(file, ws->id) || !write_string(file, ws->name, sizeof ws->name) ||
            !write_u32(file, (uint32_t)ws->tab_count) || !write_u32(file, (uint32_t)ws->active_tab))
            return false;
        for (int t = 0; t < ws->tab_count; t++) {
            const Tab *tab = ws->tabs[t];
            uint64_t before = topology.panes_seen;
            if (!tab || !take_id(&topology, tab->id) || !write_u32(file, tab->id) ||
                !write_string(file, tab->title, sizeof tab->title) ||
                !write_u32(file, (uint32_t)tab->color | (tab->pinned ? 0x100u : 0u)) ||
                !write_string(file, tab->icon, sizeof tab->icon) ||
                !write_u32(file, tab->active_pane_id) || !write_u32(file, tab->zoomed_pane_id) ||
                !write_tree(file, &topology, tab->root, nullptr, 0) ||
                !valid_tab_selection(layout, tab, topology.panes_seen ^ before))
                return false;
        }
    }
    return all_panes_seen(&topology);
}

static bool read_snapshot(FILE *file, SavedSession *snapshot)
{
    char magic[sizeof store_magic - 1];
    uint32_t version, next_id, workspaces, active_workspace, panes;
    if (fread(magic, 1, sizeof magic, file) != sizeof magic ||
        memcmp(magic, store_magic, sizeof magic) != 0 ||
        !read_u32(file, &version) || version < 1u || version > STORE_VERSION ||
        !read_u32(file, &next_id) || !read_u32(file, &workspaces) ||
        !read_u32(file, &active_workspace) || !read_u32(file, &panes) ||
        !valid_header(next_id, workspaces, active_workspace, panes))
        return false;
    Layout *layout = &snapshot->layout;
    layout->next_id = next_id;
    layout->active_workspace = (int)active_workspace;
    Topology topology = { .layout = layout, .remaining_nodes = 2u * panes - 1u };
    for (uint32_t i = 0; i < panes; i++) {
        uint32_t id;
        if (!read_u32(file, &id) || !take_id(&topology, id))
            return false;
        Pane *pane = calloc(1, sizeof *pane);
        if (!pane)
            return false;
        pane->id = id;
        layout->panes[layout->pane_count++] = pane;
        if (!read_string(file, pane->title_override, sizeof pane->title_override) ||
            !read_optional_string(file, &snapshot->panes[i].cwd, STORE_CWD_CAP) ||
            !read_optional_string(file, &snapshot->panes[i].title, STORE_TITLE_CAP))
            return false;
    }
    for (uint32_t w = 0; w < workspaces; w++) {
        uint32_t id, tabs, active_tab;
        if (!read_u32(file, &id) || !take_id(&topology, id))
            return false;
        Workspace *ws = calloc(1, sizeof *ws);
        if (!ws)
            return false;
        ws->id = id;
        layout->workspaces[layout->workspace_count++] = ws;
        if (!read_string(file, ws->name, sizeof ws->name) ||
            !read_u32(file, &tabs) || !read_u32(file, &active_tab) ||
            !valid_tab_count(tabs, active_tab))
            return false;
        ws->active_tab = (int)active_tab;
        for (uint32_t t = 0; t < tabs; t++) {
            uint64_t before = topology.panes_seen;
            if (!read_u32(file, &id) || !take_id(&topology, id))
                return false;
            Tab *tab = calloc(1, sizeof *tab);
            if (!tab)
                return false;
            tab->id = id;
            ws->tabs[ws->tab_count++] = tab;
            uint32_t style = 0;
            if (!read_string(file, tab->title, sizeof tab->title) ||
                (version >= 2u && (!read_u32(file, &style) || style > 0x1FFu ||
                                   !read_string(file, tab->icon, sizeof tab->icon))) ||
                !read_u32(file, &tab->active_pane_id) || !read_u32(file, &tab->zoomed_pane_id) ||
                !read_tree(file, &topology, &tab->root, nullptr, 0) ||
                !valid_tab_selection(layout, tab, topology.panes_seen ^ before))
                return false;
            tab->color = (uint8_t)(style & 0xFFu);
            tab->pinned = (style & 0x100u) != 0;
        }
        layout_normalize_pins(ws);
    }
    return all_panes_seen(&topology) && fgetc(file) == EOF && !ferror(file);
}

static bool snapshot_path(char *path, size_t capacity, const char *dir_override,
                          const char *name, bool create_dir)
{
    char default_dir[STORE_DIR_CAP];
    const char *dir = dir_override;
    if (!name || !*name)
        name = "default";
    for (size_t i = 0; name[i]; i++) {
        unsigned char c = (unsigned char)name[i];
        if (i == SESSION_STORE_NAME_MAX ||
            !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return false;
    }
    if (!dir || !*dir) {
        if (!config_path("sessions", default_dir, sizeof default_dir))
            return false;
        dir = default_dir;
    }
    /* The prefix also keeps Windows DOS device basenames out of the namespace. */
    int n = snprintf(path, capacity, "%s/session-%s.bin", dir, name);
    return n >= 0 && (size_t)n < capacity && (!create_dir || SDL_CreateDirectory(dir));
}

static bool finish_write(FILE *file, const Layout *layout)
{
    Sink sink = { .file = file };
    bool ok = write_snapshot(&sink, layout) && fflush(file) == 0;
    if (ok) {
#ifdef _WIN32
        ok = _commit(_fileno(file)) == 0;
#else
        ok = fsync(fileno(file)) == 0;
#endif
    }
    if (fclose(file) != 0)
        ok = false;
    return ok;
}

#ifdef _WIN32
static FILE *open_stream(HANDLE handle, int flags, const char *mode)
{
    int fd = _open_osfhandle((intptr_t)handle, flags | _O_BINARY | _O_NOINHERIT);
    if (fd < 0) {
        CloseHandle(handle);
        return nullptr;
    }
    FILE *file = _fdopen(fd, mode);
    if (!file)
        _close(fd);
    return file;
}

static FILE *open_snapshot(const char *path)
{
    wchar_t wide[STORE_PATH_CAP];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, STORE_PATH_CAP))
        return nullptr;
    HANDLE handle = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return nullptr;
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileInformationByHandle(handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(handle);
        return nullptr;
    }
    return open_stream(handle, _O_RDONLY, "rb");
}

static bool replace_snapshot(const char *path, const Layout *layout)
{
    wchar_t dst[STORE_PATH_CAP], temp[STORE_PATH_CAP];
    char candidate[STORE_PATH_CAP];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, dst, STORE_PATH_CAP))
        return false;
    unsigned long pid = GetCurrentProcessId();
    unsigned long long tick = GetTickCount64();
    for (unsigned attempt = 0; attempt < 64; attempt++) {
        int n = snprintf(candidate, sizeof candidate, "%s.tmp-%lu-%llu-%u", path, pid, tick, attempt);
        if (n < 0 || (size_t)n >= sizeof candidate ||
            !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, candidate, -1, temp, STORE_PATH_CAP))
            return false;
        HANDLE handle = CreateFileW(temp, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            DWORD error = GetLastError();
            if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)
                continue;
            return false;
        }
        FILE *file = open_stream(handle, _O_WRONLY, "wb");
        if (file && finish_write(file, layout) &&
            MoveFileExW(temp, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        DeleteFileW(temp);
        return false;
    }
    return false;
}
#else
static FILE *open_snapshot(const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return nullptr;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        FILE *file = fdopen(fd, "rb");
        if (file)
            return file;
    }
    close(fd);
    return nullptr;
}

static bool replace_snapshot(const char *path, const Layout *layout)
{
    char temp[STORE_PATH_CAP];
    int n = snprintf(temp, sizeof temp, "%s.tmp-XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof temp)
        return false;
    int fd = mkstemp(temp);  /* Exclusive creation with mode 0600. */
    if (fd < 0)
        return false;
    FILE *file = fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 ? fdopen(fd, "wb") : nullptr;
    if (!file)
        close(fd);
    else if (finish_write(file, layout) && rename(temp, path) == 0)
        return true;
    unlink(temp);
    return false;
}
#endif

bool session_store_save(const Layout *layout, const char *dir_override,
                        const char *name)
{
    char path[STORE_PATH_CAP];
    return layout && snapshot_path(path, sizeof path, dir_override, name, true) &&
           replace_snapshot(path, layout);
}

bool session_store_fingerprint(const Layout *layout, uint64_t *out)
{
    Sink sink = { .hash = UINT64_C(0xcbf29ce484222325) };
    if (!layout || !out || !write_snapshot(&sink, layout))
        return false;
    *out = sink.hash;
    return true;
}

bool session_store_remove(const char *dir_override, const char *name)
{
    char path[STORE_PATH_CAP];
    return snapshot_path(path, sizeof path, dir_override, name, false) &&
           (SDL_RemovePath(path) || !SDL_GetPathInfo(path, nullptr));
}

bool session_store_load(const char *dir_override, const char *name, SavedSession *out)
{
    char path[STORE_PATH_CAP];
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!snapshot_path(path, sizeof path, dir_override, name, false))
        return false;
    FILE *file = open_snapshot(path);
    if (!file)
        return false;
    bool ok = read_snapshot(file, out);
    if (fclose(file) != 0)
        ok = false;
    if (!ok)
        session_store_free(out);
    return ok;
}

void session_store_free(SavedSession *saved)
{
    if (!saved)
        return;
    layout_free(&saved->layout, nullptr, nullptr);
    for (int i = 0; i < LAYOUT_MAX_PANES; i++) {
        free(saved->panes[i].cwd);
        free(saved->panes[i].title);
    }
    memset(saved, 0, sizeof *saved);
}
