/* fs.c - file system & process layer: POSIX and Win32 implementations */
#if !defined(_WIN32)
#  ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE
#  endif
#  ifndef _DARWIN_C_SOURCE
#    define _DARWIN_C_SOURCE
#  endif
#endif

#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>

static int skip_dir_name(const char *n)
{
    return !strcmp(n, ".git") || !strcmp(n, ".svn") || !strcmp(n, ".hg") || !strcmp(n, "__pycache__");
}

static int cmp_cstr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char *path_join(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    int sep = la && a[la - 1] != '/' && a[la - 1] != '\\';
    char *p = xmalloc(la + lb + 2);
    memcpy(p, a, la);
    if (sep) p[la++] = '/';
    memcpy(p + la, b, lb + 1);
    return p;
}

const char *path_base(const char *p)
{
    const char *a = strrchr(p, '/'), *b = strrchr(p, '\\');
    if (b && (!a || b > a)) a = b;
    return a ? a + 1 : p;
}

void redact_home(const char *path, sbuf *out)
{
#if defined(_WIN32)
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    size_t L = home ? strlen(home) : 0;
    sb_clear(out);
    if (L > 1 && strncmp(path, home, L) == 0 && (path[L] == 0 || path[L] == '/' || path[L] == '\\')) {
        sb_putc(out, '~');
        sb_puts(out, path + L);
    } else sb_puts(out, path);
}

char *read_file(const char *path, size_t max, size_t *out_len)
{
    FILE *f = fopen_utf8(path, "rb");
    sbuf b;
    char tmp[65536];
    size_t k;
    if (!f) return NULL;
    sb_init(&b);
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) {
        if (b.len + k > max) { fclose(f); sb_free(&b); return NULL; }
        sb_putn(&b, tmp, k);
    }
    fclose(f);
    sb_cstr(&b);
    *out_len = b.len;
    return b.p;
}

#if !defined(_WIN32)
/* ============================ POSIX ============================ */
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

FILE *fopen_utf8(const char *path, const char *mode) { return fopen(path, mode); }

int list_dir(const char *path, char ***names, size_t *count)
{
    DIR *d = opendir(path);
    struct dirent *de;
    char **v = NULL;
    size_t n = 0, cap = 0;
    *names = NULL; *count = 0;
    if (!d) return -1;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (n == cap) { cap = cap ? cap * 2 : 64; v = xrealloc(v, cap * sizeof *v); }
        v[n++] = xstrdup(de->d_name);
    }
    closedir(d);
    if (n) qsort(v, n, sizeof *v, cmp_cstr);
    *names = v; *count = n;
    return 0;
}

static int walk_dir(const char *full, const char *rel, int depth, dir_filter skip, walk_cb cb, void *ctx)
{
    char **names;
    size_t n, i;
    int rc = 0;
    if (depth > 64) { warnf("directory nesting too deep at %s", full); return 0; }
    if (list_dir(full, &names, &n) != 0) { warnf("cannot open directory %s", full); return 0; }
    for (i = 0; i < n; i++) {
        if (rc == 0) {
            char *f = path_join(full, names[i]);
            char *r = rel[0] ? path_join(rel, names[i]) : xstrdup(names[i]);
            struct stat st;
            if (lstat(f, &st) == 0) {
                if (S_ISDIR(st.st_mode)) {
                    if (!skip_dir_name(names[i]) && !(skip && skip(f, ctx))) rc = walk_dir(f, r, depth + 1, skip, cb, ctx);
                } else if (S_ISREG(st.st_mode)) {
                    rc = cb(f, r, (uint64_t)st.st_size, ctx);
                }
                /* symlinks, devices, sockets, fifos are never followed or read */
            }
            free(f); free(r);
        }
        free(names[i]);
    }
    free(names);
    return rc;
}

int walk_tree(const char *root, dir_filter skip, walk_cb cb, void *ctx) { return walk_dir(root, "", 0, skip, cb, ctx); }

char *read_file_safe(const char *path, size_t max, size_t *out_len)
{
    struct stat st;
    sbuf b;
    char tmp[65536];
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return NULL;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size > max) { close(fd); return NULL; }
    sb_init(&b);
    for (;;) {
        ssize_t k = read(fd, tmp, sizeof tmp);
        if (k == 0) break;
        if (k < 0) { if (errno == EINTR) continue; close(fd); sb_free(&b); return NULL; }
        if (b.len + (size_t)k > max) { close(fd); sb_free(&b); return NULL; }
        sb_putn(&b, tmp, (size_t)k);
    }
    close(fd);
    sb_cstr(&b);
    *out_len = b.len;
    return b.p;
}

int path_is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
int path_exists(const char *p) { struct stat st; return stat(p, &st) == 0; }
char *path_real(const char *p) { return realpath(p, NULL); }
int make_dir(const char *p) { return (mkdir(p, 0755) == 0 || errno == EEXIST) ? 0 : -1; }

int have_program(const char *name)
{
    const char *path = getenv("PATH");
    char *copy, *tok, *save = NULL;
    int found = 0;
    if (!path) return 0;
    copy = xstrdup(path);
    for (tok = strtok_r(copy, ":", &save); tok && !found; tok = strtok_r(NULL, ":", &save)) {
        char *f = path_join(*tok ? tok : ".", name);
        if (access(f, X_OK) == 0) found = 1;
        free(f);
    }
    free(copy);
    return found;
}

