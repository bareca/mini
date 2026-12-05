/* rt.c - run-time support library for the Mini language
 *
 * Linked with every compiled program.  Provides
 *   - boxed dynamic values (the `any` type of table elements),
 *   - hash tables (Lua-style universal containers, insertion ordered),
 *   - immutable strings, printing, input and conversions,
 *   - garbage collection through the Boehm collector (-DUSE_GC),
 *   - a bigger stack for deeply recursive programs.
 *
 * Booleans cross the C <-> LLVM boundary as 32-bit ints.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#ifdef __linux__
#include <sys/resource.h>
#endif

#ifdef USE_GC
#include <gc.h>
#define ALLOC(n)        GC_MALLOC(n)
#define ALLOC_ATOMIC(n) GC_MALLOC_ATOMIC(n)
#else
#define ALLOC(n)        calloc(1, (n))
#define ALLOC_ATOMIC(n) calloc(1, (n))
#endif

/* ------------------------------------------------------------------ basics */

enum { TAG_NIL, TAG_BOOL, TAG_INT, TAG_FLOAT, TAG_STR, TAG_TABLE, TAG_FILE };

typedef struct Box {
    int64_t tag;
    union { int64_t i; double f; void *p; } u;
} Box;

typedef struct { Box *key; Box *val; } Entry;        /* key == NULL: deleted */
typedef struct Table {
    int64_t live, used, cap;                          /* entries              */
    Entry *e;                                         /* insertion order      */
    int64_t icap;                                     /* index size (pow 2)   */
    int32_t *idx;                                     /* 0 empty, -1 deleted, k>0 => e[k-1] */
    int64_t hint;                                     /* keys 0..hint-1 are known to exist (list part) */
} Table;

static Box nil_box = { TAG_NIL, { 0 } };

static const char *tag_name(int64_t t)
{
    switch (t) {
    case TAG_NIL: return "nil";    case TAG_BOOL: return "bool";
    case TAG_INT: return "int";    case TAG_FLOAT: return "float";
    case TAG_STR: return "string"; case TAG_FILE: return "file"; default: return "table";
    }
}

static void panic(int line, const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "Runtime error");
    if (line > 0) fprintf(stderr, " (line %d)", line);
    fprintf(stderr, ": ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void *xalloc(size_t n)
{
    void *p = ALLOC(n);
    if (!p) { fputs("Runtime error: out of memory\n", stderr); exit(1); }
    return p;
}
static void *xalloc_atomic(size_t n)
{
    void *p = ALLOC_ATOMIC(n);
    if (!p) { fputs("Runtime error: out of memory\n", stderr); exit(1); }
    return p;
}

/* ------------------------------------------------------------ start-up */

static void fatal_signal(int sig)
{
    static const char msg[] =
        "Runtime error: segmentation fault (most likely a stack overflow caused by "
        "infinite or very deep recursion)\n";
    (void)sig;
    if (write(2, msg, sizeof msg - 1) < 0) { /* nothing to do */ }
    _exit(139);
}

void rt_init(int argc, char **argv)
{
    (void)argc;
#ifdef __linux__
    /* Recursion replaces loops, so give the program a large stack (1 GiB or
     * the hard limit).  The limit is applied at exec time, so re-exec once. */
    if (!getenv("MINI_STACK_SET")) {
        struct rlimit rl;
        if (getrlimit(RLIMIT_STACK, &rl) == 0) {
            rlim_t want = (rlim_t)1 << 30;
            if (rl.rlim_max != RLIM_INFINITY && rl.rlim_max < want) want = rl.rlim_max;
            if (rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur < want) {
                rl.rlim_cur = want;
                if (setrlimit(RLIMIT_STACK, &rl) == 0) {
                    setenv("MINI_STACK_SET", "1", 1);
                    execv("/proc/self/exe", argv);       /* only returns on failure */
                }
            }
        }
    }
#else
    (void)argv;
#endif
#ifdef USE_GC
    GC_INIT();
#endif
    stack_t ss;
    ss.ss_size = 65536;
    ss.ss_sp = malloc(ss.ss_size);
    ss.ss_flags = 0;
    if (ss.ss_sp && sigaltstack(&ss, NULL) == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = fatal_signal;
        sa.sa_flags = SA_ONSTACK;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
    }
}

/* ------------------------------------------------------------ boxes */

void *rt_box_int(int64_t v)   { Box *b = xalloc(sizeof *b); b->tag = TAG_INT;   b->u.i = v; return b; }
void *rt_box_float(double v)  { Box *b = xalloc(sizeof *b); b->tag = TAG_FLOAT; b->u.f = v; return b; }
void *rt_box_bool(int32_t v)  { Box *b = xalloc(sizeof *b); b->tag = TAG_BOOL;  b->u.i = v != 0; return b; }
void *rt_box_str(char *s)     { Box *b = xalloc(sizeof *b); b->tag = TAG_STR;   b->u.p = s; return b; }
void *rt_box_table(void *t)
{
    if (!t) return &nil_box;                           /* a null table reference is nil */
    Box *b = xalloc(sizeof *b); b->tag = TAG_TABLE; b->u.p = t; return b;
}
void *rt_box_nil(void)        { return &nil_box; }

static void type_error(int line, const char *want, const Box *b)
{
    panic(line, "expected %s, got %s", want, tag_name(b->tag));
}

int64_t rt_unbox_int(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag != TAG_INT) type_error(line, "int", b);
    return b->u.i;
}
double rt_unbox_float(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_FLOAT) return b->u.f;
    if (b->tag == TAG_INT)   return (double)b->u.i;
    type_error(line, "float", b);
    return 0;
}
int32_t rt_unbox_bool(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag != TAG_BOOL) type_error(line, "bool", b);
    return (int32_t)b->u.i;
}
char *rt_unbox_str(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag != TAG_STR) type_error(line, "string", b);
    return b->u.p;
}
void *rt_unbox_table(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_NIL) return NULL;                /* nil is a valid table reference */
    if (b->tag != TAG_TABLE) type_error(line, "table", b);
    return b->u.p;
}
void *rt_check_table(void *t, int32_t line)
{
    if (!t) panic(line, "attempt to index a nil value");
    return t;
}
int64_t rt_unbox_nil(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag != TAG_NIL) type_error(line, "nil", b);
    return 0;
}

/* ------------------------------------------------------------ equality */

int32_t rt_eq(void *pa, void *pb)
{
    Box *a = pa, *b = pb;
    if ((a->tag == TAG_INT || a->tag == TAG_FLOAT) && (b->tag == TAG_INT || b->tag == TAG_FLOAT)) {
        if (a->tag == TAG_INT && b->tag == TAG_INT) return a->u.i == b->u.i;
        double x = a->tag == TAG_INT ? (double)a->u.i : a->u.f;
        double y = b->tag == TAG_INT ? (double)b->u.i : b->u.f;
        return x == y;
    }
    if (a->tag != b->tag) return 0;
    switch (a->tag) {
    case TAG_NIL:   return 1;
    case TAG_BOOL:  return a->u.i == b->u.i;
    case TAG_STR:   return strcmp(a->u.p, b->u.p) == 0;
    default:        return a->u.p == b->u.p;           /* tables: identity */
    }
}

