/* termica - signed updates and rollback (IP-305). See update.h. */
#include "update.h"
#include "update_key.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>
#endif

#define UPDATE_DEFAULT_SOURCE "https://github.com/peniel-r/termica/releases/latest/download"
#define UPDATE_VERSION_SOURCE "https://github.com/peniel-r/termica/releases/download/v"
#define SUMS_MAX   (64u * 1024u)
#define SIG_MAX    (1024u)
#define ZIP_MAX    (512u * 1024u * 1024u)
#define MANIFEST   ".termica-update"

/* ---- pure parts ---------------------------------------------------------- */

int update_version_compare(const char *a, const char *b)
{
    const char *pa = a, *pb = b;

    for (;;) {
        bool ea = !*pa || *pa == '-', eb = !*pb || *pb == '-';
        unsigned long long na = 0, nb = 0;

        if (ea && eb)
            break;
        while (isdigit((unsigned char)*pa))
            na = na * 10 + (unsigned)(*pa++ - '0');
        while (isdigit((unsigned char)*pb))
            nb = nb * 10 + (unsigned)(*pb++ - '0');
        if (na != nb)
            return na < nb ? -1 : 1;
        if (*pa == '.')
            pa++;
        if (*pb == '.')
            pb++;
        if ((*pa && *pa != '-' && !isdigit((unsigned char)*pa)) ||
            (*pb && *pb != '-' && !isdigit((unsigned char)*pb)))
            return strcmp(pa, pb) < 0 ? -1 : strcmp(pa, pb) > 0;
    }
    /* Same numbers: a pre-release sorts first. */
    if (!*pa && !*pb)
        return 0;
    if (!*pa)
        return 1;
    if (!*pb)
        return -1;
    return strcmp(pa, pb) < 0 ? -1 : strcmp(pa, pb) > 0;
}

static bool version_chars(const char *s, size_t n)
{
    if (n == 0 || n > 32 || !isdigit((unsigned char)s[0]))
        return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '.' && s[i] != '-')
            return false;
    return true;
}

bool update_find_package(const char *sums, const char *arch, const char *want_version,
                         char *name, size_t name_cap, char hash[65],
                         char *version, size_t version_cap)
{
    char suffix[48];
    char best_version[40] = "";
    bool found = false;
    const char *line = sums;

    snprintf(suffix, sizeof suffix, "-windows-%s.zip", arch);
    while (line && *line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        const char *file;
        size_t flen, slen = strlen(suffix);

        while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
            len--;
        if (len > 66 && line[64] == ' ' && (line[65] == ' ' || line[65] == '*')) {
            bool hex = true;
            for (int i = 0; i < 64; i++)
                hex = hex && isxdigit((unsigned char)line[i]);
            file = line + 66;
            flen = len - 66;
            if (hex && flen > 8 + slen && strncmp(file, "termica-", 8) == 0 &&
                memcmp(file + flen - slen, suffix, slen) == 0) {
                const char *v = file + 8;
                size_t vlen = flen - 8 - slen;
                char ver[40];

                if (version_chars(v, vlen) && vlen < sizeof ver) {
                    memcpy(ver, v, vlen);
                    ver[vlen] = '\0';
                    if ((want_version && strcmp(ver, want_version) == 0) ||
                        (!want_version && (!found || update_version_compare(ver, best_version) > 0))) {
                        if (flen >= name_cap || vlen >= version_cap)
                            return false;
                        memcpy(name, file, flen);
                        name[flen] = '\0';
                        for (int i = 0; i < 64; i++)
                            hash[i] = (char)tolower((unsigned char)line[i]);
                        hash[64] = '\0';
                        snprintf(version, version_cap, "%s", ver);
                        snprintf(best_version, sizeof best_version, "%s", ver);
                        found = true;
                    }
                }
            }
        }
        line = end ? end + 1 : NULL;
    }
    return found;
}

static bool der_int(const uint8_t **p, const uint8_t *end, uint8_t out[32])
{
    size_t n;

    if (end - *p < 2 || (*p)[0] != 0x02)
        return false;
    n = (*p)[1];
    *p += 2;
    if (n == 0 || n > 33 || (size_t)(end - *p) < n)
        return false;
    while (n > 32 && **p == 0) {
        (*p)++;
        n--;
    }
    if (n > 32)
        return false;
    memset(out, 0, 32);
    memcpy(out + 32 - n, *p, n);
    *p += n;
    return true;
}

bool update_der_to_p1363(const uint8_t *der, size_t length, uint8_t out[64])
{
    const uint8_t *p = der, *end;

    if (length < 8 || der[0] != 0x30 || der[1] != length - 2)
        return false;
    p += 2;
    end = der + length;
    return der_int(&p, end, out) && der_int(&p, end, out + 32) && p == end;
}

