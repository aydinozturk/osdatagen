/*
 * cscan.c - lexical C/C++ chunker.
 *
 * No compiler, no build system: a single pass that understands comments,
 * string/char literals, preprocessor lines and brace depth.  Preprocessor
 * conditions are evaluated against the running system's configuration when
 * possible (#ifdef CONFIG_X, IS_ENABLED(), __BITS_PER_LONG == 64 ...); when
 * a condition cannot be decided the first branch is taken ("assumed").
 */
#include "osdg.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>

enum { K_NONE, K_FUNC, K_PROTO, K_STRUCT, K_UNION, K_ENUM, K_CLASS, K_TYPEDEF,
       K_MACRO, K_DATA, K_OTHER, K_TRANSPARENT };

static const char *kind_name(int k)
{
    switch (k) {
    case K_FUNC: return "function";   case K_PROTO: return "prototype";
    case K_STRUCT: return "struct";   case K_UNION: return "union";
    case K_ENUM: return "enum";       case K_CLASS: return "class";
    case K_TYPEDEF: return "typedef"; case K_MACRO: return "macro";
    default: return "other";
    }
}

/* ------------------------------------------------------------------ */
/* global indexes shared with the syscall pass                         */
/* ------------------------------------------------------------------ */
static smap g_proto;      /* function name -> one-line signature */

typedef struct {
    char *name, *abi, *cond, *pp, *path, *root, *defline;
    long long nr;
    long line;
} sysent;
static sysent *g_sys;
static size_t g_nsys, g_capsys;

const char *proto_lookup(const char *name) { return smap_get(&g_proto, name); }

/* ------------------------------------------------------------------ */
/* #if expression evaluator (tri-state: known value or unknown)        */
/* ------------------------------------------------------------------ */
typedef struct { char type; const char *p; size_t len; long long num; } etok;
typedef struct { etok *t; int n, i, err; const config *c; } ev;
typedef struct { int known; long long v; } tv;

static tv tv_unknown(void) { tv r; r.known = 0; r.v = 0; return r; }
/* two's complement wrap-around, never signed overflow */
static long long w_add(long long a, long long b) { return (long long)((unsigned long long)a + (unsigned long long)b); }
static long long w_sub(long long a, long long b) { return (long long)((unsigned long long)a - (unsigned long long)b); }
static long long w_mul(long long a, long long b) { return (long long)((unsigned long long)a * (unsigned long long)b); }
static tv tv_val(long long v) { tv r; r.known = 1; r.v = v; return r; }

static int etokenize(const char *s, etok *t, int max)
{
    int n = 0;
    const char *p = s;
    while (*p) {
        if (n >= max) return -1;
        if (isspace((unsigned char)*p)) { p++; continue; }
        if (isalpha((unsigned char)*p) || *p == '_') {
            const char *q = p;
            while (isalnum((unsigned char)*q) || *q == '_') q++;
            t[n].type = 'i'; t[n].p = p; t[n].len = (size_t)(q - p); t[n].num = 0; n++;
            p = q; continue;
        }
        if (isdigit((unsigned char)*p)) {
            char *end;
            unsigned long long v = strtoull(p, &end, 0);
            if (end == p) { p++; continue; }
            while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L') end++;
            t[n].type = 'n'; t[n].p = p; t[n].len = (size_t)(end - p); t[n].num = (long long)v; n++;
            p = end; continue;
        }
        if (*p == '\'') {                      /* char literal: unsupported -> unknown token */
            const char *q = p + 1;
            while (*q && *q != '\'') { if (*q == '\\' && q[1]) q++; q++; }
            if (*q) q++;
            t[n].type = 'u'; t[n].p = p; t[n].len = (size_t)(q - p); t[n].num = 0; n++;
            p = q; continue;
        }
        {
            static const char *two[] = { "&&", "||", "==", "!=", "<=", ">=", "<<", ">>", NULL };
            int k, L = 1;
            for (k = 0; two[k]; k++) if (p[0] == two[k][0] && p[1] == two[k][1]) { L = 2; break; }
            t[n].type = 'o'; t[n].p = p; t[n].len = (size_t)L; t[n].num = 0; n++;
            p += L;
        }
    }
    return n;
}

static int e_op(ev *e, const char *op)
{
    etok *t;
    if (e->i >= e->n) return 0;
    t = &e->t[e->i];
    return t->type == 'o' && t->len == strlen(op) && memcmp(t->p, op, t->len) == 0;
}

static int guard_like(const char *nm)
{
    return ends_with(nm, "_H") || ends_with(nm, "_H_") || ends_with(nm, "_H__") || ends_with(nm, "_INCLUDED") ||
           ends_with(nm, "_INCLUDED_") || ends_with(nm, "_HPP");
}

static tv p_cond(ev *e);

static tv p_primary(ev *e)
{
    etok *t;
    tv v;
    if (e->i >= e->n) { e->err = 1; return tv_unknown(); }
    t = &e->t[e->i];
    if (t->type == 'n') { e->i++; return tv_val(t->num); }
    if (e_op(e, "(")) {
        e->i++;
        v = p_cond(e);
        if (e_op(e, ")")) e->i++; else e->err = 1;
        return v;
    }
    if (e_op(e, "!")) { e->i++; v = p_primary(e); return v.known ? tv_val(!v.v) : tv_unknown(); }
    if (e_op(e, "-")) { e->i++; v = p_primary(e); return (v.known && v.v != LLONG_MIN) ? tv_val(-v.v) : tv_unknown(); }
    if (e_op(e, "+")) { e->i++; return p_primary(e); }
    if (e_op(e, "~")) { e->i++; v = p_primary(e); return v.known ? tv_val(~v.v) : tv_unknown(); }
    if (t->type == 'i') {
        char name[160];
        copy_str(name, sizeof name, t->p, t->len);
        e->i++;
        if (!strcmp(name, "defined")) {
            int par = 0, d;
            char nm[160];
            if (e_op(e, "(")) { par = 1; e->i++; }
            if (e->i >= e->n || e->t[e->i].type != 'i') { e->err = 1; return tv_unknown(); }
            copy_str(nm, sizeof nm, e->t[e->i].p, e->t[e->i].len);
            e->i++;
            if (par) { if (e_op(e, ")")) e->i++; else e->err = 1; }
            d = config_defined(e->c, nm);
            if (d < 0 && e->c && guard_like(nm)) d = 0;     /* include guards: not yet defined */
            return d < 0 ? tv_unknown() : tv_val(d);
        }
        if (e_op(e, "(")) {
            int which = 0, depth = 0;
            if (!strcmp(name, "IS_ENABLED") || !strcmp(name, "IS_REACHABLE")) which = 1;
            else if (!strcmp(name, "IS_BUILTIN")) which = 2;
            else if (!strcmp(name, "IS_MODULE")) which = 3;
            if (which && e->i + 2 < e->n && e->t[e->i + 1].type == 'i' &&
                e->t[e->i + 2].type == 'o' && e->t[e->i + 2].len == 1 && e->t[e->i + 2].p[0] == ')') {
                char nm[160], mod[180];
                int b, m;
                copy_str(nm, sizeof nm, e->t[e->i + 1].p, e->t[e->i + 1].len);
                e->i += 3;
                snprintf(mod, sizeof mod, "%s_MODULE", nm);
                b = config_defined(e->c, nm);
                m = config_defined(e->c, mod);
                if (which == 1) {
                    if (b == 1 || m == 1) return tv_val(1);
                    if (b == 0 && m == 0) return tv_val(0);
                    return tv_unknown();
                }
                if (which == 2) return b < 0 ? tv_unknown() : tv_val(b);
                return m < 0 ? tv_unknown() : tv_val(m);
            }
            /* unknown function-like macro: skip its argument list */
            do {
                if (e_op(e, "(")) depth++;
                else if (e_op(e, ")")) depth--;
                e->i++;
            } while (e->i < e->n && depth > 0);
            return tv_unknown();
        }
        if (!strcmp(name, "true")) return tv_val(1);
        if (!strcmp(name, "false")) return tv_val(0);
        {
            long long val;
            if (config_value(e->c, name, &val)) return tv_val(val);
        }
        return tv_unknown();
    }
    e->err = 1;
    e->i++;
    return tv_unknown();
}

