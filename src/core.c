/* core.c - buffers, hashing, maps, JSON, license/secret sniffing, config */
#include "osdg.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

int g_quiet = 0;

void die(const char *fmt, ...)
{
    va_list ap;
    fputs("osdatagen: ", stderr);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

void warnf(const char *fmt, ...)
{
    va_list ap;
    if (g_quiet) return;
    fputs("osdatagen: warning: ", stderr);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory"); return p; }
void *xcalloc(size_t n, size_t sz) { void *p = calloc(n ? n : 1, sz ? sz : 1); if (!p) die("out of memory"); return p; }
void *xrealloc(void *p, size_t n) { void *q = realloc(p, n ? n : 1); if (!q) die("out of memory"); return q; }
char *xstrndup(const char *s, size_t n) { char *p = xmalloc(n + 1); if (n) memcpy(p, s, n); p[n] = 0; return p; }
char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

int starts_with(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }
int ends_with(const char *s, const char *x)
{
    size_t a = strlen(s), b = strlen(x);
    return a >= b && memcmp(s + a - b, x, b) == 0;
}

const char *find_n(const char *hay, size_t n, const char *needle)
{
    size_t m = strlen(needle), i;
    if (m == 0 || m > n) return NULL;
    for (i = 0; i + m <= n; i++)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, m) == 0) return hay + i;
    return NULL;
}

void copy_str(char *dst, size_t dstsz, const char *src, size_t n)
{
    if (!dstsz) return;
    if (n >= dstsz) n = dstsz - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

size_t trim_span(const char *s, size_t n, size_t *start)
{
    size_t a = 0, b = n;
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    *start = a;
    return b - a;
}

/* ---------------- sbuf ---------------- */
void sb_init(sbuf *b) { b->p = NULL; b->len = b->cap = 0; }
void sb_free(sbuf *b) { free(b->p); sb_init(b); }
void sb_clear(sbuf *b) { b->len = 0; if (b->p) b->p[0] = 0; }

static void sb_grow(sbuf *b, size_t add)
{
    size_t need, nc;
    if (add > (size_t)-1 - b->len - 1) die("buffer overflow");
    need = b->len + add + 1;
    if (need <= b->cap) return;
    nc = b->cap ? b->cap : 256;
    while (nc < need) { if (nc > ((size_t)-1) / 2) die("buffer too large"); nc *= 2; }
    b->p = xrealloc(b->p, nc);
    b->cap = nc;
}

void sb_putn(sbuf *b, const char *s, size_t n)
{
    sb_grow(b, n);
    if (n) memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}
void sb_puts(sbuf *b, const char *s) { sb_putn(b, s, strlen(s)); }
void sb_putc(sbuf *b, char c) { sb_grow(b, 1); b->p[b->len++] = c; b->p[b->len] = 0; }

void sb_printf(sbuf *b, const char *fmt, ...)
{
    va_list ap;
    char tmp[256];
    int n;
    va_start(ap, fmt); n = vsnprintf(tmp, sizeof tmp, fmt, ap); va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) { sb_putn(b, tmp, (size_t)n); return; }
    sb_grow(b, (size_t)n);
    va_start(ap, fmt); vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap); va_end(ap);
    b->len += (size_t)n;
}

const char *sb_cstr(sbuf *b)
{
    if (!b->p) { sb_grow(b, 0); b->p[0] = 0; }
    return b->p;
}