bool update_hex_decode(const char *hex, uint8_t *out, size_t out_len)
{
    if (!hex || strlen(hex) != out_len * 2)
        return false;
    for (size_t i = 0; i < out_len; i++) {
        unsigned v;
        if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) ||
            sscanf(hex + 2 * i, "%2x", &v) != 1)
            return false;
        out[i] = (uint8_t)v;
    }
    return true;
}

#ifdef _WIN32

static bool sha256(const void *data, size_t length, uint8_t digest[32])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    bool ok;

    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0)
        return false;
    ok = BCryptHash(alg, NULL, 0, (PUCHAR)data, (ULONG)length, digest, 32) == 0;
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool update_verify(const uint8_t key[65], const void *msg, size_t msg_len,
                   const uint8_t *sig, size_t sig_len)
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_KEY_HANDLE handle = NULL;
    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64];
    BCRYPT_ECCKEY_BLOB *header = (BCRYPT_ECCKEY_BLOB *)blob;
    uint8_t digest[32], rs[64];
    bool ok = false;

    if (!key || key[0] != 0x04 || msg_len > 0xFFFFFFFFu)
        return false;
    if (sig_len == 64)
        memcpy(rs, sig, 64);
    else if (!update_der_to_p1363(sig, sig_len, rs))
        return false;
    if (!sha256(msg, msg_len, digest))
        return false;
    header->dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    header->cbKey = 32;
    memcpy(blob + sizeof *header, key + 1, 64);
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) != 0)
        return false;
    if (BCryptImportKeyPair(alg, NULL, BCRYPT_ECCPUBLIC_BLOB, &handle, blob, sizeof blob, 0) == 0) {
        ok = BCryptVerifySignature(handle, NULL, digest, 32, rs, 64, 0) == 0;
        BCryptDestroyKey(handle);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

/* ---- paths and files ----------------------------------------------------- */

static wchar_t *wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w)
        MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static void narrow(const wchar_t *w, char *out, size_t cap)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL))
        snprintf(out, cap, "?");
}

static void join(wchar_t *out, size_t cap, const wchar_t *dir, const wchar_t *name)
{
    _snwprintf(out, cap, L"%ls\\%ls", dir, name);
    out[cap - 1] = 0;
}

static bool read_file(const wchar_t *path, size_t max, char **out, size_t *len)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    LARGE_INTEGER size;
    char *buf = NULL;
    DWORD got = 0;
    bool ok = false;

    if (h == INVALID_HANDLE_VALUE)
        return false;
    if (GetFileSizeEx(h, &size) && size.QuadPart >= 0 && (uint64_t)size.QuadPart <= max) {
        buf = malloc((size_t)size.QuadPart + 1);
        if (buf && ReadFile(h, buf, (DWORD)size.QuadPart, &got, NULL) &&
            got == (DWORD)size.QuadPart) {
            buf[got] = '\0';
            *out = buf;
            *len = got;
            buf = NULL;
            ok = true;
        }
    }
    free(buf);
    CloseHandle(h);
    return ok;
}

static bool write_file(const wchar_t *path, const void *data, size_t len)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD put = 0;
    bool ok;

    if (h == INVALID_HANDLE_VALUE)
        return false;
    ok = WriteFile(h, data, (DWORD)len, &put, NULL) && put == len;
    CloseHandle(h);
    return ok;
}

static void first_line(const wchar_t *path, char *out, size_t cap)
{
    char *text = NULL;
    size_t len = 0;

    out[0] = '\0';
    if (!read_file(path, 256, &text, &len))
        return;
    snprintf(out, cap, "%.*s", (int)strcspn(text, "\r\n"), text);
    free(text);
}

/* Deletes a tree without following junctions or links out of it. */
static bool remove_tree(const wchar_t *path)
{
    DWORD attr = GetFileAttributesW(path);
    wchar_t pattern[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE find;
    bool ok = true;

    if (attr == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path) != 0;
    }
    if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        join(pattern, MAX_PATH * 2, path, L"*");
        find = FindFirstFileW(pattern, &fd);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                wchar_t child[MAX_PATH * 2];
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                    continue;
                join(child, MAX_PATH * 2, path, fd.cFileName);
                ok = remove_tree(child) && ok;
            } while (FindNextFileW(find, &fd));
            FindClose(find);
        }
    }
    return RemoveDirectoryW(path) != 0 && ok;
}

typedef struct Names {
    wchar_t (*at)[MAX_PATH];
    int     n;
} Names;

static void names_free(Names *n)
{
    free(n->at);
    n->at = NULL;
    n->n = 0;
}

static bool names_add(Names *n, const wchar_t *name)
{
    void *p = realloc(n->at, (size_t)(n->n + 1) * sizeof *n->at);
    if (!p)
        return false;
    n->at = p;
    wcsncpy(n->at[n->n], name, MAX_PATH - 1);
    n->at[n->n][MAX_PATH - 1] = 0;
    n->n++;
    return true;
}

