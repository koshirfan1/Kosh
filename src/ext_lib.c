#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#ifdef _WIN32
#  include <direct.h>
#  define KH_MKDIR(p) _mkdir(p)
#else
#  include <unistd.h>
#  define KH_MKDIR(p) mkdir((p), 0777)
#endif
#include "ext_lib.h"

#define KH_MAX_PATH 4000
#define KH_MAX_READ_BYTES (32u * 1024u * 1024u)

/* ---- argument helpers: report like the stdlib does and return nil ---- */
static int bad(Interpreter *interp, const char *msg) {
    fprintf(stderr, "Runtime error: %s\n", msg);
    if (interp) interp->had_runtime_error = 1;
    return 0;
}
static int need_args(Interpreter *interp, const char *name, int argc, int lo, int hi) {
    if (argc < lo || argc > hi) {
        char m[160];
        if (lo == hi) snprintf(m, sizeof m, "%s() expects %d argument(s), got %d", name, lo, argc);
        else snprintf(m, sizeof m, "%s() expects %d to %d arguments, got %d", name, lo, hi, argc);
        return bad(interp, m);
    }
    return 1;
}
static int need_str(Interpreter *interp, const char *name, int idx, Value v) {
    if (v.type != VAL_STRING) {
        char m[160]; snprintf(m, sizeof m, "%s() argument %d must be a string", name, idx + 1);
        return bad(interp, m);
    }
    return 1;
}
static int need_num(Interpreter *interp, const char *name, int idx, Value v) {
    if (v.type != VAL_NUMBER) {
        char m[160]; snprintf(m, sizeof m, "%s() argument %d must be a number", name, idx + 1);
        return bad(interp, m);
    }
    return 1;
}

/* ========================================================================
 * UTF-8
 * ===================================================================== */
static int is_cont(unsigned char c) { return (c & 0xC0) == 0x80; }

/* length in bytes of the sequence starting at s (1..4), or 0 if malformed */
static int seq_len(const unsigned char *s) {
    unsigned char c = s[0];
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return is_cont(s[1]) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (!is_cont(s[1]) || !is_cont(s[2])) return 0;
        if (c == 0xE0 && s[1] < 0xA0) return 0;          /* overlong */
        if (c == 0xED && s[1] >= 0xA0) return 0;         /* surrogates */
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (!is_cont(s[1]) || !is_cont(s[2]) || !is_cont(s[3])) return 0;
        if (c == 0xF0 && s[1] < 0x90) return 0;          /* overlong */
        if (c == 0xF4 && s[1] >= 0x90) return 0;         /* > U+10FFFF */
        return 4;
    }
    return 0;
}

/* Walks the string one "character" at a time. A malformed byte counts as one
 * character of its own, so these functions never read past the NUL and never
 * hang on bad input. */
static int step(const unsigned char *s) {
    int n = seq_len(s);
    return n ? n : 1;
}

void fn_utf8_len(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "utf8_len", argc, 1, 1) || !need_str(interp, "utf8_len", 0, args[0])) return;
    const unsigned char *s = (const unsigned char *)args[0].as.string;
    double n = 0;
    while (*s) { s += step(s); n++; }
    *result = value_number(n);
}

void fn_utf8_substring(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "utf8_substring", argc, 2, 3) || !need_str(interp, "utf8_substring", 0, args[0]) ||
        !need_num(interp, "utf8_substring", 1, args[1])) return;
    if (argc == 3 && !need_num(interp, "utf8_substring", 2, args[2])) return;
    const unsigned char *s = (const unsigned char *)args[0].as.string;
    double start = args[1].as.number;
    double count = argc == 3 ? args[2].as.number : 1e18;
    if (start < 0) start = 0;
    if (count < 0) count = 0;
    while (*s && start >= 1) { s += step(s); start--; }
    const unsigned char *b = s;
    while (*s && count >= 1) { s += step(s); count--; }
    size_t len = (size_t)(s - b);
    char *tmp = malloc(len + 1);
    if (!tmp) return;
    memcpy(tmp, b, len); tmp[len] = '\0';
    *result = value_string(tmp);
    free(tmp);
}

void fn_chars(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "chars", argc, 1, 1) || !need_str(interp, "chars", 0, args[0])) return;
    const unsigned char *s = (const unsigned char *)args[0].as.string;
    int n = 0;
    for (const unsigned char *p = s; *p; p += step(p)) n++;
    if (n == 0) { *result = value_array(malloc(sizeof(Value)), 0); return; }
    Value *items = malloc(sizeof(Value) * (size_t)n);
    if (!items) return;
    int i = 0;
    while (*s) {
        int k = step(s);
        char tmp[5]; memcpy(tmp, s, (size_t)k); tmp[k] = '\0';
        items[i++] = value_string(tmp);
        s += k;
    }
    *result = value_array(items, n);
}