/* ---------------- hashing ---------------- */
uint64_t fnv1a64(const void *data, size_t n, uint64_t h)
{
    const unsigned char *p = data;
    size_t i;
    for (i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}

static size_t mix(uint64_t h) { return (size_t)(h ^ (h >> 29) ^ (h >> 47)); }

int hset_add(hset *s, uint64_t h)
{
    size_t i, mask;
    if (h == 0) h = 1;
    if ((s->used + 1) * 2 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 1024, j;
        uint64_t *ns = xcalloc(nc, sizeof *ns);
        for (j = 0; j < s->cap; j++) {
            uint64_t v = s->slots[j];
            if (!v) continue;
            i = mix(v) & (nc - 1);
            while (ns[i]) i = (i + 1) & (nc - 1);
            ns[i] = v;
        }
        free(s->slots);
        s->slots = ns;
        s->cap = nc;
    }
    mask = s->cap - 1;
    i = mix(h) & mask;
    while (s->slots[i]) {
        if (s->slots[i] == h) return 0;
        i = (i + 1) & mask;
    }
    s->slots[i] = h;
    s->used++;
    return 1;
}
void hset_free(hset *s) { free(s->slots); s->slots = NULL; s->cap = s->used = 0; }

static uint64_t strhash(const char *s) { return fnv1a64(s, strlen(s), FNV_OFFSET); }

static smap_ent *smap_slot(const smap *m, const char *k)
{
    size_t mask = m->cap - 1, i = mix(strhash(k)) & mask;
    while (m->e[i].key && strcmp(m->e[i].key, k) != 0) i = (i + 1) & mask;
    return &m->e[i];
}

static void smap_reserve(smap *m)
{
    size_t nc, j;
    smap_ent *old;
    size_t oldcap;
    if ((m->used + 1) * 2 <= m->cap) return;
    nc = m->cap ? m->cap * 2 : 64;
    old = m->e; oldcap = m->cap;
    m->e = xcalloc(nc, sizeof *m->e);
    m->cap = nc;
    for (j = 0; j < oldcap; j++) {
        if (old[j].key) *smap_slot(m, old[j].key) = old[j];
    }
    free(old);
}

void smap_put(smap *m, const char *k, const char *v)
{
    smap_ent *e;
    smap_reserve(m);
    e = smap_slot(m, k);
    if (e->key) { free(e->val); e->val = xstrdup(v); return; }
    e->key = xstrdup(k); e->val = xstrdup(v); m->used++;
}

int smap_put_new(smap *m, const char *k, const char *v)
{
    smap_ent *e;
    smap_reserve(m);
    e = smap_slot(m, k);
    if (e->key) return 0;
    e->key = xstrdup(k); e->val = xstrdup(v); m->used++;
    return 1;
}

const char *smap_get(const smap *m, const char *k)
{
    smap_ent *e;
    if (!m->cap) return NULL;
    e = smap_slot(m, k);
    return e->key ? e->val : NULL;
}

void smap_free(smap *m)
{
    size_t i;
    for (i = 0; i < m->cap; i++) { free(m->e[i].key); free(m->e[i].val); }
    free(m->e);
    m->e = NULL; m->cap = m->used = 0;
}

/* ---------------- UTF-8 / JSON ---------------- */
static size_t utf8_seq(const unsigned char *s, size_t n)
{
    unsigned c = s[0];
    if (c < 0x80) return 1;
    if (c < 0xC2) return 0;
    if (c < 0xE0) return (n >= 2 && (s[1] & 0xC0) == 0x80) ? 2 : 0;
    if (c < 0xF0) {
        if (n < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) return 0;
        if (c == 0xE0 && s[1] < 0xA0) return 0;   /* overlong   */
        if (c == 0xED && s[1] >= 0xA0) return 0;  /* surrogates */
        return 3;
    }
    if (c < 0xF5) {
        if (n < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) return 0;
        if (c == 0xF0 && s[1] < 0x90) return 0;
        if (c == 0xF4 && s[1] >= 0x90) return 0;
        return 4;
    }
    return 0;
}

size_t utf8_invalid_count(const unsigned char *s, size_t n)
{
    size_t i = 0, bad = 0, k;
    while (i < n) {
        if (s[i] == 0) { bad++; i++; continue; }
        k = utf8_seq(s + i, n - i);
        if (!k) { bad++; i++; } else i += k;
    }
    return bad;
}

void json_str(sbuf *o, const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0, j, k;
    sb_putc(o, '"');
    while (i < n) {
        unsigned c = p[i];
        if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') {
            j = i;
            while (j < n && p[j] >= 0x20 && p[j] < 0x7f && p[j] != '"' && p[j] != '\\') j++;
            sb_putn(o, s + i, j - i);
            i = j;
            continue;
        }
        if (c < 0x80) {
            switch (c) {
            case '"':  sb_puts(o, "\\\""); break;
            case '\\': sb_puts(o, "\\\\"); break;
            case '\n': sb_puts(o, "\\n"); break;
            case '\r': sb_puts(o, "\\r"); break;
            case '\t': sb_puts(o, "\\t"); break;
            default:   sb_printf(o, "\\u%04x", c); break;
            }
            i++;
            continue;
        }
        k = utf8_seq(p + i, n - i);
        if (k) { sb_putn(o, s + i, k); i += k; }
        else   { sb_puts(o, "\\ufffd"); i++; }
    }
    sb_putc(o, '"');
}