static bool list_dir(const wchar_t *dir, Names *out)
{
    wchar_t pattern[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE find;

    out->at = NULL;
    out->n = 0;
    join(pattern, MAX_PATH * 2, dir, L"*");
    find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE)
        return false;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") ||
            !wcscmp(fd.cFileName, L"" MANIFEST))
            continue;
        if (!names_add(out, fd.cFileName)) {
            FindClose(find);
            names_free(out);
            return false;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return true;
}

static bool read_manifest(const wchar_t *dir, Names *out)
{
    wchar_t path[MAX_PATH * 2];
    char *text = NULL, *line;
    size_t len = 0;

    out->at = NULL;
    out->n = 0;
    join(path, MAX_PATH * 2, dir, L"" MANIFEST);
    if (!read_file(path, 64 * 1024, &text, &len))
        return false;
    for (line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        wchar_t *w = wide(line);
        bool ok = w && !wcschr(w, L'\\') && !wcschr(w, L'/') && wcscmp(w, L"..") && names_add(out, w);
        free(w);
        if (!ok) {
            free(text);
            names_free(out);
            return false;
        }
    }
    free(text);
    return true;
}

static bool write_manifest(const wchar_t *dir, const Names *names)
{
    wchar_t path[MAX_PATH * 2];
    char *buf = malloc((size_t)names->n * MAX_PATH * 4 + 1);
    size_t used = 0;
    bool ok;

    if (!buf)
        return false;
    for (int i = 0; i < names->n; i++) {
        char line[MAX_PATH * 4];
        narrow(names->at[i], line, sizeof line);
        used += (size_t)sprintf(buf + used, "%s\n", line);
    }
    join(path, MAX_PATH * 2, dir, L"" MANIFEST);
    ok = write_file(path, buf, used);
    free(buf);
    return ok;
}

/* Moves `out` names from dst into keep (those dst has), then `in` names
 * from src into dst. On failure every move is undone. A running program's
 * files can be renamed, so this works with termica open. */
static bool swap_entries(const wchar_t *dst, const wchar_t *keep, const Names *out,
                         const wchar_t *src, const Names *in, char *err, size_t cap)
{
    int moved_out = 0, moved_in = 0;
    bool *was_out = calloc((size_t)out->n + 1, sizeof *was_out);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    char what[MAX_PATH * 4];

    if (!was_out) {
        snprintf(err, cap, "out of memory");
        return false;
    }
    for (int i = 0; i < out->n; i++) {
        join(a, MAX_PATH * 2, dst, out->at[i]);
        join(b, MAX_PATH * 2, keep, out->at[i]);
        if (GetFileAttributesW(a) == INVALID_FILE_ATTRIBUTES)
            continue;
        if (!MoveFileExW(a, b, 0)) {
            narrow(out->at[i], what, sizeof what);
            snprintf(err, cap, "could not move %s aside (error %lu); is it open?", what,
                     (unsigned long)GetLastError());
            goto undo_out;
        }
        was_out[i] = true;
        moved_out = i + 1;
    }
    moved_out = out->n;
    for (int i = 0; i < in->n; i++) {
        join(a, MAX_PATH * 2, src, in->at[i]);
        join(b, MAX_PATH * 2, dst, in->at[i]);
        if (!MoveFileExW(a, b, 0)) {
            narrow(in->at[i], what, sizeof what);
            snprintf(err, cap, "could not move the new %s into place (error %lu)", what,
                     (unsigned long)GetLastError());
            for (int j = moved_in - 1; j >= 0; j--) {
                join(a, MAX_PATH * 2, src, in->at[j]);
                join(b, MAX_PATH * 2, dst, in->at[j]);
                MoveFileExW(b, a, 0);
            }
            goto undo_out;
        }
        moved_in = i + 1;
    }
    free(was_out);
    return true;

undo_out:
    for (int i = moved_out - 1; i >= 0; i--) {
        if (!was_out[i])
            continue;
        join(a, MAX_PATH * 2, dst, out->at[i]);
        join(b, MAX_PATH * 2, keep, out->at[i]);
        MoveFileExW(b, a, 0);
    }
    free(was_out);
    return false;
}

/* Empties `dir` for reuse: deletes it, or (when an old termica still runs
 * from it) moves it out of the way. */
static bool clear_dir(const wchar_t *dir)
{
    wchar_t aside[MAX_PATH * 2];

    if (remove_tree(dir))
        return CreateDirectoryW(dir, NULL) != 0;
    _snwprintf(aside, MAX_PATH * 2, L"%ls.old-%llu", dir, (unsigned long long)GetTickCount64());
    aside[MAX_PATH * 2 - 1] = 0;
    return MoveFileExW(dir, aside, 0) && CreateDirectoryW(dir, NULL);
}

/* ---- fetching ------------------------------------------------------------ */