static tv p_mul(ev *e)
{
    tv l = p_primary(e), r;
    while (e_op(e, "*") || e_op(e, "/") || e_op(e, "%")) {
        char op = e->t[e->i].p[0];
        e->i++;
        r = p_primary(e);
        if (l.known && r.known && (op == '*' || (r.v != 0 && !(r.v == -1 && l.v == LLONG_MIN))))
            l = tv_val(op == '*' ? w_mul(l.v, r.v) : op == '/' ? l.v / r.v : l.v % r.v);
        else l = tv_unknown();
    }
    return l;
}
static tv p_add(ev *e)
{
    tv l = p_mul(e), r;
    while (e_op(e, "+") || e_op(e, "-")) {
        char op = e->t[e->i].p[0];
        e->i++;
        r = p_mul(e);
        l = (l.known && r.known) ? tv_val(op == '+' ? w_add(l.v, r.v) : w_sub(l.v, r.v)) : tv_unknown();
    }
    return l;
}
static tv p_shift(ev *e)
{
    tv l = p_add(e), r;
    while (e_op(e, "<<") || e_op(e, ">>")) {
        int left = e->t[e->i].p[0] == '<';
        e->i++;
        r = p_add(e);
        if (l.known && r.known && r.v >= 0 && r.v < 63 && (left || l.v >= 0))
            l = tv_val(left ? (long long)((unsigned long long)l.v << r.v) : l.v >> r.v);
        else l = tv_unknown();
    }
    return l;
}
static tv p_rel(ev *e)
{
    tv l = p_shift(e), r;
    while (e_op(e, "<") || e_op(e, ">") || e_op(e, "<=") || e_op(e, ">=")) {
        const etok *t = &e->t[e->i];
        int lt = t->p[0] == '<', eq = t->len == 2;
        e->i++;
        r = p_shift(e);
        if (l.known && r.known)
            l = tv_val(lt ? (eq ? l.v <= r.v : l.v < r.v) : (eq ? l.v >= r.v : l.v > r.v));
        else l = tv_unknown();
    }
    return l;
}
static tv p_eq(ev *e)
{
    tv l = p_rel(e), r;
    while (e_op(e, "==") || e_op(e, "!=")) {
        int is_eq = e->t[e->i].p[0] == '=';
        e->i++;
        r = p_rel(e);
        l = (l.known && r.known) ? tv_val(is_eq ? l.v == r.v : l.v != r.v) : tv_unknown();
    }
    return l;
}
static tv p_band(ev *e)
{
    tv l = p_eq(e), r;
    while (e_op(e, "&")) { e->i++; r = p_eq(e); l = (l.known && r.known) ? tv_val(l.v & r.v) : tv_unknown(); }
    return l;
}
static tv p_bxor(ev *e)
{
    tv l = p_band(e), r;
    while (e_op(e, "^")) { e->i++; r = p_band(e); l = (l.known && r.known) ? tv_val(l.v ^ r.v) : tv_unknown(); }
    return l;
}
static tv p_bor(ev *e)
{
    tv l = p_bxor(e), r;
    while (e_op(e, "|")) { e->i++; r = p_bxor(e); l = (l.known && r.known) ? tv_val(l.v | r.v) : tv_unknown(); }
    return l;
}
static tv p_land(ev *e)
{
    tv l = p_bor(e), r;
    while (e_op(e, "&&")) {
        e->i++;
        r = p_bor(e);
        if ((l.known && !l.v) || (r.known && !r.v)) l = tv_val(0);
        else if (l.known && r.known) l = tv_val(1);
        else l = tv_unknown();
    }
    return l;
}
static tv p_lor(ev *e)
{
    tv l = p_land(e), r;
    while (e_op(e, "||")) {
        e->i++;
        r = p_land(e);
        if ((l.known && l.v) || (r.known && r.v)) l = tv_val(1);
        else if (l.known && r.known) l = tv_val(0);
        else l = tv_unknown();
    }
    return l;
}
static tv p_cond(ev *e)
{
    tv c = p_lor(e), a, b;
    if (!e_op(e, "?")) return c;
    e->i++;
    a = p_cond(e);
    if (e_op(e, ":")) e->i++; else { e->err = 1; return tv_unknown(); }
    b = p_cond(e);
    if (c.known) return c.v ? a : b;
    if (a.known && b.known && a.v == b.v) return a;
    return tv_unknown();
}

/* 1 = known value (in *out), 0 = unknown */
static int eval_value(const char *expr, const config *c, long long *out)
{
    etok toks[256];
    ev e;
    tv v;
    int n = etokenize(expr, toks, 256);
    if (n <= 0) return 0;
    e.t = toks; e.n = n; e.i = 0; e.err = 0; e.c = c;
    v = p_cond(&e);
    if (e.err || e.i != e.n || !v.known) return 0;
    *out = v.v;
    return 1;
}

/* 1 true, 0 false, -1 unknown */
static int eval_cond(const char *expr, const config *c)
{
    long long v;
    if (!eval_value(expr, c, &v)) return -1;
    return v != 0;
}

/* ------------------------------------------------------------------ */
/* header tokenizer & classification                                   */
/* ------------------------------------------------------------------ */
typedef struct { char type; size_t a, b; } ctok;
#define CT_MAX 1024

static void ct_add(ctok *t, int *n, char type, size_t a, size_t b)
{
    t[*n].type = type; t[*n].a = a; t[*n].b = b; (*n)++;
}

static int ctokenize(const char *s, size_t a, size_t b, ctok *t, int max)
{
    int n = 0, bol = 1;
    size_t i = a;
    while (i < b && n < max) {
        char c = s[i];
        if (c == '\n') { bol = 1; i++; continue; }
        if (isspace((unsigned char)c)) { i++; continue; }
        if (c == '#' && bol) {
            while (i < b && s[i] != '\n') { if (s[i] == '\\' && i + 1 < b) i++; i++; }
            continue;
        }
        if (c == '\\') { i++; continue; }
        bol = 0;
        if (c == '/' && i + 1 < b && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < b && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i = (i + 2 <= b) ? i + 2 : b;
            continue;
        }
        if (c == '/' && i + 1 < b && s[i + 1] == '/') { while (i < b && s[i] != '\n') i++; continue; }
        if (c == '"' || c == '\'') {
            size_t st = i++;
            while (i < b && s[i] != c && s[i] != '\n') { if (s[i] == '\\') i++; i++; }
            if (i < b && s[i] == c) i++;
            if (i > b) i = b;
            ct_add(t, &n, 's', st, i);
            continue;
        }
        if (isalpha((unsigned char)c) || c == '_' || c == '$') {
            size_t st = i;
            while (i < b && (isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '$')) i++;
            ct_add(t, &n, 'i', st, i);
            continue;
        }
        if (isdigit((unsigned char)c)) {
            size_t st = i;
            while (i < b && (isalnum((unsigned char)s[i]) || s[i] == '.' || s[i] == '_')) i++;
            ct_add(t, &n, 'n', st, i);
            continue;
        }
        if (i + 1 < b && ((c == ':' && s[i + 1] == ':') || (c == '[' && s[i + 1] == '[') ||
                          (c == ']' && s[i + 1] == ']') || (c == '-' && s[i + 1] == '>'))) {
            ct_add(t, &n, 'p', i, i + 2);
            i += 2;
            continue;
        }
        ct_add(t, &n, 'p', i, i + 1);
        i++;
    }
    return n;
}