void json_cstr(sbuf *o, const char *s) { json_str(o, s ? s : "", s ? strlen(s) : 0); }

/* ---------------- license / secrets ---------------- */
int license_sniff(const char *buf, size_t n, char *out, size_t outsz)
{
    size_t lim = n < 4096 ? n : 4096;
    const char *p = find_n(buf, lim, "SPDX-License-Identifier:");
    if (p) {
        const char *e, *end = buf + lim;
        p += strlen("SPDX-License-Identifier:");
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        e = p;
        while (e < end && *e != '\n' && *e != '\r' && !(e + 1 < end && e[0] == '*' && e[1] == '/')) e++;
        while (e > p && isspace((unsigned char)e[-1])) e--;
        if (e > p) { copy_str(out, outsz, p, (size_t)(e - p)); return 1; }
    }
    if (find_n(buf, lim, "APPLE_OSREFERENCE_LICENSE_HEADER") || find_n(buf, lim, "Apple Public Source License"))
        { copy_str(out, outsz, "APSL-2.0", 8); return 1; }
    if (find_n(buf, lim, "GNU Lesser General Public") || find_n(buf, lim, "GNU LESSER GENERAL PUBLIC"))
        { copy_str(out, outsz, "LGPL", 4); return 1; }
    if (find_n(buf, lim, "GNU General Public License") || find_n(buf, lim, "GNU GENERAL PUBLIC LICENSE"))
        { copy_str(out, outsz, "GPL", 3); return 1; }
    if (find_n(buf, lim, "Licensed under the Apache License"))
        { copy_str(out, outsz, "Apache-2.0", 10); return 1; }
    if (find_n(buf, lim, "Redistribution and use in source and binary forms"))
        { copy_str(out, outsz, "BSD-style", 9); return 1; }
    if (find_n(buf, lim, "Permission is hereby granted, free of charge"))
        { copy_str(out, outsz, "MIT-style", 9); return 1; }
    if (find_n(buf, lim, "Copyright (c) Microsoft Corporation"))
        { copy_str(out, outsz, "Microsoft-SDK", 13); return 1; }
    return 0;
}

