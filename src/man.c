/*
 * man.c - manual pages as explanation text.  Rendering is delegated to the
 * system's own formatter (mandoc, else man-db's `man -l`), executed without a
 * shell.  Overstrike/ANSI formatting is stripped.  POSIX only; on systems
 * without a renderer the pass is skipped.
 */
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static smap g_summary;   /* "open(2)" -> NAME line ; "open" -> NAME line for section 2 */
static int  g_renderer = -1;   /* 0 none, 1 mandoc, 2 man */

const char *man_summary(const char *name, const char *section)
{
    char key[300];
    const char *v;
    snprintf(key, sizeof key, "%s(%s)", name, section);
    v = smap_get(&g_summary, key);
    return v;
}

static void strip_format(const char *s, size_t n, sbuf *out)
{
    size_t i = 0;
    sb_clear(out);
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == 0x1b && i + 1 < n && s[i + 1] == '[') {      /* ANSI SGR */
            i += 2;
            while (i < n && !isalpha((unsigned char)s[i])) i++;
            i++;
            continue;
        }
        if (c == '\b') {                                       /* overstrike: drop previous char */
            while (out->len && ((unsigned char)out->p[out->len - 1] & 0xC0) == 0x80) out->len--;
            if (out->len) out->len--;
            if (out->p) out->p[out->len] = 0;
            i++;
            continue;
        }
        sb_putc(out, (char)c);
        i++;
    }
    sb_cstr(out);
}

/* returns malloc'd text of section `title` (body lines, indentation trimmed) */
static char *section_text(const char *txt, const char *title, size_t maxlen)
{
    const char *p = txt;
    size_t tl = strlen(title);
    sbuf b;
    int in = 0;
    sb_init(&b);
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        int heading = len > 0 && isupper((unsigned char)p[0]);
        if (heading) {
            size_t k;
            for (k = 0; k < len; k++)
                if (!(isupper((unsigned char)p[k]) || p[k] == ' ')) { heading = 0; break; }
        }
        if (heading) {
            if (in) break;
            if (len == tl && memcmp(p, title, tl) == 0) in = 1;
        } else if (in && b.len < maxlen) {
            size_t a = 0;
            while (a < len && (p[a] == ' ' || p[a] == '\t')) a++;
            if (a == len) { if (b.len && b.p[b.len - 1] != '\n') sb_putc(&b, '\n'); }
            else {
                if (b.len && b.p[b.len - 1] != '\n') sb_putc(&b, ' ');
                sb_putn(&b, p + a, len - a);
            }
        }
        if (!e) break;
        p = e + 1;
    }
    while (b.len && (b.p[b.len - 1] == '\n' || b.p[b.len - 1] == ' ')) b.p[--b.len] = 0;
    if (!b.len) { sb_free(&b); return NULL; }
    return b.p;
}

/* roff requests that read other files or run commands.  ".so x" is allowed only when x
   is a relative path that resolves (without symlinks leaving it) inside the man root. */
static int roff_safe(const char *t, size_t n, const char *root, int *is_stub)
{
    int so_lines = 0, other_lines = 0;
    size_t i = 0;
    char *root_real = path_real(root);
    int ok = root_real != NULL;
    while (ok && i < n) {
        size_t e = i, a, k;
        while (e < n && t[e] != '\n') e++;
        if (e > i && (t[i] == '.' || t[i] == '\'')) {
            char req[12];
            a = i + 1;
            while (a < e && (t[a] == ' ' || t[a] == '\t')) a++;
            k = a;
            while (k < e && k - a < 11 && isalpha((unsigned char)t[k])) k++;
            if (k == a && k < e && t[k] == '\\' && k + 1 < e && t[k + 1] == '"') { i = e + 1; continue; }  /* .\" comment */
            copy_str(req, sizeof req, t + a, k - a);
            if (!strcmp(req, "so")) so_lines++; else if (k > a) other_lines++;
            if (!strcmp(req, "so")) {
                size_t s0, L = trim_span(t + k, e - k, &s0);
                const char *arg = t + k + s0;
                if (L) {
                    char *rel = xstrndup(arg, L), *p, *real;
                    if (rel[0] == '/' || rel[0] == '~' || strstr(rel, "..") || strchr(rel, '\\')) ok = 0;
                    else {
                        p = path_join(root, rel);
                        real = path_real(p);
                        if (!real || strncmp(real, root_real, strlen(root_real)) != 0 ||
                            real[strlen(root_real)] != '/') ok = 0;
                        free(real); free(p);
                    }
                    free(rel);
                }
            } else if (!strcmp(req, "mso") || !strcmp(req, "cf") || !strcmp(req, "trf") || !strcmp(req, "pso") ||
                       !strcmp(req, "sy") || !strcmp(req, "open") || !strcmp(req, "opena") || !strcmp(req, "pi") ||
                       !strcmp(req, "nx") || !strcmp(req, "rd") || !strcmp(req, "soquiet") || !strcmp(req, "msoquiet")) {
                ok = 0;
            }
        } else if (e > i && !(t[i] == '\\' && e > i + 1 && t[i + 1] == '"')) {
            size_t a2 = i;
            while (a2 < e && (t[a2] == ' ' || t[a2] == '\t' || t[a2] == '\r')) a2++;
            if (a2 < e) other_lines++;                       /* text line */
        }
        i = e + 1;
    }
    free(root_real);
    *is_stub = so_lines == 1 && other_lines == 0;            /* page is only ".so other.N" */
    return ok;
}

