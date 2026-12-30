/*
 * emit.c - writes records in four JSONL formats:
 *   raw.jsonl      every field (for audits and custom pipelines)
 *   pretrain.jsonl {"text": ...}            continued pre-training
 *   chat.jsonl     {"messages": [...]}      instruction tuning, answers are
 *                  built ONLY from text found on the system (no invention)
 *   prompt.jsonl   {"id","prompt"}          input for a teacher-model labelling pass
 * All question/answer templates live in this file.
 */
#include "osdg.h"
#include <stdlib.h>
#include <string.h>

stats g_st;

static struct {
    FILE *raw, *pre, *chat, *prompt;
    const osid *id;
    hset seen;
    char os_line[1200];
    char os_short[512];
    char *dir;
    char *formats;
} E;

void rec_extra(record *r, const char *k, const char *v)
{
    if (r->ne < MAX_EXTRA && k && v) { r->ek[r->ne] = k; r->ev[r->ne] = v; r->ne++; }
}

static const char *extra(const record *r, const char *k)
{
    int i;
    for (i = 0; i < r->ne; i++) if (!strcmp(r->ek[i], k)) return r->ev[i];
    return NULL;
}

void stat_kind(const char *source, const char *kind)
{
    char key[96];
    int i;
    snprintf(key, sizeof key, "%s/%s", source, kind);
    for (i = 0; i < g_st.nkinds; i++) if (!strcmp(g_st.kinds[i].name, key)) { g_st.kinds[i].n++; return; }
    if (g_st.nkinds < 48) { g_st.kinds[g_st.nkinds].name = xstrdup(key); g_st.kinds[g_st.nkinds].n = 1; g_st.nkinds++; }
}

static FILE *open_out(const char *name)
{
    char *p = path_join(E.dir, name);
    FILE *f = fopen_utf8(p, "wb");
    if (!f) die("cannot create %s", p);
    free(p);
    return f;
}

static int want(const char *formats, const char *f)
{
    const char *p = formats;
    size_t L = strlen(f);
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == L && memcmp(p, f, L) == 0) return 1;
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

int emit_open(const char *dir, const char *formats, const osid *id)
{
    memset(&E.seen, 0, sizeof E.seen);
    E.id = id;
    E.dir = xstrdup(dir);
    E.formats = xstrdup(formats);
    if (make_dir(dir) != 0) die("cannot create output directory %s", dir);
    if (want(formats, "raw")) E.raw = open_out("raw.jsonl");
    if (want(formats, "pretrain")) E.pre = open_out("pretrain.jsonl");
    if (want(formats, "chat")) E.chat = open_out("chat.jsonl");
    if (want(formats, "prompt")) E.prompt = open_out("prompt.jsonl");
    if (!E.raw && !E.pre && !E.chat && !E.prompt) die("no valid output format in '%s'", formats);
    snprintf(E.os_short, sizeof E.os_short, "%s %s (%s)", id->sysname, id->release, id->machine);
    snprintf(E.os_line, sizeof E.os_line, "%s%s%s%s%s", E.os_short,
             id->pretty[0] ? ", " : "", id->pretty,
             id->vendor[0] ? ", " : "", id->vendor);
    return 0;
}

static void write_line(FILE *f, sbuf *b)
{
    sb_putc(b, '\n');
    if (fwrite(b->p, 1, b->len, f) != b->len) die("write failed");
}