static bool http_get(const char *url, size_t max, char **out, size_t *len, char *err, size_t cap)
{
    wchar_t *wurl = wide(url);
    wchar_t host[256], path[4096], extra[1024], full[5120];
    URL_COMPONENTS uc = { .dwStructSize = sizeof uc };
    HINTERNET session = NULL, connect = NULL, request = NULL;
    DWORD status = 0, size = sizeof status;
    char *buf = NULL;
    size_t used = 0, bufcap = 0;
    bool ok = false;

    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4096;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 1024;
    if (!wurl || !WinHttpCrackUrl(wurl, 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        snprintf(err, cap, "not an https URL: %s", url);
        goto done;
    }
    _snwprintf(full, 5120, L"%ls%ls", path, extra);
    full[5119] = 0;
    session = WinHttpOpen(L"termica-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        session = WinHttpOpen(L"termica-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session)
        connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (connect)
        request = WinHttpOpenRequest(connect, L"GET", full, NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request || !WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        snprintf(err, cap, "could not reach %s (error %lu)", url, (unsigned long)GetLastError());
        goto done;
    }
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) ||
        status != 200) {
        snprintf(err, cap, "%s answered HTTP %lu", url, (unsigned long)status);
        goto done;
    }
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            snprintf(err, cap, "download of %s failed (error %lu)", url, (unsigned long)GetLastError());
            goto done;
        }
        if (avail == 0)
            break;
        if (used + avail > max) {
            snprintf(err, cap, "%s is larger than %zu bytes", url, max);
            goto done;
        }
        if (used + avail + 1 > bufcap) {
            size_t want = (used + avail + 1) * 2;
            char *p = realloc(buf, want > max + 1 ? max + 1 : want);
            if (!p) {
                snprintf(err, cap, "out of memory");
                goto done;
            }
            buf = p;
            bufcap = want > max + 1 ? max + 1 : want;
        }
        if (!WinHttpReadData(request, buf + used, avail, &got)) {
            snprintf(err, cap, "download of %s failed (error %lu)", url, (unsigned long)GetLastError());
            goto done;
        }
        used += got;
    }
    if (!buf)
        buf = malloc(1);
    if (buf) {
        buf[used] = '\0';
        *out = buf;
        *len = used;
        buf = NULL;
        ok = true;
    }
done:
    free(buf);
    if (request)
        WinHttpCloseHandle(request);
    if (connect)
        WinHttpCloseHandle(connect);
    if (session)
        WinHttpCloseHandle(session);
    free(wurl);
    return ok;
}

/* `source` is an https URL prefix or a local folder. */
static bool fetch(const char *source, const char *name, size_t max, char **out, size_t *len,
                  char *err, size_t cap)
{
    if (strncmp(source, "https://", 8) == 0) {
        char url[2048];
        snprintf(url, sizeof url, "%s/%s", source, name);
        return http_get(url, max, out, len, err, cap);
    }
    if (strncmp(source, "http://", 7) == 0) {
        snprintf(err, cap, "refusing a plain http source; use https");
        return false;
    }
    {
        char path[2048];
        wchar_t *w;
        bool ok;
        snprintf(path, sizeof path, "%s\\%s", source, name);
        w = wide(path);
        ok = w && read_file(w, max, out, len);
        free(w);
        if (!ok)
            snprintf(err, cap, "could not read %s", path);
        return ok;
    }
}

/* ---- the command --------------------------------------------------------- */

typedef struct Install {
    wchar_t dir[MAX_PATH];
    wchar_t previous[MAX_PATH + 16];
    wchar_t staged[MAX_PATH + 16];
    char    dir_utf8[MAX_PATH * 4];
    char    version[64];
    char    arch[16];
} Install;

static bool find_install(Install *in)
{
    wchar_t path[MAX_PATH * 2];
    wchar_t *slash;
    char raw[32];

    if (!GetModuleFileNameW(NULL, in->dir, MAX_PATH))
        return false;
    slash = wcsrchr(in->dir, L'\\');
    if (!slash)
        return false;
    *slash = 0;
    _snwprintf(in->previous, MAX_PATH + 16, L"%ls.previous", in->dir);
    _snwprintf(in->staged, MAX_PATH + 16, L"%ls.staged", in->dir);
    narrow(in->dir, in->dir_utf8, sizeof in->dir_utf8);
    join(path, MAX_PATH * 2, in->dir, L"VERSION");
    first_line(path, in->version, sizeof in->version);
    join(path, MAX_PATH * 2, in->dir, L"ARCH");
    first_line(path, raw, sizeof raw);
    snprintf(in->arch, sizeof in->arch, "%s",
             !strcmp(raw, "x86_64") || !strcmp(raw, "x64") ? "x64"
             : !strcmp(raw, "aarch64") || !strcmp(raw, "arm64") ? "arm64" : "");
    return true;
}

typedef struct Options {
    const char *source;
    const char *version;
    const char *key_hex;
    bool        force;
} Options;

static int fail(const char *message)
{
    fprintf(stderr, "termica update: %s\n", message);
    return 1;
}