static int tk_is(const char *s, const ctok *t, const char *w)
{
    size_t L = strlen(w);
    return t->type == 'i' && t->b - t->a == L && memcmp(s + t->a, w, L) == 0;
}
static int tk_p(const char *s, const ctok *t, const char *p)
{
    size_t L = strlen(p);
    return t->type == 'p' && t->b - t->a == L && memcmp(s + t->a, p, L) == 0;
}
static int tk_in(const char *s, const ctok *t, const char *const *list)
{
    int k;
    if (t->type != 'i') return 0;
    for (k = 0; list[k]; k++) if (tk_is(s, t, list[k])) return 1;
    return 0;
}

static const char *const QUALS[] = {
    "static", "extern", "const", "volatile", "inline", "register", "typedef", "_Thread_local",
    "__extension__", "constexpr", "export", "virtual", "explicit", "friend", "mutable", NULL };
static const char *const TYPEKW[] = {
    "void", "char", "short", "int", "long", "float", "double", "signed", "unsigned", "_Bool", "bool",
    "struct", "union", "enum", "class", "auto", "if", "for", "while", "switch", "return", "sizeof",
    "typeof", "__typeof__", "decltype", "alignof", "_Alignof", "do", "else", "case", "goto", "new",
    "delete", "defined", NULL };
static const char *const ATTRS[] = {
    "__attribute__", "__attribute", "__declspec", "__printf", "__scanf", "__aligned", "__section",
    "__alloc_size", "__printflike", "__scanflike", "__acquires", "__releases", "__must_hold",
    "__deprecated_msg", "__diagnose_if", "_Pragma", "alignas", "_Alignas", "asm", "__asm", "__asm__",
    "DECLSPEC_ALIGN", "__nonnull", "__format_arg", NULL };

static int has_lower(const char *s, size_t a, size_t b)
{
    size_t i;
    for (i = a; i < b; i++) if (s[i] >= 'a' && s[i] <= 'z') return 1;
    return 0;
}

/* identifier at t[k] followed by '(' at t[k+1] that is an attribute, not a function name */
static int attr_like(const char *s, const ctok *t, int k, int n)
{
    size_t L = t[k].b - t[k].a;
    const char *p = s + t[k].a;
    if (tk_in(s, &t[k], ATTRS)) return 1;
    if (k + 2 < n && tk_p(s, &t[k + 2], "(")) return 1;                 /* name((...)) */
    if (L >= 3 && p[0] == '_' && p[L - 1] == '_' && !(L >= 2 && p[1] == '_')) return 1; /* SAL _In_() */
    if (L >= 3 && p[0] == '_' && p[1] == '_' && !has_lower(s, t[k].a, t[k].b)) return 1; /* __API_AVAILABLE */
    return 0;
}

static int skip_group(const char *s, const ctok *t, int k, int n)    /* t[k] is '(' ; returns index after ')' */
{
    int d = 0;
    for (; k < n; k++) {
        if (tk_p(s, &t[k], "(")) d++;
        else if (tk_p(s, &t[k], ")")) { d--; if (d == 0) return k + 1; }
    }
    return n;
}

static void tok_text(const char *s, const ctok *t, char *out, size_t outsz)
{
    copy_str(out, outsz, s + t->a, t->b - t->a);
}

/* finds the function name before the first non-attribute top-level '(' group */
static int find_func_name(const char *s, const ctok *t, int n, int *name_k, int *grp_k)
{
    int k, depth = 0, brk = 0;
    for (k = 0; k < n; k++) {
        if (tk_p(s, &t[k], "[")) { brk++; continue; }
        if (tk_p(s, &t[k], "]")) { if (brk) brk--; continue; }
        if (brk) continue;                         /* array bounds: a[MACRO(x)] */
        if (tk_p(s, &t[k], "(")) {
            if (depth == 0 && k > 0 && t[k - 1].type == 'i' && !tk_in(s, &t[k - 1], TYPEKW)) {
                if (attr_like(s, t, k - 1, n)) { k = skip_group(s, t, k, n) - 1; continue; }
                *name_k = k - 1; *grp_k = k;
                return 1;
            }
            depth++;
        } else if (tk_p(s, &t[k], ")")) {
            if (depth) depth--;
        }
    }
    return 0;
}

typedef struct { int kind; char name[256]; char tag[256]; int typedef_agg; } hinfo;

static int all_quals_before(const char *s, const ctok *t, int upto)
{
    int k;
    for (k = 0; k < upto; k++) if (!tk_in(s, &t[k], QUALS)) return 0;
    return 1;
}

static void name_from_func(const char *s, const ctok *t, int n, int term, hinfo *h)
{
    int nk, gk, start;
    char nm[256];
    if (!find_func_name(s, t, n, &nk, &gk)) { h->kind = term == '{' ? K_OTHER : K_NONE; return; }
    start = nk;
    tok_text(s, &t[nk], nm, sizeof nm);
    /* C++ qualified names A::B, destructors ~A */
    while (start >= 2 && tk_p(s, &t[start - 1], "::") && t[start - 2].type == 'i') start -= 2;
    if (start >= 1 && tk_p(s, &t[start - 1], "~")) start--;
    if (start != nk) {
        size_t a = t[start].a, b = t[nk].b;
        copy_str(nm, sizeof nm, s + a, b - a);
    }
    if (start == 0) {
        /* no return type: syscall definers, C++ constructors, else a macro call */
        int k;
        const char *defs[] = { "SYSCALL_DEFINE", "COMPAT_SYSCALL_DEFINE", NULL };
        for (k = 0; defs[k]; k++) {
            size_t L = strlen(defs[k]);
            if (strlen(nm) == L + 1 && strncmp(nm, defs[k], L) == 0 && isdigit((unsigned char)nm[L]) &&
                gk + 1 < n && t[gk + 1].type == 'i') {
                char arg[200];
                tok_text(s, &t[gk + 1], arg, sizeof arg);
                snprintf(h->name, sizeof h->name, "%s%s", k == 0 ? "sys_" : "compat_sys_", arg);
                h->kind = term == '{' ? K_FUNC : K_NONE;
                return;
            }
        }
        if (!strstr(nm, "::")) { h->kind = term == '{' ? K_OTHER : K_NONE; return; }
    } else if (all_quals_before(s, t, start) && !has_lower(s, t[nk].a, t[nk].b)) {
        h->kind = term == '{' ? K_OTHER : K_NONE;      /* static DEFINE_MUTEX(x) */
        return;
    }
    copy_str(h->name, sizeof h->name, nm, strlen(nm));
    h->kind = term == '{' ? K_FUNC : K_PROTO;
}