/* ---------------- question / answer templates ---------------- */
static void chat_pair(const record *r, sbuf *q, sbuf *a)
{
    const char *v;
    sb_clear(q); sb_clear(a);
    if (!strcmp(r->source, "osinfo")) {
        sb_puts(q, "Which operating system and kernel are you running on?");
        sb_printf(a, "This system runs %s.", E.os_line);
        if (E.id->version[0]) sb_printf(a, " Kernel build: %s.", E.id->version);
        if (E.id->hardware[0]) sb_printf(a, " Hardware: %s.", E.id->hardware);
        return;
    }
    if (!strcmp(r->source, "code")) {
        if (!r->doc_len) return;                         /* nothing grounded to say */
        sb_printf(q, "Explain the %s `%s` from `%s` in %s.\n\n```c\n", r->kind, r->symbol, r->path, E.os_short);
        sb_putn(q, r->code, r->code_len);
        sb_puts(q, "\n```");
        sb_printf(a, "`%s` is a %s defined in `%s` (lines %ld-%ld). Its source documentation says:\n\n",
                  r->symbol, r->kind, r->path, r->line_start, r->line_end);
        sb_putn(a, r->doc, r->doc_len);
        if (r->cond && r->pp && !strcmp(r->pp, "resolved"))
            sb_printf(a, "\n\nIt is compiled on this system because the condition `%s` holds in the running configuration.", r->cond);
        else if (r->cond)
            sb_printf(a, "\n\nIt is only present when `%s` is true (not decided from the running configuration).", r->cond);
        return;
    }
    if (!strcmp(r->source, "kconfig")) {
        const char *val = extra(r, "value"), *prompt = extra(r, "prompt"), *dep = extra(r, "depends");
        const char *state;
        if (!val) return;
        state = !strcmp(val, "y") ? "built into the kernel (y)" : !strcmp(val, "m") ? "built as a loadable module (m)" :
                !strcmp(val, "n") ? "disabled (not set)" : NULL;
        sb_printf(q, "Is %s enabled in the kernel this system is running, and what does it do?", r->symbol);
        if (state) sb_printf(a, "On this system (%s) %s is %s.", E.os_short, r->symbol, state);
        else sb_printf(a, "On this system (%s) %s is set to %s.", E.os_short, r->symbol, val);
        if (prompt) sb_printf(a, " Its menu title is \"%s\".", prompt);
        if (r->doc_len) { sb_puts(a, "\n\nKconfig help text:\n"); sb_putn(a, r->doc, r->doc_len); }
        if (dep) sb_printf(a, "\n\nIt depends on: %s.", dep);
        return;
    }
    if (!strcmp(r->source, "syscall")) {
        const char *num = extra(r, "number"), *abi = extra(r, "abi"), *entry = extra(r, "entry"),
                   *proto = extra(r, "prototype");
        sb_printf(q, "What is the system call number of `%s` on this system, and how is it implemented?", r->symbol);
        sb_printf(a, "On %s (syscall table: %s) `%s` is system call number %s, defined in `%s`.",
                  E.os_short, abi ? abi : "?", r->symbol, num ? num : "?", r->path);
        if (entry && proto) sb_printf(a, " Its kernel entry point is `%s`:\n\n```c\n%s;\n```", entry, proto);
        if (r->doc_len) { sb_puts(a, "\n\nManual summary: "); sb_putn(a, r->doc, r->doc_len); }
        if (r->cond && r->pp && !strcmp(r->pp, "assumed"))
            sb_printf(a, "\n\nNote: this number is defined under the condition `%s`, which could not be checked on this system.", r->cond);
        return;
    }
    if (!strcmp(r->source, "manpage")) {
        v = extra(r, "description");
        if (!v && !r->doc_len) return;
        sb_printf(q, "What does `%s` do on %s?", r->symbol, E.os_short);
        if (r->doc_len) { sb_putn(a, r->doc, r->doc_len); sb_puts(a, "\n\n"); }
        if (v) {
            size_t L = strlen(v);
            if (L > 3000) {                                   /* cut at a paragraph boundary */
                size_t c = 3000;
                while (c > 1000 && v[c] != '\n') c--;
                L = c;
            }
            sb_putn(a, v, L);
        }
        return;
    }
}

static void teacher_prompt(const record *r, sbuf *p)
{
    sb_clear(p);
    if (!strcmp(r->source, "code")) {
        sb_printf(p, "You are writing training data about the operating system %s.\n"
                     "Using ONLY the material below, explain the %s `%s` from `%s`: its purpose, "
                     "parameters or fields, return value, side effects, locking or context rules if visible, "
                     "and how it fits into the operating system. If the material is not enough, say so "
                     "instead of guessing.\n\n", E.os_line, r->kind, r->symbol, r->path);
        if (r->doc_len) { sb_puts(p, "Existing comment:\n"); sb_putn(p, r->doc, r->doc_len); sb_puts(p, "\n\n"); }
        if (r->cond) sb_printf(p, "Preprocessor condition: %s (%s)\n\n", r->cond, r->pp ? r->pp : "");
        sb_puts(p, "Code:\n```c\n");
        sb_putn(p, r->code, r->code_len);
        sb_puts(p, "\n```\n");
        return;
    }
    if (!strcmp(r->source, "kconfig") && !r->doc_len) {
        sb_printf(p, "Operating system: %s.\nThe kernel build option %s is set to \"%s\". "
                     "Using ONLY the definition below, explain what this option controls. If it is not "
                     "enough, say so.\n\n", E.os_line, r->symbol, extra(r, "value") ? extra(r, "value") : "");
        sb_putn(p, r->code, r->code_len);
        sb_putc(p, '\n');
    }
}