/* ------------------------------------------------------------ tables */

static uint64_t mix(uint64_t x)
{
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static uint64_t hash_key(const Box *k)
{
    switch (k->tag) {
    case TAG_INT:  return mix((uint64_t)k->u.i);
    case TAG_BOOL: return mix((uint64_t)k->u.i + 0x9e3779b97f4a7c15ULL);
    case TAG_FLOAT: { uint64_t b; memcpy(&b, &k->u.f, sizeof b); return mix(b); }
    case TAG_STR: {
        uint64_t h = 1469598103934665603ULL;
        for (const unsigned char *s = k->u.p; *s; s++) { h ^= *s; h *= 1099511628211ULL; }
        return mix(h);
    }
    default: return mix((uint64_t)(uintptr_t)k->u.p);
    }
}

static int key_eq(const Box *a, const Box *b)
{
    if (a->tag != b->tag) return 0;
    switch (a->tag) {
    case TAG_FLOAT: return a->u.f == b->u.f;
    case TAG_STR:   return strcmp(a->u.p, b->u.p) == 0;
    case TAG_TABLE: return a->u.p == b->u.p;
    default:        return a->u.i == b->u.i;
    }
}

/* floats with an integral value are the same key as the int (like Lua) */
static const Box *norm_key(const Box *k, Box *tmp)
{
    if (k->tag == TAG_FLOAT) {
        double f = k->u.f;
        if (f != f) panic(0, "a table key cannot be NaN");
        if (f == floor(f) && fabs(f) < 9.0e18) {
            tmp->tag = TAG_INT; tmp->u.i = (int64_t)f;
            return tmp;
        }
    }
    return k;
}

static int64_t tfind(const Table *t, const Box *k, uint64_t h, uint64_t *slot)
{
    if (!t->icap) return -1;
    uint64_t mask = (uint64_t)t->icap - 1, i = h & mask;
    for (;;) {
        int32_t s = t->idx[i];
        if (s == 0) return -1;
        if (s > 0 && key_eq(t->e[s - 1].key, k)) { if (slot) *slot = i; return s - 1; }
        i = (i + 1) & mask;
    }
}

static void tplace(Table *t, int64_t entry, uint64_t h)
{
    uint64_t mask = (uint64_t)t->icap - 1, i = h & mask;
    while (t->idx[i] != 0) i = (i + 1) & mask;
    t->idx[i] = (int32_t)(entry + 1);
}

static void tgrow(Table *t)
{
    int64_t ncap = t->live * 2 > 8 ? t->live * 2 : 8;
    Entry *ne = xalloc((size_t)ncap * sizeof *ne);
    int64_t n = 0;
    for (int64_t i = 0; i < t->used; i++)
        if (t->e[i].key) ne[n++] = t->e[i];
    int64_t nicap = 16;
    while (nicap < ncap * 2) nicap <<= 1;
    int32_t *nidx = xalloc_atomic((size_t)nicap * sizeof *nidx);
    memset(nidx, 0, (size_t)nicap * sizeof *nidx);
    t->e = ne; t->used = n; t->cap = ncap; t->idx = nidx; t->icap = nicap;
    for (int64_t i = 0; i < n; i++) tplace(t, i, hash_key(ne[i].key));
}

void *rt_table_new(void)
{
    return xalloc(sizeof(Table));
}

/* Core lookup / update.  `probe` may live on the C stack: a key box is
 * allocated only when a new entry is really created. */
static Box *tget(Table *t, const Box *probe)
{
    Box tmp;
    const Box *k = norm_key(probe, &tmp);
    int64_t i = tfind(t, k, hash_key(k), NULL);
    return i < 0 ? &nil_box : t->e[i].val;
}

static void tset(Table *t, const Box *probe, Box *val)
{
    Box tmp;
    if (probe->tag == TAG_NIL) panic(0, "a table key cannot be nil");
    const Box *k = norm_key(probe, &tmp);
    uint64_t h = hash_key(k), slot = 0;
    int64_t i = tfind(t, k, h, &slot);
    if (val->tag == TAG_NIL) {                         /* t[k] = nil deletes */
        if (i >= 0) {
            t->e[i].key = NULL; t->e[i].val = NULL; t->idx[slot] = -1; t->live--;
            if (k->tag == TAG_INT && k->u.i >= 0 && k->u.i < t->hint) t->hint = k->u.i;
        }
        return;
    }
    if (i >= 0) { t->e[i].val = val; return; }
    if (t->used == t->cap) tgrow(t);
    Box *kb = xalloc(sizeof *kb);
    *kb = *k;
    int64_t n = t->used++;
    t->e[n].key = kb; t->e[n].val = val; t->live++;
    tplace(t, n, h);
}

void *rt_table_get(void *t, void *k) { return tget(t, k); }
void *rt_table_get_i(void *t, int64_t i)
{
    Box k; k.tag = TAG_INT; k.u.i = i;
    return tget(t, &k);
}
void *rt_table_get_s(void *t, char *s)
{
    Box k; k.tag = TAG_STR; k.u.p = s;
    return tget(t, &k);
}
void rt_table_set(void *t, void *k, void *v) { tset(t, k, v); }
void rt_table_set_i(void *t, int64_t i, void *v)
{
    Box k; k.tag = TAG_INT; k.u.i = i;
    tset(t, &k, v);
}
void rt_table_set_s(void *t, char *s, void *v)
{
    Box k; k.tag = TAG_STR; k.u.p = s;
    tset(t, &k, v);
}
int64_t rt_table_len(void *t) { return ((Table *)t)->live; }

void *rt_table_keys(void *tp)
{
    Table *t = tp;
    Table *r = rt_table_new();
    int64_t n = 0;
    for (int64_t i = 0; i < t->used; i++)
        if (t->e[i].key) rt_table_set_i(r, n++, t->e[i].key);
    return r;
}

/* ------------------------------------------------------------ strings */

static char *new_string(size_t len)
{
    char *s = xalloc_atomic(len + 1);
    s[len] = '\0';
    return s;
}

char *rt_str_concat(char *a, char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    char *r = new_string(la + lb);
    memcpy(r, a, la);
    memcpy(r + la, b, lb);
    return r;
}
int32_t rt_str_cmp(char *a, char *b) { int c = strcmp(a, b); return c < 0 ? -1 : c > 0; }
int64_t rt_str_len(char *s)          { return (int64_t)strlen(s); }

char *rt_str_index(char *s, int64_t i, int32_t line)
{
    int64_t n = (int64_t)strlen(s);
    int64_t j = i < 0 ? i + n : i;                      /* s[-1] is the last byte */
    if (j < 0 || j >= n) panic(line, "string index %lld out of range (length %lld)", (long long)i, (long long)n);
    char *r = new_string(1);
    r[0] = s[j];
    return r;
}

/* ------------------------------------------------------------ arithmetic */

int64_t rt_idiv(int64_t a, int64_t b, int32_t line)
{
    if (b == 0) panic(line, "division by zero");
    if (b == -1) return (int64_t)(0 - (uint64_t)a);
    return a / b;
}
int64_t rt_imod(int64_t a, int64_t b, int32_t line)
{
    if (b == 0) panic(line, "modulo by zero");
    if (b == -1) return 0;
    return a % b;
}

/* ------------------------------------------------------------ formatting */

typedef struct { char *p; size_t n, cap; } SBuf;

static void sb_add(SBuf *sb, const char *s, size_t len)
{
    if (sb->n + len + 1 > sb->cap) {
        size_t nc = (sb->n + len + 1) * 2;
        char *np = xalloc_atomic(nc);
        if (sb->n) memcpy(np, sb->p, sb->n);
        sb->p = np; sb->cap = nc;
    }
    memcpy(sb->p + sb->n, s, len);
    sb->n += len;
    sb->p[sb->n] = '\0';
}
static void sb_str(SBuf *sb, const char *s) { sb_add(sb, s, strlen(s)); }

/* shortest representation that round-trips, Python style (1.0, 0.1, 1e+20) */
static void fmt_float(char *buf, size_t n, double d)
{
    if (d != d) { snprintf(buf, n, "nan"); return; }
    if (isinf(d)) { snprintf(buf, n, d < 0 ? "-inf" : "inf"); return; }
    int p;
    for (p = 1; p <= 17; p++) {
        snprintf(buf, n, "%.*e", p - 1, d);
        if (strtod(buf, NULL) == d) break;
    }
    if (p > 17) p = 17;
    const char *e = strchr(buf, 'e');
    int x = e ? atoi(e + 1) : 0;
    if (x >= -4 && x < 16) {
        int decimals = p - 1 - x;
        if (decimals < 0) decimals = 0;
        snprintf(buf, n, "%.*f", decimals, d);
        if (!strchr(buf, '.')) strncat(buf, ".0", n - strlen(buf) - 1);
    }
}

static int is_ident(const char *s)
{
    if (!(isalpha((unsigned char)*s) || *s == '_')) return 0;
    for (; *s; s++) if (!(isalnum((unsigned char)*s) || *s == '_')) return 0;
    return 1;
}

static void fmt_box(SBuf *sb, const Box *b, int top, int depth);
static void fmt_file(SBuf *sb, const void *f);

static void fmt_quoted(SBuf *sb, const char *s)
{
    sb_str(sb, "\"");
    for (; *s; s++) {
        switch (*s) {
        case '\n': sb_str(sb, "\\n");  break;
        case '\t': sb_str(sb, "\\t");  break;
        case '\r': sb_str(sb, "\\r");  break;
        case '\\': sb_str(sb, "\\\\"); break;
        case '"':  sb_str(sb, "\\\""); break;
        default:   sb_add(sb, s, 1);
        }
    }
    sb_str(sb, "\"");
}

static void fmt_table(SBuf *sb, const Table *t, int depth)
{
    if (depth >= 8) { sb_str(sb, "{...}"); return; }
    sb_str(sb, "{");
    int64_t pos = 0;
    int first = 1;
    for (int64_t i = 0; i < t->used; i++) {
        const Entry *en = &t->e[i];
        if (!en->key) continue;
        if (!first) sb_str(sb, ", ");
        first = 0;
        if (en->key->tag == TAG_INT && en->key->u.i == pos) {
            pos++;                                      /* positional */
        } else if (en->key->tag == TAG_STR && is_ident(en->key->u.p)) {
            sb_str(sb, en->key->u.p); sb_str(sb, " = ");
        } else {
            sb_str(sb, "["); fmt_box(sb, en->key, 0, depth + 1); sb_str(sb, "] = ");
        }
        fmt_box(sb, en->val, 0, depth + 1);
    }
    sb_str(sb, "}");
}

static void fmt_box(SBuf *sb, const Box *b, int top, int depth)
{
    char tmp[64];
    switch (b->tag) {
    case TAG_NIL:   sb_str(sb, "nil"); break;
    case TAG_BOOL:  sb_str(sb, b->u.i ? "true" : "false"); break;
    case TAG_INT:   snprintf(tmp, sizeof tmp, "%lld", (long long)b->u.i); sb_str(sb, tmp); break;
    case TAG_FLOAT: fmt_float(tmp, sizeof tmp, b->u.f); sb_str(sb, tmp); break;
    case TAG_STR:   if (top) sb_str(sb, b->u.p); else fmt_quoted(sb, b->u.p); break;
    case TAG_FILE:  fmt_file(sb, b->u.p); break;
    default:        fmt_table(sb, b->u.p, depth); break;
    }
}

/* ------------------------------------------------------------ printing */

void rt_print_int(int64_t v)   { printf("%lld", (long long)v); }
void rt_print_float(double v)  { char b[64]; fmt_float(b, sizeof b, v); fputs(b, stdout); }
void rt_print_bool(int32_t v)  { fputs(v ? "true" : "false", stdout); }
void rt_print_str(char *s)     { fputs(s, stdout); }
void rt_print_nil(void)        { fputs("nil", stdout); }
void rt_print_space(void)      { fputc(' ', stdout); }
void rt_print_nl(void)         { fputc('\n', stdout); }

void rt_print_any(void *p)
{
    SBuf sb = {0};
    fmt_box(&sb, p, 1, 0);
    if (sb.p) fputs(sb.p, stdout);
}
void rt_print_table(void *t)
{
    if (!t) { rt_print_nil(); return; }
    Box b; b.tag = TAG_TABLE; b.u.p = t;
    rt_print_any(&b);
}

char *rt_any_to_str(void *p)
{
    SBuf sb = {0};
    fmt_box(&sb, p, 1, 0);
    if (!sb.p) return new_string(0);
    return sb.p;
}

/* ------------------------------------------------------------ input */

char *rt_input(char *prompt)
{
    if (prompt) fputs(prompt, stdout);
    fflush(stdout);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n < 0) { free(line); return new_string(0); }       /* EOF -> "" */
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
    char *r = new_string((size_t)n);
    memcpy(r, line, (size_t)n);
    free(line);
    return r;
}

