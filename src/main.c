/*
 * main.c - command line, orchestration.
 *
 *   osdatagen                       # describe the OS this binary runs on
 *   osdatagen -s ~/zephyr -c build/zephyr/.config --target Zephyr --target-release 3.7 --target-arch cortex-m4
 *                                   # host mode: an RTOS / foreign OS source tree
 */
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#if defined(_MSC_VER)
#pragma comment(lib, "shell32.lib")
#endif
/* argv as UTF-8 regardless of the console code page */
static char **utf8_argv(int *argc)
{
    int n, i;
    LPWSTR *wv = CommandLineToArgvW(GetCommandLineW(), &n);
    char **v;
    if (!wv) return NULL;
    v = xmalloc(((size_t)n + 1) * sizeof *v);
    for (i = 0; i < n; i++) {
        int L = WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, NULL, 0, NULL, NULL);
        v[i] = xmalloc(L > 0 ? (size_t)L : 1);
        if (L <= 0 || !WideCharToMultiByte(CP_UTF8, 0, wv[i], -1, v[i], L, NULL, NULL)) v[i][0] = 0;
    }
    v[n] = NULL;
    LocalFree(wv);
    *argc = n;
    return v;
}
#endif

static const char *USAGE =
"osdatagen " OSDG_VERSION " - training data about the operating system it runs on\n"
"\n"
"usage: osdatagen [options]\n"
"  -o DIR              output directory (default: osdata_out)\n"
"  -f LIST             formats: raw,pretrain,chat,prompt (default: raw,pretrain,chat,prompt)\n"
"  -s [LABEL=]PATH     add a source/header root (repeatable)\n"
"  -m PATH             add a man page root (repeatable)\n"
"  -S SECTIONS         man sections to read (default: 24579)\n"
"  -c FILE             build configuration: .config, autoconf.h, FreeRTOSConfig.h ... (repeatable)\n"
"  --no-defaults       do not add the OS profile's default roots\n"
"  --no-live           do not read the running system's configuration\n"
"  --no-eval           do not evaluate #if conditions (always take the first branch)\n"
"  --target NAME       host mode: describe NAME (e.g. an RTOS) instead of this machine\n"
"  --target-release R  host mode: release/version string of the target\n"
"  --target-arch A     host mode: CPU architecture of the target\n"
"  --max-file BYTES    skip larger files (default 4194304)\n"
"  --max-chunk BYTES   skip larger chunks (default 65536)\n"
"  --allow-any-root    permit roots under home/etc/var (off by default for privacy)\n"
"  -q                  quiet\n";

const char *host_syscall_table(const osid *id, const char *root_label, const char *rel);
int host_skip_rel(const osid *id, const char *rel);
void os_karch(const char *machine, char *out, size_t outsz);

typedef struct {
    const osid *id;
    int host, allow_any;
    const config *cfg;
    int eval;
    size_t max_file, max_chunk;
    const char *sections;
    const root *rt;
} walkctx;