static void pretrain_text(const record *r, sbuf *t)
{
    sb_clear(t);
    if (!strcmp(r->source, "code")) {
        sb_printf(t, "// %s | %s:%ld-%ld | %s %s\n", E.os_short, r->path, r->line_start, r->line_end, r->kind, r->symbol);
        if (r->cond) sb_printf(t, "// condition: %s (%s)\n", r->cond, r->pp ? r->pp : "");
        if (r->doc_len) { sb_puts(t, "/*\n"); sb_putn(t, r->doc, r->doc_len); sb_puts(t, "\n*/\n"); }
        sb_putn(t, r->code, r->code_len);
        return;
    }
    if (!strcmp(r->source, "kconfig")) {
        sb_printf(t, "Kernel option %s on %s = %s\n", r->symbol, E.os_short, extra(r, "value") ? extra(r, "value") : "");
        sb_putn(t, r->code, r->code_len);
        return;
    }
    if (!strcmp(r->source, "syscall")) {
        sb_printf(t, "System call %s on %s: number %s (%s)\n", r->symbol, E.os_short,
                  extra(r, "number") ? extra(r, "number") : "?", extra(r, "abi") ? extra(r, "abi") : "?");
        sb_putn(t, r->code, r->code_len);
        if (r->doc_len) { sb_puts(t, "\n"); sb_putn(t, r->doc, r->doc_len); }
        return;
    }
    if (!strcmp(r->source, "manpage")) {
        sb_printf(t, "Manual page %s on %s\n\n", r->symbol, E.os_short);
        sb_putn(t, r->code, r->code_len);
        return;
    }
    sb_putn(t, r->code, r->code_len);
}

static void meta_obj(sbuf *b, const record *r, const char *hash)
{
    sb_puts(b, "{\"source\":"); json_cstr(b, r->source);
    sb_puts(b, ",\"kind\":"); json_cstr(b, r->kind);
    sb_puts(b, ",\"symbol\":"); json_cstr(b, r->symbol);
    sb_puts(b, ",\"path\":"); json_cstr(b, r->path);
    sb_puts(b, ",\"license\":"); json_cstr(b, r->license);
    sb_puts(b, ",\"os\":"); json_cstr(b, E.os_short);
    sb_puts(b, ",\"hash\":"); json_cstr(b, hash);
    sb_putc(b, '}');
}

void emit(const record *r)
{
    uint64_t h;
    char hash[40];
    sbuf b, t, q, a;
    int i;

    if (has_secret(r->code, r->code_len) || (r->doc_len && has_secret(r->doc, r->doc_len))) { g_st.secret++; return; }
    h = fnv1a64(r->source, strlen(r->source), FNV_OFFSET);
    h = fnv1a64("", 1, h);
    h = fnv1a64(r->code, r->code_len, h);
    if (!hset_add(&E.seen, h)) { g_st.dup++; return; }
    snprintf(hash, sizeof hash, "fnv1a64:%016llx", (unsigned long long)h);
    g_st.emitted++;
    stat_kind(r->source, r->kind);

    sb_init(&b); sb_init(&t); sb_init(&q); sb_init(&a);
    if (E.raw) {
        sb_puts(&b, "{\"source\":"); json_cstr(&b, r->source);
        sb_puts(&b, ",\"kind\":"); json_cstr(&b, r->kind);
        sb_puts(&b, ",\"symbol\":"); json_cstr(&b, r->symbol);
        sb_puts(&b, ",\"path\":"); json_cstr(&b, r->path);
        sb_puts(&b, ",\"root\":"); json_cstr(&b, r->root);
        sb_printf(&b, ",\"line_start\":%ld,\"line_end\":%ld", r->line_start, r->line_end);
        sb_puts(&b, ",\"license\":"); json_cstr(&b, r->license);
        sb_puts(&b, ",\"license_from\":"); json_cstr(&b, r->license_from ? r->license_from : "none");
        if (r->cond) { sb_puts(&b, ",\"cond\":"); json_cstr(&b, r->cond); }
        if (r->pp) { sb_puts(&b, ",\"pp\":"); json_cstr(&b, r->pp); }
        for (i = 0; i < r->ne; i++) { sb_putc(&b, ','); json_cstr(&b, r->ek[i]); sb_putc(&b, ':'); json_cstr(&b, r->ev[i]); }
        sb_puts(&b, ",\"doc\":"); json_str(&b, r->doc ? r->doc : "", r->doc_len);
        sb_puts(&b, ",\"code\":"); json_str(&b, r->code, r->code_len);
        sb_puts(&b, ",\"os\":"); json_cstr(&b, E.os_line);
        sb_puts(&b, ",\"hash\":"); json_cstr(&b, hash);
        sb_putc(&b, '}');
        write_line(E.raw, &b);
    }
    if (E.pre) {
        sb_clear(&b);
        pretrain_text(r, &t);
        sb_puts(&b, "{\"text\":"); json_str(&b, t.p ? t.p : "", t.len);
        sb_puts(&b, ",\"meta\":"); meta_obj(&b, r, hash);
        sb_putc(&b, '}');
        write_line(E.pre, &b);
    }
    if (E.chat) {
        chat_pair(r, &q, &a);
        if (q.len && a.len) {
            sb_clear(&b); sb_clear(&t);
            sb_printf(&t, "You are an assistant that knows the internals of the operating system you run on: %s.", E.os_line);
            sb_puts(&b, "{\"messages\":[{\"role\":\"system\",\"content\":"); json_str(&b, t.p, t.len);
            sb_puts(&b, "},{\"role\":\"user\",\"content\":"); json_str(&b, q.p, q.len);
            sb_puts(&b, "},{\"role\":\"assistant\",\"content\":"); json_str(&b, a.p, a.len);
            sb_puts(&b, "}],\"meta\":"); meta_obj(&b, r, hash);
            sb_putc(&b, '}');
            write_line(E.chat, &b);
        }
    }
    if (E.prompt) {
        teacher_prompt(r, &t);
        if (t.len) {
            sb_clear(&b);
            sb_puts(&b, "{\"id\":"); json_cstr(&b, hash);
            sb_puts(&b, ",\"prompt\":"); json_str(&b, t.p, t.len);
            sb_puts(&b, ",\"meta\":"); meta_obj(&b, r, hash);
            sb_putc(&b, '}');
            write_line(E.prompt, &b);
        }
    }
    sb_free(&b); sb_free(&t); sb_free(&q); sb_free(&a);
}