/* ------------------------------------------------------------ conversions */

int64_t rt_float_to_int(double d)
{
    if (d != d || d >= 9.2233720368547758e18 || d <= -9.2233720368547758e18)
        panic(0, "cannot convert float %g to int (out of range)", d);
    return (int64_t)d;
}

int64_t rt_str_to_int(char *s, int32_t line)
{
    char *end;
    errno = 0;
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    long long v = strtoll(p, &end, 10);
    if (end == p || errno == ERANGE) panic(line, "cannot convert \"%s\" to int", s);
    while (isspace((unsigned char)*end)) end++;
    if (*end) panic(line, "cannot convert \"%s\" to int", s);
    return v;
}

double rt_str_to_float(char *s, int32_t line)
{
    char *end;
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    double v = strtod(p, &end);
    if (end == p) panic(line, "cannot convert \"%s\" to float", s);
    while (isspace((unsigned char)*end)) end++;
    if (*end) panic(line, "cannot convert \"%s\" to float", s);
    return v;
}

int64_t rt_any_to_int(void *p, int32_t line)
{
    Box *b = p;
    switch (b->tag) {
    case TAG_INT:   return b->u.i;
    case TAG_BOOL:  return b->u.i;
    case TAG_FLOAT: return rt_float_to_int(b->u.f);
    case TAG_STR:   return rt_str_to_int(b->u.p, line);
    default:        panic(line, "cannot convert %s to int", tag_name(b->tag));
    }
    return 0;
}