static const char *const CODE_EXT[] = { ".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".hxx", ".inl", NULL };

static int is_code(const char *rel)
{
    int k;
    for (k = 0; CODE_EXT[k]; k++) if (ends_with(rel, CODE_EXT[k])) return 1;
    return 0;
}

static const char *base_name(const char *rel)
{
    const char *b = strrchr(rel, '/');
    return b ? b + 1 : rel;
}

static int src_cb(const char *full, const char *rel, uint64_t size, void *vctx)
{
    walkctx *w = vctx;
    const char *base = base_name(rel);
    int kconf = starts_with(base, "Kconfig"), code = is_code(rel);
    size_t n;
    char *buf;
    g_st.files_seen++;
    if (!kconf && !code) { g_st.skip_ext++; return 0; }
    if (w->host ? host_skip_rel(w->id, rel) : os_skip_rel(w->id, rel)) { g_st.skip_arch++; return 0; }
    if (size > w->max_file) { g_st.skip_size++; return 0; }
    buf = read_file_safe(full, w->max_file, &n);
    if (!buf) { g_st.skip_read++; return 0; }
    if (memchr(buf, 0, n) || utf8_invalid_count((const unsigned char *)buf, n) > n / 100 + 4) {
        g_st.skip_binary++;
        free(buf);
        return 0;
    }
    if (kconf) {
        g_st.files_kconfig++;
        kconfig_parse(buf, n, rel, w->rt->label);
    } else {
        char lic[128];
        const char *from = "file";
        cscan_opts o;
        g_st.files_code++;
        if (!license_sniff(buf, n, lic, sizeof lic)) {
            if (w->rt->license) { copy_str(lic, sizeof lic, w->rt->license, strlen(w->rt->license)); from = "tree"; }
            else { copy_str(lic, sizeof lic, "unknown", 7); from = "none"; }
        }
        o.cfg = w->eval ? w->cfg : NULL;
        o.syscall_abi = w->host ? host_syscall_table(w->id, w->rt->label, rel) : os_syscall_table(w->id, w->rt->label, rel);
        o.max_chunk = w->max_chunk;
        cscan_file(buf, n, rel, w->rt->label, lic, from, &o);
    }
    free(buf);
    return 0;
}

/* a root may contain private folders (e.g. -s /private): never descend into them */
static int skip_private_dir(const char *full, void *vctx)
{
    const walkctx *w = vctx;
    return !w->allow_any && os_root_denied(full);
}

static int man_cb(const char *full, const char *rel, uint64_t size, void *vctx)
{
    walkctx *w = vctx;
    (void)size;
    man_file(full, rel, w->rt->label, w->sections, w->max_chunk);
    return 0;
}

/* tree-level license: COPYING / LICENSE file at the root, else a profile default */
static char *tree_license(const char *path, const osid *id, const char *label)
{
    static const char *names[] = { "COPYING", "LICENSE", "LICENSE.txt", "LICENSE.md", "APPLE_LICENSE", NULL };
    int k;
    char lic[128];
    for (k = 0; names[k]; k++) {
        char *p = path_join(path, names[k]);
        size_t n;
        char *t = read_file_safe(p, 1 << 20, &n);      /* no FIFOs, no symlinks out of the root */
        free(p);
        if (t) {
            int ok = license_sniff(t, n, lic, sizeof lic);
            free(t);
            if (ok) return xstrdup(lic);
        }
    }
    if (!strcmp(id->profile, "linux") && !strcmp(label, "kernel")) return xstrdup("GPL-2.0 (Linux kernel tree)");
    if (!strcmp(id->profile, "windows")) return xstrdup("Microsoft-SDK");
    if (!strcmp(id->profile, "darwin")) return xstrdup("Apple-SDK (see file headers)");
    return NULL;
}

static void add_root_arg(rootlist *rl, const char *arg)
{
    const char *eq = strchr(arg, '=');
    char label[64];
    size_t L = eq ? (size_t)(eq - arg) : 0;
    if (eq && L > 0 && L < sizeof label && !memchr(arg, '/', L) && !memchr(arg, '\\', L) && !memchr(arg, ':', L)) {
        copy_str(label, sizeof label, arg, L);
        rootlist_add(rl, label, eq + 1);
    } else {
        snprintf(label, sizeof label, "src%lu", (unsigned long)rl->n);
        rootlist_add(rl, label, arg);
    }
}

static void check_roots(rootlist *rl, int allow_any)
{
    size_t k, j = 0;
    for (k = 0; k < rl->n; k++) {
        char *real = path_real(rl->v[k].path);
        if (!real || !path_is_dir(real)) {
            warnf("skipping root %s: not a directory", rl->v[k].path);
            free(real); free(rl->v[k].label); free(rl->v[k].path);
            continue;
        }
        if (!allow_any && os_root_denied(real)) {
            warnf("skipping root %s: private location (use --allow-any-root to override)", real);
            free(real); free(rl->v[k].label); free(rl->v[k].path);
            continue;
        }
        free(rl->v[k].path);
        rl->v[k].path = real;
        rl->v[j++] = rl->v[k];
    }
    rl->n = j;
}

static void roots_json(sbuf *b, const char *key, const rootlist *rl)
{
    size_t k;
    json_cstr(b, key);
    sb_puts(b, ": [");
    for (k = 0; k < rl->n; k++) {
        if (k) sb_putc(b, ',');
        sb_puts(b, "{\"label\":"); json_cstr(b, rl->v[k].label);
        sb_puts(b, ",\"path\":");
        { sbuf r; sb_init(&r); redact_home(rl->v[k].path, &r); json_cstr(b, r.p); sb_free(&r); }
        sb_puts(b, ",\"license\":"); json_cstr(b, rl->v[k].license ? rl->v[k].license : "");
        sb_putc(b, '}');
    }
    sb_putc(b, ']');
}

int main(int argc, char **argv)
{
    const char *outdir = "osdata_out", *formats = "raw,pretrain,chat,prompt", *sections = "24579";
    const char *target = NULL, *t_release = "", *t_arch = "";
    const char *cfgfiles[16];
    int ncfg = 0, no_defaults = 0, no_live = 0, no_eval = 0, allow_any = 0, i;
    size_t max_file = 4u << 20, max_chunk = 64u << 10, k;
    rootlist src, man, usrc, uman;
    config cfg;
    osid id;
    walkctx w;
    sbuf mx;
    clock_t t0 = clock();

#if defined(_WIN32)
    { char **u = utf8_argv(&argc); if (u) argv = u; }
#endif
    memset(&src, 0, sizeof src); memset(&man, 0, sizeof man);
    memset(&usrc, 0, sizeof usrc); memset(&uman, 0, sizeof uman);
    memset(&cfg, 0, sizeof cfg);

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
#define NEXT() (i + 1 < argc ? argv[++i] : (die("%s needs an argument", a), ""))
        if (!strcmp(a, "-o")) outdir = NEXT();
        else if (!strcmp(a, "-f")) formats = NEXT();
        else if (!strcmp(a, "-s")) add_root_arg(&usrc, NEXT());
        else if (!strcmp(a, "-m")) rootlist_add(&uman, "man", NEXT());
        else if (!strcmp(a, "-S")) sections = NEXT();
        else if (!strcmp(a, "-c")) { if (ncfg >= 16) die("too many -c"); cfgfiles[ncfg++] = NEXT(); }
        else if (!strcmp(a, "--no-defaults")) no_defaults = 1;
        else if (!strcmp(a, "--no-live")) no_live = 1;
        else if (!strcmp(a, "--no-eval")) no_eval = 1;
        else if (!strcmp(a, "--allow-any-root")) allow_any = 1;
        else if (!strcmp(a, "--target")) target = NEXT();
        else if (!strcmp(a, "--target-release")) t_release = NEXT();
        else if (!strcmp(a, "--target-arch")) t_arch = NEXT();
        else if (!strcmp(a, "--max-file")) max_file = (size_t)strtoull(NEXT(), NULL, 10);
        else if (!strcmp(a, "--max-chunk")) max_chunk = (size_t)strtoull(NEXT(), NULL, 10);
        else if (!strcmp(a, "-q")) g_quiet = 1;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { fputs(USAGE, stdout); return 0; }
        else { fputs(USAGE, stderr); die("unknown option %s", a); }
#undef NEXT
    }

    /* identity */
    if (target) {
        memset(&id, 0, sizeof id);
        copy_str(id.profile, sizeof id.profile, "host", 4);
        copy_str(id.sysname, sizeof id.sysname, target, strlen(target));
        copy_str(id.release, sizeof id.release, t_release, strlen(t_release));
        copy_str(id.machine, sizeof id.machine, t_arch, strlen(t_arch));
        if (t_arch[0]) os_karch(t_arch, id.karch, sizeof id.karch);
        no_live = 1;
        no_defaults = 1;
    } else {
        os_detect(&id);
    }

    /* roots: profile defaults first, then user roots */
    if (!no_defaults) os_defaults(&id, &src, &man);
    for (k = 0; k < usrc.n; k++) rootlist_add(&src, usrc.v[k].label, usrc.v[k].path);
    for (k = 0; k < uman.n; k++) rootlist_add(&man, uman.v[k].label, uman.v[k].path);
    check_roots(&src, allow_any);
    check_roots(&man, allow_any);
    for (k = 0; k < src.n; k++) src.v[k].license = tree_license(src.v[k].path, &id, src.v[k].label);

    /* configuration */
    for (i = 0; i < ncfg; i++) {
        size_t n;
        char *t = read_file(cfgfiles[i], 16u << 20, &n);
        if (!t) die("cannot read config %s", cfgfiles[i]);
        if (!config_load_text(&cfg, t, n, cfgfiles[i])) warnf("no settings recognised in %s", cfgfiles[i]);
        free(t);
    }
    if (!cfg.loaded && !no_live && !os_live_config(&id, &cfg)) warnf("running configuration not available");
    if (!target) os_predefines(&id, &cfg, &src);

    if (!g_quiet) {
        fprintf(stderr, "osdatagen: %s %s (%s) profile=%s\n", id.sysname, id.release, id.machine, id.profile);
        for (k = 0; k < src.n; k++) fprintf(stderr, "  source %-16s %s\n", src.v[k].label, src.v[k].path);
        for (k = 0; k < man.n; k++) fprintf(stderr, "  man    %-16s %s\n", man.v[k].label, man.v[k].path);
        fprintf(stderr, "  config %s\n", cfg.loaded ? cfg.source : "(none)");
    }

    emit_open(outdir, formats, &id);

    /* the OS identity itself */
    {
        record r;
        sbuf c;
        sb_init(&c);
        sb_printf(&c, "sysname=%s\nrelease=%s\nversion=%s\nmachine=%s\npretty=%s\nvendor=%s\nhardware=%s\n",
                  id.sysname, id.release, id.version, id.machine, id.pretty, id.vendor, id.hardware);
        memset(&r, 0, sizeof r);
        r.source = "osinfo"; r.kind = "identity"; r.symbol = id.sysname; r.path = ""; r.root = "";
        r.doc = ""; r.code = c.p; r.code_len = c.len; r.license = ""; r.license_from = "none";
        emit(&r);
        sb_free(&c);
    }

    memset(&w, 0, sizeof w);
    w.id = &id; w.host = target != NULL; w.cfg = &cfg; w.eval = !no_eval;
    w.max_file = max_file; w.max_chunk = max_chunk; w.sections = sections;

    w.allow_any = allow_any;
    for (k = 0; k < man.n; k++) { w.rt = &man.v[k]; walk_tree(man.v[k].path, skip_private_dir, man_cb, &w); }
    for (k = 0; k < src.n; k++) { w.rt = &src.v[k]; walk_tree(src.v[k].path, skip_private_dir, src_cb, &w); }
    kconfig_emit(&cfg, &id);
    cscan_finish(&id);

    sb_init(&mx);
    roots_json(&mx, "source_roots", &src);
    sb_puts(&mx, ",\n  ");
    roots_json(&mx, "man_roots", &man);
    sb_puts(&mx, ",\n  \"config\": ");
    { sbuf r; sb_init(&r); redact_home(cfg.loaded ? cfg.source : "", &r); json_cstr(&mx, r.p); sb_free(&r); }
    sb_printf(&mx, ",\n  \"preprocessor_eval\": %s", no_eval ? "false" : "true");
    emit_close(mx.p);
    sb_free(&mx);

    if (!g_quiet) {
        int q;
        fprintf(stderr, "osdatagen: %ld records -> %s  (%.1fs cpu)\n", g_st.emitted, outdir,
                (double)(clock() - t0) / CLOCKS_PER_SEC);
        for (q = 0; q < g_st.nkinds; q++) fprintf(stderr, "  %-22s %ld\n", g_st.kinds[q].name, g_st.kinds[q].n);
        fprintf(stderr, "  skipped: %ld duplicates, %ld secrets, %ld binary, %ld foreign-arch files\n",
                g_st.dup, g_st.secret, g_st.skip_binary, g_st.skip_arch);
    }

    for (k = 0; k < src.n; k++) { free(src.v[k].label); free(src.v[k].path); free(src.v[k].license); }
    for (k = 0; k < man.n; k++) { free(man.v[k].label); free(man.v[k].path); free(man.v[k].license); }
    for (k = 0; k < usrc.n; k++) { free(usrc.v[k].label); free(usrc.v[k].path); }
    for (k = 0; k < uman.n; k++) { free(uman.v[k].label); free(uman.v[k].path); }
    free(src.v); free(man.v); free(usrc.v); free(uman.v);
    config_free(&cfg);
    for (i = 0; i < g_st.nkinds; i++) free((char *)g_st.kinds[i].name);
    return 0;
}