void fn_ord(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "ord", argc, 1, 1) || !need_str(interp, "ord", 0, args[0])) return;
    const unsigned char *s = (const unsigned char *)args[0].as.string;
    if (!*s) return;
    int n = seq_len(s);
    unsigned long cp;
    if (n == 0) cp = s[0];                       /* malformed: return the raw byte */
    else if (n == 1) cp = s[0];
    else if (n == 2) cp = ((s[0] & 0x1FUL) << 6) | (s[1] & 0x3FUL);
    else if (n == 3) cp = ((s[0] & 0x0FUL) << 12) | ((s[1] & 0x3FUL) << 6) | (s[2] & 0x3FUL);
    else cp = ((s[0] & 0x07UL) << 18) | ((s[1] & 0x3FUL) << 12) | ((s[2] & 0x3FUL) << 6) | (s[3] & 0x3FUL);
    *result = value_number((double)cp);
}

void fn_chr(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "chr", argc, 1, 1) || !need_num(interp, "chr", 0, args[0])) return;
    double d = args[0].as.number;
    if (d != (double)(long)d || d < 1 || d > 0x10FFFF || (d >= 0xD800 && d <= 0xDFFF)) {
        bad(interp, "chr() needs a whole code point from 1 to 0x10FFFF (not a surrogate)");
        return;
    }
    unsigned long c = (unsigned long)d;
    char b[5]; int n = 0;
    if (c < 0x80) b[n++] = (char)c;
    else if (c < 0x800) { b[n++] = (char)(0xC0 | (c >> 6)); b[n++] = (char)(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { b[n++] = (char)(0xE0 | (c >> 12)); b[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); b[n++] = (char)(0x80 | (c & 0x3F)); }
    else { b[n++] = (char)(0xF0 | (c >> 18)); b[n++] = (char)(0x80 | ((c >> 12) & 0x3F)); b[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); b[n++] = (char)(0x80 | (c & 0x3F)); }
    b[n] = '\0';
    *result = value_string(b);
}

void fn_utf8_valid(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "utf8_valid", argc, 1, 1) || !need_str(interp, "utf8_valid", 0, args[0])) return;
    const unsigned char *s = (const unsigned char *)args[0].as.string;
    while (*s) { int n = seq_len(s); if (!n) { *result = value_bool(0); return; } s += n; }
    *result = value_bool(1);
}

/* ========================================================================
 * File system
 * ===================================================================== */
static int cmp_names(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

void fn_list_dir(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "list_dir", argc, 1, 1) || !need_str(interp, "list_dir", 0, args[0])) return;
    DIR *d = opendir(args[0].as.string);
    if (!d) return;                                   /* nil: cannot open */
    int cap = 64, n = 0;
    char **names = malloc(sizeof(char *) * (size_t)cap);
    struct dirent *e;
    while (names && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (n == cap) {
            char **nn = realloc(names, sizeof(char *) * (size_t)cap * 2);
            if (!nn) break;
            names = nn; cap *= 2;
        }
        names[n] = strdup(e->d_name);
        if (names[n]) n++;
    }
    closedir(d);
    if (!names) return;
    qsort(names, (size_t)n, sizeof(char *), cmp_names);
    Value *items = malloc(sizeof(Value) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) { items[i] = value_string(names[i]); free(names[i]); }
    free(names);
    *result = value_array(items, n);
}

static int is_directory(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

void fn_is_dir(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "is_dir", argc, 1, 1) || !need_str(interp, "is_dir", 0, args[0])) return;
    *result = value_bool(is_directory(args[0].as.string));
}

/* mkdir -p: creates every missing parent. true if the directory exists afterwards. */
void fn_make_dir(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "make_dir", argc, 1, 1) || !need_str(interp, "make_dir", 0, args[0])) return;
    const char *path = args[0].as.string;
    size_t len = strlen(path);
    if (len == 0 || len > KH_MAX_PATH) { *result = value_bool(0); return; }
    char *tmp = strdup(path);
    if (!tmp) { *result = value_bool(0); return; }
    for (size_t i = 1; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            char c = tmp[i]; tmp[i] = '\0';
            if (!is_directory(tmp)) KH_MKDIR(tmp);
            tmp[i] = c;
        }
    }
    if (!is_directory(tmp)) KH_MKDIR(tmp);
    *result = value_bool(is_directory(tmp));
    free(tmp);
}

void fn_file_size(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "file_size", argc, 1, 1) || !need_str(interp, "file_size", 0, args[0])) return;
    struct stat st;
    if (stat(args[0].as.string, &st) != 0 || S_ISDIR(st.st_mode)) return;
    *result = value_number((double)st.st_size);
}