double rt_any_to_float(void *p, int32_t line)
{
    Box *b = p;
    switch (b->tag) {
    case TAG_INT:   return (double)b->u.i;
    case TAG_FLOAT: return b->u.f;
    case TAG_STR:   return rt_str_to_float(b->u.p, line);
    default:        panic(line, "cannot convert %s to float", tag_name(b->tag));
    }
    return 0;
}

char *rt_any_type(void *p)
{
    return (char *)tag_name(((Box *)p)->tag);          /* static string literal */
}

int64_t rt_any_len(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_STR)   return (int64_t)strlen(b->u.p);
    if (b->tag == TAG_TABLE) return ((Table *)b->u.p)->live;
    panic(line, "len() expects a string or a table, got %s", tag_name(b->tag));
    return 0;
}


/* ================================================================== slices */

/* s[lo:hi] with Python semantics: negative bounds count from the end and
 * out-of-range bounds are clamped. A missing end arrives as INT64_MAX. */
char *rt_str_slice(char *s, int64_t lo, int64_t hi)
{
    int64_t n = (int64_t)strlen(s);
    if (lo < 0) { lo += n; if (lo < 0) lo = 0; }
    if (hi < 0) { hi += n; if (hi < 0) hi = 0; }
    if (lo > n) lo = n;
    if (hi > n) hi = n;
    if (hi < lo) hi = lo;
    char *r = new_string((size_t)(hi - lo));
    memcpy(r, s + lo, (size_t)(hi - lo));
    return r;
}

/* ============================================================ string methods */

char *rt_str_upper(char *s)
{
    size_t n = strlen(s);
    char *r = new_string(n);
    for (size_t i = 0; i < n; i++) r[i] = (char)toupper((unsigned char)s[i]);
    return r;
}
char *rt_str_lower(char *s)
{
    size_t n = strlen(s);
    char *r = new_string(n);
    for (size_t i = 0; i < n; i++) r[i] = (char)tolower((unsigned char)s[i]);
    return r;
}
char *rt_str_strip(char *s)
{
    size_t a = 0, b = strlen(s);
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    char *r = new_string(b - a);
    memcpy(r, s + a, b - a);
    return r;
}
int64_t rt_str_find(char *s, char *sub)
{
    char *p = strstr(s, sub);
    return p ? (int64_t)(p - s) : -1;
}
int32_t rt_str_contains(char *s, char *sub)   { return strstr(s, sub) != NULL; }
int32_t rt_str_startswith(char *s, char *pre) { return strncmp(s, pre, strlen(pre)) == 0; }
int32_t rt_str_endswith(char *s, char *suf)
{
    size_t n = strlen(s), m = strlen(suf);
    return m <= n && memcmp(s + n - m, suf, m) == 0;
}

char *rt_str_replace(char *s, char *old, char *rep)
{
    size_t n = strlen(s), lo = strlen(old), lr = strlen(rep);
    SBuf sb = {0};
    if (lo == 0) {                                   /* "ab".replace("", "-") == "-a-b-" */
        for (size_t i = 0; i < n; i++) { sb_add(&sb, rep, lr); sb_add(&sb, s + i, 1); }
        sb_add(&sb, rep, lr);
    } else {
        const char *p = s, *q;
        while ((q = strstr(p, old)) != NULL) {
            sb_add(&sb, p, (size_t)(q - p));
            sb_add(&sb, rep, lr);
            p = q + lo;
        }
        sb_str(&sb, p);
    }
    return sb.p ? sb.p : new_string(0);
}

static char *dup_range(const char *s, size_t len)
{
    char *r = new_string(len);
    memcpy(r, s, len);
    return r;
}

void *rt_str_split(char *s, char *sep, int32_t line)
{
    size_t ls = strlen(sep);
    if (ls == 0) panic(line, "split() needs a non-empty separator");
    Table *t = rt_table_new();
    int64_t k = 0;
    const char *p = s, *q;
    while ((q = strstr(p, sep)) != NULL) {
        rt_table_set_i(t, k++, rt_box_str(dup_range(p, (size_t)(q - p))));
        p = q + ls;
    }
    rt_table_set_i(t, k, rt_box_str(dup_range(p, strlen(p))));
    return t;
}

/* sep.join(table): joins the values in order; non-strings are converted */
char *rt_str_join(char *sep, void *tp, int32_t line)
{
    Table *t = tp;
    if (!t) panic(line, "join() expects a table, got nil");
    SBuf sb = {0};
    int first = 1;
    for (int64_t i = 0; i < t->used; i++) {
        if (!t->e[i].key) continue;
        if (!first) sb_str(&sb, sep);
        first = 0;
        fmt_box(&sb, t->e[i].val, 1, 0);
    }
    return sb.p ? sb.p : new_string(0);
}

char *rt_str_repeat(char *s, int64_t n, int32_t line)
{
    size_t len = strlen(s);
    if (n <= 0 || len == 0) return new_string(0);
    if ((uint64_t)n > (1u << 30) / len) panic(line, "repeat(): result too large");
    char *r = new_string(len * (size_t)n);
    for (int64_t i = 0; i < n; i++) memcpy(r + (size_t)i * len, s, len);
    return r;
}

/* ============================================================ ord / chr (UTF-8) */

int64_t rt_ord(char *s, int32_t line)
{
    const unsigned char *u = (const unsigned char *)s;
    int64_t cp; int len;
    if (u[0] == 0)            panic(line, "ord() expects a string of length 1, got an empty string");
    else if (u[0] < 0x80)     { cp = u[0]; len = 1; }
    else if ((u[0] >> 5) == 6)  { cp = u[0] & 0x1F; len = 2; }
    else if ((u[0] >> 4) == 14) { cp = u[0] & 0x0F; len = 3; }
    else if ((u[0] >> 3) == 30) { cp = u[0] & 0x07; len = 4; }
    else                      { cp = u[0]; len = 1; }            /* stray byte */
    for (int i = 1; i < len; i++) {
        if ((u[i] & 0xC0) != 0x80) panic(line, "ord(): invalid UTF-8 sequence");
        cp = (cp << 6) | (u[i] & 0x3F);
    }
    if (u[len] != 0) panic(line, "ord() expects a string of length 1, got %lld bytes", (long long)strlen(s));
    return cp;
}