void emit_close(const char *manifest_extra_json)
{
    FILE *m;
    sbuf b;
    int i;
    if (E.raw) fclose(E.raw);
    if (E.pre) fclose(E.pre);
    if (E.chat) fclose(E.chat);
    if (E.prompt) fclose(E.prompt);
    sb_init(&b);
    sb_printf(&b, "{\n  \"tool\": \"osdatagen %s\",\n  \"os\": {", OSDG_VERSION);
    sb_puts(&b, "\"profile\":"); json_cstr(&b, E.id->profile);
    sb_puts(&b, ",\"sysname\":"); json_cstr(&b, E.id->sysname);
    sb_puts(&b, ",\"release\":"); json_cstr(&b, E.id->release);
    sb_puts(&b, ",\"version\":"); json_cstr(&b, E.id->version);
    sb_puts(&b, ",\"machine\":"); json_cstr(&b, E.id->machine);
    sb_puts(&b, ",\"pretty\":"); json_cstr(&b, E.id->pretty);
    sb_puts(&b, ",\"vendor\":"); json_cstr(&b, E.id->vendor);
    sb_puts(&b, ",\"hardware\":"); json_cstr(&b, E.id->hardware);
    sb_puts(&b, "},\n  \"formats\": "); json_cstr(&b, E.formats);
    sb_printf(&b, ",\n  \"records\": %ld,\n  \"by_kind\": {", g_st.emitted);
    for (i = 0; i < g_st.nkinds; i++) {
        if (i) sb_putc(&b, ',');
        json_cstr(&b, g_st.kinds[i].name);
        sb_printf(&b, ":%ld", g_st.kinds[i].n);
    }
    sb_printf(&b, "},\n  \"skipped\": {\"duplicates\":%ld,\"secrets\":%ld,\"too_large_chunks\":%ld,"
                  "\"binary_files\":%ld,\"oversize_files\":%ld,\"other_ext\":%ld,\"foreign_arch\":%ld,"
                  "\"unreadable\":%ld,\"man_failed\":%ld,\"syscall_unresolved\":%ld,\"kconfig_without_help\":%ld},\n"
                  "  \"scan\": {\"files_seen\":%ld,\"code_files\":%ld,\"kconfig_files\":%ld,\"man_pages\":%ld,"
                  "\"unbalanced_files\":%ld,\"stray_braces\":%ld,\"cond_overflow\":%ld}",
              g_st.dup, g_st.secret, g_st.chunk_too_large, g_st.skip_binary, g_st.skip_size, g_st.skip_ext,
              g_st.skip_arch, g_st.skip_read, g_st.man_failed, g_st.syscall_unresolved, g_st.kconfig_unmatched,
              g_st.files_seen, g_st.files_code, g_st.files_kconfig, g_st.files_man, g_st.unbalanced, g_st.stray,
              g_st.cond_overflow);
    if (manifest_extra_json && *manifest_extra_json) { sb_puts(&b, ",\n  "); sb_puts(&b, manifest_extra_json); }
    sb_puts(&b, "\n}\n");
    m = open_out("manifest.json");
    if (fwrite(b.p, 1, b.len, m) != b.len) die("write failed");
    fclose(m);
    sb_free(&b);
    hset_free(&E.seen);
    free(E.dir); free(E.formats);
}
