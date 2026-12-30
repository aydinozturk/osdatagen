/*
 * kconfig.c - Kconfig parser (Linux, Zephyr, NuttX, Buildroot ...) and the
 * join with the running/target configuration: each option that the build
 * configuration mentions becomes a record carrying its help text and value.
 */
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    char *name, *type, *prompt, *path, *raw;
    sbuf help, depends, selects, defaults;
    long line;
    int defs;
} kent;

static kent  *K;
static size_t nK, capK;
static smap   kidx;          /* name -> index (decimal) */

static kent *kget(const char *name)
{
    const char *ix = smap_get(&kidx, name);
    char num[32];
    kent *e;
    if (ix) return &K[strtoul(ix, NULL, 10)];
    if (nK == capK) { capK = capK ? capK * 2 : 1024; K = xrealloc(K, capK * sizeof *K); }
    e = &K[nK];
    memset(e, 0, sizeof *e);
    e->name = xstrdup(name);
    snprintf(num, sizeof num, "%lu", (unsigned long)nK);
    smap_put(&kidx, name, num);
    nK++;
    return e;
}

static int indent_of(const char *l, size_t len)
{
    size_t i;
    int col = 0;
    for (i = 0; i < len; i++) {
        if (l[i] == ' ') col++;
        else if (l[i] == '\t') col = (col / 8 + 1) * 8;
        else break;
    }
    return col;
}

/* text after `skip` columns of indentation */
static const char *after_indent(const char *l, size_t len, int skip, size_t *rem)
{
    size_t i = 0;
    int col = 0;
    while (i < len && col < skip && (l[i] == ' ' || l[i] == '\t')) {
        col = l[i] == '\t' ? (col / 8 + 1) * 8 : col + 1;
        i++;
    }
    *rem = len - i;
    return l + i;
}

static char *quoted(const char *s, size_t n)
{
    const char *a = memchr(s, '"', n), *b;
    if (!a) return NULL;
    b = memchr(a + 1, '"', n - (size_t)(a + 1 - s));
    if (!b) return NULL;
    return xstrndup(a + 1, (size_t)(b - a - 1));
}

static int word_is(const char *w, size_t wl, const char *lit)
{
    return wl == strlen(lit) && memcmp(w, lit, wl) == 0;
}

void kconfig_parse(const char *buf, size_t n, const char *rel, const char *root_label)
{
    size_t i = 0, entry_start = 0;
    long line = 0, entry_line = 0;
    kent *cur = NULL;
    int new_def = 0, in_help = 0, help_indent = -1, help_base = 0;
    (void)root_label;

#define CLOSE_ENTRY(endpos) do { \
        if (cur && new_def && !cur->raw) cur->raw = xstrndup(buf + entry_start, (endpos) - entry_start); \
        cur = NULL; new_def = 0; } while (0)

    while (i < n) {
        size_t e = i, len, a, wl, rest_len;
        const char *l, *w, *rest;
        int ind;
        while (e < n && buf[e] != '\n') e++;
        line++;
        l = buf + i; len = e - i;
        while (len && (l[len - 1] == '\r' || l[len - 1] == ' ' || l[len - 1] == '\t')) len--;

        if (in_help) {
            if (len == 0) { if (cur && new_def && cur->help.len) sb_putc(&cur->help, '\n'); i = e + 1; continue; }
            ind = indent_of(l, len);
            if (help_indent < 0 && ind > help_base) help_indent = ind;
            if (help_indent >= 0 && ind >= help_indent) {
                if (cur && new_def) {
                    size_t r;
                    const char *t = after_indent(l, len, help_indent, &r);
                    sb_putn(&cur->help, t, r);
                    sb_putc(&cur->help, '\n');
                }
                i = e + 1;
                continue;
            }
            in_help = 0;
        }

        a = 0; while (a < len && (l[a] == ' ' || l[a] == '\t')) a++;
        if (a == len || l[a] == '#') { i = e + 1; continue; }
        ind = indent_of(l, len);
        w = l + a; wl = 0;
        while (a + wl < len && !isspace((unsigned char)w[wl])) wl++;
        rest = w + wl; rest_len = len - a - wl;
        while (rest_len && (*rest == ' ' || *rest == '\t')) { rest++; rest_len--; }

        if (word_is(w, wl, "config") || word_is(w, wl, "menuconfig")) {
            size_t k = 0;
            char *nm;
            CLOSE_ENTRY(i);
            while (k < rest_len && (isalnum((unsigned char)rest[k]) || rest[k] == '_')) k++;
            if (k) {
                char full[300];
                nm = xstrndup(rest, k);
                snprintf(full, sizeof full, "CONFIG_%s", nm);
                free(nm);
                cur = kget(full);
                cur->defs++;
                g_st.kconfig_defs++;
                new_def = cur->path == NULL;        /* first definition site wins */
                if (new_def) { cur->path = xstrdup(rel); cur->line = line; }
                entry_start = i; entry_line = line;
                (void)entry_line;
            }
        } else if (word_is(w, wl, "menu") || word_is(w, wl, "endmenu") || word_is(w, wl, "choice") ||
                   word_is(w, wl, "endchoice") || word_is(w, wl, "comment") || word_is(w, wl, "if") ||
                   word_is(w, wl, "endif") || word_is(w, wl, "source") || word_is(w, wl, "rsource") ||
                   word_is(w, wl, "osource") || word_is(w, wl, "orsource") || word_is(w, wl, "mainmenu")) {
            CLOSE_ENTRY(i);
        } else if (cur) {
            if (word_is(w, wl, "help") || word_is(w, wl, "---help---")) {
                in_help = 1; help_indent = -1; help_base = ind;
            } else if (new_def) {
                if (word_is(w, wl, "bool") || word_is(w, wl, "tristate") || word_is(w, wl, "string") ||
                    word_is(w, wl, "int") || word_is(w, wl, "hex")) {
                    if (!cur->type) cur->type = xstrndup(w, wl);
                    if (!cur->prompt) cur->prompt = quoted(rest, rest_len);
                } else if (word_is(w, wl, "def_bool") || word_is(w, wl, "def_tristate")) {
                    if (!cur->type) cur->type = xstrdup(w[4] == 'b' ? "bool" : "tristate");
                    if (!cur->defaults.len) sb_putn(&cur->defaults, rest, rest_len);
                } else if (word_is(w, wl, "prompt")) {
                    if (!cur->prompt) cur->prompt = quoted(rest, rest_len);
                } else if (word_is(w, wl, "depends")) {
                    if (rest_len > 3 && memcmp(rest, "on", 2) == 0) {
                        if (cur->depends.len) sb_puts(&cur->depends, " && ");
                        sb_putn(&cur->depends, rest + 3, rest_len - 3);
                    }
                } else if (word_is(w, wl, "select") || word_is(w, wl, "imply")) {
                    if (cur->selects.len) sb_puts(&cur->selects, ", ");
                    sb_putn(&cur->selects, rest, rest_len);
                } else if (word_is(w, wl, "default")) {
                    if (!cur->defaults.len) sb_putn(&cur->defaults, rest, rest_len);
                }
            }
        }
        i = e + 1;
    }
    CLOSE_ENTRY(n);