static int run_of(const char *s, size_t n, size_t i, size_t len, int (*pred)(int))
{
    size_t k;
    if (i + len > n) return 0;
    for (k = 0; k < len; k++) if (!pred((unsigned char)s[i + k])) return 0;
    return 1;
}
static int is_upnum(int c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
static int is_alnum_(int c) { return isalnum(c) || c == '_'; }

int has_secret(const char *s, size_t n)
{
    size_t i;
    if (find_n(s, n, "PRIVATE KEY-----")) return 1;
    for (i = 0; i + 4 <= n; i++) {
        int left_ok = (i == 0) || !is_alnum_((unsigned char)s[i - 1]);
        if (!left_ok) continue;
        if (memcmp(s + i, "AKIA", 4) == 0 && run_of(s, n, i + 4, 16, is_upnum) &&
            (i + 20 == n || !is_alnum_((unsigned char)s[i + 20]))) return 1;
        if (i + 4 <= n && (memcmp(s + i, "ghp_", 4) == 0 || memcmp(s + i, "gho_", 4) == 0 ||
                           memcmp(s + i, "ghs_", 4) == 0) && run_of(s, n, i + 4, 36, is_alnum_)) return 1;
        if (i + 5 <= n && memcmp(s + i, "xox", 3) == 0 && strchr("bpas", s[i + 3]) && s[i + 4] == '-' &&
            run_of(s, n, i + 5, 10, is_alnum_)) return 1;
    }
    return 0;
}

/* Remove comment markers from one or more consecutive C/C++ comments. */
void clean_comment(const char *s, size_t n, sbuf *out)
{
    size_t i = 0;
    int blank_pending = 0;
    sb_clear(out);
    while (i < n) {
        size_t e = i, a, len;
        const char *l;
        while (e < n && s[e] != '\n') e++;
        l = s + i; len = e - i;
        /* trim left */
        a = 0;
        while (a < len && (l[a] == ' ' || l[a] == '\t' || l[a] == '\r')) a++;
        l += a; len -= a;
        if (len >= 3 && (memcmp(l, "/**", 3) == 0 || memcmp(l, "/*!", 3) == 0 || memcmp(l, "///", 3) == 0 ||
                         memcmp(l, "//!", 3) == 0)) { l += 3; len -= 3; }
        else if (len >= 2 && (memcmp(l, "/*", 2) == 0 || memcmp(l, "//", 2) == 0)) { l += 2; len -= 2; }
        else if (len >= 1 && l[0] == '*' && !(len >= 2 && l[1] == '/')) { l += 1; len -= 1; }
        /* trailing */
        while (len && (l[len - 1] == ' ' || l[len - 1] == '\t' || l[len - 1] == '\r')) len--;
        if (len >= 2 && l[len - 2] == '*' && l[len - 1] == '/') len -= 2;
        while (len && (l[len - 1] == '*' || l[len - 1] == ' ' || l[len - 1] == '\t')) len--;
        /* one leading space */
        if (len && l[0] == ' ') { l++; len--; }
        /* decorative lines of only *, -, = */
        {
            size_t k; int deco = len > 0;
            for (k = 0; k < len; k++) if (!strchr("*-=/ ", l[k])) { deco = 0; break; }
            if (deco) len = 0;
        }
        if (len == 0) { if (out->len) blank_pending = 1; }
        else {
            if (out->len) sb_puts(out, blank_pending ? "\n\n" : "\n");
            blank_pending = 0;
            sb_putn(out, l, len);
        }
        i = e + 1;
    }
    sb_cstr(out);
}

/* ---------------- config ---------------- */
void config_set(config *c, const char *name, const char *val)
{
    if (!smap_get(&c->vals, name)) {
        if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 256; c->order = xrealloc(c->order, c->cap * sizeof *c->order); }
        c->order[c->n++] = xstrdup(name);
    }
    smap_put(&c->vals, name, val);
}

void config_closed_prefix(config *c, const char *prefix)
{
    int i;
    for (i = 0; i < c->nclosed; i++) if (!strcmp(c->closed[i], prefix)) return;
    if (c->nclosed < 8) c->closed[c->nclosed++] = xstrdup(prefix);
}

static int is_ident_start(int ch) { return isalpha(ch) || ch == '_'; }
static int is_ident(int ch) { return isalnum(ch) || ch == '_'; }

/* Accepts a Kconfig .config ("CONFIG_X=y", "# CONFIG_X is not set") or a header
   of object-like defines ("#define configUSE_X 1", autoconf.h, FreeRTOSConfig.h). */