char *rt_chr(int64_t cp, int32_t line)
{
    if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        panic(line, "chr() argument %lld is not a valid code point", (long long)cp);
    char buf[5]; int n;
    if (cp < 0x80)        { buf[0] = (char)cp; n = 1; }
    else if (cp < 0x800)  { buf[0] = (char)(0xC0 | (cp >> 6));  buf[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000){ buf[0] = (char)(0xE0 | (cp >> 12)); buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                            buf[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
    else                  { buf[0] = (char)(0xF0 | (cp >> 18)); buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
                            buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); buf[3] = (char)(0x80 | (cp & 0x3F)); n = 4; }
    return dup_range(buf, (size_t)n);
}

/* ============================================================ format() */

/* insert `sep` between groups of three digits of the integer part */
static char *group_digits(const char *digits, char sep)
{
    size_t ilen = 0;
    while (isdigit((unsigned char)digits[ilen])) ilen++;
    size_t extra = ilen > 3 ? (ilen - 1) / 3 : 0;
    char *r = new_string(strlen(digits) + extra);
    size_t w = 0;
    for (size_t i = 0; i < ilen; i++) {
        if (i && (ilen - i) % 3 == 0) r[w++] = sep;
        r[w++] = digits[i];
    }
    strcpy(r + w, digits + ilen);
    return r;
}

/* format(value, spec) with a subset of Python's format-spec mini-language:
 *   [[fill]align][sign][#][0][width][, or _][.precision][type]
 *   align < > ^   sign + - (space)   type d f F e E g G % x X o b s       */
char *rt_format(void *vp, char *spec, int32_t line)
{
    Box *b = vp;
    char fill = ' ', align = 0, sign = '-', type = 0, group = 0;
    int zero = 0, fill_explicit = 0, alt = 0;
    long width = 0, prec = -1;
    const char *p = spec;
    size_t sl = strlen(spec);

    if (sl >= 2 && strchr("<>^", spec[1]))      { fill = spec[0]; fill_explicit = 1; align = spec[1]; p = spec + 2; }
    else if (sl >= 1 && strchr("<>^", spec[0])) { align = spec[0]; p = spec + 1; }
    if (*p == '+' || *p == '-' || *p == ' ') sign = *p++;
    if (*p == '#') { alt = 1; p++; }
    if (*p == '0') { zero = 1; p++; }
    while (isdigit((unsigned char)*p)) { width = width * 10 + (*p++ - '0'); if (width > 100000) panic(line, "format width too large"); }
    if (*p == ',' || *p == '_') group = *p++;
    if (*p == '.') {
        p++;
        if (!isdigit((unsigned char)*p)) panic(line, "invalid format spec '%s'", spec);
        prec = 0;
        while (isdigit((unsigned char)*p)) { prec = prec * 10 + (*p++ - '0'); if (prec > 1000) panic(line, "format precision too large"); }
    }
    if (*p) type = *p++;
    if (*p) panic(line, "invalid format spec '%s'", spec);

    int is_int = b->tag == TAG_INT, is_float = b->tag == TAG_FLOAT;
    if (type == 0) type = is_int ? 'd' : is_float ? (prec >= 0 ? 'g' : 'r') : 's';

    int numeric = 1, neg = 0;
    char *digits = NULL;                       /* the number without its sign, or the text */
    char tmp[1100];

    switch (type) {
    case 'd': case 'x': case 'X': case 'o': case 'b': {
        if (!is_int) panic(line, "cannot format %s with format code '%c'", tag_name(b->tag), type);
        int64_t v = b->u.i;
        neg = v < 0;
        uint64_t m = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
        if (type == 'd') snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)m);
        else if (type == 'x') snprintf(tmp, sizeof tmp, "%llx", (unsigned long long)m);
        else if (type == 'X') snprintf(tmp, sizeof tmp, "%llX", (unsigned long long)m);
        else if (type == 'o') snprintf(tmp, sizeof tmp, "%llo", (unsigned long long)m);
        else {
            char rev[72]; int k = 0;
            if (m == 0) rev[k++] = '0';
            while (m) { rev[k++] = (char)('0' + (m & 1)); m >>= 1; }
            for (int i = 0; i < k; i++) tmp[i] = rev[k - 1 - i];
            tmp[k] = '\0';
        }
        digits = dup_range(tmp, strlen(tmp));
        break;
    }
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case '%': case 'r': {
        if (!is_int && !is_float) panic(line, "cannot format %s with format code '%c'", tag_name(b->tag), type);
        double d = is_int ? (double)b->u.i : b->u.f;
        neg = signbit(d) && d == d;
        double a = fabs(d);
        int pr = prec < 0 ? 6 : (int)prec;
        int n;
        if (type == 'r') {
            fmt_float(tmp, sizeof tmp, a);
            digits = dup_range(tmp, strlen(tmp));
        } else if (type == '%') {
            n = snprintf(NULL, 0, "%.*f%%", pr, a * 100.0);
            digits = new_string((size_t)n);
            snprintf(digits, (size_t)n + 1, "%.*f%%", pr, a * 100.0);
        } else {
            char conv = type == 'F' ? 'f' : type;
            char f2[5] = { '%', '.', '*', conv, '\0' };
            int pp = (pr == 0 && (conv == 'g' || conv == 'G')) ? 1 : pr;
            n = snprintf(NULL, 0, f2, pp, a);
            digits = new_string((size_t)n);
            snprintf(digits, (size_t)n + 1, f2, pp, a);
        }
        if (type == 'F' || type == 'E' || type == 'G') for (char *c = digits; *c; c++) *c = (char)toupper((unsigned char)*c);
        break;
    }
    case 's': {
        numeric = 0;
        SBuf sb = {0};
        fmt_box(&sb, b, 1, 0);
        size_t len = sb.p ? sb.n : 0;
        if (prec >= 0 && (size_t)prec < len) len = (size_t)prec;
        digits = dup_range(sb.p ? sb.p : "", len);
        break;
    }
    default:
        panic(line, "unknown format code '%c'", type);
    }

    if (numeric && group && type != 'x' && type != 'X' && type != 'o' && type != 'b')
        digits = group_digits(digits, group);

    const char *sg = "";
    if (numeric) sg = neg ? "-" : sign == '+' ? "+" : sign == ' ' ? " " : "";
    if (numeric && alt && (type == 'x' || type == 'X' || type == 'o' || type == 'b')) {
        char *pre = new_string(strlen(sg) + 2);          /* sign, then 0x / 0X / 0o / 0b */
        strcpy(pre, sg);
        pre[strlen(sg)] = '0';
        pre[strlen(sg) + 1] = type;
        sg = pre;
    }
    size_t total = strlen(sg) + strlen(digits);

    if (zero) {
        if (!fill_explicit) fill = '0';
        if (!align) align = numeric ? '=' : '<';
    }
    if (!align) align = numeric ? '>' : '<';

    size_t pad = (size_t)width > total ? (size_t)width - total : 0;
    size_t left = 0, right = 0, mid = 0;
    if (align == '<') right = pad;
    else if (align == '>') left = pad;
    else if (align == '^') { left = pad / 2; right = pad - left; }
    else mid = pad;                                          /* '=' : between sign and digits */

    char *r = new_string(left + strlen(sg) + mid + strlen(digits) + right);
    char *w = r;
    memset(w, fill, left); w += left;
    memcpy(w, sg, strlen(sg)); w += strlen(sg);
    memset(w, fill, mid); w += mid;
    memcpy(w, digits, strlen(digits)); w += strlen(digits);
    memset(w, fill, right);
    return r;
}


/* =========================================================== table slices / methods */

/* The "list part" of a table is the run of integer keys 0, 1, 2, ... up to the
 * first gap.  Its length is cached in `hint` so that append stays O(1). */

