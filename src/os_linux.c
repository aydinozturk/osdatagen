/* os_linux.c - Linux backend: identity, kernel tree, running config, man pages */
#if defined(__linux__)
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

void os_karch(const char *machine, char *out, size_t outsz);
int  os_path_has_prefix(const char *path, const char *prefix);

/* first line of a small file, trimmed; returns 1 on success */
static int read_line_of(const char *path, const char *key, char *out, size_t outsz)
{
    size_t n, i = 0;
    char *t = read_file(path, 1 << 16, &n);
    if (!t) return 0;
    while (i < n) {
        size_t e = i, s0, L;
        while (e < n && t[e] != '\n') e++;
        if (!key || (e - i > strlen(key) && strncmp(t + i, key, strlen(key)) == 0)) {
            const char *v = t + i + (key ? strlen(key) : 0);
            size_t vl = e - i - (key ? strlen(key) : 0);
            size_t k;
            for (k = 0; k < vl; k++) if (v[k] == 0) { vl = k; break; }
            L = trim_span(v, vl, &s0);
            v += s0;
            if (L >= 2 && v[0] == '"' && v[L - 1] == '"') { v++; L -= 2; }
            if (!key && L >= 2 && v[0] == '#' && v[1] == ' ') { v += 2; L -= 2; }
            copy_str(out, outsz, v, L);
            free(t);
            return L > 0;
        }
        i = e + 1;
    }
    free(t);
    return 0;
}

void os_detect(osid *id)
{
    struct utsname u;
    memset(id, 0, sizeof *id);
    copy_str(id->profile, sizeof id->profile, "linux", 5);
    if (uname(&u) == 0) {
        copy_str(id->sysname, sizeof id->sysname, u.sysname, strlen(u.sysname));
        copy_str(id->release, sizeof id->release, u.release, strlen(u.release));
        copy_str(id->version, sizeof id->version, u.version, strlen(u.version));
        copy_str(id->machine, sizeof id->machine, u.machine, strlen(u.machine));
        /* u.nodename (host name) is deliberately not used */
    }
    /* allow-listed, non-personal identity files only */
    read_line_of("/etc/os-release", "PRETTY_NAME=", id->pretty, sizeof id->pretty);
    if (!read_line_of("/etc/nv_tegra_release", NULL, id->vendor, sizeof id->vendor))
        read_line_of("/etc/lsb-release", "DISTRIB_DESCRIPTION=", id->vendor, sizeof id->vendor);
    read_line_of("/proc/device-tree/model", NULL, id->hardware, sizeof id->hardware);
    os_karch(id->machine, id->karch, sizeof id->karch);
}

void os_defaults(const osid *id, rootlist *src, rootlist *man)
{
    char p[512];
    char *r;
    snprintf(p, sizeof p, "/lib/modules/%s/build", id->release);
    r = path_real(p);
    if (!r) {
        snprintf(p, sizeof p, "/usr/src/linux-headers-%s", id->release);
        r = path_real(p);
    }
    if (!r) {
        snprintf(p, sizeof p, "/usr/src/linux-%s", id->release);
        r = path_real(p);
    }
    if (r && path_is_dir(r)) rootlist_add(src, "kernel", r);
    else warnf("no kernel source/header tree found for %s (install the matching headers package or pass -s)", id->release);
    free(r);
    if (path_is_dir("/usr/share/man")) rootlist_add(man, "man", "/usr/share/man");
}

int os_live_config(const osid *id, config *cfg)
{
    char p[512];
    size_t n;
    char *t;
    if (path_exists("/proc/config.gz")) {
        sbuf out;
        char *argv[] = { (char *)"zcat", (char *)"/proc/config.gz", NULL };
        sb_init(&out);
        if (run_capture(argv, NULL, NULL, &out, 16u << 20) == 0 && config_load_text(cfg, out.p, out.len, "/proc/config.gz")) {
            sb_free(&out);
            return 1;
        }
        sb_free(&out);
    }
    snprintf(p, sizeof p, "/boot/config-%s", id->release);
    t = read_file(p, 16u << 20, &n);
    if (t) {
        int ok = config_load_text(cfg, t, n, p) > 0;
        free(t);
        if (ok) return 1;
    }
    return 0;
}

