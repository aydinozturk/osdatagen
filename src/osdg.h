/*
 * osdatagen - builds AI training data that describes the operating system
 * the program runs on (or, in host mode, an OS/RTOS source tree).
 *
 * Portable core (C99) + one backend per OS, selected at compile time.
 */
#ifndef OSDG_H
#define OSDG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define OSDG_VERSION "0.1.0"

/* ------------------------------------------------------------------ */
/* memory / strings                                                    */
/* ------------------------------------------------------------------ */
typedef struct { char *p; size_t len, cap; } sbuf;

void  sb_init(sbuf *b);
void  sb_free(sbuf *b);
void  sb_clear(sbuf *b);
void  sb_putn(sbuf *b, const char *s, size_t n);
void  sb_puts(sbuf *b, const char *s);
void  sb_putc(sbuf *b, char c);
void  sb_printf(sbuf *b, const char *fmt, ...);
const char *sb_cstr(sbuf *b);

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t sz);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
void  die(const char *fmt, ...);
void  warnf(const char *fmt, ...);
extern int g_quiet;

int   starts_with(const char *s, const char *prefix);
int   ends_with(const char *s, const char *suffix);
const char *find_n(const char *hay, size_t n, const char *needle);
void  copy_str(char *dst, size_t dstsz, const char *src, size_t n);
size_t trim_span(const char *s, size_t n, size_t *start);   /* returns trimmed length */

/* ------------------------------------------------------------------ */
/* hashing, sets, maps                                                 */
/* ------------------------------------------------------------------ */
#define FNV_OFFSET 0xcbf29ce484222325ULL
uint64_t fnv1a64(const void *data, size_t n, uint64_t h);

typedef struct { uint64_t *slots; size_t cap, used; } hset;
int  hset_add(hset *s, uint64_t h);          /* 1 = new, 0 = already present */
void hset_free(hset *s);

typedef struct { char *key; char *val; } smap_ent;
typedef struct { smap_ent *e; size_t cap, used; } smap;
void        smap_put(smap *m, const char *k, const char *v);     /* overwrite */
int         smap_put_new(smap *m, const char *k, const char *v); /* keep first */
const char *smap_get(const smap *m, const char *k);
void        smap_free(smap *m);

/* ------------------------------------------------------------------ */
/* text helpers                                                        */
/* ------------------------------------------------------------------ */
size_t utf8_invalid_count(const unsigned char *s, size_t n);
void   json_str(sbuf *o, const char *s, size_t n);
void   json_cstr(sbuf *o, const char *s);
int    license_sniff(const char *buf, size_t n, char *out, size_t outsz);
int    has_secret(const char *s, size_t n);
void   clean_comment(const char *s, size_t n, sbuf *out);  /* strip comment markers */

/* ------------------------------------------------------------------ */
/* file system / process layer (fs.c: POSIX or Win32)                  */
/* ------------------------------------------------------------------ */
typedef int (*walk_cb)(const char *full, const char *rel, uint64_t size, void *ctx);
typedef int (*dir_filter)(const char *full, void *ctx);   /* non-zero: do not enter */
int   walk_tree(const char *root, dir_filter skip, walk_cb cb, void *ctx); /* sorted, never follows links */
int   list_dir(const char *path, char ***names, size_t *n); /* sorted names, caller frees */
char *read_file(const char *path, size_t max, size_t *out_len);
/* regular files only: refuses symlinks, FIFOs, devices (used for everything inside roots) */
char *read_file_safe(const char *path, size_t max, size_t *out_len);
const char *path_base(const char *p);
void  redact_home(const char *path, sbuf *out);
int   path_is_dir(const char *path);
int   path_exists(const char *path);
char *path_join(const char *a, const char *b);
char *path_real(const char *p);
int   make_dir(const char *p);
FILE *fopen_utf8(const char *path, const char *mode);
int   have_program(const char *name);
/* run argv (no shell), capture stdout up to max bytes; env = "K=V" list or NULL.
   returns 0 ok, 1 child failed, 2 truncated, -1 not supported/failed to start */
int   run_capture(char *const argv[], const char *const env[], const char *cwd, sbuf *out, size_t max);