#undef CLOSE_ENTRY
}

static void trim_sb(sbuf *b)
{
    while (b->len && (b->p[b->len - 1] == '\n' || b->p[b->len - 1] == ' ')) b->p[--b->len] = 0;
}

void kconfig_emit(const config *cfg, const osid *id)
{
    size_t k;
    (void)id;
    if (!cfg || !cfg->loaded) goto done;
    for (k = 0; k < cfg->n; k++) {
        const char *name = cfg->order[k];
        const char *val = smap_get(&cfg->vals, name);
        const char *ix = smap_get(&kidx, name);
        kent *e = ix ? &K[strtoul(ix, NULL, 10)] : NULL;
        record r;
        sbuf code;
        sb_init(&code);
        memset(&r, 0, sizeof r);
        r.source = "kconfig";
        r.kind = "option";
        r.symbol = name;
        r.license = "";
        r.license_from = "none";
        if (e && e->raw) {
            trim_sb(&e->help);
            r.path = e->path;
            r.root = "kconfig";
            r.line_start = e->line;
            r.line_end = e->line;
            r.doc = e->help.p ? e->help.p : "";
            r.doc_len = e->help.len;
            sb_puts(&code, e->raw);
            trim_sb(&code);
            if (e->type) rec_extra(&r, "type", e->type);
            if (e->prompt) rec_extra(&r, "prompt", e->prompt);
            if (e->depends.len) rec_extra(&r, "depends", e->depends.p);
            if (e->selects.len) rec_extra(&r, "selects", e->selects.p);
            if (e->defaults.len) rec_extra(&r, "default", e->defaults.p);
        } else {
            g_st.kconfig_unmatched++;
            r.path = cfg->source ? path_base(cfg->source) : "";
            r.root = "config";
            r.doc = "";
            sb_printf(&code, "%s=%s", name, val ? val : "");
        }
        rec_extra(&r, "value", val ? val : "");
        rec_extra(&r, "config_source", cfg->source ? (starts_with(cfg->source, "/proc/") || starts_with(cfg->source, "/boot/")
                                                      ? cfg->source : path_base(cfg->source)) : "");
        r.code = code.p ? code.p : "";
        r.code_len = code.len;
        emit(&r);
        sb_free(&code);
    }
done:
    for (k = 0; k < nK; k++) {
        free(K[k].name); free(K[k].type); free(K[k].prompt); free(K[k].path); free(K[k].raw);
        sb_free(&K[k].help); sb_free(&K[k].depends); sb_free(&K[k].selects); sb_free(&K[k].defaults);
    }
    free(K);
    K = NULL; nK = capK = 0;
    smap_free(&kidx);
}