static void scan_arch_wants(config *cfg, const char *file)
{
    size_t n, i = 0;
    int got = 0;
    char *t = read_file(file, 1 << 20, &n);
    if (!t) return;
    while (i < n) {
        size_t e = i;
        while (e < n && t[e] != '\n') e++;
        if (e - i > 22 && strncmp(t + i, "#define __ARCH_WANT_", 20) == 0) {
            size_t k = 8;
            char nm[160];
            while (i + k < e && t[i + k] != ' ' && t[i + k] != '\t' && t[i + k] != '\r') k++;
            copy_str(nm, sizeof nm, t + i + 8, k - 8);
            smap_put(&cfg->predef, nm, "1");
            got++;
        }
        i = e + 1;
    }
    free(t);
    if (got) config_closed_prefix(cfg, "__ARCH_WANT_");
}

void os_predefines(const osid *id, config *cfg, const rootlist *src)
{
    size_t k;
    int bits = (strstr(id->machine, "64") != NULL) ? 64 : 32;
    char num[8];
    snprintf(num, sizeof num, "%d", bits);
    smap_put(&cfg->predef, "__KERNEL__", "1");
    smap_put(&cfg->predef, "__linux__", "1");
    smap_put(&cfg->predef, "__GNUC__", "7");
    smap_put(&cfg->predef, "__ASSEMBLY__", "");
    smap_put(&cfg->predef, "__ASSEMBLER__", "");
    smap_put(&cfg->predef, "__cplusplus", "");
    smap_put(&cfg->predef, "__CHECKER__", "");
    smap_put(&cfg->predef, "__GENKSYMS__", "");
    smap_put(&cfg->predef, "__BITS_PER_LONG", num);
    smap_put(&cfg->predef, "BITS_PER_LONG", num);
    smap_put(&cfg->predef, "__SYSCALL_COMPAT", "");
    if (!strcmp(id->karch, "arm64")) smap_put(&cfg->predef, "__aarch64__", "1");
    if (!strcmp(id->karch, "x86")) smap_put(&cfg->predef, bits == 64 ? "__x86_64__" : "__i386__", "1");
    for (k = 0; k < src->n; k++) {
        char *a, *b;
        char rel1[128], rel2[128];
        snprintf(rel1, sizeof rel1, "arch/%s/include/uapi/asm/unistd.h", id->karch);
        snprintf(rel2, sizeof rel2, "arch/%s/include/asm/unistd.h", id->karch);
        a = path_join(src->v[k].path, rel1);
        b = path_join(src->v[k].path, rel2);
        scan_arch_wants(cfg, a);
        scan_arch_wants(cfg, b);
        free(a); free(b);
    }
}

const char *os_syscall_table(const osid *id, const char *root_label, const char *rel)
{
    static char abi[96];
    (void)root_label;
    if (!strcmp(id->karch, "arm64") || !strcmp(id->karch, "riscv") || !strcmp(id->karch, "loongarch")) {
        if (!strcmp(rel, "include/uapi/asm-generic/unistd.h")) {
            snprintf(abi, sizeof abi, "asm-generic (%s)", id->machine);
            return abi;
        }
    } else if (!strcmp(id->karch, "x86")) {
        if (ends_with(rel, strstr(id->machine, "64") ? "asm/unistd_64.h" : "asm/unistd_32.h") &&
            starts_with(rel, "arch/x86/")) {
            snprintf(abi, sizeof abi, "x86 (%s)", id->machine);
            return abi;
        }
    }
    return NULL;
}

int os_root_denied(const char *p)
{
    static const char *deny[] = { "/home", "/root", "/etc", "/var", "/proc", "/sys", "/dev", "/run",
                                  "/boot", "/mnt", "/media", "/srv", NULL };
    int i;
    if (!strcmp(p, "/")) return 1;
    for (i = 0; deny[i]; i++) if (os_path_has_prefix(p, deny[i])) return 1;
    return 0;
}

int os_skip_rel(const osid *id, const char *rel)
{
    /* kernel trees carry every architecture; only the running one is part of this OS build */
    if (id->karch[0] && starts_with(rel, "arch/")) {
        const char *a = rel + 5;
        size_t L = strlen(id->karch);
        if (!strchr(a, '/')) return 0;                      /* arch/Kconfig itself */
        if (strncmp(a, id->karch, L) == 0 && a[L] == '/') return 0;
        return 1;
    }
    return 0;
}
#else
typedef int osdg_linux_unused;
#endif