static Table *need_table(void *tp, int32_t line)
{
    if (!tp) panic(line, "attempt to index a nil value");
    return tp;
}

static Box *list_at(Table *t, int64_t i)
{
    Box k; k.tag = TAG_INT; k.u.i = i;
    return tget(t, &k);
}

static void list_put(Table *t, int64_t i, Box *v)
{
    Box k; k.tag = TAG_INT; k.u.i = i;
    tset(t, &k, v);
}

static int64_t list_len(Table *t)
{
    int64_t i = t->hint;
    Box k; k.tag = TAG_INT;
    for (;;) {
        k.u.i = i;
        if (tfind(t, &k, hash_key(&k), NULL) < 0) break;
        i++;
    }
    t->hint = i;
    return i;
}

static void list_remove_at(Table *t, int64_t j, int64_t n)
{
    for (int64_t k = j; k + 1 < n; k++) list_put(t, k, list_at(t, k + 1));
    list_put(t, n - 1, &nil_box);                          /* deletes the last key */
}

void *rt_tbl_slice(void *tp, int64_t lo, int64_t hi, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    if (lo < 0) { lo += n; if (lo < 0) lo = 0; }
    if (hi < 0) { hi += n; if (hi < 0) hi = 0; }
    if (lo > n) lo = n;
    if (hi > n) hi = n;
    Table *r = rt_table_new();
    for (int64_t i = lo; i < hi; i++) list_put(r, i - lo, list_at(t, i));
    return r;
}

/* s[a:b] on a value whose type is only known at run time */
void *rt_any_slice(void *p, int64_t lo, int64_t hi, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_STR)   return rt_box_str(rt_str_slice(b->u.p, lo, hi));
    if (b->tag == TAG_TABLE) return rt_box_table(rt_tbl_slice(b->u.p, lo, hi, line));
    panic(line, "cannot slice %s (only strings and tables)", tag_name(b->tag));
    return NULL;
}

void *rt_tbl_append(void *tp, void *v, int32_t line)
{
    Table *t = need_table(tp, line);
    if (((Box *)v)->tag == TAG_NIL) panic(line, "append(): tables cannot store nil");
    list_put(t, list_len(t), v);
    return t;
}

void *rt_tbl_pop(void *tp, int64_t i, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    if (n == 0) panic(line, "pop() from an empty table");
    int64_t j = i < 0 ? i + n : i;
    if (j < 0 || j >= n) panic(line, "pop index %lld out of range (list length %lld)", (long long)i, (long long)n);
    Box *val = list_at(t, j);
    list_remove_at(t, j, n);
    return val;
}

void *rt_tbl_insert(void *tp, int64_t i, void *v, int32_t line)
{
    Table *t = need_table(tp, line);
    if (((Box *)v)->tag == TAG_NIL) panic(line, "insert(): tables cannot store nil");
    int64_t n = list_len(t);
    if (i < 0) { i += n; if (i < 0) i = 0; }
    if (i > n) i = n;
    for (int64_t k = n; k > i; k--) list_put(t, k, list_at(t, k - 1));
    list_put(t, i, v);
    return t;
}

void *rt_tbl_remove(void *tp, void *v, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    for (int64_t i = 0; i < n; i++) {
        if (rt_eq(list_at(t, i), v)) { list_remove_at(t, i, n); return t; }
    }
    panic(line, "remove(): value not found");
    return NULL;
}

void *rt_tbl_extend(void *tp, void *op, int32_t line)
{
    Table *t = need_table(tp, line);
    Table *o = need_table(op, line);
    int64_t n2 = list_len(o);                              /* snapshot: t.extend(t) is fine */
    for (int64_t i = 0; i < n2; i++) list_put(t, list_len(t), list_at(o, i));
    return t;
}

int64_t rt_tbl_index(void *tp, void *v, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    for (int64_t i = 0; i < n; i++)
        if (rt_eq(list_at(t, i), v)) return i;
    return -1;
}

/* is the value stored under any key? (works for lists and for dictionaries) */
int32_t rt_tbl_contains(void *tp, void *v, int32_t line)
{
    Table *t = need_table(tp, line);
    for (int64_t i = 0; i < t->used; i++)
        if (t->e[i].key && rt_eq(t->e[i].val, v)) return 1;
    return 0;
}

void *rt_tbl_reverse(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    for (int64_t i = 0; i < n / 2; i++) {
        Box *a = list_at(t, i), *b = list_at(t, n - 1 - i);
        list_put(t, i, b);
        list_put(t, n - 1 - i, a);
    }
    return t;
}

static int sort_le(const Box *a, const Box *b)             /* a <= b, same kind guaranteed */
{
    if (a->tag == TAG_STR) return strcmp(a->u.p, b->u.p) <= 0;
    if (a->tag == TAG_INT && b->tag == TAG_INT) return a->u.i <= b->u.i;
    double x = a->tag == TAG_INT ? (double)a->u.i : a->u.f;
    double y = b->tag == TAG_INT ? (double)b->u.i : b->u.f;
    return x <= y;
}

/* stable ascending sort of the list part (all numbers, or all strings) */
void *rt_tbl_sort(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    if (n < 2) return t;
    Box **a = xalloc((size_t)n * sizeof *a);
    Box **tmp = xalloc((size_t)n * sizeof *tmp);
    int kind = 0;
    for (int64_t i = 0; i < n; i++) {
        Box *b = list_at(t, i);
        int k = (b->tag == TAG_INT || b->tag == TAG_FLOAT) ? 1 : b->tag == TAG_STR ? 2 : 0;
        if (!k) panic(line, "sort() cannot compare %s values", tag_name(b->tag));
        if (kind && kind != k) panic(line, "sort() cannot compare numbers with strings");
        kind = k;
        a[i] = b;
    }
    for (int64_t w = 1; w < n; w *= 2) {
        for (int64_t lo = 0; lo < n; lo += 2 * w) {
            int64_t mid = lo + w < n ? lo + w : n;
            int64_t hi = lo + 2 * w < n ? lo + 2 * w : n;
            int64_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = sort_le(a[i], a[j]) ? a[i++] : a[j++];
            while (i < mid) tmp[k++] = a[i++];
            while (j < hi)  tmp[k++] = a[j++];
        }
        Box **sw = a; a = tmp; tmp = sw;
    }
    for (int64_t i = 0; i < n; i++) list_put(t, i, a[i]);
    return t;
}

/* shallow copy of every entry, in insertion order */
void *rt_tbl_copy(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    Table *r = rt_table_new();
    for (int64_t i = 0; i < t->used; i++)
        if (t->e[i].key) tset(r, t->e[i].key, t->e[i].val);
    return r;
}


/* =================================================================== files */

typedef struct {
    FILE *fp;
    char *path;
    int mode;                     /* 0 read, 1 write, 2 append */
    int closed;
} File;

static void fmt_file(SBuf *sb, const void *fp)
{
    const File *f = fp;
    sb_str(sb, f->closed ? "<closed file " : "<file ");
    sb_str(sb, f->path);
    sb_str(sb, f->mode == 0 ? " (r)>" : f->mode == 1 ? " (w)>" : " (a)>");
}