static void classify(const char *s, size_t a, size_t b, int term, int has_eq, hinfo *h)
{
    static ctok t[CT_MAX];
    int n = ctokenize(s, a, b, t, CT_MAX), k = 0, is_td = 0, agg = 0;
    memset(h, 0, sizeof *h);
    h->kind = K_NONE;
    if (n == 0) { h->kind = term == '{' ? K_OTHER : K_NONE; return; }

    if (term == '{') {
        if (n == 2 && tk_is(s, &t[0], "extern") && t[1].type == 's') { h->kind = K_TRANSPARENT; return; }
        if (tk_is(s, &t[0], "namespace") || (n > 1 && tk_is(s, &t[0], "inline") && tk_is(s, &t[1], "namespace")))
            { h->kind = K_TRANSPARENT; return; }
        if (has_eq) { h->kind = K_DATA; return; }
    } else if (has_eq) {
        return;                                    /* variable definition */
    }

    /* skip leading qualifiers / attributes / templates */
    while (k < n) {
        if (tk_is(s, &t[k], "typedef")) { is_td = 1; k++; continue; }
        if (tk_in(s, &t[k], QUALS)) { k++; continue; }
        if (t[k].type == 'i' && k + 1 < n && tk_p(s, &t[k + 1], "(") && attr_like(s, t, k, n))
            { k = skip_group(s, t, k + 1, n); continue; }
        if (tk_p(s, &t[k], "[[")) { while (k < n && !tk_p(s, &t[k], "]]")) k++; k++; continue; }
        if (tk_is(s, &t[k], "template") && k + 1 < n && tk_p(s, &t[k + 1], "<")) {
            int d = 0;
            for (k = k + 1; k < n; k++) {
                if (tk_p(s, &t[k], "<")) d++;
                else if (tk_p(s, &t[k], ">")) { if (--d == 0) { k++; break; } }
            }
            continue;
        }
        if (t[k].type == 'i' && t[k].b - t[k].a > 2 && s[t[k].a] == '_' && s[t[k].a + 1] == '_' &&
            !(k + 1 < n && tk_p(s, &t[k + 1], "("))) {
            /* bare attribute macro like __init, __must_check: skip only before struct/union/enum */
            int j = k + 1;
            if (j < n && (tk_is(s, &t[j], "struct") || tk_is(s, &t[j], "union") || tk_is(s, &t[j], "enum")))
                { k++; continue; }
        }
        break;
    }
    if (k >= n) { h->kind = term == '{' ? K_OTHER : K_NONE; return; }

    if (tk_is(s, &t[k], "struct")) agg = K_STRUCT;
    else if (tk_is(s, &t[k], "union")) agg = K_UNION;
    else if (tk_is(s, &t[k], "enum")) agg = K_ENUM;
    else if (tk_is(s, &t[k], "class")) agg = K_CLASS;

    if (term == '{' && agg) {
        int j = k + 1, tag_a = -1, tag_b = -1;
        if (agg == K_ENUM && j < n && (tk_is(s, &t[j], "class") || tk_is(s, &t[j], "struct"))) j++;
        while (j < n) {   /* attributes between keyword and tag */
            if (t[j].type == 'i' && j + 1 < n && tk_p(s, &t[j + 1], "(") && attr_like(s, t, j, n))
                { j = skip_group(s, t, j + 1, n); continue; }
            if (tk_p(s, &t[j], "[[")) { while (j < n && !tk_p(s, &t[j], "]]")) j++; j++; continue; }
            break;
        }
        if (j < n && t[j].type == 'i') {
            tag_a = j; tag_b = j;
            while (tag_b + 2 < n && tk_p(s, &t[tag_b + 1], "::") && t[tag_b + 2].type == 'i') tag_b += 2;
            j = tag_b + 1;
        }
        while (j < n && t[j].type == 'i' && (tk_is(s, &t[j], "final") ||
               (j + 1 < n && tk_p(s, &t[j + 1], "(") && attr_like(s, t, j, n)))) {
            j = tk_is(s, &t[j], "final") ? j + 1 : skip_group(s, t, j + 1, n);
        }
        if (j >= n || tk_p(s, &t[j], ":")) {
            int bad = 0, q;
            for (q = j; q < n; q++) if (tk_p(s, &t[q], "(")) { bad = 1; break; }
            if (!bad) {
                h->kind = agg;
                h->typedef_agg = is_td;
                if (tag_a >= 0) copy_str(h->tag, sizeof h->tag, s + t[tag_a].a, t[tag_b].b - t[tag_a].a);
                copy_str(h->name, sizeof h->name, h->tag, strlen(h->tag));
                return;
            }
        }
    }

    if (term == ';' && is_td) {
        int q, depth = 0, last = -1;
        /* function-pointer typedef: ( [attrs] * NAME ) */
        for (q = 0; q + 1 < n; q++) {
            if (tk_p(s, &t[q], "(")) {
                int r = q + 1;
                while (r < n && t[r].type == 'i') r++;
                if (r + 1 < n && (tk_p(s, &t[r], "*") || tk_p(s, &t[r], "^")) && t[r + 1].type == 'i') {
                    tok_text(s, &t[r + 1], h->name, sizeof h->name);
                    h->kind = K_TYPEDEF;
                    return;
                }
            }
        }
        for (q = 0; q < n; q++) {
            if (tk_p(s, &t[q], "(") || tk_p(s, &t[q], "[")) depth++;
            else if (tk_p(s, &t[q], ")") || tk_p(s, &t[q], "]")) { if (depth) depth--; }
            else if (depth == 0 && tk_p(s, &t[q], ",")) break;
            else if (depth == 0 && t[q].type == 'i' && !tk_in(s, &t[q], QUALS) &&
                     !(q + 1 < n && tk_p(s, &t[q + 1], "(") && attr_like(s, t, q, n))) last = q;
        }
        if (last >= 0 && !tk_in(s, &t[last], TYPEKW)) {
            tok_text(s, &t[last], h->name, sizeof h->name);
            h->kind = K_TYPEDEF;
        }
        return;
    }
    if (is_td) { h->kind = term == '{' ? K_OTHER : K_NONE; return; }

    name_from_func(s, t, n, term, h);
}

/* declarator name after "} ... ;" of a typedef'd aggregate */
static void tail_name(const char *s, size_t a, size_t b, char *out, size_t outsz)
{
    static ctok t[CT_MAX];
    int n = ctokenize(s, a, b, t, CT_MAX), q, depth = 0, last = -1;
    out[0] = 0;
    for (q = 0; q < n; q++) {
        if (tk_p(s, &t[q], "(") || tk_p(s, &t[q], "[")) depth++;
        else if (tk_p(s, &t[q], ")") || tk_p(s, &t[q], "]")) { if (depth) depth--; }
        else if (depth == 0 && tk_p(s, &t[q], ",")) break;
        else if (depth == 0 && t[q].type == 'i' && !tk_in(s, &t[q], QUALS) &&
                 !(q + 1 < n && tk_p(s, &t[q + 1], "(") && attr_like(s, t, q, n))) last = q;
    }
    if (last >= 0) tok_text(s, &t[last], out, outsz);
}

static void first_ident(const char *s, size_t a, size_t b, char *out, size_t outsz)
{
    static ctok t[16];
    int n = ctokenize(s, a, b, t, 16), q;
    out[0] = 0;
    for (q = 0; q < n; q++) if (t[q].type == 'i') { tok_text(s, &t[q], out, outsz); return; }
}

/* one-line signature, comments removed, whitespace collapsed */
static void make_sig(const char *s, size_t a, size_t b, sbuf *out)
{
    size_t i = a;
    int space = 0;
    sb_clear(out);
    while (i < b && out->len < 480) {
        char c = s[i];
        if (c == '/' && i + 1 < b && s[i + 1] == '*') {
            i += 2; while (i + 1 < b && !(s[i] == '*' && s[i + 1] == '/')) i++;
            i += 2; space = 1; continue;
        }
        if (c == '/' && i + 1 < b && s[i + 1] == '/') { while (i < b && s[i] != '\n') i++; space = 1; continue; }
        if (c == '#' && (i == a || s[i - 1] == '\n')) { while (i < b && s[i] != '\n') i++; continue; }
        if (isspace((unsigned char)c) || c == '\\') { space = 1; i++; continue; }
        if (space && out->len) sb_putc(out, ' ');
        space = 0;
        sb_putc(out, c);
        i++;
    }
    sb_cstr(out);
}