void fn_copy_file(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "copy_file", argc, 2, 2) || !need_str(interp, "copy_file", 0, args[0]) ||
        !need_str(interp, "copy_file", 1, args[1])) return;
    FILE *in = fopen(args[0].as.string, "rb");
    if (!in) { *result = value_bool(0); return; }
    FILE *out = fopen(args[1].as.string, "wb");
    if (!out) { fclose(in); *result = value_bool(0); return; }
    char buf[65536]; size_t n; int ok = 1;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = 0; break; }
    }
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    *result = value_bool(ok);
}

void fn_rename_file(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "rename_file", argc, 2, 2) || !need_str(interp, "rename_file", 0, args[0]) ||
        !need_str(interp, "rename_file", 1, args[1])) return;
#ifdef _WIN32
    remove(args[1].as.string);
#endif
    *result = value_bool(rename(args[0].as.string, args[1].as.string) == 0);
}

/* ========================================================================
 * Binary I/O
 * ===================================================================== */
void fn_read_bytes(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "read_bytes", argc, 1, 3) || !need_str(interp, "read_bytes", 0, args[0])) return;
    if (argc >= 2 && !need_num(interp, "read_bytes", 1, args[1])) return;
    if (argc == 3 && !need_num(interp, "read_bytes", 2, args[2])) return;
    FILE *f = fopen(args[0].as.string, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long total = ftell(f);
    if (total < 0) { fclose(f); return; }
    double off = argc >= 2 ? args[1].as.number : 0;
    if (off < 0 || off > (double)total) off = off < 0 ? 0 : (double)total;
    double want = argc == 3 ? args[2].as.number : (double)total - off;
    if (want < 0) want = 0;
    if (want > (double)total - off) want = (double)total - off;
    if (want > (double)KH_MAX_READ_BYTES) {
        fclose(f);
        bad(interp, "read_bytes() will not load more than 32 MB at once (pass offset and count)");
        return;
    }
    size_t count = (size_t)want;
    unsigned char *buf = malloc(count ? count : 1);
    Value *items = malloc(sizeof(Value) * (count ? count : 1));
    if (!buf || !items) { free(buf); free(items); fclose(f); return; }
    fseek(f, (long)off, SEEK_SET);
    size_t got = fread(buf, 1, count, f);
    fclose(f);
    for (size_t i = 0; i < got; i++) items[i] = value_number((double)buf[i]);
    free(buf);
    *result = value_array(items, (int)got);
}

void fn_write_bytes(Value *result, Interpreter *interp, int argc, Value *args) {
    *result = value_nil();
    if (!need_args(interp, "write_bytes", argc, 2, 3) || !need_str(interp, "write_bytes", 0, args[0])) return;
    if (args[1].type != VAL_ARRAY) { bad(interp, "write_bytes() argument 2 must be an array of numbers"); return; }
    int append = (argc == 3 && args[2].type == VAL_BOOL && args[2].as.boolean);
    int n = AS_ARRAY_COUNT(args[1]);
    unsigned char *buf = malloc((size_t)(n ? n : 1));
    if (!buf) return;
    for (int i = 0; i < n; i++) {
        Value v = AS_ARRAY_ITEMS(args[1])[i];
        if (v.type != VAL_NUMBER || v.as.number < 0 || v.as.number > 255 || v.as.number != (double)(int)v.as.number) {
            free(buf);
            bad(interp, "write_bytes() array items must be whole numbers from 0 to 255");
            return;
        }
        buf[i] = (unsigned char)(int)v.as.number;
    }
    FILE *f = fopen(args[0].as.string, append ? "ab" : "wb");
    if (!f) { free(buf); *result = value_bool(0); return; }
    int ok = fwrite(buf, 1, (size_t)n, f) == (size_t)n;
    if (fclose(f) != 0) ok = 0;
    free(buf);
    *result = value_bool(ok);
}

void ext_register_all(Environment *env) {
    env_define(env, "utf8_len",       value_native("utf8_len",       fn_utf8_len));
    env_define(env, "utf8_substring", value_native("utf8_substring", fn_utf8_substring));
    env_define(env, "chars",          value_native("chars",          fn_chars));
    env_define(env, "ord",            value_native("ord",            fn_ord));
    env_define(env, "chr",            value_native("chr",            fn_chr));
    env_define(env, "utf8_valid",     value_native("utf8_valid",     fn_utf8_valid));
    env_define(env, "list_dir",       value_native("list_dir",       fn_list_dir));
    env_define(env, "make_dir",       value_native("make_dir",       fn_make_dir));
    env_define(env, "is_dir",         value_native("is_dir",         fn_is_dir));
    env_define(env, "file_size",      value_native("file_size",      fn_file_size));
    env_define(env, "copy_file",      value_native("copy_file",      fn_copy_file));
    env_define(env, "rename_file",    value_native("rename_file",    fn_rename_file));
    env_define(env, "read_bytes",     value_native("read_bytes",     fn_read_bytes));
    env_define(env, "write_bytes",    value_native("write_bytes",    fn_write_bytes));
}