void *rt_box_file(void *f)
{
    if (!f) return &nil_box;                          /* a null handle is nil */
    Box *b = xalloc(sizeof *b); b->tag = TAG_FILE; b->u.p = f; return b;
}
void *rt_unbox_file(void *p, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_NIL) return NULL;
    if (b->tag != TAG_FILE) type_error(line, "file", b);
    return b->u.p;
}

#ifdef USE_GC
static void file_finalizer(void *obj, void *client)
{
    File *f = obj;
    (void)client;
    if (!f->closed && f->fp) { fclose(f->fp); f->closed = 1; }
}
#endif

/* open(path, "r" | "w" | "a"): returns nil when the file cannot be opened */
void *rt_open(char *path, char *mode, int32_t line)
{
    int m;
    if (!strcmp(mode, "r")) m = 0;
    else if (!strcmp(mode, "w")) m = 1;
    else if (!strcmp(mode, "a")) m = 2;
    else panic(line, "open(): invalid mode \"%s\" (use \"r\", \"w\" or \"a\")", mode);
    FILE *fp = fopen(path, mode);
    if (!fp) return NULL;
    File *f = xalloc(sizeof *f);
    f->fp = fp;
    f->path = dup_range(path, strlen(path));
    f->mode = m;
#ifdef USE_GC
    GC_REGISTER_FINALIZER(f, file_finalizer, NULL, NULL, NULL);
#endif
    return f;
}

static File *need_file(void *fp, int32_t line, int reading, const char *what)
{
    File *f = fp;
    if (!f) panic(line, "%s: the file is nil (did open() fail?)", what);
    if (f->closed) panic(line, "%s: I/O operation on a closed file", what);
    if (reading && f->mode != 0) panic(line, "%s: the file is not open for reading", what);
    if (!reading && f->mode == 0) panic(line, "%s: the file is not open for writing", what);
    return f;
}

char *rt_file_read(void *fp, int32_t line)
{
    File *f = need_file(fp, line, 1, "read()");
    SBuf sb = {0};
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f->fp)) > 0) sb_add(&sb, buf, n);
    return sb.p ? sb.p : new_string(0);
}

/* one line including its "\n"; "" at end of file */
char *rt_file_readline(void *fp, int32_t line)
{
    File *f = need_file(fp, line, 1, "readline()");
    char *buf = NULL;
    size_t cap = 0;
    ssize_t n = getline(&buf, &cap, f->fp);
    if (n < 0) { free(buf); return new_string(0); }
    char *r = dup_range(buf, (size_t)n);
    free(buf);
    return r;
}

void *rt_file_readlines(void *fp, int32_t line)
{
    File *f = need_file(fp, line, 1, "readlines()");
    Table *t = rt_table_new();
    int64_t k = 0;
    char *buf = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&buf, &cap, f->fp)) >= 0)
        rt_table_set_i(t, k++, rt_box_str(dup_range(buf, (size_t)n)));
    free(buf);
    return t;
}

int64_t rt_file_write(void *fp, char *s, int32_t line)
{
    File *f = need_file(fp, line, 0, "write()");
    size_t n = strlen(s);
    if (n && fwrite(s, 1, n, f->fp) != n) panic(line, "write(): could not write to \"%s\"", f->path);
    return (int64_t)n;
}

int64_t rt_file_close(void *fp, int32_t line)
{
    File *f = fp;
    if (!f) panic(line, "close(): the file is nil (did open() fail?)");
    if (!f->closed) { fclose(f->fp); f->closed = 1; }
    return 0;
}

/* ================================================================ random */

/* xoshiro256** seeded through splitmix64: the same seed gives the same
 * numbers on every machine (they differ from Python's, which uses another generator). */
static uint64_t rng_state[4];
static int rng_ready;