int run_capture(char *const argv[], const char *const env[], const char *cwd, sbuf *out, size_t max)
{
    int fd[2], st = 0, truncated = 0;
    pid_t pid;
    char tmp[8192];
    if (pipe(fd) != 0) return -1;
    pid = fork();
    if (pid < 0) { close(fd[0]); close(fd[1]); return -1; }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (env) {
            int i;
            for (i = 0; env[i]; i++) {
                const char *eq = strchr(env[i], '=');
                if (eq) { char *k = xstrndup(env[i], (size_t)(eq - env[i])); setenv(k, eq + 1, 1); free(k); }
            }
        }
        if (cwd && chdir(cwd) != 0) _exit(126);
        dup2(fd[1], 1);
        if (devnull >= 0) { dup2(devnull, 0); dup2(devnull, 2); }
        close(fd[0]); close(fd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fd[1]);
    for (;;) {
        ssize_t k = read(fd[0], tmp, sizeof tmp);
        if (k == 0) break;
        if (k < 0) { if (errno == EINTR) continue; break; }
        if (out->len + (size_t)k <= max) sb_putn(out, tmp, (size_t)k); else truncated = 1;
    }
    close(fd[0]);
    while (waitpid(pid, &st, 0) < 0) { if (errno != EINTR) return -1; }
    sb_cstr(out);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) return 1;
    return truncated ? 2 : 0;
}

#else
/* ============================ Win32 ============================ */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>

static wchar_t *to_w(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0) n = 1;
    w = xmalloc((size_t)n * sizeof(wchar_t));
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
    return w;
}

static char *from_w(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s;
    if (n <= 0) n = 1;
    s = xmalloc((size_t)n);
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL)) s[0] = 0;
    return s;
}

FILE *fopen_utf8(const char *path, const char *mode)
{
    wchar_t *wp = to_w(path), *wm = to_w(mode);
    FILE *f = _wfopen(wp, wm);
    free(wp); free(wm);
    return f;
}

typedef struct { char *name; int isdir; uint64_t size; } went;
static int cmp_went(const void *a, const void *b)
{
    return strcmp(((const went *)a)->name, ((const went *)b)->name);
}

static int scan_dir(const char *path, went **out, size_t *count)
{
    char *pat = path_join(path, "*");
    wchar_t *wpat = to_w(pat);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(wpat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    went *v = NULL;
    size_t n = 0, cap = 0;
    free(pat); free(wpat);
    *out = NULL; *count = 0;
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;  /* links/junctions */
        if (n == cap) { cap = cap ? cap * 2 : 64; v = xrealloc(v, cap * sizeof *v); }
        v[n].name = from_w(fd.cFileName);
        v[n].isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        v[n].size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        n++;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (n) qsort(v, n, sizeof *v, cmp_went);
    *out = v; *count = n;
    return 0;
}

int list_dir(const char *path, char ***names, size_t *count)
{
    went *v;
    size_t n, i;
    char **r;
    *names = NULL; *count = 0;
    if (scan_dir(path, &v, &n) != 0) return -1;
    r = xmalloc((n ? n : 1) * sizeof *r);
    for (i = 0; i < n; i++) r[i] = v[i].name;
    free(v);
    *names = r; *count = n;
    return 0;
}

static int walk_dir(const char *full, const char *rel, int depth, dir_filter skip, walk_cb cb, void *ctx)
{
    went *v;
    size_t n, i;
    int rc = 0;
    if (depth > 64) return 0;
    if (scan_dir(full, &v, &n) != 0) { warnf("cannot open directory %s", full); return 0; }
    for (i = 0; i < n; i++) {
        if (rc == 0) {
            char *f = path_join(full, v[i].name);
            char *r = rel[0] ? path_join(rel, v[i].name) : xstrdup(v[i].name);
            if (v[i].isdir) { if (!skip_dir_name(v[i].name) && !(skip && skip(f, ctx))) rc = walk_dir(f, r, depth + 1, skip, cb, ctx); }
            else rc = cb(f, r, v[i].size, ctx);
            free(f); free(r);
        }
        free(v[i].name);
    }
    free(v);
    return rc;
}

int walk_tree(const char *root, dir_filter skip, walk_cb cb, void *ctx) { return walk_dir(root, "", 0, skip, cb, ctx); }

char *read_file_safe(const char *path, size_t max, size_t *out_len)
{
    wchar_t *w = to_w(path);
    DWORD a = GetFileAttributesW(w);
    free(w);
    if (a == INVALID_FILE_ATTRIBUTES || (a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)))
        return NULL;
    return read_file(path, max, out_len);
}

int path_is_dir(const char *p)
{
    wchar_t *w = to_w(p);
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

int path_exists(const char *p)
{
    wchar_t *w = to_w(p);
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}

/* canonical path with junctions/symlinks resolved; "\\?\" prefixes removed */
char *path_real(const char *p)
{
    wchar_t *w = to_w(p), buf[4096];
    const wchar_t *r = buf;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    DWORD n;
    free(w);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    n = GetFinalPathNameByHandleW(h, buf, 4096, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= 4096) return NULL;
    if (wcsncmp(buf, L"\\\\?\\UNC\\", 8) == 0) { buf[6] = L'\\'; r = buf + 6; }   /* \\?\UNC\x -> \\x */
    else if (wcsncmp(buf, L"\\\\?\\", 4) == 0) r = buf + 4;
    return from_w(r);
}

int make_dir(const char *p)
{
    wchar_t *w = to_w(p);
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD err = GetLastError();
    free(w);
    return (ok || err == ERROR_ALREADY_EXISTS) ? 0 : -1;
}

int have_program(const char *name) { (void)name; return 0; }

int run_capture(char *const argv[], const char *const env[], const char *cwd, sbuf *out, size_t max)
{
    (void)argv; (void)env; (void)cwd; (void)out; (void)max;
    return -1;   /* not needed by the Windows backend */
}
#endif
