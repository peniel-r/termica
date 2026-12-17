/* Desktop notification and taskbar backend; see desktop_signal.h. */
#include "desktop_signal.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool decimal(const char *data, size_t length, size_t *at,
                    unsigned maximum, int *out)
{
    unsigned value = 0;
    size_t start = *at;
    while (*at < length && data[*at] >= '0' && data[*at] <= '9') {
        unsigned digit = (unsigned)(data[*at] - '0');
        if (value > maximum / 10 ||
            (value == maximum / 10 && digit > maximum % 10))
            return false;
        value = value * 10 + digit;
        ++*at;
    }
    if (*at == start)
        return false;
    *out = (int)value;
    return true;
}

bool desktop_signal_parse_progress(const char *data, size_t length,
                                   DesktopSignalProgress *out)
{
    DesktopSignalProgress parsed;
    size_t at = 4;
    if (!data || !out || length < 5 || memcmp(data, "9;4;", 4) != 0 ||
        !decimal(data, length, &at, 4, &parsed.state))
        return false;
    parsed.progress = -1;
    if (at < length) {
        if (data[at++] != ';' ||
            !decimal(data, length, &at, 100, &parsed.progress))
            return false;
    }
    if (at != length)
        return false;
    *out = parsed;
    return true;
}

/* Validate UTF-8 and append escaped XML text, or measure it when dst is NULL.
 * XML 1.0 excludes C0 controls other than tab/newline/CR and U+FFFE/U+FFFF. */