/* ------------------------------------------------------------------ */
/* scanner state                                                       */
/* ------------------------------------------------------------------ */
#define PP_MAX 64
typedef struct {
    int parent_active, active, taken, guard, tri;
    char *cond;
    char guard_name[160];
} ppframe;

typedef struct { char *name, *value, *cond, *pp; long line; } sdef;

typedef struct {
    const char *s; size_t n, i; long line;
    const cscan_opts *o;
    const char *rel, *root, *license, *license_from;
    ppframe st[PP_MAX]; int sp, overflow, pending_guard;
    int at_bol;
    int in_stmt; size_t stmt_start; long stmt_line;
    int depth, paren, tdepth, has_eq, agg_closed;
    size_t open_pos, close_pos, first_paren;
    int mc_pending; long mc_line;     /* "MACRO(args)" line without ';' */
    hinfo h;
    int sdoc; size_t sdoc_s, sdoc_e;
    long last_end_line;
    int have_doc; size_t doc_s, doc_e; long doc_line, doc_e_line, doc_anchor_line;
    sdef *defs; size_t ndefs, capdefs;
} scan;

static int is_active(const scan *S) { return S->overflow == 0 && (S->sp == 0 || S->st[S->sp - 1].active); }

static const char *build_cond(const scan *S, sbuf *out)
{
    int k, any = 0, assumed = 0;
    sb_clear(out);
    for (k = 0; k < S->sp; k++) {
        const ppframe *f = &S->st[k];
        if (f->guard || !f->cond) continue;
        if (out->len < 1024) {
            int wrap = strpbrk(f->cond, "&|?") != NULL;
            if (out->len) sb_puts(out, " && ");
            if (wrap) sb_putc(out, '(');
            sb_puts(out, f->cond);
            if (wrap) sb_putc(out, ')');
        }
        any = 1;
        if (f->tri < 0) assumed = 1;
    }
    sb_cstr(out);
    return !any ? NULL : assumed ? "assumed" : "resolved";
}

static int is_license_doc(const char *d)
{
    return strstr(d, "Copyright") || strstr(d, "SPDX-License-Identifier") || strstr(d, "Permission is hereby granted") ||
           strstr(d, "Redistribution and use") || strstr(d, "General Public License") || strstr(d, "Licensed under") ||
           strstr(d, "APPLE_LICENSE_HEADER") || strstr(d, "@APPLE_OSREFERENCE");
}

static void emit_chunk(scan *S, int kind, const char *name, size_t a, size_t b, long l1, long l2, const char *tag)
{
    record r;
    sbuf doc, cond;
    if (!name || !name[0]) return;
    if (b - a > S->o->max_chunk) { g_st.chunk_too_large++; return; }
    memset(&r, 0, sizeof r);
    sb_init(&doc); sb_init(&cond);
    if (S->sdoc && S->sdoc_e > S->sdoc_s) {
        clean_comment(S->s + S->sdoc_s, S->sdoc_e - S->sdoc_s, &doc);
        if (is_license_doc(doc.p)) sb_clear(&doc);
    }
    r.source = "code";
    r.kind = kind_name(kind);
    r.symbol = name;
    r.path = S->rel;
    r.root = S->root;
    r.line_start = l1;
    r.line_end = l2;
    r.doc = doc.p ? doc.p : "";
    r.doc_len = doc.len;
    r.code = S->s + a;
    r.code_len = b - a;
    r.license = S->license;
    r.license_from = S->license_from;
    r.pp = build_cond(S, &cond);
    r.cond = cond.len ? cond.p : NULL;
    if (tag && tag[0] && strcmp(tag, name) != 0) rec_extra(&r, "tag", tag);
    emit(&r);
    sb_free(&doc); sb_free(&cond);
}

static void reset_stmt(scan *S)
{
    S->in_stmt = 0;
    S->paren = 0;
    S->has_eq = 0;
    S->agg_closed = 0;
    S->mc_pending = 0;
    S->h.kind = K_NONE;
    S->sdoc = 0;
    S->last_end_line = S->line;
}

static int doc_attaches(const scan *S, long line_at_pos)
{
    return S->have_doc && S->doc_line != S->last_end_line && line_at_pos - S->doc_anchor_line <= 1;
}

static void begin_stmt(scan *S)
{
    if (S->in_stmt) return;
    S->in_stmt = 1;
    S->stmt_start = S->i;
    S->stmt_line = S->line;
    S->paren = 0; S->has_eq = 0; S->agg_closed = 0;
    S->first_paren = (size_t)-1; S->mc_pending = 0;
    memset(&S->h, 0, sizeof S->h);
    S->sdoc = doc_attaches(S, S->line);
    if (S->sdoc) { S->sdoc_s = S->doc_s; S->sdoc_e = S->doc_e; }
    S->have_doc = 0;
    S->pending_guard = -1;
}

static void note_comment(scan *S, size_t cs, size_t ce, long cline)
{
    if (S->depth > 0 || S->in_stmt) return;
    if (cline == S->last_end_line) { S->have_doc = 0; return; }   /* trailing comment */
    if (S->have_doc && cline - S->doc_e_line <= 1) S->doc_e = ce;
    else { S->have_doc = 1; S->doc_s = cs; S->doc_e = ce; S->doc_line = cline; }
    S->doc_e_line = S->line;          /* line where the comment ends */
    S->doc_anchor_line = S->line;
}

static void store_proto(const char *name, const char *s, size_t a, size_t b)
{
    sbuf sig;
    sb_init(&sig);
    make_sig(s, a, b, &sig);
    if (sig.len) smap_put_new(&g_proto, name, sig.p);
    sb_free(&sig);
}

/* ------------------------------------------------------------------ */
/* preprocessor                                                        */
/* ------------------------------------------------------------------ */
static void pp_push(scan *S, int tri, const char *cond)
{
    ppframe *f;
    int parent = is_active(S);
    if (S->sp >= PP_MAX) { S->overflow++; g_st.cond_overflow++; return; }
    f = &S->st[S->sp++];
    memset(f, 0, sizeof *f);
    f->parent_active = parent;
    if (!parent) { f->active = 0; f->taken = 1; return; }
    f->tri = tri;
    f->cond = cond ? xstrdup(cond) : NULL;
    if (tri == 0) { f->active = 0; f->taken = 0; }
    else { f->active = 1; f->taken = 1; }
}

static void add_def(scan *S, const char *name, const char *value, long line)
{
    sbuf c;
    sdef *d;
    const char *pp;
    if (S->ndefs == S->capdefs) {
        S->capdefs = S->capdefs ? S->capdefs * 2 : 128;
        S->defs = xrealloc(S->defs, S->capdefs * sizeof *S->defs);
    }
    sb_init(&c);
    pp = build_cond(S, &c);
    d = &S->defs[S->ndefs++];
    d->name = xstrdup(name);
    d->value = xstrdup(value);
    d->cond = c.len ? xstrdup(c.p) : NULL;
    d->pp = pp ? xstrdup(pp) : NULL;
    d->line = line;
    sb_free(&c);
}