static uint64_t splitmix64(uint64_t *x)
{
    uint64_t z = (*x += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

static void rng_seed(uint64_t seed)
{
    for (int i = 0; i < 4; i++) rng_state[i] = splitmix64(&seed);
    rng_ready = 1;
}

static uint64_t rotl64(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

static uint64_t rng_next(void)
{
    if (!rng_ready) {                                   /* unseeded: use the clock and the pid */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        rng_seed((uint64_t)ts.tv_sec * 1000000007ULL ^ (uint64_t)ts.tv_nsec ^ ((uint64_t)getpid() << 32));
    }
    uint64_t *s = rng_state;
    uint64_t result = rotl64(s[1] * 5, 7) * 9;
    uint64_t t = s[1] << 17;
    s[2] ^= s[0]; s[3] ^= s[1]; s[1] ^= s[2]; s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl64(s[3], 45);
    return result;
}

/* uniform in [0, n), n > 0, without modulo bias */
static uint64_t rng_below(uint64_t n)
{
    uint64_t threshold = (0 - n) % n;
    for (;;) {
        uint64_t r = rng_next();
        if (r >= threshold) return r % n;
    }
}

int64_t rt_random_seed(int64_t seed, int32_t line)
{
    (void)line;
    rng_seed((uint64_t)seed);
    return 0;
}

double rt_random_random(int32_t line)
{
    (void)line;
    return (double)(rng_next() >> 11) * (1.0 / 9007199254740992.0);      /* [0, 1) */
}

int64_t rt_random_randint(int64_t a, int64_t b, int32_t line)
{
    if (a > b) panic(line, "random.randint(): empty range (%lld > %lld)", (long long)a, (long long)b);
    uint64_t range = (uint64_t)b - (uint64_t)a + 1;
    if (range == 0) return (int64_t)rng_next();                          /* the whole int64 range */
    return (int64_t)((uint64_t)a + rng_below(range));
}

void *rt_random_choice(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    if (n == 0) panic(line, "random.choice(): the table is empty");
    return list_at(t, (int64_t)rng_below((uint64_t)n));
}

void *rt_random_choices(void *tp, int64_t k, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    if (k < 0) panic(line, "random.choices(): k must not be negative");
    if (k > 0 && n == 0) panic(line, "random.choices(): the table is empty");
    if (k > 100000000) panic(line, "random.choices(): k is too large");
    Table *r = rt_table_new();
    for (int64_t i = 0; i < k; i++) list_put(r, i, list_at(t, (int64_t)rng_below((uint64_t)n)));
    return r;
}

/* in-place Fisher-Yates shuffle of the list part; returns the table */
void *rt_random_shuffle(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    for (int64_t i = n - 1; i > 0; i--) {
        int64_t j = (int64_t)rng_below((uint64_t)i + 1);
        Box *a = list_at(t, i), *b = list_at(t, j);
        list_put(t, i, b);
        list_put(t, j, a);
    }
    return t;
}

/* ================================================================== time */

static double now_seconds(clockid_t id)
{
    struct timespec ts;
    clock_gettime(id, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

double rt_time_time(int32_t line)      { (void)line; return now_seconds(CLOCK_REALTIME); }
double rt_time_monotonic(int32_t line) { (void)line; return now_seconds(CLOCK_MONOTONIC); }

int64_t rt_time_sleep(double seconds, int32_t line)
{
    if (!(seconds >= 0)) panic(line, "time.sleep(): the duration must be a non-negative number");
    fflush(stdout);
    struct timespec ts, rem;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    while (nanosleep(&ts, &rem) != 0 && errno == EINTR) ts = rem;
    return 0;
}

static struct tm local_tm(double ts, int32_t line)
{
    time_t t = ts != ts ? time(NULL) : (time_t)ts;          /* NaN means "now" */
    struct tm tmv;
    if (!localtime_r(&t, &tmv)) panic(line, "time: timestamp out of range");
    return tmv;
}

/* {year, month, day, hour, minute, second, weekday (0 = Monday), yearday (1-366)} */
void *rt_time_now(double ts, int32_t line)
{
    struct tm tmv = local_tm(ts, line);
    Table *t = rt_table_new();
    rt_table_set_s(t, "year",    rt_box_int(tmv.tm_year + 1900));
    rt_table_set_s(t, "month",   rt_box_int(tmv.tm_mon + 1));
    rt_table_set_s(t, "day",     rt_box_int(tmv.tm_mday));
    rt_table_set_s(t, "hour",    rt_box_int(tmv.tm_hour));
    rt_table_set_s(t, "minute",  rt_box_int(tmv.tm_min));
    rt_table_set_s(t, "second",  rt_box_int(tmv.tm_sec));
    rt_table_set_s(t, "weekday", rt_box_int((tmv.tm_wday + 6) % 7));
    rt_table_set_s(t, "yearday", rt_box_int(tmv.tm_yday + 1));
    return t;
}

char *rt_time_strftime(char *fmt, double ts, int32_t line)
{
    struct tm tmv = local_tm(ts, line);
    size_t size = 128;
    for (;;) {
        char *buf = xalloc_atomic(size);
        size_t n = strftime(buf, size, fmt, &tmv);
        if (n > 0 || fmt[0] == '\0') { buf[n] = '\0'; return buf; }
        if (size > 65536) return new_string(0);
        size *= 4;
    }
}


/* =================================================== slice steps, values, min/max/sum */

/* Python's slice.indices(): first index and element count of s[lo:hi:step].
 * flags bit 0: lo was given, bit 1: hi was given (defaults depend on the sign of step). */
static void slice_range(int64_t n, int64_t lo, int64_t hi, int64_t step, int flags, int32_t line,
                        int64_t *start, int64_t *count)
{
    if (step == 0) panic(line, "slice step cannot be zero");
    int64_t lower = step > 0 ? 0 : -1;
    int64_t upper = step > 0 ? n : n - 1;
    int64_t s, e;
    if (!(flags & 1)) s = step < 0 ? upper : lower;
    else { s = lo; if (s < 0) { s += n; if (s < lower) s = lower; } else if (s > upper) s = upper; }
    if (!(flags & 2)) e = step < 0 ? lower : upper;
    else { e = hi; if (e < 0) { e += n; if (e < lower) e = lower; } else if (e > upper) e = upper; }
    uint64_t ustep = step < 0 ? (uint64_t)0 - (uint64_t)step : (uint64_t)step;
    int64_t cnt = 0;
    if (step < 0) { if (e < s) cnt = (int64_t)((uint64_t)(s - e - 1) / ustep) + 1; }
    else          { if (s < e) cnt = (int64_t)((uint64_t)(e - s - 1) / ustep) + 1; }
    *start = s;
    *count = cnt;
}

char *rt_str_slice_step(char *str, int64_t lo, int64_t hi, int64_t step, int32_t flags, int32_t line)
{
    int64_t n = (int64_t)strlen(str), start, count;
    slice_range(n, lo, hi, step, flags, line, &start, &count);
    char *r = new_string((size_t)count);
    for (int64_t i = 0; i < count; i++) r[i] = str[start + i * step];
    return r;
}

void *rt_tbl_slice_step(void *tp, int64_t lo, int64_t hi, int64_t step, int32_t flags, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t), start, count;
    slice_range(n, lo, hi, step, flags, line, &start, &count);
    Table *r = rt_table_new();
    for (int64_t i = 0; i < count; i++) list_put(r, i, list_at(t, start + i * step));
    return r;
}

void *rt_any_slice_step(void *p, int64_t lo, int64_t hi, int64_t step, int32_t flags, int32_t line)
{
    Box *b = p;
    if (b->tag == TAG_STR)   return rt_box_str(rt_str_slice_step(b->u.p, lo, hi, step, flags, line));
    if (b->tag == TAG_TABLE) return rt_box_table(rt_tbl_slice_step(b->u.p, lo, hi, step, flags, line));
    panic(line, "cannot slice %s (only strings and tables)", tag_name(b->tag));
    return NULL;
}

/* the values of a table, in insertion order, as a new list */
void *rt_tbl_values(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    Table *r = rt_table_new();
    int64_t k = 0;
    for (int64_t i = 0; i < t->used; i++)
        if (t->e[i].key) list_put(r, k++, t->e[i].val);
    return r;
}

/* sum of the list part: ints give an int, any float makes it a float */
void *rt_tbl_sum(void *tp, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    int64_t isum = 0;
    double fsum = 0.0;
    int any_float = 0;
    for (int64_t i = 0; i < n; i++) {
        Box *b = list_at(t, i);
        if (b->tag == TAG_INT)        { isum = (int64_t)((uint64_t)isum + (uint64_t)b->u.i); fsum += (double)b->u.i; }
        else if (b->tag == TAG_FLOAT) { any_float = 1; fsum += b->u.f; }
        else panic(line, "sum() needs numbers, got %s", tag_name(b->tag));
    }
    return any_float ? rt_box_float(fsum) : rt_box_int(isum);
}

/* min / max of the list part (all numbers or all strings); the first of equal elements wins */
static void *tbl_extreme(void *tp, int want_max, int32_t line)
{
    Table *t = need_table(tp, line);
    int64_t n = list_len(t);
    const char *name = want_max ? "max()" : "min()";
    if (n == 0) panic(line, "%s of an empty table", name);
    Box *best = NULL;
    int kind = 0;
    for (int64_t i = 0; i < n; i++) {
        Box *b = list_at(t, i);
        int k = (b->tag == TAG_INT || b->tag == TAG_FLOAT) ? 1 : b->tag == TAG_STR ? 2 : 0;
        if (!k) panic(line, "%s cannot compare %s values", name, tag_name(b->tag));
        if (kind && kind != k) panic(line, "%s cannot compare numbers with strings", name);
        kind = k;
        if (!best) { best = b; continue; }
        int better;
        if (k == 2) { int c = strcmp(b->u.p, best->u.p); better = want_max ? c > 0 : c < 0; }
        else if (b->tag == TAG_INT && best->tag == TAG_INT) better = want_max ? b->u.i > best->u.i : b->u.i < best->u.i;
        else {
            double x = b->tag == TAG_INT ? (double)b->u.i : b->u.f;
            double y = best->tag == TAG_INT ? (double)best->u.i : best->u.f;
            better = want_max ? x > y : x < y;
        }
        if (better) best = b;
    }
    return best;
}
void *rt_tbl_min(void *tp, int32_t line) { return tbl_extreme(tp, 0, line); }
void *rt_tbl_max(void *tp, int32_t line) { return tbl_extreme(tp, 1, line); }