static bool xml_text(const char *src, size_t len, char *dst, size_t *written)
{
    size_t at = 0, used = 0;
    while (at < len) {
        const unsigned char *p = (const unsigned char *)src + at;
        unsigned cp, n, j;
        const char *replacement = NULL;
        size_t count;
        if (p[0] < 0x80) {
            cp = p[0]; n = 1;
        } else if (p[0] >= 0xc2 && p[0] <= 0xdf) {
            cp = p[0] & 0x1f; n = 2;
        } else if (p[0] >= 0xe0 && p[0] <= 0xef) {
            cp = p[0] & 0x0f; n = 3;
        } else if (p[0] >= 0xf0 && p[0] <= 0xf4) {
            cp = p[0] & 0x07; n = 4;
        } else {
            return false;
        }
        if (n > len - at)
            return false;
        for (j = 1; j < n; ++j) {
            if ((p[j] & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (p[j] & 0x3f);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff)
            return false;
        if (cp == '&') replacement = "&amp;";
        else if (cp == '<') replacement = "&lt;";
        else if (cp == '>') replacement = "&gt;";
        else if ((cp < 0x20 && cp != 9 && cp != 10 && cp != 13) ||
                 cp == 0xfffe || cp == 0xffff)
            replacement = "\xef\xbf\xbd";
        count = replacement ? strlen(replacement) : n;
        if (used > SIZE_MAX - count)
            return false;
        if (dst)
            memcpy(dst + used, replacement ? replacement : src + at, count);
        used += count;
        at += n;
    }
    *written = used;
    return true;
}

bool desktop_signal_notification_xml(const char *title, size_t title_length,
                                     const char *body, size_t body_length,
                                     char **xml, size_t *xml_length)
{
    static const char prefix[] = "<toast><visual><binding template=\"ToastGeneric\"><text>";
    static const char middle[] = "</text><text>";
    static const char suffix[] = "</text></binding></visual></toast>";
    size_t title_size, body_size, total, at, n;
    char *result;
    if (!xml || !xml_length || (!title && title_length) ||
        (!body && body_length))
        return false;
    if (!title_length) {
        title = "termica";
        title_length = sizeof("termica") - 1;
    }
    if (!xml_text(title, title_length, NULL, &title_size) ||
        !xml_text(body, body_length, NULL, &body_size))
        return false;
    total = sizeof(prefix) - 1 + sizeof(middle) - 1 + sizeof(suffix) - 1;
    if (title_size > SIZE_MAX - total || body_size > SIZE_MAX - total - title_size ||
        total + title_size + body_size == SIZE_MAX)
        return false;
    total += title_size + body_size;
    result = (char *)malloc(total + 1);
    if (!result)
        return false;
    at = 0;
    memcpy(result + at, prefix, sizeof(prefix) - 1); at += sizeof(prefix) - 1;
    (void)xml_text(title, title_length, result + at, &n); at += n;
    memcpy(result + at, middle, sizeof(middle) - 1); at += sizeof(middle) - 1;
    (void)xml_text(body, body_length, result + at, &n); at += n;
    memcpy(result + at, suffix, sizeof(suffix) - 1); at += sizeof(suffix) - 1;
    result[at] = '\0';
    *xml = result;
    *xml_length = at;
    return true;
}

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.data.xml.dom.h>
#include <windows.ui.notifications.h>
#include <wchar.h>

#include <SDL3/SDL_events.h>

/* Locally defined GUIDs avoid a dependency on generated WinRT UUID libraries
 * and work with both the Windows SDK and llvm-mingw headers. */
static const GUID clsid_shell_link = {0x00021401,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID iid_shell_link = {0x000214f9,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID iid_persist_file = {0x0000010b,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID iid_property_store = {0x886d8eeb,0x8cf2,0x4446,{0x8d,0x02,0xcd,0xba,0x1d,0xbd,0xcf,0x99}};
static const PROPERTYKEY app_id_key = {{0x9f4c2855,0x9f79,0x4b39,{0xa8,0xd0,0xe1,0xd4,0x2d,0xe1,0xd5,0xf3}},5};
static const GUID clsid_taskbar = {0x56fdf344,0xfd6d,0x11d0,{0x95,0x8a,0,0x60,0x97,0xc9,0xa0,0x90}};
static const GUID iid_taskbar3 = {0xea1afb91,0x9e28,0x4b86,{0x90,0xe9,0x9e,0x9f,0x8a,0x5e,0xef,0xaf}};
static const GUID iid_xml_document = {0xf7f3a506,0x1e87,0x42d6,{0xbc,0xfb,0xb8,0xc8,0x09,0xfa,0x54,0x94}};
static const GUID iid_xml_io = {0x6cd0e74e,0xee65,0x4489,{0x9e,0xbf,0xca,0x43,0xe8,0x7b,0xa6,0x37}};
static const GUID iid_toast_factory = {0x04124b20,0x82c6,0x4229,{0xb1,0x09,0xfd,0x9e,0xd4,0x66,0x2b,0x53}};
static const GUID iid_toast_manager = {0x50ac103f,0xd235,0x4598,{0xbb,0xef,0x98,0xfe,0x4d,0x1a,0x3a,0xd4}};
static const WCHAR app_id[] = L"termica.Terminal";

/* COM may already be initialized with either apartment model on the UI
 * thread. Balance only a successful initialization, including S_FALSE. */
static bool com_enter(bool runtime)
{
    HRESULT hr;
    if (runtime) {
        hr = RoInitialize(RO_INIT_SINGLETHREADED);
        if (hr == RPC_E_CHANGED_MODE)
            hr = RoInitialize(RO_INIT_MULTITHREADED);
    } else {
        hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        if (hr == RPC_E_CHANGED_MODE)
            hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    }
    return SUCCEEDED(hr);
}

/* The file name part of a path. */
static const WCHAR *base_name(const WCHAR *path)
{
    const WCHAR *base = path;
    for (const WCHAR *p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/')
            base = p + 1;
    return base;
}

/* A shortcut for toasts must carry the app ID, and the shell names the app
 * after it (taskbar, Task Manager). Rules, so that no build takes over
 * another's shortcut:
 *  - missing: create it, pointing at this exe, with the app ID;
 *  - has the app ID: keep it; retarget only when its target is gone;
 *  - no app ID but points at a termica.exe (the installer's shortcut):
 *    add the app ID, keeping its target;
 *  - anything else is the user's: ERROR_ALREADY_EXISTS, try another name. */
static HRESULT register_shortcut_path(const WCHAR *path, const WCHAR *directory,
                                      const WCHAR *target)
{
    IShellLinkW *link = NULL;
    IPropertyStore *store = NULL;
    IPersistFile *file = NULL;
    PROPVARIANT value;
    WCHAR old_target[32768], temporary[MAX_PATH];
    DWORD attributes, error;
    HRESULT hr;
    bool exists, owned = false, changed = false;

    attributes = GetFileAttributesW(path);
    exists = attributes != INVALID_FILE_ATTRIBUTES;
    if (!exists) {
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND)
            return HRESULT_FROM_WIN32(error);
    }
    hr = CoCreateInstance(&clsid_shell_link, NULL, CLSCTX_INPROC_SERVER,
                          &iid_shell_link, (void **)&link);
    if (FAILED(hr)) goto done;
    hr = link->lpVtbl->QueryInterface(link, &iid_persist_file, (void **)&file);
    if (FAILED(hr)) goto done;
    if (exists) {
        /* Read-write so the property store can take the app ID. */
        hr = file->lpVtbl->Load(file, path, STGM_READWRITE);
        if (FAILED(hr))
            hr = file->lpVtbl->Load(file, path, STGM_READ);
        if (FAILED(hr)) {
            hr = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
            goto done;
        }
    }
    hr = link->lpVtbl->QueryInterface(link, &iid_property_store, (void **)&store);
    if (FAILED(hr)) goto done;
    memset(&value, 0, sizeof(value));
    if (exists) {
        bool has_id;
        hr = store->lpVtbl->GetValue(store, &app_id_key, &value);
        owned = SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal &&
                wcscmp(value.pwszVal, app_id) == 0;
        has_id = SUCCEEDED(hr) && value.vt == VT_LPWSTR && value.pwszVal && value.pwszVal[0];
        PropVariantClear(&value);
        old_target[0] = L'\0';
        hr = link->lpVtbl->GetPath(link, old_target,
                                   (int)(sizeof(old_target) / sizeof(old_target[0])),
                                   NULL, SLGP_RAWPATH);
        if (FAILED(hr)) goto done;
        if (!owned && (has_id || CompareStringOrdinal(base_name(old_target), -1,
                                                      L"termica.exe", -1, TRUE) != CSTR_EQUAL)) {
            hr = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
            goto done;
        }
        if (!owned) {
            /* A termica.exe link that cannot take the ID is skipped. */
            value.vt = VT_LPWSTR;
            value.pwszVal = (LPWSTR)app_id; /* SetValue copies this string. */
            hr = store->lpVtbl->SetValue(store, &app_id_key, &value);
            if (SUCCEEDED(hr)) hr = store->lpVtbl->Commit(store);
            if (SUCCEEDED(hr)) hr = file->lpVtbl->Save(file, path, TRUE);
            if (FAILED(hr)) {
                hr = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
                goto done;
            }
        }
        /* Another build's shortcut stays theirs while that exe exists. */
        if (!old_target[0] || GetFileAttributesW(old_target) == INVALID_FILE_ATTRIBUTES) {
            hr = link->lpVtbl->SetPath(link, target);
            if (FAILED(hr)) goto done;
            changed = true;
        }
        /* Preserve every other property of the link. */
        hr = changed ? file->lpVtbl->Save(file, path, TRUE) : S_OK;
        goto done;
    }
    hr = link->lpVtbl->SetPath(link, target);
    if (FAILED(hr)) goto done;
    hr = link->lpVtbl->SetDescription(link, L"termica terminal");
    if (FAILED(hr)) goto done;
    value.vt = VT_LPWSTR;
    value.pwszVal = (LPWSTR)app_id; /* SetValue copies this string. */
    hr = store->lpVtbl->SetValue(store, &app_id_key, &value);
    if (FAILED(hr)) goto done;
    hr = store->lpVtbl->Commit(store);
    if (FAILED(hr)) goto done;
    /* Save to a temporary file, then publish without replacement. Another
     * process may have created an unrelated shortcut since the check. */
    if (!GetTempFileNameW(directory, L"tca", 0, temporary)) {
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto done;
    }
    hr = file->lpVtbl->Save(file, temporary, FALSE);
    if (SUCCEEDED(hr) && !MoveFileW(temporary, path)) {
        error = GetLastError();
        hr = HRESULT_FROM_WIN32(error == ERROR_FILE_EXISTS
                                ? ERROR_ALREADY_EXISTS : error);
    }
    DeleteFileW(temporary);
done:
    if (file) file->lpVtbl->Release(file);
    if (store) store->lpVtbl->Release(store);
    if (link) link->lpVtbl->Release(link);
    return hr;
}

/* True when the shortcut at path carries this app's ID. */
static bool owned_shortcut(const WCHAR *path)
{
    IShellLinkW *link = NULL;
    IPropertyStore *store = NULL;
    IPersistFile *file = NULL;
    PROPVARIANT value;
    bool owned = false;

    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        return false;
    if (FAILED(CoCreateInstance(&clsid_shell_link, NULL, CLSCTX_INPROC_SERVER,
                                &iid_shell_link, (void **)&link)))
        return false;
    if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &iid_persist_file, (void **)&file)) &&
        SUCCEEDED(file->lpVtbl->Load(file, path, STGM_READ)) &&
        SUCCEEDED(link->lpVtbl->QueryInterface(link, &iid_property_store, (void **)&store))) {
        memset(&value, 0, sizeof(value));
        owned = SUCCEEDED(store->lpVtbl->GetValue(store, &app_id_key, &value)) &&
                value.vt == VT_LPWSTR && value.pwszVal && wcscmp(value.pwszVal, app_id) == 0;
        PropVariantClear(&value);
    }
    if (file) file->lpVtbl->Release(file);
    if (store) store->lpVtbl->Release(store);
    link->lpVtbl->Release(link);
    return owned;
}

static bool shortcut_name(WCHAR *path, size_t directory_length, unsigned index)
{
    int count;
    if (index == 0)
        count = swprintf(path + directory_length, MAX_PATH - directory_length, L"\\termica.lnk");
    else if (index == 1)
        count = swprintf(path + directory_length, MAX_PATH - directory_length,
                         L"\\termica notifications.lnk");
    else
        count = swprintf(path + directory_length, MAX_PATH - directory_length,
                         L"\\termica notifications (%u).lnk", index - 1);
    return count >= 0 && (size_t)count < MAX_PATH - directory_length;
}

/* Registers in `directory` (the Start menu Programs folder; a temporary
 * folder in the self test) a shortcut to `target` carrying the app ID. */
static HRESULT register_shortcut_in(const WCHAR *directory, const WCHAR *target)
{
    WCHAR path[MAX_PATH];
    HRESULT hr = E_FAIL;
    size_t directory_length = wcslen(directory);
    unsigned index;

    if (directory_length >= MAX_PATH) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    for (index = 0; index < 1000; ++index) {
        memcpy(path, directory, (directory_length + 1) * sizeof(path[0]));
        if (!shortcut_name(path, directory_length, index))
            return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        hr = register_shortcut_path(path, directory, target);
        if (hr != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS))
            break;
    }
    if (index == 0 && SUCCEEDED(hr)) {
        /* "termica.lnk" names the app now. Older builds made a separate
         * "termica notifications" link with the same ID, which the shell
         * would use for the app's name instead: remove the ones that are
         * ours. */
        for (unsigned old = 1; old < 1000; ++old) {
            memcpy(path, directory, (directory_length + 1) * sizeof(path[0]));
            if (!shortcut_name(path, directory_length, old) ||
                GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
                break;
            if (owned_shortcut(path))
                DeleteFileW(path);
        }
    }
    return index == 1000 ? HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) : hr;
}

static HRESULT register_shortcut(void)
{
    WCHAR directory[MAX_PATH], target[32768];
    DWORD target_length;
    HRESULT hr;

    hr = SHGetFolderPathW(NULL, CSIDL_PROGRAMS | CSIDL_FLAG_CREATE, NULL,
                          SHGFP_TYPE_CURRENT, directory);
    if (FAILED(hr)) return hr;
    target_length = GetModuleFileNameW(NULL, target, (DWORD)(sizeof(target) / sizeof(target[0])));
    if (!target_length || target_length >= sizeof(target) / sizeof(target[0]))
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    return register_shortcut_in(directory, target);
}

/* Self test helpers: write a link with an optional app ID, read one back. */
static bool test_make_link(const WCHAR *path, const WCHAR *target, const WCHAR *id)
{
    IShellLinkW *link = NULL;
    IPropertyStore *store = NULL;
    IPersistFile *file = NULL;
    PROPVARIANT value;
    bool ok = false;

    if (FAILED(CoCreateInstance(&clsid_shell_link, NULL, CLSCTX_INPROC_SERVER,
                                &iid_shell_link, (void **)&link)))
        return false;
    if (FAILED(link->lpVtbl->SetPath(link, target))) goto done;
    if (id) {
        if (FAILED(link->lpVtbl->QueryInterface(link, &iid_property_store, (void **)&store)))
            goto done;
        memset(&value, 0, sizeof(value));
        value.vt = VT_LPWSTR;
        value.pwszVal = (LPWSTR)id;
        if (FAILED(store->lpVtbl->SetValue(store, &app_id_key, &value)) ||
            FAILED(store->lpVtbl->Commit(store)))
            goto done;
    }
    if (FAILED(link->lpVtbl->QueryInterface(link, &iid_persist_file, (void **)&file)))
        goto done;
    ok = SUCCEEDED(file->lpVtbl->Save(file, path, TRUE));
done:
    if (file) file->lpVtbl->Release(file);
    if (store) store->lpVtbl->Release(store);
    link->lpVtbl->Release(link);
    return ok;
}

static bool test_link_is(const WCHAR *path, const WCHAR *target, bool with_id)
{
    IShellLinkW *link = NULL;
    IPersistFile *file = NULL;
    WCHAR actual[32768], actual_long[MAX_PATH], target_long[MAX_PATH];
    bool ok = false;

    if (owned_shortcut(path) != with_id) {
        printf("      %ls: app ID %s\n", base_name(path), with_id ? "missing" : "unexpected");
        return false;
    }
    if (FAILED(CoCreateInstance(&clsid_shell_link, NULL, CLSCTX_INPROC_SERVER,
                                &iid_shell_link, (void **)&link)))
        return false;
    actual[0] = L'\0';
    if (SUCCEEDED(link->lpVtbl->QueryInterface(link, &iid_persist_file, (void **)&file)) &&
        SUCCEEDED(file->lpVtbl->Load(file, path, STGM_READ)) &&
        SUCCEEDED(link->lpVtbl->GetPath(link, actual, 32768, NULL, SLGP_RAWPATH))) {
        /* Compare long forms: either side may be an 8.3 path. */
        if (!GetLongPathNameW(actual, actual_long, MAX_PATH))
            wcsncpy(actual_long, actual, MAX_PATH - 1), actual_long[MAX_PATH - 1] = 0;
        if (!GetLongPathNameW(target, target_long, MAX_PATH))
            wcsncpy(target_long, target, MAX_PATH - 1), target_long[MAX_PATH - 1] = 0;
        ok = CompareStringOrdinal(actual_long, -1, target_long, -1, TRUE) == CSTR_EQUAL;
        if (!ok)
            printf("      %ls: target %ls, expected %ls\n", base_name(path), actual, target);
    } else {
        printf("      %ls: cannot read the link\n", base_name(path));
    }
    if (file) file->lpVtbl->Release(file);
    link->lpVtbl->Release(link);
    return ok;
}

static bool test_register(const WCHAR *dir, const WCHAR *target)
{
    HRESULT hr = register_shortcut_in(dir, target);
    if (FAILED(hr)) printf("      register: HRESULT 0x%08lx\n", (unsigned long)hr);
    return SUCCEEDED(hr);
}

static void test_touch(const WCHAR *path)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

/* The shortcut rules, run against a temporary folder, never the Start menu. */
int desktop_signal_shortcut_selftest(void)
{
    WCHAR root[MAX_PATH], dir[MAX_PATH], self[MAX_PATH], installed[MAX_PATH],
          other[MAX_PATH], gone[MAX_PATH], main_link[MAX_PATH], extra_link[MAX_PATH],
          extra2_link[MAX_PATH], file[MAX_PATH];
    int failures = 0;
    bool com;

#define SHORTCUT_CHECK(cond, text) \
    do { bool ok_ = (cond); printf("%s  %s\n", ok_ ? "PASS" : "FAIL", text); if (!ok_) ++failures; } while (0)
    /* The temp path may be 8.3 (C:\Users\RUNNER~1\...); links store long
     * paths, so expand it before comparing targets. */
    if (!GetTempPathW(MAX_PATH, dir) || !GetLongPathNameW(dir, root, MAX_PATH)) {
        printf("FAIL  shortcut: no temporary folder\n");
        return 1;
    }
    swprintf(dir, MAX_PATH, L"%stermica-shortcut-test-%lu", root, GetCurrentProcessId());
    if (!CreateDirectoryW(dir, NULL)) return 1;
    swprintf(self, MAX_PATH, L"%s\\dev\\termica.exe", dir);
    swprintf(installed, MAX_PATH, L"%s\\installed\\termica.exe", dir);
    swprintf(other, MAX_PATH, L"%s\\other.exe", dir);
    swprintf(gone, MAX_PATH, L"%s\\gone\\termica.exe", dir);
    swprintf(main_link, MAX_PATH, L"%s\\termica.lnk", dir);
    swprintf(extra_link, MAX_PATH, L"%s\\termica notifications.lnk", dir);
    swprintf(extra2_link, MAX_PATH, L"%s\\termica notifications (1).lnk", dir);
    swprintf(file, MAX_PATH, L"%s\\dev", dir); CreateDirectoryW(file, NULL);
    swprintf(file, MAX_PATH, L"%s\\installed", dir); CreateDirectoryW(file, NULL);
    test_touch(self); test_touch(installed); test_touch(other);
    com = com_enter(false);

    SHORTCUT_CHECK(test_register(dir, self) &&
                   test_link_is(main_link, self, true) &&
                   GetFileAttributesW(extra_link) == INVALID_FILE_ATTRIBUTES,
                   "shortcut: none yet creates termica.lnk with the app ID");
    DeleteFileW(main_link);

    test_make_link(main_link, installed, NULL);
    test_make_link(extra_link, self, app_id);
    SHORTCUT_CHECK(test_register(dir, self) &&
                   test_link_is(main_link, installed, true) &&
                   GetFileAttributesW(extra_link) == INVALID_FILE_ATTRIBUTES,
                   "shortcut: the installer's link gains the app ID, keeps its target, "
                   "and an old 'termica notifications' link is removed");
    SHORTCUT_CHECK(test_register(dir, self) &&
                   test_link_is(main_link, installed, true),
                   "shortcut: another build never retargets a link whose exe exists");
    DeleteFileW(main_link);

    test_make_link(main_link, gone, app_id);
    SHORTCUT_CHECK(test_register(dir, self) &&
                   test_link_is(main_link, self, true),
                   "shortcut: an owned link to a removed exe is retargeted");
    DeleteFileW(main_link);

    test_make_link(main_link, other, NULL);
    test_make_link(extra_link, other, L"someone.Else");
    SHORTCUT_CHECK(test_register(dir, self) &&
                   test_link_is(main_link, other, false) &&
                   test_link_is(extra2_link, self, true),
                   "shortcut: links that are not termica's are left alone");

    DeleteFileW(main_link); DeleteFileW(extra_link); DeleteFileW(extra2_link);
    DeleteFileW(self); DeleteFileW(installed); DeleteFileW(other);
    swprintf(file, MAX_PATH, L"%s\\dev", dir); RemoveDirectoryW(file);
    swprintf(file, MAX_PATH, L"%s\\installed", dir); RemoveDirectoryW(file);
    SHORTCUT_CHECK(RemoveDirectoryW(dir), "shortcut: the test folder is left empty");
    if (com) CoUninitialize();
#undef SHORTCUT_CHECK
    return failures;
}
bool desktop_signal_init(void)
{
    return SUCCEEDED(SetCurrentProcessExplicitAppUserModelID(app_id));
}

typedef __x_ABI_CWindows_CData_CXml_CDom_CIXmlDocument XmlDocument;
typedef __x_ABI_CWindows_CData_CXml_CDom_CIXmlDocumentIO XmlIO;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotificationFactory ToastFactory;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotificationManagerStatics ToastManager;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotification Toast;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotifier ToastNotifier;

static HRESULT runtime_string(const WCHAR *text, HSTRING *out)
{
    size_t length = wcslen(text);
    if (length > UINT32_MAX) return E_INVALIDARG;
    return WindowsCreateString(text, (UINT32)length, out);
}

/* IP-108: the Activated handler. It is agile (no marshalling to the UI
 * apartment), so Invoke runs on a system thread and only pushes an event. */
typedef __FITypedEventHandler_2_Windows__CUI__CNotifications__CToastNotification_IInspectable ClickHandler;

typedef struct ClickObject {
    ClickHandler   iface;
    volatile LONG  refs;
    uint32_t       tag;
} ClickObject;

static const GUID iid_unknown = {0x00000000,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static const GUID iid_agile = {0x94ea2b94,0xe9cc,0x49e0,{0xc0,0xff,0xee,0x64,0xca,0x8f,0x5b,0x90}};
static const GUID iid_click_handler = {0xab54de2d,0x97d9,0x5528,{0xb6,0xad,0x10,0x5a,0xfe,0x15,0x65,0x30}};
static uint32_t click_event_type;
static int32_t click_event_code;

void desktop_signal_set_click_event(uint32_t sdl_event_type, int32_t code)
{
    click_event_type = sdl_event_type;
    click_event_code = code;
}

static HRESULT STDMETHODCALLTYPE click_query(ClickHandler *self, REFIID riid, void **out)
{
    if (!out)
        return E_POINTER;
    if (IsEqualGUID(riid, &iid_unknown) || IsEqualGUID(riid, &iid_agile) ||
        IsEqualGUID(riid, &iid_click_handler)) {
        *out = self;
        InterlockedIncrement(&((ClickObject *)self)->refs);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE click_add_ref(ClickHandler *self)
{
    return (ULONG)InterlockedIncrement(&((ClickObject *)self)->refs);
}

static ULONG STDMETHODCALLTYPE click_release(ClickHandler *self)
{
    LONG refs = InterlockedDecrement(&((ClickObject *)self)->refs);
    if (refs == 0)
        free(self);
    return (ULONG)refs;
}

static HRESULT STDMETHODCALLTYPE click_invoke(ClickHandler *self,
    __x_ABI_CWindows_CUI_CNotifications_CIToastNotification *sender, IInspectable *args)
{
    SDL_Event event;

    (void)sender;
    (void)args;
    if (click_event_type) {
        SDL_zero(event);
        event.type = click_event_type;
        event.user.code = click_event_code;
        event.user.data1 = (void *)(uintptr_t)((ClickObject *)self)->tag;
        SDL_PushEvent(&event);
    }
    return S_OK;
}

static const __FITypedEventHandler_2_Windows__CUI__CNotifications__CToastNotification_IInspectableVtbl click_vtbl = {
    click_query, click_add_ref, click_release, click_invoke
};

/* A toast must outlive Show for its Activated event to reach us; keep the
 * last few alive. UI thread only. */
#define KEPT_TOASTS 8
static __x_ABI_CWindows_CUI_CNotifications_CIToastNotification *kept_toasts[KEPT_TOASTS];
static int kept_next;

static void keep_toast(__x_ABI_CWindows_CUI_CNotifications_CIToastNotification *toast)
{
    if (kept_toasts[kept_next])
        kept_toasts[kept_next]->lpVtbl->Release(kept_toasts[kept_next]);
    toast->lpVtbl->AddRef(toast);
    kept_toasts[kept_next] = toast;
    kept_next = (kept_next + 1) % KEPT_TOASTS;
}

bool desktop_signal_notify(bool allowed, const char *title, size_t title_length,
                           const char *body, size_t body_length)
{
    return desktop_signal_notify_tagged(allowed, title, title_length, body,
                                        body_length, 0);
}

bool desktop_signal_notify_tagged(bool allowed, const char *title, size_t title_length,
                                  const char *body, size_t body_length, uint32_t tag)
{
    char *xml = NULL;
    size_t xml_length = 0;
    WCHAR *wide = NULL;
    int wide_length;
    HSTRING xml_string = NULL, class_string = NULL, id_string = NULL;
    IInspectable *object = NULL;
    XmlDocument *document = NULL;
    XmlIO *io = NULL;
    ToastFactory *factory = NULL;
    ToastManager *manager = NULL;
    ToastNotifier *notifier = NULL;
    Toast *toast = NULL;
    HRESULT hr = E_FAIL;
    bool initialized = false;

    if (!allowed || !desktop_signal_notification_xml(title, title_length, body,
                                                      body_length, &xml, &xml_length))
        return false;
    if (xml_length > INT_MAX) goto done;
    wide_length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, xml,
                                      (int)xml_length, NULL, 0);
    if (!wide_length) goto done;
    wide = (WCHAR *)malloc((size_t)wide_length * sizeof(*wide));
    if (!wide) goto done;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, xml,
                             (int)xml_length, wide, wide_length)) goto done;
    if (!com_enter(true)) goto done;
    initialized = true;
    hr = register_shortcut();
    if (FAILED(hr)) goto done;
    hr = WindowsCreateString(wide, (UINT32)wide_length, &xml_string);
    if (FAILED(hr)) goto done;
    hr = runtime_string(L"Windows.Data.Xml.Dom.XmlDocument", &class_string);
    if (FAILED(hr)) goto done;
    hr = RoActivateInstance(class_string, &object);
    WindowsDeleteString(class_string); class_string = NULL;
    if (FAILED(hr)) goto done;
    hr = object->lpVtbl->QueryInterface(object, &iid_xml_document, (void **)&document);
    if (FAILED(hr)) goto done;
    hr = object->lpVtbl->QueryInterface(object, &iid_xml_io, (void **)&io);
    if (FAILED(hr)) goto done;
    hr = io->lpVtbl->LoadXml(io, xml_string);
    if (FAILED(hr)) goto done;
    hr = runtime_string(L"Windows.UI.Notifications.ToastNotification", &class_string);
    if (FAILED(hr)) goto done;
    hr = RoGetActivationFactory(class_string, &iid_toast_factory, (void **)&factory);
    WindowsDeleteString(class_string); class_string = NULL;
    if (FAILED(hr)) goto done;
    hr = factory->lpVtbl->CreateToastNotification(factory, document, &toast);
    if (FAILED(hr)) goto done;
    if (tag) {
        ClickObject *click = (ClickObject *)calloc(1, sizeof *click);
        EventRegistrationToken token;

        if (click) {
            click->iface.lpVtbl = (void *)&click_vtbl;
            click->refs = 1;
            click->tag = tag;
            /* The toast holds its own reference once registered. */
            if (SUCCEEDED(toast->lpVtbl->add_Activated(toast, &click->iface, &token)))
                keep_toast(toast);
            click->iface.lpVtbl->Release(&click->iface);
        }
    }
    hr = runtime_string(L"Windows.UI.Notifications.ToastNotificationManager", &class_string);
    if (FAILED(hr)) goto done;
    hr = RoGetActivationFactory(class_string, &iid_toast_manager, (void **)&manager);
    if (FAILED(hr)) goto done;
    hr = runtime_string(app_id, &id_string);
    if (FAILED(hr)) goto done;
    hr = manager->lpVtbl->CreateToastNotifierWithId(manager, id_string, &notifier);
    if (FAILED(hr)) goto done;
    hr = notifier->lpVtbl->Show(notifier, toast);
done:
    if (notifier) notifier->lpVtbl->Release(notifier);
    if (manager) manager->lpVtbl->Release(manager);
    if (toast) toast->lpVtbl->Release(toast);
    if (factory) factory->lpVtbl->Release(factory);
    if (io) io->lpVtbl->Release(io);
    if (document) document->lpVtbl->Release(document);
    if (object) object->lpVtbl->Release(object);
    if (id_string) WindowsDeleteString(id_string);
    if (class_string) WindowsDeleteString(class_string);
    if (xml_string) WindowsDeleteString(xml_string);
    if (initialized) RoUninitialize();
    free(wide);
    free(xml);
    return SUCCEEDED(hr);
}

bool desktop_signal_progress(void *native_hwnd, int state, int progress)
{
    static const TBPFLAG states[] = {
        TBPF_NOPROGRESS, TBPF_NORMAL, TBPF_ERROR, TBPF_INDETERMINATE, TBPF_PAUSED
    };
    ITaskbarList3 *taskbar = NULL;
    HWND hwnd = (HWND)native_hwnd;
    HRESULT hr;
    if (!hwnd || state < 0 || state > 4 || progress < -1 || progress > 100)
        return false;
    if (!com_enter(false)) return false;
    hr = CoCreateInstance(&clsid_taskbar, NULL, CLSCTX_INPROC_SERVER,
                          &iid_taskbar3, (void **)&taskbar);
    if (SUCCEEDED(hr)) hr = taskbar->lpVtbl->HrInit(taskbar);
    /* SetProgressValue can reset the visual state to normal, so apply the
     * desired error/paused state afterwards. Clear/indeterminate have no value. */
    if (SUCCEEDED(hr) && progress >= 0 && state != 0 && state != 3)
        hr = taskbar->lpVtbl->SetProgressValue(taskbar, hwnd, (ULONGLONG)progress, 100);
    if (SUCCEEDED(hr)) hr = taskbar->lpVtbl->SetProgressState(taskbar, hwnd, states[state]);
    if (taskbar) taskbar->lpVtbl->Release(taskbar);
    CoUninitialize();
    return SUCCEEDED(hr);
}
#elif defined(__linux__) || defined(__APPLE__)
#ifdef __linux__
#include <gio/gio.h>
#else
/* Implemented in the Cocoa bridge, called only on the UI thread. */
bool desktop_signal_macos_notify(const char *title, const char *body);
bool desktop_signal_macos_progress(int state, int progress);
#endif

/* Match the Windows UTF-8/control policy without interpreting markup or
 * truncating at an embedded NUL. The caller owns the returned buffer. */
static char *notification_text(const char *text, size_t length)
{
    size_t ignored, at, used = 0;
    char *result;
    if ((!text && length) || length > (SIZE_MAX - 1) / 3 ||
        !xml_text(text, length, NULL, &ignored)) return NULL;
    result = (char *)malloc(length * 3 + 1);
    if (!result) return NULL;
    for (at = 0; at < length; ++at) {
        unsigned char c = (unsigned char)text[at];
        if ((c < 0x20 && c != 9 && c != 10 && c != 13) ||
            (c == 0xef && length - at >= 3 &&
             (unsigned char)text[at + 1] == 0xbf &&
             ((unsigned char)text[at + 2] == 0xbe ||
              (unsigned char)text[at + 2] == 0xbf))) {
            memcpy(result + used, "\xef\xbf\xbd", 3);
            used += 3;
            if (c == 0xef) at += 2;
        } else {
            result[used++] = text[at];
        }
    }
    result[used] = '\0';
    return result;
}

int desktop_signal_shortcut_selftest(void) { return 0; }

bool desktop_signal_init(void) { return true; }

bool desktop_signal_notify(bool allowed, const char *title, size_t title_length,
                           const char *body, size_t body_length)
{
    char *safe_title, *safe_body;
    bool ok = false;
    if (!allowed || (!title && title_length) || (!body && body_length)) return false;
    if (!title_length) { title = "termica"; title_length = sizeof("termica") - 1; }
    safe_title = notification_text(title, title_length);
    safe_body = notification_text(body, body_length);
    if (!safe_title || !safe_body) goto done;
#ifdef __linux__
    {
        GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
        GVariant *reply;
        char *escaped;
        if (!bus) goto done;
        /* Freedesktop notification bodies may contain markup; terminal text
         * is plain text, never an instruction to the notification daemon. */
        escaped = g_markup_escape_text(safe_body, -1);
        reply = g_dbus_connection_call_sync(bus, "org.freedesktop.Notifications",
            "/org/freedesktop/Notifications", "org.freedesktop.Notifications",
            "Notify", g_variant_new("(susss@as@a{sv}i)", "termica", 0u,
                "", safe_title, escaped, g_variant_new_strv(NULL, 0),
                g_variant_new_array(G_VARIANT_TYPE("{sv}"), NULL, 0), -1),
            G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 750, NULL, NULL);
        if (reply) { g_variant_unref(reply); ok = true; }
        g_free(escaped);
        g_object_unref(bus);
    }
#else
    ok = desktop_signal_macos_notify(safe_title, safe_body);
#endif
done:
    free(safe_title);
    free(safe_body);
    return ok;
}

void desktop_signal_set_click_event(uint32_t sdl_event_type, int32_t code)
{
    (void)sdl_event_type; (void)code;
}

bool desktop_signal_notify_tagged(bool allowed, const char *title, size_t title_length,
                                  const char *body, size_t body_length, uint32_t tag)
{
    (void)tag;
    return desktop_signal_notify(allowed, title, title_length, body, body_length);
}

bool desktop_signal_progress(void *native_hwnd, int state, int progress)
{
    (void)native_hwnd;
    if (state < 0 || state > 4 || progress < -1 || progress > 100) return false;
#ifdef __APPLE__
    return desktop_signal_macos_progress(state, progress);
#else
    /* No standard freedesktop taskbar progress protocol exists. */
    return false;
#endif
}
#else
int desktop_signal_shortcut_selftest(void) { return 0; }
bool desktop_signal_init(void) { return false; }
bool desktop_signal_notify(bool allowed, const char *title, size_t title_length,
                           const char *body, size_t body_length)
{
    (void)allowed; (void)title; (void)title_length; (void)body; (void)body_length;
    return false;
}
void desktop_signal_set_click_event(uint32_t sdl_event_type, int32_t code)
{
    (void)sdl_event_type; (void)code;
}
bool desktop_signal_notify_tagged(bool allowed, const char *title, size_t title_length,
                                  const char *body, size_t body_length, uint32_t tag)
{
    (void)allowed; (void)title; (void)title_length; (void)body; (void)body_length; (void)tag;
    return false;
}
bool desktop_signal_progress(void *native_hwnd, int state, int progress)
{
    (void)native_hwnd; (void)state; (void)progress;
    return false;
}
#endif
