/* os_windows.c - Windows backend: identity (RtlGetVersion) and Windows SDK/WDK headers.
 * Windows ships no OS source; the SDK/WDK headers are the documented kernel and Win32
 * interface.  System call numbers are not public and change between builds, so none
 * are extracted. */
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "osdg.h"
#include <stdlib.h>
#include <string.h>

void os_karch(const char *machine, char *out, size_t outsz);

typedef LONG (WINAPI *rtl_get_version_fn)(PRTL_OSVERSIONINFOW);

void os_detect(osid *id)
{
    RTL_OSVERSIONINFOW vi;
    SYSTEM_INFO si;
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    rtl_get_version_fn fn = nt ? (rtl_get_version_fn)(void *)GetProcAddress(nt, "RtlGetVersion") : NULL;
    const char *arch = "unknown";
    memset(id, 0, sizeof *id);
    copy_str(id->profile, sizeof id->profile, "windows", 7);
    copy_str(id->sysname, sizeof id->sysname, "Windows_NT", 10);
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    if (fn && fn(&vi) == 0) {
        snprintf(id->release, sizeof id->release, "%lu.%lu.%lu",
                 (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber);
        snprintf(id->version, sizeof id->version, "build %lu", (unsigned long)vi.dwBuildNumber);
        if (vi.dwMajorVersion == 10)
            snprintf(id->pretty, sizeof id->pretty, "Windows %s (build %lu)",
                     vi.dwBuildNumber >= 22000 ? "11" : "10", (unsigned long)vi.dwBuildNumber);
        else
            snprintf(id->pretty, sizeof id->pretty, "Windows NT %lu.%lu",
                     (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
    }
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: arch = "x86_64"; break;
    case PROCESSOR_ARCHITECTURE_INTEL: arch = "x86"; break;
#ifdef PROCESSOR_ARCHITECTURE_ARM64
    case PROCESSOR_ARCHITECTURE_ARM64: arch = "arm64"; break;
#endif
    case PROCESSOR_ARCHITECTURE_ARM: arch = "arm"; break;
    default: break;
    }
    copy_str(id->machine, sizeof id->machine, arch, strlen(arch));
    os_karch(id->machine, id->karch, sizeof id->karch);
}

/* picks the highest "10.0.N.M" directory under <Windows Kits>\10\Include */
static char *latest_kit(const char *base)
{
    char **names;
    size_t n, i;
    char *best = NULL;
    if (list_dir(base, &names, &n) != 0) return NULL;
    for (i = 0; i < n; i++) {
        if (names[i][0] >= '0' && names[i][0] <= '9') {
            if (!best) best = xstrdup(names[i]);
            else {
                unsigned a[4] = {0}, b[4] = {0};
                int k, newer = 0;
                sscanf(names[i], "%u.%u.%u.%u", &a[0], &a[1], &a[2], &a[3]);
                sscanf(best, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]);
                for (k = 0; k < 4; k++) { if (a[k] != b[k]) { newer = a[k] > b[k]; break; } }
                if (newer) { free(best); best = xstrdup(names[i]); }
            }
        }
        free(names[i]);
    }
    free(names);
    return best;
}

void os_defaults(const osid *id, rootlist *src, rootlist *man)
{
    const char *pf = getenv("ProgramFiles(x86)");
    char *base, *ver;
    static const char *parts[] = { "um", "shared", "km", "ucrt", NULL };
    int k;
    (void)id; (void)man;
    if (!pf) pf = "C:\\Program Files (x86)";
    base = path_join(pf, "Windows Kits/10/Include");
    ver = latest_kit(base);
    if (!ver) { warnf("Windows SDK not found under %s (install the Windows SDK / WDK or pass -s)", base); free(base); return; }
    for (k = 0; parts[k]; k++) {
        char *v = path_join(base, ver), *p = path_join(v, parts[k]);
        char label[32];
        snprintf(label, sizeof label, "sdk-%s", parts[k]);
        if (path_is_dir(p)) rootlist_add(src, label, p);
        free(v); free(p);
    }
    free(ver); free(base);
}

int os_live_config(const osid *id, config *cfg) { (void)id; (void)cfg; return 0; }

void os_predefines(const osid *id, config *cfg, const rootlist *src)
{
    (void)src;
    smap_put(&cfg->predef, "_WIN32", "1");
    smap_put(&cfg->predef, "_WIN64", strstr(id->machine, "64") ? "1" : "");
    smap_put(&cfg->predef, "__cplusplus", "");
    smap_put(&cfg->predef, "RC_INVOKED", "");
    smap_put(&cfg->predef, "MIDL_PASS", "");
    if (!strcmp(id->machine, "x86_64")) smap_put(&cfg->predef, "_M_AMD64", "1");
    if (!strcmp(id->machine, "arm64")) smap_put(&cfg->predef, "_M_ARM64", "1");
}

const char *os_syscall_table(const osid *id, const char *root_label, const char *rel)
{
    (void)id; (void)root_label; (void)rel;
    return NULL;
}

static int icontains(const char *h, const char *n)
{
    size_t L = strlen(n);
    for (; *h; h++) if (_strnicmp(h, n, L) == 0) return 1;
    return 0;
}

static int iprefix_dir(const char *p, const char *pre)   /* p == pre or p starts with pre + separator */
{
    size_t L = strlen(pre);
    return _strnicmp(p, pre, L) == 0 && (p[L] == 0 || p[L] == '\\' || p[L] == '/');
}

int os_root_denied(const char *p)
{
    /* drive roots, user profiles, registry hives; p is canonical (junctions resolved) */
    size_t L = strlen(p);
    if (!strncmp(p, "\\\\?\\", 4)) { p += 4; L -= 4; }
    if (L <= 3) return 1;
    if (L >= 2 && p[1] == ':') {
        if (iprefix_dir(p + 2, "\\Users") || iprefix_dir(p + 2, "/Users") ||
            iprefix_dir(p + 2, "\\Documents and Settings") || iprefix_dir(p + 2, "\\ProgramData")) return 1;
    }
    if (icontains(p, "\\System32\\config") || icontains(p, "/System32/config")) return 1;
    return 0;
}

int os_skip_rel(const osid *id, const char *rel) { (void)id; (void)rel; return 0; }
#else
typedef int osdg_windows_unused;
#endif