static void directive(scan *S)
{
    const char *s = S->s;
    size_t n = S->n, start = S->i, j = S->i + 1, text_end, p, q;
    long line0 = S->line, line_last;
    int was_active = is_active(S), consumed_nl = 0, toplevel;
    sbuf t;
    char dname[32];
    const char *d, *rest;

    sb_init(&t);
    while (j < n) {
        char c = s[j];
        if (c == '\\' && j + 1 < n && s[j + 1] == '\n') { j += 2; S->line++; sb_putc(&t, ' '); continue; }
        if (c == '\\' && j + 2 < n && s[j + 1] == '\r' && s[j + 2] == '\n') { j += 3; S->line++; sb_putc(&t, ' '); continue; }
        if (c == '\n') break;
        if (c == '/' && j + 1 < n && s[j + 1] == '*') {
            j += 2;
            while (j < n && !(s[j] == '*' && j + 1 < n && s[j + 1] == '/')) { if (s[j] == '\n') S->line++; j++; }
            j = (j < n) ? j + 2 : n;
            sb_putc(&t, ' ');
            continue;
        }
        if (c == '/' && j + 1 < n && s[j + 1] == '/') { while (j < n && s[j] != '\n') j++; break; }
        if (c != '\r') sb_putc(&t, c);
        j++;
    }
    text_end = j;
    line_last = S->line;
    if (j < n) { j++; S->line++; consumed_nl = 1; }
    (void)consumed_nl;
    S->i = j;
    S->at_bol = 1;

    d = sb_cstr(&t);
    p = 0;
    while (d[p] == ' ' || d[p] == '\t') p++;
    q = p;
    while (isalpha((unsigned char)d[q])) q++;
    copy_str(dname, sizeof dname, d + p, q - p);
    while (d[q] == ' ' || d[q] == '\t') q++;
    rest = d + q;
    if (S->in_stmt && S->mc_pending && S->depth == 0) reset_stmt(S);
    toplevel = (S->depth == 0 && !S->in_stmt);

    if (!strcmp(dname, "if") || !strcmp(dname, "ifdef") || !strcmp(dname, "ifndef")) {
        const config *cfg = S->o->cfg;
        if (!strcmp(dname, "if")) {
            size_t rs, rl = trim_span(rest, strlen(rest), &rs);
            char *expr = xstrndup(rest + rs, rl);
            pp_push(S, was_active ? eval_cond(expr, cfg) : 0, expr);
            if (was_active && !S->overflow && S->sp && S->st[S->sp - 1].tri == 1 && starts_with(expr, "!defined(")) {
                char nm[160];
                size_t k = 9;
                while (expr[k] && (isalnum((unsigned char)expr[k]) || expr[k] == '_')) k++;
                copy_str(nm, sizeof nm, expr + 9, k - 9);
                if (guard_like(nm)) { ppframe *f = &S->st[S->sp - 1]; f->guard = 1; free(f->cond); f->cond = NULL; }
            }
            free(expr);
            S->pending_guard = -1;
        } else {
            char nm[160], cond[200];
            size_t k = 0;
            int dd;
            while (rest[k] && (isalnum((unsigned char)rest[k]) || rest[k] == '_')) k++;
            copy_str(nm, sizeof nm, rest, k);
            dd = was_active ? config_defined(cfg, nm) : 0;
            if (dname[2] == 'n') {   /* ifndef */
                snprintf(cond, sizeof cond, "!defined(%s)", nm);
                pp_push(S, dd < 0 ? -1 : !dd, cond);
                if (was_active && toplevel && S->sp > 0 && !S->overflow) {
                    copy_str(S->st[S->sp - 1].guard_name, sizeof S->st[S->sp - 1].guard_name, nm, strlen(nm));
                    S->pending_guard = S->sp - 1;
                } else S->pending_guard = -1;
            } else {
                snprintf(cond, sizeof cond, "defined(%s)", nm);
                pp_push(S, dd, cond);
                S->pending_guard = -1;
            }
        }
        if (toplevel && S->have_doc && line0 - S->doc_anchor_line <= 1) S->doc_anchor_line = line_last;
    } else if (!strcmp(dname, "elif") || !strcmp(dname, "elifdef") || !strcmp(dname, "elifndef")) {
        S->pending_guard = -1;
        if (!S->overflow && S->sp) {
            ppframe *f = &S->st[S->sp - 1];
            if (f->parent_active) {
                f->guard = 0;
                if (f->taken) { f->active = 0; free(f->cond); f->cond = NULL; }
                else {
                    size_t rs, rl = trim_span(rest, strlen(rest), &rs);
                    char *expr;
                    int tri;
                    if (dname[4]) {   /* elifdef / elifndef (C23) */
                        sbuf e2; sb_init(&e2);
                        sb_printf(&e2, "%sdefined(%.*s)", dname[4] == 'n' ? "!" : "", (int)rl, rest + rs);
                        expr = xstrdup(e2.p); sb_free(&e2);
                    } else expr = xstrndup(rest + rs, rl);
                    tri = eval_cond(expr, S->o->cfg);
                    free(f->cond);
                    f->cond = expr;
                    f->tri = tri;
                    if (tri == 0) f->active = 0; else { f->active = 1; f->taken = 1; }
                }
            }
        }
        if (toplevel && S->have_doc && line0 - S->doc_anchor_line <= 1) S->doc_anchor_line = line_last;
    } else if (!strcmp(dname, "else")) {
        S->pending_guard = -1;
        if (!S->overflow && S->sp) {
            ppframe *f = &S->st[S->sp - 1];
            if (f->parent_active) {
                f->guard = 0;
                if (f->taken) { f->active = 0; free(f->cond); f->cond = NULL; }
                else {
                    sbuf c2; sb_init(&c2);
                    sb_printf(&c2, "!(%s)", f->cond ? f->cond : "?");
                    free(f->cond);
                    f->cond = xstrdup(c2.p);
                    sb_free(&c2);
                    f->active = 1; f->taken = 1; f->tri = 1;
                }
            }
        }
        if (toplevel && S->have_doc && line0 - S->doc_anchor_line <= 1) S->doc_anchor_line = line_last;
    } else if (!strcmp(dname, "endif")) {
        S->pending_guard = -1;
        if (S->overflow) S->overflow--;
        else if (S->sp) { free(S->st[S->sp - 1].cond); S->sp--; }
        if (toplevel && S->have_doc && line0 - S->doc_anchor_line <= 1) S->doc_anchor_line = line_last;
    } else if (was_active && !strcmp(dname, "define")) {
        char nm[160];
        size_t k = 0;
        int is_func, is_guard = 0;
        while (rest[k] && (isalnum((unsigned char)rest[k]) || rest[k] == '_')) k++;
        copy_str(nm, sizeof nm, rest, k);
        is_func = rest[k] == '(';
        if (S->pending_guard >= 0 && S->pending_guard == S->sp - 1 && !strcmp(nm, S->st[S->sp - 1].guard_name)) {
            ppframe *f = &S->st[S->sp - 1];
            f->guard = 1; f->tri = 1;
            free(f->cond); f->cond = NULL;
            is_guard = 1;
        }
        S->pending_guard = -1;
        if (toplevel && nm[0]) {
            if (is_func && !is_guard) {
                S->sdoc = doc_attaches(S, line0);
                if (S->sdoc) { S->sdoc_s = S->doc_s; S->sdoc_e = S->doc_e; }
                emit_chunk(S, K_MACRO, nm, start, text_end, line0, line_last, NULL);
                S->sdoc = 0;
            }
            S->have_doc = 0;
            S->last_end_line = line_last;
        }
        if (!is_func && nm[0] && S->o->syscall_abi) {
            size_t vs, vl = trim_span(rest + k, strlen(rest + k), &vs);
            char *val = xstrndup(rest + k + vs, vl);
            add_def(S, nm, val, line0);
            free(val);
        }
    } else if (was_active) {
        S->pending_guard = -1;
        if (toplevel) S->have_doc = 0;   /* #include, #undef, #pragma ... break doc adjacency */
    }
    sb_free(&t);
}