/* Fetches and verifies SHA256SUMS; picks this architecture's package. */
static int resolve(const Install *in, const Options *o, char *name, size_t name_cap,
                   char hash[65], char *version, size_t version_cap, const char **source)
{
    static char versioned[256];
    uint8_t key[65];
    char *sums = NULL, *sig = NULL;
    size_t sums_len = 0, sig_len = 0;
    char err[512] = "";
    const char *key_hex = o->key_hex ? o->key_hex : TERMICA_UPDATE_PUBLIC_KEY;

    if (!key_hex[0])
        return fail("this build has no update signing key, so it cannot verify a release. "
                    "Download the release zip from GitHub and run its install.ps1 instead.");
    if (!update_hex_decode(key_hex, key, sizeof key) || key[0] != 0x04)
        return fail("the public key is not 130 hex digits of an uncompressed P-256 point");
    if (!in->arch[0])
        return fail("this folder has no ARCH file; it is not an installed release");
    *source = o->source;
    if (!*source && o->version) {
        snprintf(versioned, sizeof versioned, "%s%s", UPDATE_VERSION_SOURCE, o->version);
        *source = versioned;
    }
    if (!*source)
        *source = UPDATE_DEFAULT_SOURCE;
    if (!fetch(*source, "SHA256SUMS", SUMS_MAX, &sums, &sums_len, err, sizeof err) ||
        !fetch(*source, "SHA256SUMS.sig", SIG_MAX, &sig, &sig_len, err, sizeof err)) {
        free(sums);
        free(sig);
        return fail(err);
    }
    if (!update_verify(key, sums, sums_len, (const uint8_t *)sig, sig_len)) {
        free(sums);
        free(sig);
        return fail("SHA256SUMS does not carry a valid signature for this key; nothing was installed");
    }
    free(sig);
    if (!update_find_package(sums, in->arch, o->version, name, name_cap, hash, version, version_cap)) {
        char m[160];
        free(sums);
        snprintf(m, sizeof m, "the signed SHA256SUMS lists no %s package%s%s", in->arch,
                 o->version ? " for version " : "", o->version ? o->version : "");
        return fail(m);
    }
    free(sums);
    return 0;
}