void man_file(const char *full, const char *rel, const char *root_label, const char *sections, size_t max_chunk)
{
    char *mroot;
    size_t fl, rl;
    int is_alias = 0;
    const char *base, *dot;
    char name[256], sec[16], dir_sec;
    size_t bl;
    sbuf raw, txt;
    int rc;
    record r;
    char *namesec, *desc;

    /* rel must look like man<sec>/<name>.<sec>[.gz] */
    if (!starts_with(rel, "man") || !rel[3]) return;
    dir_sec = rel[3];
    if (!strchr(sections, dir_sec)) return;
    base = strrchr(rel, '/');
    if (!base) return;
    base++;
    bl = strlen(base);
    if (ends_with(base, ".gz")) bl -= 3;
    {
        char tmp[300];
        copy_str(tmp, sizeof tmp, base, bl);
        dot = strrchr(tmp, '.');
        if (!dot || dot == tmp || dot[1] != dir_sec) return;
        if (strlen(dot + 1) > 3) return;                        /* 3perl, 3pm, 3ssl ... */
        copy_str(name, sizeof name, tmp, (size_t)(dot - tmp));
        copy_str(sec, sizeof sec, dot + 1, strlen(dot + 1));
    }

    if (g_renderer < 0) g_renderer = have_program("mandoc") ? 1 : have_program("man") ? 2 : 0;
    if (g_renderer == 0) { g_st.man_failed++; return; }

    /* the man root is `full` minus "/<rel>" */
    fl = strlen(full); rl = strlen(rel);
    if (fl <= rl + 1) return;
    mroot = xstrndup(full, fl - rl - 1);
    sb_init(&raw); sb_init(&txt);
    {
        /* inspect the roff source before handing it to a formatter */
        size_t n = 0;
        char *src = NULL;
        int safe, stub = 0;
        if (ends_with(full, ".gz")) {
            char *zargv[] = { (char *)"zcat", (char *)full, NULL };
            if (run_capture(zargv, NULL, NULL, &raw, 8u << 20) == 0) { src = raw.p; n = raw.len; }
        } else {
            src = read_file_safe(full, 8u << 20, &n);
        }
        safe = src && roff_safe(src, n, mroot, &stub);
        is_alias = stub;
        if (src && src != raw.p) free(src);
        sb_clear(&raw);
        if (!safe) { g_st.man_failed++; free(mroot); sb_free(&raw); sb_free(&txt); return; }
    }
    if (g_renderer == 1) {
        char *argv[] = { (char *)"mandoc", (char *)"-T", (char *)"utf8", (char *)"-O", (char *)"width=78",
                         (char *)full, NULL };
        rc = run_capture(argv, NULL, mroot, &raw, 4u << 20);
    } else {
        char *argv[] = { (char *)"man", (char *)"-l", (char *)"-P", (char *)"cat", (char *)full, NULL };
        const char *env[] = { "MANWIDTH=78", "MAN_KEEP_FORMATTING=", "GROFF_NO_SGR=1", "LANG=C.UTF-8",
                              "LC_ALL=C.UTF-8", NULL };
        rc = run_capture(argv, env, mroot, &raw, 4u << 20);
    }
    free(mroot);
    if (rc != 0 || raw.len == 0) { g_st.man_failed++; sb_free(&raw); sb_free(&txt); return; }
    g_st.files_man++;
    strip_format(raw.p, raw.len, &txt);

    namesec = section_text(txt.p, "NAME", 400);
    desc = section_text(txt.p, "DESCRIPTION", 6000);
    {
        char key[300];
        snprintf(key, sizeof key, "%s(%s)", name, sec);
        if (namesec) smap_put_new(&g_summary, key, namesec);
    }
    if (is_alias) {                 /* alias stub: summary kept, record belongs to the real page */
        free(namesec); free(desc);
        sb_free(&raw); sb_free(&txt);
        return;
    }

    memset(&r, 0, sizeof r);
    {
        char sym[300], kind[32];
        size_t s0, L = trim_span(txt.p, txt.len, &s0);
        snprintf(sym, sizeof sym, "%s(%s)", name, sec);
        snprintf(kind, sizeof kind, "man%s", sec);
        if (L > max_chunk) L = max_chunk;
        r.source = "manpage";
        r.kind = kind;
        r.symbol = sym;
        r.path = rel;
        r.root = root_label;
        r.doc = namesec ? namesec : "";
        r.doc_len = namesec ? strlen(namesec) : 0;
        r.code = txt.p + s0;
        r.code_len = L;
        r.license = "";
        r.license_from = "none";
        if (desc) rec_extra(&r, "description", desc);
        emit(&r);
    }
    free(namesec); free(desc);
    sb_free(&raw); sb_free(&txt);
}