static void skip_inactive_line(scan *S)
{
    const char *s = S->s;
    size_t n = S->n, j = S->i;
    while (j < n && (s[j] == ' ' || s[j] == '\t' || s[j] == '\r' || s[j] == '\f')) j++;
    if (j < n && s[j] == '#') { S->i = j; directive(S); return; }
    while (j < n && s[j] != '\n') {
        if (s[j] == '\\' && j + 1 < n && s[j + 1] == '\n') { j += 2; S->line++; continue; }
        j++;
    }
    if (j < n) { j++; S->line++; }
    S->i = j;
    S->at_bol = 1;
}

/* ------------------------------------------------------------------ */
/* code structure                                                      */
/* ------------------------------------------------------------------ */
static void open_brace(scan *S)
{
    if (S->agg_closed) { S->h.kind = K_DATA; S->depth = 1; return; }
    classify(S->s, S->stmt_start, S->i, '{', S->has_eq, &S->h);
    if (S->h.kind == K_TRANSPARENT) { S->tdepth++; reset_stmt(S); return; }
    S->depth = 1;
    S->open_pos = S->i;
    if (S->h.kind == K_FUNC) store_proto(S->h.name, S->s, S->stmt_start, S->i);
}

static void body_closed(scan *S)
{
    size_t end = S->i + 1;
    switch (S->h.kind) {
    case K_FUNC:
        emit_chunk(S, K_FUNC, S->h.name, S->stmt_start, end, S->stmt_line, S->line, NULL);
        reset_stmt(S);
        break;
    case K_STRUCT: case K_UNION: case K_ENUM: case K_CLASS: case K_DATA:
        S->agg_closed = 1;
        S->close_pos = end;
        break;
    default:
        reset_stmt(S);
        break;
    }
}

static void stmt_semicolon(scan *S)
{
    size_t end = S->i + 1;
    if (S->agg_closed) {
        int k = S->h.kind;
        if (k == K_STRUCT || k == K_UNION || k == K_ENUM || k == K_CLASS) {
            char sym[256];
            sym[0] = 0;
            if (S->h.typedef_agg) tail_name(S->s, S->close_pos, S->i, sym, sizeof sym);
            if (!sym[0]) copy_str(sym, sizeof sym, S->h.tag, strlen(S->h.tag));
            if (!sym[0] && k == K_ENUM) {
                char first[200];
                first_ident(S->s, S->open_pos + 1, S->close_pos, first, sizeof first);
                if (first[0]) snprintf(sym, sizeof sym, "enum{%s}", first);
            }
            emit_chunk(S, k, sym, S->stmt_start, end, S->stmt_line, S->line, S->h.tag);
        }
        reset_stmt(S);
        return;
    }
    classify(S->s, S->stmt_start, S->i, ';', S->has_eq, &S->h);
    if (S->h.kind == K_PROTO) {
        store_proto(S->h.name, S->s, S->stmt_start, S->i);
        emit_chunk(S, K_PROTO, S->h.name, S->stmt_start, end, S->stmt_line, S->line, NULL);
    } else if (S->h.kind == K_TYPEDEF) {
        emit_chunk(S, K_TYPEDEF, S->h.name, S->stmt_start, end, S->stmt_line, S->line, NULL);
    }
    reset_stmt(S);
}

static void skip_literal(scan *S, char q)
{
    const char *s = S->s;
    size_t n = S->n, j = S->i + 1;
    while (j < n) {
        if (s[j] == '\\') {
            if (j + 1 < n && s[j + 1] == '\n') S->line++;
            j += 2;
            continue;
        }
        if (s[j] == q) { j++; break; }
        if (s[j] == '\n') break;          /* unterminated literal: stop at end of line */
        j++;
    }
    S->i = j > n ? n : j;
}

static int single_ident(const char *s, size_t a, size_t b)
{
    size_t st, L, k;
    if (b == (size_t)-1 || b <= a) return 0;
    L = trim_span(s + a, b - a, &st);
    if (!L || !(isalpha((unsigned char)s[a + st]) || s[a + st] == '_')) return 0;
    for (k = 0; k < L; k++) if (!(isalnum((unsigned char)s[a + st + k]) || s[a + st + k] == '_')) return 0;
    return 1;
}

static void code_char(scan *S, char c)
{
    const char *s = S->s;
    if (c == '"' || c == '\'') { if (S->depth == 0) begin_stmt(S); skip_literal(S, c); return; }
    if (S->depth > 0) {
        if (c == '{') S->depth++;
        else if (c == '}') { S->depth--; if (S->depth == 0) body_closed(S); }
        S->i++;
        return;
    }
    if (S->paren > 0 && (c == '{' || c == '}' || c == ';')) {   /* braces inside macro arguments */
        S->i++;
        return;
    }
    if (c == ';') { if (S->in_stmt) stmt_semicolon(S); S->i++; return; }
    if (c == '{') { begin_stmt(S); open_brace(S); S->i++; return; }
    if (c == '}') {
        if (S->tdepth > 0) S->tdepth--; else g_st.stray++;
        reset_stmt(S);
        S->i++;
        return;
    }
    if (S->mc_pending) {
        S->mc_pending = 0;
        if (S->line > S->mc_line && (isalpha((unsigned char)c) || c == '_')) reset_stmt(S);
    }
    begin_stmt(S);
    if (c == '(') {
        if (S->paren == 0 && S->first_paren == (size_t)-1) S->first_paren = S->i;
        S->paren++;
    } else if (c == ')') {
        if (S->paren > 0 && --S->paren == 0 && S->h.kind == K_NONE && !S->agg_closed &&
            single_ident(s, S->stmt_start, S->first_paren)) {
            S->mc_pending = 1;
            S->mc_line = S->line;
        }
    }
    else if (c == '=' && S->paren == 0 && !S->agg_closed) {
        char pv = S->i > 0 ? s[S->i - 1] : 0, nx = S->i + 1 < S->n ? s[S->i + 1] : 0;
        if (nx != '=' && pv != '=' && pv != '<' && pv != '>' && pv != '!') S->has_eq = 1;
    }
    if (isalpha((unsigned char)c) || c == '_') {
        size_t id0 = S->i;
        while (S->i < S->n && (isalnum((unsigned char)s[S->i]) || s[S->i] == '_')) S->i++;
        /* __BEGIN_DECLS / __END_DECLS / G_BEGIN_DECLS: linkage wrappers, not part of a declaration */
        if (id0 == S->stmt_start && S->i - id0 >= 9 && memcmp(s + S->i - 6, "_DECLS", 6) == 0) reset_stmt(S);
    } else if (isdigit((unsigned char)c)) {
        while (S->i < S->n && (isalnum((unsigned char)s[S->i]) || s[S->i] == '.')) S->i++;
    } else {
        S->i++;
    }
    /* runaway header (unbalanced parens caused by preprocessor tricks) */
    if (S->in_stmt && S->h.kind == K_NONE && !S->agg_closed && S->i - S->stmt_start > (1u << 16)) {
        g_st.stray++;
        reset_stmt(S);
    }
}

static int is_int_literal(const char *v)
{
    char *end;
    if (!*v) return 0;
    (void)strtoll(v, &end, 0);
    while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L') end++;
    return end != v && *end == 0;
}

