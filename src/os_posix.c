/* os_posix.c - fallback for other POSIX systems (BSDs, QNX, NuttX, VxWorks RTP, ...):
 * identity from uname(); source roots, config and man pages must be passed explicitly. */
#if !defined(__linux__) && !defined(__APPLE__) && !defined(_WIN32)
#include "osdg.h"
#include <string.h>
#include <sys/utsname.h>

void os_karch(const char *machine, char *out, size_t outsz);
int  os_path_has_prefix(const char *path, const char *prefix);

void os_detect(osid *id)
{
    struct utsname u;
    memset(id, 0, sizeof *id);
    copy_str(id->profile, sizeof id->profile, "posix", 5);
    if (uname(&u) == 0) {
        copy_str(id->sysname, sizeof id->sysname, u.sysname, strlen(u.sysname));
        copy_str(id->release, sizeof id->release, u.release, strlen(u.release));
        copy_str(id->version, sizeof id->version, u.version, strlen(u.version));
        copy_str(id->machine, sizeof id->machine, u.machine, strlen(u.machine));
    }
    copy_str(id->pretty, sizeof id->pretty, id->sysname, strlen(id->sysname));
    os_karch(id->machine, id->karch, sizeof id->karch);
}
void os_defaults(const osid *id, rootlist *src, rootlist *man)
{
    (void)id; (void)src;
    if (path_is_dir("/usr/share/man")) rootlist_add(man, "man", "/usr/share/man");
    if (path_is_dir("/usr/src/sys")) rootlist_add(src, "kernel", "/usr/src/sys");   /* BSD kernel source */
}
int  os_live_config(const osid *id, config *cfg) { (void)id; (void)cfg; return 0; }
void os_predefines(const osid *id, config *cfg, const rootlist *src) { (void)id; (void)cfg; (void)src; }
const char *os_syscall_table(const osid *id, const char *root_label, const char *rel)
{
    static char abi[96];
    if (!strcmp(rel, "sys/syscall.h") || !strcmp(rel, "include/sys/syscall.h")) {
        (void)root_label;
        snprintf(abi, sizeof abi, "%s (%s)", id->sysname, id->machine);
        return abi;
    }
    return NULL;
}
int os_root_denied(const char *p)
{
    static const char *deny[] = { "/home", "/root", "/etc", "/var", "/proc", "/dev", "/usr/home", NULL };
    int i;
    if (!strcmp(p, "/")) return 1;
    for (i = 0; deny[i]; i++) if (os_path_has_prefix(p, deny[i])) return 1;
    return 0;
}
int os_skip_rel(const osid *id, const char *rel) { (void)id; (void)rel; return 0; }
#else
typedef int osdg_posix_unused;
#endif