int config_load_text(config *c, const char *t, size_t n, const char *source)
{
    size_t i = 0;
    int got = 0, kconfig_style = 0;
    while (i < n) {
        size_t e = i, a, len, k;
        const char *l;
        while (e < n && t[e] != '\n') e++;
        l = t + i; len = e - i;
        a = 0; while (a < len && (l[a] == ' ' || l[a] == '\t')) a++;
        l += a; len -= a;
        while (len && (l[len - 1] == '\r' || l[len - 1] == ' ' || l[len - 1] == '\t')) len--;
        if (len > 9 && starts_with(l, "# CONFIG_") && find_n(l, len, " is not set")) {
            k = 2; while (k < len && is_ident((unsigned char)l[k])) k++;
            { char *nm = xstrndup(l + 2, k - 2); config_set(c, nm, "n"); free(nm); }
            got++; kconfig_style = 1;
        } else if (len > 7 && starts_with(l, "CONFIG_")) {
            k = 0; while (k < len && is_ident((unsigned char)l[k])) k++;
            if (k < len && l[k] == '=') {
                char *nm = xstrndup(l, k), *v = xstrndup(l + k + 1, len - k - 1);
                config_set(c, nm, v); free(nm); free(v);
                got++; kconfig_style = 1;
            }
        } else if (len > 8 && l[0] == '#') {
            size_t p = 1;
            while (p < len && (l[p] == ' ' || l[p] == '\t')) p++;
            if (len - p > 7 && memcmp(l + p, "define", 6) == 0 && (l[p + 6] == ' ' || l[p + 6] == '\t')) {
                size_t ns, ne, vs, vlen;
                p += 6;
                while (p < len && (l[p] == ' ' || l[p] == '\t')) p++;
                ns = p;
                if (p < len && is_ident_start((unsigned char)l[p])) {
                    while (p < len && is_ident((unsigned char)l[p])) p++;
                    ne = p;
                    if (p < len && l[p] == '(') { i = e + 1; continue; }   /* function-like: ignore */
                    vlen = trim_span(l + p, len - p, &vs);
                    {
                        char *nm = xstrndup(l + ns, ne - ns);
                        char *v = vlen ? xstrndup(l + p + vs, vlen) : xstrdup("1");
                        /* strip trailing comment and wrapping parens: "( 1 )" -> "1" */
                        char *cm = strstr(v, "/*"); if (!cm) cm = strstr(v, "//");
                        if (cm) { *cm = 0; }
                        {
                            size_t s0, L = trim_span(v, strlen(v), &s0);
                            memmove(v, v + s0, L); v[L] = 0;
                            while (L >= 2 && v[0] == '(' && v[L - 1] == ')') {
                                memmove(v, v + 1, L - 2); L -= 2; v[L] = 0;
                                L = trim_span(v, L, &s0); memmove(v, v + s0, L); v[L] = 0;
                            }
                            if (!L) { free(v); v = xstrdup("1"); }
                        }
                        if (!(ends_with(nm, "_H") || ends_with(nm, "_H_") || ends_with(nm, "_H__") || ends_with(nm, "_INCLUDED"))) {
                            config_set(c, nm, v);
                            smap_put(&c->predef, nm, v);
                            got++;
                        }
                        free(nm); free(v);
                    }
                }
            }
        }
        i = e + 1;
    }
    if (got) {
        c->loaded = 1;
        free(c->source);
        c->source = xstrdup(source);
        if (kconfig_style) config_closed_prefix(c, "CONFIG_");
    }
    return got;
}

void config_free(config *c)
{
    size_t i; int k;
    smap_free(&c->vals); smap_free(&c->predef);
    for (i = 0; i < c->n; i++) free(c->order[i]);
    free(c->order); free(c->source);
    for (k = 0; k < c->nclosed; k++) free(c->closed[k]);
    memset(c, 0, sizeof *c);
}

int config_defined(const config *c, const char *name)
{
    const char *v;
    int i;
    if (!c) return -1;
    v = smap_get(&c->predef, name);
    if (v) return v[0] ? 1 : 0;
    if (c->loaded && starts_with(name, "CONFIG_")) {
        v = smap_get(&c->vals, name);
        if (v) return (strcmp(v, "n") == 0 || strcmp(v, "m") == 0) ? 0 : 1;
        if (ends_with(name, "_MODULE")) {
            char *base = xstrndup(name, strlen(name) - 7);
            v = smap_get(&c->vals, base);
            free(base);
            if (v) return strcmp(v, "m") == 0;
        }
    }
    for (i = 0; i < c->nclosed; i++) if (starts_with(name, c->closed[i])) return 0;
    return -1;
}

int config_value(const config *c, const char *name, long long *out)
{
    const char *v;
    char *end;
    int d = config_defined(c, name);
    if (d == 0) { *out = 0; return 1; }
    if (d < 0) return 0;
    v = smap_get(&c->predef, name);
    if (!v) v = smap_get(&c->vals, name);
    if (!v) return 0;
    if (!strcmp(v, "y")) { *out = 1; return 1; }
    *out = strtoll(v, &end, 0);
    while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L') end++;
    return end != v && *end == 0;
}

void rootlist_add(rootlist *rl, const char *label, const char *path)
{
    if (rl->n == rl->cap) { rl->cap = rl->cap ? rl->cap * 2 : 8; rl->v = xrealloc(rl->v, rl->cap * sizeof *rl->v); }
    rl->v[rl->n].label = xstrdup(label);
    rl->v[rl->n].path = xstrdup(path);
    rl->v[rl->n].license = NULL;
    rl->n++;
}