/* ------------------------------------------------------------------ */
/* OS identity / profile                                               */
/* ------------------------------------------------------------------ */
typedef struct {
    char profile[32];        /* linux | darwin | windows | posix | host */
    char sysname[64];
    char release[128];
    char version[256];
    char machine[64];
    char pretty[256];        /* distribution / product name */
    char vendor[256];        /* vendor release line, e.g. NVIDIA L4T */
    char hardware[256];      /* board model if the OS exposes one */
    char karch[32];          /* kernel arch dir name, e.g. arm64 */
} osid;

typedef struct { char *label; char *path; char *license; } root;
typedef struct { root *v; size_t n, cap; } rootlist;
void rootlist_add(rootlist *rl, const char *label, const char *path);

typedef struct {
    smap   vals;             /* NAME -> value ("y","m","n",number,"string") */
    char **order; size_t n, cap;
    char  *source;
    smap   predef;           /* NAME -> value ("" = known undefined)        */
    char  *closed[8]; int nclosed;  /* prefixes where "absent" == undefined */
    int    loaded;
} config;
void config_set(config *c, const char *name, const char *val);
int  config_load_text(config *c, const char *text, size_t n, const char *source);
void config_closed_prefix(config *c, const char *prefix);
void config_free(config *c);
/* 1 defined, 0 undefined, -1 unknown */
int  config_defined(const config *c, const char *name);
/* 1 known (value in *v), 0 unknown */
int  config_value(const config *c, const char *name, long long *v);

/* implemented once per OS backend */
void        os_detect(osid *id);
void        os_defaults(const osid *id, rootlist *src, rootlist *man);
int         os_live_config(const osid *id, config *cfg);
void        os_predefines(const osid *id, config *cfg, const rootlist *src);
const char *os_syscall_table(const osid *id, const char *root_label, const char *rel);
int         os_root_denied(const char *canonical_path);
int         os_skip_rel(const osid *id, const char *rel);   /* e.g. foreign arch dirs */

/* ------------------------------------------------------------------ */
/* records / emitter (emit.c)                                          */
/* ------------------------------------------------------------------ */
#define MAX_EXTRA 8
typedef struct {
    const char *source;      /* code | kconfig | syscall | manpage | osinfo */
    const char *kind;
    const char *symbol;
    const char *path;
    const char *root;
    long        line_start, line_end;
    const char *doc;  size_t doc_len;
    const char *code; size_t code_len;
    const char *license;
    const char *license_from;   /* file | tree | none */
    const char *cond;           /* enclosing preprocessor conditions */
    const char *pp;             /* resolved | assumed | NULL */
    const char *ek[MAX_EXTRA];
    const char *ev[MAX_EXTRA];
    int         ne;
} record;
void rec_extra(record *r, const char *k, const char *v);

int  emit_open(const char *dir, const char *formats, const osid *id);
void emit(const record *r);
void emit_close(const char *manifest_extra_json);

typedef struct { const char *name; long n; } kcount;
typedef struct {
    long files_seen, files_code, files_kconfig, files_man;
    long skip_ext, skip_size, skip_binary, skip_arch, skip_read;
    long chunk_too_large, dup, secret, unbalanced, stray, cond_overflow;
    long kconfig_defs, kconfig_unmatched, syscall_unresolved, man_failed;
    long emitted;
    kcount kinds[48]; int nkinds;
} stats;
extern stats g_st;
void stat_kind(const char *source, const char *kind);

/* ------------------------------------------------------------------ */
/* scanners                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    const config *cfg;        /* NULL = no evaluation (first-branch policy) */
    const char   *syscall_abi;/* non-NULL if this file is a syscall table   */
    size_t        max_chunk;
} cscan_opts;
void cscan_file(const char *buf, size_t n, const char *rel, const char *root_label,
                const char *license, const char *license_from, const cscan_opts *o);
void cscan_finish(const osid *id);          /* emits syscall records */
const char *proto_lookup(const char *name); /* signature captured by cscan */

void kconfig_parse(const char *buf, size_t n, const char *rel, const char *root_label);
void kconfig_emit(const config *cfg, const osid *id);

void man_file(const char *full, const char *rel, const char *root_label,
              const char *sections, size_t max_chunk);
const char *man_summary(const char *name, const char *section);

#endif