static int run_tar(const wchar_t *zip, const wchar_t *dir)
{
    wchar_t tar[MAX_PATH], cmd[MAX_PATH * 3];
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    DWORD code = 1;
    UINT n = GetSystemDirectoryW(tar, MAX_PATH);

    if (!n || n > MAX_PATH - 10)
        return -1;
    wcscat(tar, L"\\tar.exe");
    _snwprintf(cmd, MAX_PATH * 3, L"\"%ls\" -xf \"%ls\" -C \"%ls\"", tar, zip, dir);
    cmd[MAX_PATH * 3 - 1] = 0;
    if (!CreateProcessW(tar, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

static int cmd_status(const Install *in)
{
    wchar_t path[MAX_PATH * 2];
    char previous[64];

    join(path, MAX_PATH * 2, in->previous, L"VERSION");
    first_line(path, previous, sizeof previous);
    printf("installed:  %s (%s) in %s\n", in->version[0] ? in->version : "unknown",
           in->arch[0] ? in->arch : "unknown arch", in->dir_utf8);
    printf("previous:   %s\n", previous[0] ? previous : "none (rollback unavailable)");
    printf("signing key: %s\n", TERMICA_UPDATE_PUBLIC_KEY[0] ? "built in" : "none in this build");
    return 0;
}

static int cmd_check(const Install *in, const Options *o)
{
    char name[256], hash[65], version[64];
    const char *source;
    int rc = resolve(in, o, name, sizeof name, hash, version, sizeof version, &source);

    if (rc)
        return rc;
    if (update_version_compare(version, in->version) > 0)
        printf("termica %s is available (installed: %s). Run `termica update apply`.\n", version,
               in->version);
    else
        printf("termica %s is the newest signed release; %s is installed.\n", version, in->version);
    return 0;
}

static int cmd_apply(const Install *in, const Options *o)
{
    char name[256], hash[65], version[64], got_hex[65], err[512] = "";
    const char *source;
    char *zip = NULL;
    size_t zip_len = 0;
    uint8_t digest[32];
    wchar_t zip_path[MAX_PATH * 2], *wname = NULL;
    wchar_t tree[MAX_PATH * 2];
    Names in_names = { 0 };
    int rc;

    if (!in->version[0] || (strstr(in->version, "-dev") && !o->force))
        return fail("this is a development build (no release VERSION); use --force to update it anyway");
    rc = resolve(in, o, name, sizeof name, hash, version, sizeof version, &source);
    if (rc)
        return rc;
    if (!o->version && update_version_compare(version, in->version) <= 0) {
        printf("termica %s is up to date.\n", in->version);
        return 0;
    }
    printf("Downloading %s ...\n", name);
    if (!fetch(source, name, ZIP_MAX, &zip, &zip_len, err, sizeof err))
        return fail(err);
    if (!sha256(zip, zip_len, digest)) {
        free(zip);
        return fail("could not hash the download");
    }
    for (int i = 0; i < 32; i++)
        sprintf(got_hex + 2 * i, "%02x", digest[i]);
    if (strcmp(got_hex, hash) != 0) {
        free(zip);
        return fail("the download does not match its signed SHA-256; nothing was installed");
    }
    printf("Verified the signature and SHA-256.\n");

    if (!remove_tree(in->staged) || !CreateDirectoryW(in->staged, NULL)) {
        free(zip);
        return fail("could not create the staging folder next to the install folder");
    }
    join(zip_path, MAX_PATH * 2, in->staged, L"package.zip");
    rc = write_file(zip_path, zip, zip_len) ? 0 : 1;
    free(zip);
    if (rc || run_tar(zip_path, in->staged) != 0) {
        remove_tree(in->staged);
        return fail("could not extract the package (tar.exe)");
    }
    DeleteFileW(zip_path);
    name[strlen(name) - 4] = '\0';            /* the zip's top folder */
    wname = wide(name);
    join(tree, MAX_PATH * 2, in->staged, wname ? wname : L"?");
    free(wname);
    {
        wchar_t exe[MAX_PATH * 2], ver[MAX_PATH * 2];
        char staged_version[64];
        join(exe, MAX_PATH * 2, tree, L"termica.exe");
        join(ver, MAX_PATH * 2, tree, L"VERSION");
        first_line(ver, staged_version, sizeof staged_version);
        if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES || strcmp(staged_version, version)) {
            remove_tree(in->staged);
            return fail("the package does not hold termica.exe and the expected VERSION");
        }
    }
    if (!list_dir(tree, &in_names) || !clear_dir(in->previous)) {
        names_free(&in_names);
        remove_tree(in->staged);
        return fail("could not prepare the .previous folder");
    }
    if (!swap_entries(in->dir, in->previous, &in_names, tree, &in_names, err, sizeof err)) {
        names_free(&in_names);
        remove_tree(in->staged);
        return fail(err);
    }
    {
        wchar_t prev_version[MAX_PATH * 2];
        join(prev_version, MAX_PATH * 2, in->previous, L"VERSION");
        if (GetFileAttributesW(prev_version) == INVALID_FILE_ATTRIBUTES) {
            /* Keep rollback honest: the old VERSION always goes along. */
            char line[80];
            snprintf(line, sizeof line, "%s\n", in->version);
            write_file(prev_version, line, strlen(line));
        }
    }
    write_manifest(in->previous, &in_names);
    names_free(&in_names);
    remove_tree(in->staged);
    printf("Installed termica %s in %s. %s is kept for `termica update rollback`.\n"
           "Open termica windows keep running %s until they are closed.\n",
           version, in->dir_utf8, in->version, in->version);
    return 0;
}

static int cmd_rollback(const Install *in)
{
    wchar_t temp[MAX_PATH + 16], prev_version[MAX_PATH * 2];
    Names current = { 0 }, previous = { 0 };
    char version[64], err[512] = "";

    join(prev_version, MAX_PATH * 2, in->previous, L"VERSION");
    first_line(prev_version, version, sizeof version);
    if (!version[0] || !read_manifest(in->previous, &current) || !list_dir(in->previous, &previous)) {
        names_free(&current);
        return fail("there is no previous version to roll back to");
    }
    _snwprintf(temp, MAX_PATH + 16, L"%ls.rollback", in->dir);
    if (!clear_dir(temp) ||
        !swap_entries(in->dir, temp, &current, in->previous, &previous, err, sizeof err)) {
        names_free(&current);
        names_free(&previous);
        remove_tree(temp);
        return fail(err[0] ? err : "could not prepare the rollback folder");
    }
    write_manifest(temp, &previous);
    names_free(&current);
    names_free(&previous);
    /* The emptied .previous (just its manifest) gives way to the version
     * that was installed, so a second rollback undoes the first. */
    remove_tree(in->previous);
    if (!MoveFileExW(temp, in->previous, 0))
        fprintf(stderr, "termica update: the replaced version stays in %ls\n", temp);
    printf("Rolled back to termica %s in %s.\n", version, in->dir_utf8);
    return 0;
}

int update_cli_main(int argc, char **argv)
{
    const char *command = argc > 2 ? argv[2] : "status";
    Options o = { 0 };
    Install in = { 0 };

    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--from") && i + 1 < argc)
            o.source = argv[++i];
        else if (!strcmp(argv[i], "--version") && i + 1 < argc)
            o.version = argv[++i];
        else if (!strcmp(argv[i], "--public-key") && i + 1 < argc)
            o.key_hex = argv[++i];
        else if (!strcmp(argv[i], "--force"))
            o.force = true;
        else {
            fprintf(stderr, "termica update: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (o.version && !version_chars(o.version, strlen(o.version)))
        return fail("--version takes a version such as 0.6.0");
    if (!find_install(&in))
        return fail("could not find the install folder");
    if (!strcmp(command, "status"))
        return cmd_status(&in);
    if (!strcmp(command, "check"))
        return cmd_check(&in, &o);
    if (!strcmp(command, "apply"))
        return cmd_apply(&in, &o);
    if (!strcmp(command, "rollback"))
        return cmd_rollback(&in);
    fprintf(stderr, "usage: termica update [status|check|apply|rollback] "
                    "[--from URL|DIR] [--version V] [--public-key HEX] [--force]\n");
    return 2;
}

/* Shared with `termica plugin install --from URL` (IP-303). */
bool update_download(const char *url, size_t max, char **out, size_t *len, char *err, size_t cap)
{
    return http_get(url, max, out, len, err, cap);
}

bool update_extract_zip(const char *zip, const char *dir)
{
    wchar_t *wz = wide(zip), *wd = wide(dir);
    bool ok = wz && wd && run_tar(wz, wd) == 0;
    free(wz);
    free(wd);
    return ok;
}

#else /* !_WIN32 */

bool update_download(const char *url, size_t max, char **out, size_t *len, char *err, size_t cap)
{
    (void)url; (void)max; (void)out; (void)len;
    snprintf(err, cap, "downloads are only built for Windows");
    return false;
}

bool update_extract_zip(const char *zip, const char *dir)
{
    (void)zip; (void)dir;
    return false;
}

bool update_verify(const uint8_t key[65], const void *msg, size_t msg_len,
                   const uint8_t *sig, size_t sig_len)
{
    (void)key; (void)msg; (void)msg_len; (void)sig; (void)sig_len;
    return false;
}

int update_cli_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    fprintf(stderr, "termica update: updates are only packaged for Windows; "
                    "use your package manager.\n");
    return 1;
}

#endif

/* ---- self-test ----------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  update: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

#ifdef _WIN32
static size_t to_der(const uint8_t rs[64], uint8_t *out)
{
    size_t n = 2;
    for (int k = 0; k < 2; k++) {
        const uint8_t *v = rs + 32 * k;
        int skip = 0;
        while (skip < 31 && v[skip] == 0)
            skip++;
        bool pad = v[skip] & 0x80;
        out[n++] = 0x02;
        out[n++] = (uint8_t)(32 - skip + pad);
        if (pad)
            out[n++] = 0;
        memcpy(out + n, v + skip, (size_t)(32 - skip));
        n += (size_t)(32 - skip);
    }
    out[0] = 0x30;
    out[1] = (uint8_t)(n - 2);
    return n;
}

static void touch(const wchar_t *dir, const wchar_t *name, const char *text)
{
    wchar_t p[MAX_PATH * 2];
    join(p, MAX_PATH * 2, dir, name);
    write_file(p, text, strlen(text));
}

static bool holds(const wchar_t *dir, const wchar_t *name, const char *text)
{
    wchar_t p[MAX_PATH * 2];
    char line[64];
    join(p, MAX_PATH * 2, dir, name);
    first_line(p, line, sizeof line);
    return text ? strcmp(line, text) == 0 : GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES;
}
#endif

int update_selftest(void)
{
    failures = 0;
    check(update_version_compare("0.6.0", "0.5.3") > 0 && update_version_compare("0.5.10", "0.5.9") > 0 &&
          update_version_compare("0.6.0-dev", "0.6.0") < 0 && update_version_compare("1.0", "1.0.0") == 0 &&
          update_version_compare("0.6.0-rc2", "0.6.0-rc1") > 0,
          "versions compare by number, a pre-release first");
    {
        const char *sums =
            "1111111111111111111111111111111111111111111111111111111111111111  termica-0.6.0-windows-x64.zip\n"
            "2222222222222222222222222222222222222222222222222222222222222222  termica-0.6.0-windows-arm64.zip\n"
            "3333333333333333333333333333333333333333333333333333333333333333 *termica-0.5.3-windows-x64.zip\r\n"
            "4444444444444444444444444444444444444444444444444444444444444444  ../termica-9.9.9-windows-x64.zip\n"
            "5555555555555555555555555555555555555555555555555555555555555555  termica-9.9.9-windows-x64.zip.sha256\n";
        char name[128], hash[65], version[32];
        bool a = update_find_package(sums, "x64", NULL, name, sizeof name, hash, version, sizeof version);
        check(a && !strcmp(version, "0.6.0") && hash[0] == '1' && !strcmp(name, "termica-0.6.0-windows-x64.zip"),
              "the newest package for the architecture is picked; other names are ignored");
        a = update_find_package(sums, "x64", "0.5.3", name, sizeof name, hash, version, sizeof version);
        check(a && hash[0] == '3', "an asked-for version is found (binary-mode line)");
        check(!update_find_package(sums, "x64", "0.4.0", name, sizeof name, hash, version, sizeof version),
              "a version not listed is not found");
    }
    {
        uint8_t key[65];
        check(update_hex_decode("04ab", key, 2) && key[0] == 4 && key[1] == 0xab &&
              !update_hex_decode("04a", key, 2) && !update_hex_decode("zz", key, 1),
              "hex keys decode, and odd or bad digits are refused");
    }
#ifdef _WIN32
    {
        BCRYPT_ALG_HANDLE alg = NULL;
        BCRYPT_KEY_HANDLE k = NULL;
        uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 64], key[65], digest[32], rs[64], der[80], back[64];
        ULONG got = 0;
        const char msg[] = "1111  termica-0.6.0-windows-x64.zip\n";
        bool made = BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, NULL, 0) == 0 &&
                    BCryptGenerateKeyPair(alg, &k, 256, 0) == 0 && BCryptFinalizeKeyPair(k, 0) == 0 &&
                    sha256(msg, sizeof msg - 1, digest) &&
                    BCryptSignHash(k, NULL, digest, 32, rs, 64, &got, 0) == 0 &&
                    BCryptExportKey(k, NULL, BCRYPT_ECCPUBLIC_BLOB, blob, sizeof blob, &got, 0) == 0;
        key[0] = 4;
        memcpy(key + 1, blob + sizeof(BCRYPT_ECCKEY_BLOB), 64);
        check(made && update_verify(key, msg, sizeof msg - 1, rs, 64), "a P1363 signature verifies");
        size_t dl = to_der(rs, der);
        check(update_der_to_p1363(der, dl, back) && !memcmp(back, rs, 64) &&
              update_verify(key, msg, sizeof msg - 1, der, dl), "a DER signature (openssl) verifies");
        check(!update_verify(key, "2222", 4, rs, 64), "a changed SHA256SUMS fails");
        der[dl - 1] ^= 1;
        check(!update_verify(key, msg, sizeof msg - 1, der, dl), "a changed signature fails");
        key[10] ^= 1;
        check(!update_verify(key, msg, sizeof msg - 1, rs, 64), "another key fails");
        check(!update_der_to_p1363(der, 7, back), "a truncated DER signature is refused");
        if (k)
            BCryptDestroyKey(k);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
    }
    {
        wchar_t base[MAX_PATH], d[MAX_PATH * 2], p[MAX_PATH * 2], n[MAX_PATH * 2], t[MAX_PATH * 2];
        Names names = { 0 }, current = { 0 }, prev = { 0 };
        char err[256] = "";
        GetTempPathW(MAX_PATH, base);
        _snwprintf(d, MAX_PATH * 2, L"%lstermica-update-test-%lu", base, GetCurrentProcessId());
        d[MAX_PATH * 2 - 1] = 0;
        _snwprintf(p, MAX_PATH * 2, L"%ls.previous", d);
        _snwprintf(n, MAX_PATH * 2, L"%ls.new", d);
        _snwprintf(t, MAX_PATH * 2, L"%ls.rollback", d);
        remove_tree(d); remove_tree(p); remove_tree(n); remove_tree(t);
        CreateDirectoryW(d, NULL);
        CreateDirectoryW(n, NULL);
        touch(d, L"VERSION", "1.0.0");
        touch(d, L"user-file", "keep");
        touch(n, L"VERSION", "2.0.0");
        touch(n, L"locales", "new");
        bool ok = list_dir(n, &names) && clear_dir(p) &&
                  swap_entries(d, p, &names, n, &names, err, sizeof err) && write_manifest(p, &names);
        check(ok && holds(d, L"VERSION", "2.0.0") && holds(d, L"locales", "new") &&
              holds(d, L"user-file", "keep") && holds(p, L"VERSION", "1.0.0") && holds(p, L"user-file", NULL),
              "apply swaps in the new entries, keeps the old ones in .previous and leaves other files");
        names_free(&names);
        ok = read_manifest(p, &current) && list_dir(p, &prev) && clear_dir(t) &&
             swap_entries(d, t, &current, p, &prev, err, sizeof err) && write_manifest(t, &prev);
        remove_tree(p);
        ok = ok && MoveFileExW(t, p, 0);
        check(ok && holds(d, L"VERSION", "1.0.0") && holds(d, L"locales", NULL) && holds(d, L"user-file", "keep") &&
              holds(p, L"VERSION", "2.0.0") && holds(p, L"locales", "new"),
              "rollback restores the old entries and removes the new-only ones");
        names_free(&current);
        names_free(&prev);
        {
            Names bad = { 0 };
            CreateDirectoryW(t, NULL);
            names_add(&bad, L"VERSION");
            names_add(&bad, L"missing-in-src");
            ok = swap_entries(d, t, &bad, n, &bad, err, sizeof err);
            check(!ok && holds(d, L"VERSION", "1.0.0"), "a failed swap is undone");
            names_free(&bad);
        }
        remove_tree(d); remove_tree(p); remove_tree(n); remove_tree(t);
    }
#endif
    return failures;
}
