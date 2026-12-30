/* os_common.c - helpers shared by the OS backends (portable) */
#include "osdg.h"
#include <string.h>

void os_karch(const char *machine, char *out, size_t outsz);
int  os_path_has_prefix(const char *path, const char *prefix);

void os_karch(const char *m, char *out, size_t outsz)
{
    const char *k = m;
    if (!strcmp(m, "aarch64") || !strcmp(m, "arm64")) k = "arm64";
    else if (!strcmp(m, "x86_64") || !strcmp(m, "amd64") || (m[0] == 'i' && strstr(m, "86"))) k = "x86";
    else if (starts_with(m, "armv") || !strcmp(m, "arm")) k = "arm";
    else if (starts_with(m, "riscv")) k = "riscv";
    else if (starts_with(m, "ppc") || starts_with(m, "powerpc")) k = "powerpc";
    else if (starts_with(m, "mips")) k = "mips";
    else if (starts_with(m, "s390")) k = "s390";
    else if (starts_with(m, "loongarch")) k = "loongarch";
    copy_str(out, outsz, k, strlen(k));
}

/* path equals prefix or continues with a separator after it */
int os_path_has_prefix(const char *path, const char *prefix)
{
    size_t L = strlen(prefix);
    if (strncmp(path, prefix, L) != 0) return 0;
    return path[L] == 0 || path[L] == '/' || path[L] == '\\';
}

/* host mode (describing a foreign OS/RTOS tree): portable rules, no live data */
const char *host_syscall_table(const osid *id, const char *root_label, const char *rel);
int host_skip_rel(const osid *id, const char *rel);

const char *host_syscall_table(const osid *id, const char *root_label, const char *rel)
{
    static char abi[160];
    (void)root_label;
    if (!strcmp(rel, "include/uapi/asm-generic/unistd.h") || ends_with(rel, "/sys/syscall.h") ||
        !strcmp(rel, "sys/syscall.h")) {
        snprintf(abi, sizeof abi, "%s (%s)", id->sysname, id->machine[0] ? id->machine : "?");
        return abi;
    }
    return NULL;
}

int host_skip_rel(const osid *id, const char *rel)
{
    if (id->karch[0] && starts_with(rel, "arch/")) {
        const char *a = rel + 5;
        size_t L = strlen(id->karch);
        if (!strchr(a, '/')) return 0;
        if (strncmp(a, id->karch, L) == 0 && a[L] == '/') return 0;
        return 1;
    }
    return 0;
}