static void collect_syscalls(scan *S)
{
    config tmp;
    smap last;      /* name -> index of its last definition in the file */
    size_t k;
    int pass;
    memset(&tmp, 0, sizeof tmp);
    memset(&last, 0, sizeof last);
    for (k = 0; k < S->ndefs; k++) {
        char ix[32];
        snprintf(ix, sizeof ix, "%lu", (unsigned long)k);
        smap_put(&last, S->defs[k].name, ix);
        if (S->defs[k].value[0]) smap_put(&tmp.predef, S->defs[k].name, S->defs[k].value);
    }
    /* resolve alias chains (A -> B -> 25) a few levels deep */
    for (pass = 0; pass < 8; pass++) {
        int changed = 0;
        size_t j;
        for (j = 0; j < tmp.predef.cap; j++) {
            smap_ent *en = &tmp.predef.e[j];
            long long v;
            if (!en->key || is_int_literal(en->val)) continue;
            if (eval_value(en->val, &tmp, &v)) {
                char num[32];
                snprintf(num, sizeof num, "%lld", v);
                free(en->val);
                en->val = xstrdup(num);
                changed = 1;
            }
        }
        if (!changed) break;
    }
    for (k = 0; k < S->ndefs; k++) {
        sdef *d = &S->defs[k];
        const char *sym, *lx;
        long long nr;
        sysent *e;
        sbuf dl;
        lx = smap_get(&last, d->name);
        if (!lx || strtoul(lx, NULL, 10) != k) continue;          /* superseded by a later #define */
        if (starts_with(d->name, "__NR_")) sym = d->name + 5;
        else if (starts_with(d->name, "SYS_")) sym = d->name + 4;
        else continue;
        if (!*sym || !strcmp(sym, "syscalls") || starts_with(sym, "MAXSYSCALL") || !strcmp(sym, "invalid") ||
            !strcmp(sym, "arch_specific_syscall")) continue;
        if (!d->value[0] || !eval_value(d->value, &tmp, &nr)) { g_st.syscall_unresolved++; continue; }
        if (g_nsys == g_capsys) { g_capsys = g_capsys ? g_capsys * 2 : 512; g_sys = xrealloc(g_sys, g_capsys * sizeof *g_sys); }
        e = &g_sys[g_nsys++];
        e->name = xstrdup(sym);
        e->abi = xstrdup(S->o->syscall_abi);
        e->cond = d->cond ? xstrdup(d->cond) : NULL;
        e->pp = d->pp ? xstrdup(d->pp) : NULL;
        e->path = xstrdup(S->rel);
        e->root = xstrdup(S->root);
        sb_init(&dl);
        sb_printf(&dl, "#define %s %s", d->name, d->value);
        e->defline = xstrdup(dl.p);
        sb_free(&dl);
        e->nr = nr;
        e->line = d->line;
    }
    smap_free(&tmp.predef);
    smap_free(&last);
}

void cscan_file(const char *buf, size_t n, const char *rel, const char *root_label,
                const char *license, const char *license_from, const cscan_opts *o)
{
    scan *S = xcalloc(1, sizeof *S);
    size_t k;
    S->s = buf; S->n = n; S->line = 1; S->o = o;
    S->rel = rel; S->root = root_label; S->license = license; S->license_from = license_from;
    S->pending_guard = -1; S->at_bol = 1;
    while (S->i < S->n) {
        char c;
        if (!is_active(S)) { skip_inactive_line(S); continue; }
        c = buf[S->i];
        if (c == '\n') { S->line++; S->i++; S->at_bol = 1; continue; }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') { S->i++; continue; }
        if (c == '\\' && S->i + 1 < n && buf[S->i + 1] == '\n') { S->i += 2; S->line++; continue; }
        if (c == '#' && S->at_bol) { directive(S); continue; }
        if (c == '/' && S->i + 1 < n && buf[S->i + 1] == '*') {
            size_t cs = S->i, j = S->i + 2;
            long cl = S->line;
            while (j < n) {
                if (buf[j] == '*' && j + 1 < n && buf[j + 1] == '/') { j += 2; break; }
                if (buf[j] == '\n') S->line++;
                j++;
            }
            S->i = j > n ? n : j;
            note_comment(S, cs, S->i, cl);
            continue;
        }
        if (c == '/' && S->i + 1 < n && buf[S->i + 1] == '/') {
            size_t cs = S->i, j = S->i;
            long cl = S->line;
            while (j < n && buf[j] != '\n') {
                if (buf[j] == '\\' && j + 1 < n && buf[j + 1] == '\n') { j += 2; S->line++; continue; }
                j++;
            }
            S->i = j;
            note_comment(S, cs, j, cl);
            continue;
        }
        S->at_bol = 0;
        code_char(S, c);
    }
    if (S->depth > 0 || S->paren > 0 || S->sp > 0) g_st.unbalanced++;
    if (o->syscall_abi) collect_syscalls(S);
    for (k = 0; k < (size_t)S->sp && k < PP_MAX; k++) free(S->st[k].cond);
    for (k = 0; k < S->ndefs; k++) {
        free(S->defs[k].name); free(S->defs[k].value); free(S->defs[k].cond); free(S->defs[k].pp);
    }
    free(S->defs);
    free(S);
}

/* ------------------------------------------------------------------ */
/* syscall records                                                     */
/* ------------------------------------------------------------------ */
static int cmp_sys(const void *a, const void *b)
{
    const sysent *x = a, *y = b;
    int c = strcmp(x->abi, y->abi);
    if (c) return c;
    if (x->nr != y->nr) return x->nr < y->nr ? -1 : 1;
    return strcmp(x->name, y->name);
}

void cscan_finish(const osid *id)
{
    size_t k;
    hset seen;
    (void)id;
    memset(&seen, 0, sizeof seen);
    if (g_nsys) qsort(g_sys, g_nsys, sizeof *g_sys, cmp_sys);
    for (k = 0; k < g_nsys; k++) {
        sysent *e = &g_sys[k];
        record r;
        sbuf code, entry, num;
        const char *proto = NULL, *man;
        uint64_t h = fnv1a64(e->abi, strlen(e->abi), FNV_OFFSET);
        h = fnv1a64(e->name, strlen(e->name), h);
        if (!hset_add(&seen, h)) continue;
        sb_init(&code); sb_init(&entry); sb_init(&num);
        {
            const char *cands[3];
            int c;
            char b1[200], b2[200];
            snprintf(b1, sizeof b1, "sys_%s", e->name);
            snprintf(b2, sizeof b2, "__sys_%s", e->name);
            cands[0] = b1; cands[1] = b2; cands[2] = e->name;
            for (c = 0; c < 3 && !proto; c++) {
                proto = proto_lookup(cands[c]);
                if (proto) sb_puts(&entry, cands[c]);
            }
        }
        sb_puts(&code, e->defline);
        if (proto) { sb_putc(&code, '\n'); sb_puts(&code, proto); sb_putc(&code, ';'); }
        sb_printf(&num, "%lld", e->nr);
        man = man_summary(e->name, "2");
        memset(&r, 0, sizeof r);
        r.source = "syscall";
        r.kind = "syscall";
        r.symbol = e->name;
        r.path = e->path;
        r.root = e->root;
        r.line_start = r.line_end = e->line;
        r.doc = man ? man : "";
        r.doc_len = man ? strlen(man) : 0;
        r.code = code.p;
        r.code_len = code.len;
        r.license = "";
        r.license_from = "none";
        r.cond = e->cond;
        r.pp = e->pp;
        rec_extra(&r, "number", num.p);
        rec_extra(&r, "abi", e->abi);
        if (proto) { rec_extra(&r, "entry", entry.p); rec_extra(&r, "prototype", proto); }
        emit(&r);
        sb_free(&code); sb_free(&entry); sb_free(&num);
    }
    hset_free(&seen);
    for (k = 0; k < g_nsys; k++) {
        free(g_sys[k].name); free(g_sys[k].abi); free(g_sys[k].cond); free(g_sys[k].pp);
        free(g_sys[k].path); free(g_sys[k].root); free(g_sys[k].defline);
    }
    free(g_sys);
    g_sys = NULL; g_nsys = g_capsys = 0;
    smap_free(&g_proto);
}
