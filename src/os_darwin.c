/* os_darwin.c - macOS backend: identity, SDK headers, Kernel.framework, man pages */
#if defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <sys/types.h>
#include <sys/sysctl.h>

void os_karch(const char *machine, char *out, size_t outsz);
int  os_path_has_prefix(const char *path, const char *prefix);

static void sysctl_str(const char *name, char *out, size_t outsz)
{
    size_t len = outsz;
    if (sysctlbyname(name, out, &len, NULL, 0) != 0) out[0] = 0;
    else out[outsz - 1] = 0;
}

void os_detect(osid *id)
{
    struct utsname u;
    char prod[64], build[64];
    memset(id, 0, sizeof *id);
    copy_str(id->profile, sizeof id->profile, "darwin", 6);
    if (uname(&u) == 0) {
        copy_str(id->sysname, sizeof id->sysname, u.sysname, strlen(u.sysname));
        copy_str(id->release, sizeof id->release, u.release, strlen(u.release));
        copy_str(id->version, sizeof id->version, u.version, strlen(u.version));
        copy_str(id->machine, sizeof id->machine, u.machine, strlen(u.machine));
    }
    sysctl_str("kern.osproductversion", prod, sizeof prod);
    sysctl_str("kern.osversion", build, sizeof build);
    if (prod[0]) snprintf(id->pretty, sizeof id->pretty, "macOS %s", prod);
    if (build[0]) snprintf(id->vendor, sizeof id->vendor, "build %s", build);
    sysctl_str("hw.model", id->hardware, sizeof id->hardware);
    os_karch(id->machine, id->karch, sizeof id->karch);
}

static char *sdk_path(void)
{
    const char *env = getenv("SDKROOT");
    sbuf out;
    char *argv[] = { (char *)"xcrun", (char *)"--show-sdk-path", NULL };
    if (env && path_is_dir(env)) return xstrdup(env);
    sb_init(&out);
    if (run_capture(argv, NULL, NULL, &out, 4096) == 0 && out.len) {
        size_t s0, L = trim_span(out.p, out.len, &s0);
        char *p = xstrndup(out.p + s0, L);
        sb_free(&out);
        if (path_is_dir(p)) return p;
        free(p);
        return NULL;
    }
    sb_free(&out);
    if (path_is_dir("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk"))
        return xstrdup("/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk");
    return NULL;
}

void os_defaults(const osid *id, rootlist *src, rootlist *man)
{
    char *sdk = sdk_path();
    (void)id;
    if (sdk) {
        char *inc = path_join(sdk, "usr/include");
        char *kf = path_join(sdk, "System/Library/Frameworks/Kernel.framework/Headers");
        char *mp = path_join(sdk, "usr/share/man");
        if (path_is_dir(inc)) rootlist_add(src, "sdk-include", inc);
        if (path_is_dir(kf)) rootlist_add(src, "kernel-framework", kf);
        if (path_is_dir(mp)) rootlist_add(man, "sdk-man", mp);
        free(inc); free(kf); free(mp);
        free(sdk);
    } else {
        warnf("no macOS SDK found (install Xcode Command Line Tools or set SDKROOT)");
    }
    if (path_is_dir("/usr/share/man")) rootlist_add(man, "man", "/usr/share/man");
}

int os_live_config(const osid *id, config *cfg) { (void)id; (void)cfg; return 0; }

void os_predefines(const osid *id, config *cfg, const rootlist *src)
{
    (void)src;
    smap_put(&cfg->predef, "__APPLE__", "1");
    smap_put(&cfg->predef, "__MACH__", "1");
    smap_put(&cfg->predef, "__LP64__", strstr(id->machine, "64") ? "1" : "");
    smap_put(&cfg->predef, "__cplusplus", "");
    smap_put(&cfg->predef, "__ASSEMBLER__", "");
    smap_put(&cfg->predef, "__OBJC__", "");
    if (!strcmp(id->karch, "arm64")) { smap_put(&cfg->predef, "__arm64__", "1"); smap_put(&cfg->predef, "__x86_64__", ""); }
    if (!strcmp(id->karch, "x86")) { smap_put(&cfg->predef, "__x86_64__", "1"); smap_put(&cfg->predef, "__arm64__", ""); }
}

const char *os_syscall_table(const osid *id, const char *root_label, const char *rel)
{
    static char abi[96];
    if (!strcmp(root_label, "sdk-include") && !strcmp(rel, "sys/syscall.h")) {
        snprintf(abi, sizeof abi, "xnu BSD (%s)", id->machine);
        return abi;
    }
    return NULL;
}

int os_root_denied(const char *p)
{
    static const char *deny[] = { "/Users", "/private/etc", "/private/var", "/etc", "/var", "/Volumes",
                                  "/System/Volumes/Data/Users", "/dev", NULL };
    int i;
    if (!strcmp(p, "/")) return 1;
    for (i = 0; deny[i]; i++) if (os_path_has_prefix(p, deny[i])) return 1;
    return 0;
}

int os_skip_rel(const osid *id, const char *rel) { (void)id; (void)rel; return 0; }
#else
typedef int osdg_darwin_unused;
#endif
