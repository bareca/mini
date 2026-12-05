/* codegen.c - LLVM IR generation for the Mini language
 *
 * Value representation
 *   int    -> i64              float -> double        bool -> i1
 *   string -> i8* (GC'd, NUL terminated, immutable)
 *   nil    -> i64 0            table -> i8* (runtime Table object)
 *   any    -> i8* (runtime Box {tag, payload}) - type of table elements
 *
 * Every local lives in an alloca placed in the entry block (so LLVM can
 * promote it to registers and perform tail-call elimination).  Because the
 * language has no loops, each basic block runs at most once per call.
 *
 * Everything dynamic (boxes, tables, strings, printing, conversions) is
 * implemented in runtime/rt.c and linked in.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codegen.h"
#include "semantic.h"

/* ----------------------------------------------------------- string buffer */

typedef struct { char *p; size_t n, cap; } Buf;

static void buf_vprintf(Buf *b, const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (b->n + (size_t)need + 1 > b->cap) {
        b->cap = (b->n + (size_t)need + 1) * 2;
        b->p = realloc(b->p, b->cap);
    }
    vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
    b->n += (size_t)need;
}
static void buf_printf(Buf *b, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt); buf_vprintf(b, fmt, ap); va_end(ap);
}
static void buf_reset(Buf *b) { b->n = 0; if (b->p) b->p[0] = '\0'; }
static void buf_free(Buf *b)  { free(b->p); b->p = NULL; b->n = b->cap = 0; }

/* ----------------------------------------------------------- state */

static int opaque;
static const char *P;       /* pointer-to-i8 type: "i8*" or "ptr"   */
static const char *PP;      /* pointer-to-pointer: "i8**" or "ptr"  */

static Buf consts;          /* string constants                      */
static Buf funcs;           /* finished function definitions         */
static Buf code;            /* body of the function being generated  */
static Buf allocas;         /* entry-block allocas of that function  */

static int ntmp, nlbl, nstr;
static int closed;          /* current basic block already has a terminator */
static char curbb[64];      /* label of the current basic block             */

typedef struct { char s[240]; Type t; } Val;

/* ----------------------------------------------------------- emit helpers */

static void I(const char *fmt, ...)
{
    va_list ap;
    buf_printf(&code, "  ");
    va_start(ap, fmt); buf_vprintf(&code, fmt, ap); va_end(ap);
    buf_printf(&code, "\n");
}

/* terminator: br / ret / unreachable */
static void T(const char *fmt, ...)
{
    va_list ap;
    buf_printf(&code, "  ");
    va_start(ap, fmt); buf_vprintf(&code, fmt, ap); va_end(ap);
    buf_printf(&code, "\n");
    closed = 1;
}

static void L(const char *label)
{
    buf_printf(&code, "%s:\n", label);
    snprintf(curbb, sizeof curbb, "%s", label);
    closed = 0;
}

static void newtmp(char *out) { sprintf(out, "%%t%d", ntmp++); }

static void ptr_to(char *out, const char *ty)
{
    if (opaque) strcpy(out, "ptr"); else sprintf(out, "%s*", ty);
}

static const char *llty(Type t)
{
    switch (t) {
    case TY_INT: case TY_NIL: return "i64";
    case TY_FLOAT:            return "double";
    case TY_BOOL:             return "i1";
    default:                  return P;      /* string, table, any */
    }
}

/* res = call <llret> @fn(<args>) */
static void rcall(char *res, const char *llret, const char *fn, const char *fmt, ...)
{
    char args[1024];
    va_list ap;
    va_start(ap, fmt); vsnprintf(args, sizeof args, fmt, ap); va_end(ap);
    newtmp(res);
    I("%s = call %s @%s(%s)", res, llret, fn, args);
}
static void rcall_void(const char *fn, const char *fmt, ...)
{
    char args[1024];
    va_list ap;
    va_start(ap, fmt); vsnprintf(args, sizeof args, fmt, ap); va_end(ap);
    I("call void @%s(%s)", fn, args);
}

static Val mkval(Type t, const char *s)
{
    Val v;
    v.t = t;
    snprintf(v.s, sizeof v.s, "%s", s);
    return v;
}

/* ----------------------------------------------------------- constants */

static Val str_const(const char *s)
{
    int id = nstr++;
    size_t n = strlen(s) + 1;
    buf_printf(&consts, "@.str.%d = private unnamed_addr constant [%zu x i8] c\"", id, n);
    for (const unsigned char *c = (const unsigned char *)s; *c; c++) {
        if (*c >= 32 && *c < 127 && *c != '"' && *c != '\\')
            buf_printf(&consts, "%c", *c);
        else
            buf_printf(&consts, "\\%02X", *c);
    }
    buf_printf(&consts, "\\00\"\n");
    Val v; v.t = TY_STRING;
    if (opaque) snprintf(v.s, sizeof v.s, "@.str.%d", id);
    else snprintf(v.s, sizeof v.s,
                  "getelementptr inbounds ([%zu x i8], [%zu x i8]* @.str.%d, i64 0, i64 0)", n, n, id);
    return v;
}

static Val float_const(double d)
{
    union { double d; unsigned long long u; } x;
    x.d = d;
    char b[40];
    snprintf(b, sizeof b, "0x%016llX", x.u);
    return mkval(TY_FLOAT, b);
}

/* ----------------------------------------------------------- boxing */

static Val box(Val v)
{
    Val r; r.t = TY_ANY;
    char z[40];
    switch (v.t) {
    case TY_INT:    rcall(r.s, P, "rt_box_int",   "i64 %s", v.s); break;
    case TY_FLOAT:  rcall(r.s, P, "rt_box_float", "double %s", v.s); break;
    case TY_BOOL:   newtmp(z); I("%s = zext i1 %s to i32", z, v.s);
                    rcall(r.s, P, "rt_box_bool",  "i32 %s", z); break;
    case TY_STRING: rcall(r.s, P, "rt_box_str",   "%s %s", P, v.s); break;
    case TY_TABLE:  rcall(r.s, P, "rt_box_table", "%s %s", P, v.s); break;
    case TY_FILE:   rcall(r.s, P, "rt_box_file",  "%s %s", P, v.s); break;
    case TY_NIL:    rcall(r.s, P, "rt_box_nil",   ""); break;
    default:        return v;                      /* already any */
    }
    return r;
}

/* table references are nullable: indexing one needs a run-time check */
static Val table_nn(Val t, int line)
{
    Val r; r.t = TY_TABLE;
    rcall(r.s, P, "rt_check_table", "%s %s, i32 %d", P, t.s, line);
    return r;
}

/* Convert a value to the type required by its context. */
static Val coerce(Val v, Type to, int line)
{
    if (v.t == to || to == TY_UNDEF) return v;
    Val r; r.t = to;
    char t[40];
    if (v.t == TY_NIL && (to == TY_TABLE || to == TY_FILE)) return mkval(to, "null");
    if (to == TY_FLOAT && v.t == TY_INT) {
        newtmp(r.s); I("%s = sitofp i64 %s to double", r.s, v.s);
        return r;
    }
    if (v.t == TY_ANY) {
        switch (to) {
        case TY_INT:    rcall(r.s, "i64",    "rt_unbox_int",   "%s %s, i32 %d", P, v.s, line); break;
        case TY_FLOAT:  rcall(r.s, "double", "rt_unbox_float", "%s %s, i32 %d", P, v.s, line); break;
        case TY_STRING: rcall(r.s, P,        "rt_unbox_str",   "%s %s, i32 %d", P, v.s, line); break;
        case TY_TABLE:  rcall(r.s, P,        "rt_unbox_table", "%s %s, i32 %d", P, v.s, line); break;
        case TY_FILE:   rcall(r.s, P,        "rt_unbox_file",  "%s %s, i32 %d", P, v.s, line); break;
        case TY_NIL:    rcall(r.s, "i64",    "rt_unbox_nil",   "%s %s, i32 %d", P, v.s, line); break;
        case TY_BOOL:   rcall(t, "i32", "rt_unbox_bool", "%s %s, i32 %d", P, v.s, line);
                        newtmp(r.s); I("%s = icmp ne i32 %s, 0", r.s, t); break;
        default: break;
        }
        return r;
    }
    if (to == TY_ANY) return box(v);
    fprintf(stderr, "internal error: cannot coerce %s to %s\n", type_name(v.t), type_name(to));
    exit(2);
}

/* ----------------------------------------------------------- symbols */

static void sym_ptr(const Symbol *s, char *out)
{
    if (s->is_global) sprintf(out, "@mn_g_%s", s->name);
    else strcpy(out, s->slot);
}

static void make_slot(Symbol *s)
{
    char buf[128];
    snprintf(buf, sizeof buf, "%%%s.%d", s->name, s->id);
    free(s->slot);
    s->slot = strdup(buf);
    buf_printf(&allocas, "  %s = alloca %s\n", s->slot, llty(s->type));
}

static Val load_sym(Symbol *s)
{
    char p[160], pt[32];
    sym_ptr(s, p);
    ptr_to(pt, llty(s->type));
    Val v; v.t = s->type;
    newtmp(v.s);
    I("%s = load %s, %s %s", v.s, llty(s->type), pt, p);
    return v;
}

static void store_sym(Symbol *s, Val v)
{
    char p[160], pt[32];
    sym_ptr(s, p);
    ptr_to(pt, llty(s->type));
    I("store %s %s, %s %s", llty(s->type), v.s, pt, p);
}

/* ----------------------------------------------------------- expressions */

static Val gen_expr(Node *e);

static Val gen_table_get(Val tbl, Node *key_node, int line)
{
    Val k = gen_expr(key_node);
    Val r; r.t = TY_ANY;
    (void)line;
    if (k.t == TY_INT)         rcall(r.s, P, "rt_table_get_i", "%s %s, i64 %s", P, tbl.s, k.s);
    else if (k.t == TY_STRING) rcall(r.s, P, "rt_table_get_s", "%s %s, %s %s", P, tbl.s, P, k.s);
    else { Val b = box(k);     rcall(r.s, P, "rt_table_get",   "%s %s, %s %s", P, tbl.s, P, b.s); }
    return r;
}

static void gen_table_set_val(Val tbl, Val k, Val v)
{
    Val bv = box(v);
    if (k.t == TY_INT)         rcall_void("rt_table_set_i", "%s %s, i64 %s, %s %s", P, tbl.s, k.s, P, bv.s);
    else if (k.t == TY_STRING) rcall_void("rt_table_set_s", "%s %s, %s %s, %s %s", P, tbl.s, P, k.s, P, bv.s);
    else { Val b = box(k);     rcall_void("rt_table_set",   "%s %s, %s %s, %s %s", P, tbl.s, P, b.s, P, bv.s); }
}

static Val gen_logic(Node *e, int is_and)
{
    Val l = coerce(gen_expr(e->a), TY_BOOL, e->line);
    int id = nlbl++;
    char rhs[48], end[48], lbb[64], rbb[64];
    snprintf(rhs, sizeof rhs, "%s.rhs%d", is_and ? "and" : "or", id);
    snprintf(end, sizeof end, "%s.end%d", is_and ? "and" : "or", id);
    snprintf(lbb, sizeof lbb, "%s", curbb);
    if (is_and) T("br i1 %s, label %%%s, label %%%s", l.s, rhs, end);
    else        T("br i1 %s, label %%%s, label %%%s", l.s, end, rhs);
    L(rhs);
    Val r = coerce(gen_expr(e->b), TY_BOOL, e->line);
    snprintf(rbb, sizeof rbb, "%s", curbb);
    T("br label %%%s", end);
    L(end);
    Val v; v.t = TY_BOOL;
    newtmp(v.s);
    I("%s = phi i1 [ %s, %%%s ], [ %s, %%%s ]", v.s, is_and ? "false" : "true", lbb, r.s, rbb);
    return v;
}

static Val gen_arith(Node *e)
{
    Type ot = e->optype;
    Val l = coerce(gen_expr(e->a), ot, e->line);
    Val r = coerce(gen_expr(e->b), ot, e->line);
    Val v; v.t = ot;
    if (ot == TY_STRING) {                                   /* only '+' */
        rcall(v.s, P, "rt_str_concat", "%s %s, %s %s", P, l.s, P, r.s);
        return v;
    }
    if (ot == TY_INT) {
        switch (e->kind) {
        case N_ADD: newtmp(v.s); I("%s = add i64 %s, %s", v.s, l.s, r.s); break;
        case N_SUB: newtmp(v.s); I("%s = sub i64 %s, %s", v.s, l.s, r.s); break;
        case N_MUL: newtmp(v.s); I("%s = mul i64 %s, %s", v.s, l.s, r.s); break;
        case N_DIV: rcall(v.s, "i64", "rt_idiv", "i64 %s, i64 %s, i32 %d", l.s, r.s, e->line); break;
        default:    rcall(v.s, "i64", "rt_imod", "i64 %s, i64 %s, i32 %d", l.s, r.s, e->line); break;
        }
    } else {
        const char *op = e->kind == N_ADD ? "fadd" : e->kind == N_SUB ? "fsub" :
                         e->kind == N_MUL ? "fmul" : e->kind == N_DIV ? "fdiv" : "frem";
        newtmp(v.s);
        I("%s = %s double %s, %s", v.s, op, l.s, r.s);
    }
    return v;
}

static Val gen_compare(Node *e)
{
    Type ot = e->optype;
    int eq = (e->kind == N_EQ), ne = (e->kind == N_NE);
    Val v; v.t = TY_BOOL;

    if (ot == TY_NIL) {                       /* nil == nil */
        strcpy(v.s, eq ? "true" : "false");
        gen_expr(e->a); gen_expr(e->b);
        return v;
    }
    if (ot == TY_ANY) {                       /* dynamic equality */
        Val l = box(gen_expr(e->a));
        Val r = box(gen_expr(e->b));
        char c[40];
        rcall(c, "i32", "rt_eq", "%s %s, %s %s", P, l.s, P, r.s);
        newtmp(v.s);
        I("%s = icmp %s i32 %s, 0", v.s, eq ? "ne" : "eq", c);
        return v;
    }

    Val l = coerce(gen_expr(e->a), ot, e->line);
    Val r = coerce(gen_expr(e->b), ot, e->line);
    const char *ipred = ne ? "ne" : eq ? "eq" : e->kind == N_LT ? "slt" :
                        e->kind == N_LE ? "sle" : e->kind == N_GT ? "sgt" : "sge";
    const char *fpred = ne ? "une" : eq ? "oeq" : e->kind == N_LT ? "olt" :
                        e->kind == N_LE ? "ole" : e->kind == N_GT ? "ogt" : "oge";
    newtmp(v.s);
    switch (ot) {
    case TY_INT:   I("%s = icmp %s i64 %s, %s", v.s, ipred, l.s, r.s); break;
    case TY_FLOAT: I("%s = fcmp %s double %s, %s", v.s, fpred, l.s, r.s); break;
    case TY_BOOL:  I("%s = icmp %s i1 %s, %s", v.s, ipred, l.s, r.s); break;
    case TY_TABLE:
    case TY_FILE:  I("%s = icmp %s %s %s, %s", v.s, ipred, P, l.s, r.s); break;
    case TY_STRING: {
        char c[40];
        newtmp(c);
        I("%s = call i32 @rt_str_cmp(%s %s, %s %s)", c, P, l.s, P, r.s);
        I("%s = icmp %s i32 %s, 0", v.s, ipred, c);
        break;
    }
    default: break;
    }
    return v;
}

static Val gen_builtin(Node *e)
{
    Symbol *s = e->sym;
    Val r;
    switch (s->builtin) {
    case BI_PRINT: {
        int n = 0;
        Node *sepn = NULL, *endn = NULL;
        for (Node *a = e->list; a; a = a->next) {
            if (a->kind != N_KWARG) n++;
            else if (a->flag == 1) sepn = a;
            else if (a->flag == 2) endn = a;
        }
        Val *vs = calloc((size_t)(n ? n : 1), sizeof *vs);
        int i = 0;
        for (Node *a = e->list; a; a = a->next)
            if (a->kind != N_KWARG) vs[i++] = gen_expr(a);
        Val sepv, endv;
        if (sepn) sepv = coerce(gen_expr(sepn->a), TY_STRING, sepn->line);
        if (endn) endv = coerce(gen_expr(endn->a), TY_STRING, endn->line);
        for (i = 0; i < n; i++) {
            if (i) {
                if (sepn) rcall_void("rt_print_str", "%s %s", P, sepv.s);
                else rcall_void("rt_print_space", "");
            }
            Val v = vs[i];
            char z[40];
            switch (v.t) {
            case TY_INT:    rcall_void("rt_print_int",   "i64 %s", v.s); break;
            case TY_FLOAT:  rcall_void("rt_print_float", "double %s", v.s); break;
            case TY_BOOL:   newtmp(z); I("%s = zext i1 %s to i32", z, v.s);
                            rcall_void("rt_print_bool",  "i32 %s", z); break;
            case TY_STRING: rcall_void("rt_print_str",   "%s %s", P, v.s); break;
            case TY_TABLE:  rcall_void("rt_print_table", "%s %s", P, v.s); break;
            case TY_NIL:    rcall_void("rt_print_nil",   ""); break;
            default: {                                   /* any, file: print the boxed value */
                Val bx = box(v);
                rcall_void("rt_print_any", "%s %s", P, bx.s);
            }
            }
        }
        if (endn) rcall_void("rt_print_str", "%s %s", P, endv.s);
        else rcall_void("rt_print_nl", "");
        free(vs);
        return mkval(TY_NIL, "0");
    }
    case BI_VALUES: case BI_SUM: {
        Val a = table_nn(coerce(gen_expr(e->list), TY_TABLE, e->line), e->line);
        r.t = s->builtin == BI_VALUES ? TY_TABLE : TY_ANY;
        rcall(r.s, P, s->builtin == BI_VALUES ? "rt_tbl_values" : "rt_tbl_sum", "%s %s, i32 %d", P, a.s, e->line);
        return r;
    }
    case BI_MIN: case BI_MAX: {
        int is_min = s->builtin == BI_MIN;
        int n = 0;
        for (Node *a = e->list; a; a = a->next) n++;
        if (n == 1) {                                       /* min(table) */
            Val a = table_nn(coerce(gen_expr(e->list), TY_TABLE, e->line), e->line);
            r.t = TY_ANY;
            rcall(r.s, P, is_min ? "rt_tbl_min" : "rt_tbl_max", "%s %s, i32 %d", P, a.s, e->line);
            return r;
        }
        Type ot = e->optype;                                /* min(a, b, ...): fold with select */
        Val acc = coerce(gen_expr(e->list), ot, e->line);
        for (Node *a = e->list->next; a; a = a->next) {
            Val b = coerce(gen_expr(a), ot, a->line);
            char c[40], res[40];
            if (ot == TY_STRING) {
                char k[40];
                rcall(k, "i32", "rt_str_cmp", "%s %s, %s %s", P, b.s, P, acc.s);
                newtmp(c);
                I("%s = icmp %s i32 %s, 0", c, is_min ? "slt" : "sgt", k);
            } else {
                newtmp(c);
                if (ot == TY_FLOAT) I("%s = fcmp %s double %s, %s", c, is_min ? "olt" : "ogt", b.s, acc.s);
                else I("%s = icmp %s i64 %s, %s", c, is_min ? "slt" : "sgt", b.s, acc.s);
            }
            newtmp(res);
            I("%s = select i1 %s, %s %s, %s %s", res, c, llty(ot), b.s, llty(ot), acc.s);
            acc = mkval(ot, res);
        }
        return acc;
    }
    case BI_OPEN: {
        Val path = coerce(gen_expr(e->list), TY_STRING, e->line);
        Val mode = e->list->next ? coerce(gen_expr(e->list->next), TY_STRING, e->line) : str_const("r");
        r.t = TY_FILE;
        rcall(r.s, P, "rt_open", "%s %s, %s %s, i32 %d", P, path.s, P, mode.s, e->line);
        return r;
    }
    case BI_INPUT: {
        r.t = TY_STRING;
        if (e->list) {
            Val p = coerce(gen_expr(e->list), TY_STRING, e->line);
            rcall(r.s, P, "rt_input", "%s %s", P, p.s);
        } else {
            rcall(r.s, P, "rt_input", "%s null", P);
        }
        return r;
    }
    case BI_LEN: {
        Val a = gen_expr(e->list);
        r.t = TY_INT;
        if (a.t == TY_STRING)     rcall(r.s, "i64", "rt_str_len",   "%s %s", P, a.s);
        else if (a.t == TY_TABLE) {
            a = table_nn(a, e->line);
            rcall(r.s, "i64", "rt_table_len", "%s %s", P, a.s);
        }
        else                      rcall(r.s, "i64", "rt_any_len",   "%s %s, i32 %d", P, a.s, e->line);
        return r;
    }
    case BI_KEYS: {
        Val a = table_nn(coerce(gen_expr(e->list), TY_TABLE, e->line), e->line);
        r.t = TY_TABLE;
        rcall(r.s, P, "rt_table_keys", "%s %s", P, a.s);
        return r;
    }
    case BI_INT: {
        Val a = gen_expr(e->list);
        r.t = TY_INT;
        switch (a.t) {
        case TY_INT:    return a;
        case TY_FLOAT:  rcall(r.s, "i64", "rt_float_to_int", "double %s", a.s); break;
        case TY_BOOL:   newtmp(r.s); I("%s = zext i1 %s to i64", r.s, a.s); break;
        case TY_STRING: rcall(r.s, "i64", "rt_str_to_int", "%s %s, i32 %d", P, a.s, e->line); break;
        default:        rcall(r.s, "i64", "rt_any_to_int", "%s %s, i32 %d", P, a.s, e->line); break;
        }
        return r;
    }
    case BI_FLOAT: {
        Val a = gen_expr(e->list);
        r.t = TY_FLOAT;
        switch (a.t) {
        case TY_FLOAT:  return a;
        case TY_INT:    newtmp(r.s); I("%s = sitofp i64 %s to double", r.s, a.s); break;
        case TY_STRING: rcall(r.s, "double", "rt_str_to_float", "%s %s, i32 %d", P, a.s, e->line); break;
        default:        rcall(r.s, "double", "rt_any_to_float", "%s %s, i32 %d", P, a.s, e->line); break;
        }
        return r;
    }
    case BI_STRING: {
        Val a = gen_expr(e->list);
        if (a.t == TY_STRING) return a;
        Val b = box(a);
        r.t = TY_STRING;
        rcall(r.s, P, "rt_any_to_str", "%s %s", P, b.s);
        return r;
    }
    case BI_FORMAT: {
        Val v = gen_expr(e->list);
        Val sp = coerce(gen_expr(e->list->next), TY_STRING, e->line);
        Val b = box(v);
        r.t = TY_STRING;
        rcall(r.s, P, "rt_format", "%s %s, %s %s, i32 %d", P, b.s, P, sp.s, e->line);
        return r;
    }
    case BI_ORD: {
        Val a = coerce(gen_expr(e->list), TY_STRING, e->line);
        r.t = TY_INT;
        rcall(r.s, "i64", "rt_ord", "%s %s, i32 %d", P, a.s, e->line);
        return r;
    }
    case BI_CHR: {
        Val a = coerce(gen_expr(e->list), TY_INT, e->line);
        r.t = TY_STRING;
        rcall(r.s, P, "rt_chr", "i64 %s, i32 %d", a.s, e->line);
        return r;
    }
    case BI_TYPE: {
        Val a = gen_expr(e->list);
        switch (a.t) {                      /* statically known: no run-time work */
        case TY_INT:    return str_const("int");
        case TY_FLOAT:  return str_const("float");
        case TY_STRING: return str_const("string");
        case TY_BOOL:   return str_const("bool");
        case TY_NIL:    return str_const("nil");
        default: {                          /* table (maybe nil) or any: ask the runtime */
            Val b = box(a);
            r.t = TY_STRING;
            rcall(r.s, P, "rt_any_type", "%s %s", P, b.s);
            return r;
        }
        }
    }
    default:
        break;
    }
    fprintf(stderr, "internal error: unknown builtin\n");
    exit(2);
}


static Val gen_user_call(Node *e)
{
    Symbol *s = e->sym;
    int n = s->nparams;
    Val *vs = calloc((size_t)(n ? n : 1), sizeof *vs);
    int i = 0;
    for (Node *a = e->list; a; a = a->next, i++)
        vs[i] = coerce(gen_expr(a), s->ptypes[i], a->line);

    Buf args = {0};
    for (i = 0; i < n; i++)
        buf_printf(&args, "%s%s %s", i ? ", " : "", llty(s->ptypes[i]), vs[i].s);
    free(vs);

    Val r; r.t = s->type;
    newtmp(r.s);
    I("%s = call %s @mn_%s(%s)", r.s, llty(s->type), s->name, args.p ? args.p : "");
    buf_free(&args);
    return r;
}

static Val gen_expr(Node *e)
{
    Val v;
    switch (e->kind) {
    case N_INT: {
        char b[40]; snprintf(b, sizeof b, "%lld", (long long)e->ival);
        return mkval(TY_INT, b);
    }
    case N_FLOAT:  return float_const(e->fval);
    case N_STRING: return str_const(e->text);
    case N_TRUE:   return mkval(TY_BOOL, "true");
    case N_FALSE:  return mkval(TY_BOOL, "false");
    case N_NIL:    return mkval(TY_NIL, "0");
    case N_IDENT:  return load_sym(e->sym);

    case N_CALL:
        if (e->sym->kind == SYM_BUILTIN) return gen_builtin(e);
        return gen_user_call(e);

    case N_INDEX: {
        Val base = gen_expr(e->a);
        if (base.t == TY_STRING) {
            Val k = coerce(gen_expr(e->b), TY_INT, e->line);
            v.t = TY_STRING;
            rcall(v.s, P, "rt_str_index", "%s %s, i64 %s, i32 %d", P, base.s, k.s, e->line);
            return v;
        }
        base = table_nn(coerce(base, TY_TABLE, e->line), e->line);
        return gen_table_get(base, e->b, e->line);
    }
    case N_FIELD: {
        Val base = table_nn(coerce(gen_expr(e->a), TY_TABLE, e->line), e->line);
        Val k = str_const(e->text);
        v.t = TY_ANY;
        rcall(v.s, P, "rt_table_get_s", "%s %s, %s %s", P, base.s, P, k.s);
        return v;
    }
    case N_SLICE: {
        Val base = gen_expr(e->a);
        Val lo = e->b ? coerce(gen_expr(e->b), TY_INT, e->b->line) : mkval(TY_INT, "0");
        Val hi = e->c ? coerce(gen_expr(e->c), TY_INT, e->c->line) : mkval(TY_INT, "9223372036854775807");
        if (e->list) {                                       /* s[a:b:step] */
            Val st = coerce(gen_expr(e->list), TY_INT, e->list->line);
            int flags = (e->b ? 1 : 0) | (e->c ? 2 : 0);
            const char *fn = base.t == TY_STRING ? "rt_str_slice_step" : base.t == TY_TABLE ? "rt_tbl_slice_step"
                                                                                          : "rt_any_slice_step";
            v.t = base.t == TY_STRING ? TY_STRING : base.t == TY_TABLE ? TY_TABLE : TY_ANY;
            rcall(v.s, P, fn, "%s %s, i64 %s, i64 %s, i64 %s, i32 %d, i32 %d", P, base.s, lo.s, hi.s, st.s, flags, e->line);
        } else if (base.t == TY_STRING) {
            v.t = TY_STRING;
            rcall(v.s, P, "rt_str_slice", "%s %s, i64 %s, i64 %s", P, base.s, lo.s, hi.s);
        } else if (base.t == TY_TABLE) {
            v.t = TY_TABLE;
            rcall(v.s, P, "rt_tbl_slice", "%s %s, i64 %s, i64 %s, i32 %d", P, base.s, lo.s, hi.s, e->line);
        } else {                                   /* any: string or table, decided at run time */
            v.t = TY_ANY;
            rcall(v.s, P, "rt_any_slice", "%s %s, i64 %s, i64 %s, i32 %d", P, base.s, lo.s, hi.s, e->line);
        }
        return v;
    }
    case N_METHOD: {
        if (e->flag == 3) {                                   /* module function: random.randint(1, 6) */
            const ModuleFn *f = &module_fns[e->ival];
            Val args[2];
            int have[2] = { 0, 0 }, pi = 0;
            for (Node *a = e->list; a; a = a->next) {
                if (a->kind == N_KWARG) {
                    int slot = a->flag - 1;
                    args[slot] = coerce(gen_expr(a->a), f->ptypes[slot], a->a->line);
                    have[slot] = 1;
                } else {
                    args[pi] = coerce(gen_expr(a), f->ptypes[pi], a->line);
                    have[pi] = 1;
                    pi++;
                }
            }
            char fn[64], list[600] = "";
            snprintf(fn, sizeof fn, "rt_%s_%s", f->module, f->name);
            for (int i = 0; i < f->nargs; i++) {
                const char *val = have[i] ? args[i].s
                                : f->ptypes[i] == TY_INT ? "1"                 /* choices(t) means k = 1 */
                                : "0x7FF8000000000000";                       /* NaN = "now" */
                char one[400];
                snprintf(one, sizeof one, "%s%s %.200s", i ? ", " : "", llty(f->ptypes[i]), val);
                strncat(list, one, sizeof list - strlen(list) - 1);
            }
            char one[40];
            snprintf(one, sizeof one, "%si32 %d", f->nargs ? ", " : "", e->line);
            strncat(list, one, sizeof list - strlen(list) - 1);
            v.t = f->ret;
            rcall(v.s, llty(f->ret), fn, "%s", list);
            return v;
        }

        int fam = e->flag;                                    /* 0 string, 1 table, 2 file */
        const MethodInfo *m = (fam == 0 ? string_methods : fam == 1 ? table_methods : file_methods) + e->ival;
        Type rtype = fam == 0 ? TY_STRING : fam == 1 ? TY_TABLE : TY_FILE;
        Val recv = coerce(gen_expr(e->a), rtype, e->line);
        Val args[2];
        int nargs = 0;
        for (Node *a = e->list; a; a = a->next, nargs++)
            args[nargs] = coerce(gen_expr(a), m->ptypes[nargs], a->line);

        char fn[64], list[600];
        snprintf(fn, sizeof fn, "%s%s", fam == 0 ? "rt_str_" : fam == 1 ? "rt_tbl_" : "rt_file_", m->name);
        snprintf(list, sizeof list, "%s %s", P, recv.s);
        for (int i = 0; i < nargs; i++) {
            char one[400];
            snprintf(one, sizeof one, ", %s %.200s", llty(m->ptypes[i]), args[i].s);
            strncat(list, one, sizeof list - strlen(list) - 1);
        }
        if (fam == 1 && !strcmp(m->name, "pop") && nargs == 0)       /* pop() == pop(-1) */
            strncat(list, ", i64 -1", sizeof list - strlen(list) - 1);
        if (fam != 0 || !strcmp(m->name, "split") || !strcmp(m->name, "join") || !strcmp(m->name, "repeat")) {
            char one[40];
            snprintf(one, sizeof one, ", i32 %d", e->line);
            strncat(list, one, sizeof list - strlen(list) - 1);
        }
        v.t = m->ret;
        if (m->ret == TY_BOOL) {
            char c[40];
            rcall(c, "i32", fn, "%s", list);
            newtmp(v.s);
            I("%s = icmp ne i32 %s, 0", v.s, c);
        } else {
            rcall(v.s, llty(m->ret), fn, "%s", list);
        }
        return v;
    }
    case N_TABLE: {
        Val t; t.t = TY_TABLE;
        rcall(t.s, P, "rt_table_new", "");
        int pos = 0;
        for (Node *en = e->list; en; en = en->next) {
            Val k;
            if (en->a) k = gen_expr(en->a);
            else { char b[32]; snprintf(b, sizeof b, "%d", pos++); k = mkval(TY_INT, b); }
            Val val = gen_expr(en->b);
            gen_table_set_val(t, k, val);
        }
        return t;
    }

    case N_OR:  return gen_logic(e, 0);
    case N_AND: return gen_logic(e, 1);
    case N_NOT: {
        Val a = coerce(gen_expr(e->a), TY_BOOL, e->line);
        v.t = TY_BOOL; newtmp(v.s);
        I("%s = xor i1 %s, true", v.s, a.s);
        return v;
    }
    case N_NEG: {
        Val a = gen_expr(e->a);
        v.t = a.t; newtmp(v.s);
        if (a.t == TY_INT) I("%s = sub i64 0, %s", v.s, a.s);
        else               I("%s = fsub double 0x8000000000000000, %s", v.s, a.s);
        return v;
    }
    case N_EQ: case N_NE: case N_LT: case N_LE: case N_GT: case N_GE:
        return gen_compare(e);
    case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD:
        return gen_arith(e);
    default:
        break;
    }
    fprintf(stderr, "internal error: cannot generate expression %s\n", kind_name(e->kind));
    exit(2);
}

/* ----------------------------------------------------------- statements */

static void gen_block(Node *block);

static void gen_stmt(Node *s)
{
    if (closed) {                             /* statement after return: dead block */
        char l[48]; snprintf(l, sizeof l, "dead%d", nlbl++);
        L(l);
    }
    switch (s->kind) {
    case N_VARDECL: {
        Symbol *sym = s->sym;
        Val v = coerce(gen_expr(s->b), sym->type, s->b->line);
        make_slot(sym);
        store_sym(sym, v);
        break;
    }
    case N_ASSIGN: {
        Node *tg = s->a;
        if (tg->kind == N_IDENT) {
            Symbol *sym = tg->sym;
            Val v = coerce(gen_expr(s->b), sym->type, s->b->line);
            if (s->flag) make_slot(sym);
            store_sym(sym, v);
        } else if (tg->kind == N_INDEX) {
            Val base = table_nn(coerce(gen_expr(tg->a), TY_TABLE, tg->line), tg->line);
            Val k = gen_expr(tg->b);
            Val v = gen_expr(s->b);
            gen_table_set_val(base, k, v);
        } else {                              /* N_FIELD */
            Val base = table_nn(coerce(gen_expr(tg->a), TY_TABLE, tg->line), tg->line);
            Val k = str_const(tg->text);
            Val v = gen_expr(s->b);
            gen_table_set_val(base, k, v);
        }
        break;
    }
    case N_EXPRSTMT:
        gen_expr(s->a);
        break;
    default:
        break;
    }
}

static Symbol *gen_fn;

static void gen_return(Node *s)
{
    Type rt = gen_fn->type;
    if (!s->a) { T("ret i64 0"); return; }
    Val v = gen_expr(s->a);
    if (rt == TY_NIL) { T("ret i64 0"); return; }
    v = coerce(v, rt, s->a->line);
    T("ret %s %s", llty(rt), v.s);
}

static void gen_if(Node *s)
{
    int id = nlbl++;
    char thn[48], els[48], end[48];
    snprintf(thn, sizeof thn, "if.then%d", id);
    snprintf(els, sizeof els, "if.else%d", id);
    snprintf(end, sizeof end, "if.end%d", id);

    Val c = coerce(gen_expr(s->a), TY_BOOL, s->a->line);
    T("br i1 %s, label %%%s, label %%%s", c.s, thn, s->c ? els : end);
    L(thn);
    gen_block(s->b);
    if (!closed) T("br label %%%s", end);
    if (s->c) {
        L(els);
        if (s->c->kind == N_IF) gen_if(s->c); else gen_block(s->c);
        if (!closed) T("br label %%%s", end);
    }
    L(end);
}

static void gen_stmt_full(Node *s)
{
    if (s->kind == N_IF || s->kind == N_RETURN) {
        if (closed) {
            char l[48]; snprintf(l, sizeof l, "dead%d", nlbl++);
            L(l);
        }
        if (s->kind == N_IF) gen_if(s); else gen_return(s);
        return;
    }
    gen_stmt(s);
}

static void gen_block(Node *block)
{
    for (Node *s = block->list; s; s = s->next) gen_stmt_full(s);
}

/* ----------------------------------------------------------- functions */

static void gen_function(Node *f)
{
    Symbol *fs = f->sym;
    gen_fn = fs;
    buf_reset(&code);
    buf_reset(&allocas);
    ntmp = 0; nlbl = 0; closed = 0;
    strcpy(curbb, "entry");

    Buf hdr = {0};
    buf_printf(&hdr, "define %s @mn_%s(", llty(fs->type), fs->name);
    int i = 0;
    for (Node *p = f->list; p; p = p->next, i++)
        buf_printf(&hdr, "%s%s %%p.%s", i ? ", " : "", llty(fs->ptypes[i]), p->text);
    buf_printf(&hdr, ") {\nentry:\n");

    for (Node *p = f->list; p; p = p->next) {
        Symbol *ps = p->sym;
        make_slot(ps);
        Val v; v.t = ps->type;
        snprintf(v.s, sizeof v.s, "%%p.%s", p->text);
        store_sym(ps, v);
    }
    gen_block(f->b);
    if (!closed) {
        if (fs->type == TY_NIL) T("ret i64 0");
        else T("unreachable");
    }

    buf_printf(&funcs, "%s%s%s}\n\n", hdr.p, allocas.p ? allocas.p : "", code.p ? code.p : "");
    buf_free(&hdr);
}

static void gen_init(Node *prog)
{
    gen_fn = NULL;
    buf_reset(&code);
    buf_reset(&allocas);
    ntmp = 0; nlbl = 0; closed = 0;
    strcpy(curbb, "entry");

    /* safe defaults first, so a function called from an initialiser never
     * sees a null string / table */
    for (Node *it = prog->list; it; it = it->next) {
        if (it->kind != N_VARDECL) continue;
        Symbol *s = it->sym;
        char pt[32]; ptr_to(pt, llty(s->type));
        if (s->type == TY_STRING) {
            Val e = str_const("");
            I("store %s %s, %s @mn_g_%s", P, e.s, pt, s->name);
        } else if (s->type == TY_ANY) {
            char t[40];
            rcall(t, P, "rt_box_nil", "");
            I("store %s %s, %s @mn_g_%s", P, t, pt, s->name);
        }
    }
    for (Node *it = prog->list; it; it = it->next) {
        if (it->kind != N_VARDECL) continue;
        Symbol *s = it->sym;
        Val v = coerce(gen_expr(it->b), s->type, it->b->line);
        store_sym(s, v);
    }
    T("ret void");
    buf_printf(&funcs, "define void @mn_init() {\nentry:\n%s%s}\n\n",
               allocas.p ? allocas.p : "", code.p ? code.p : "");
}

/* Runtime functions.  $P is the i8* type, $Q is i8** (both become "ptr" with
 * opaque pointers). */
static const char *const runtime_decls[] = {
    "declare void @rt_init(i32, $Q)",
    "declare $P @rt_box_int(i64)", "declare $P @rt_box_float(double)", "declare $P @rt_box_bool(i32)",
    "declare $P @rt_box_str($P)", "declare $P @rt_box_table($P)", "declare $P @rt_box_nil()",
    "declare i64 @rt_unbox_int($P, i32)", "declare double @rt_unbox_float($P, i32)",
    "declare i32 @rt_unbox_bool($P, i32)", "declare $P @rt_unbox_str($P, i32)",
    "declare $P @rt_unbox_table($P, i32)", "declare i64 @rt_unbox_nil($P, i32)",
    "declare $P @rt_table_new()", "declare $P @rt_check_table($P, i32)",
    "declare $P @rt_table_get($P, $P)", "declare $P @rt_table_get_i($P, i64)", "declare $P @rt_table_get_s($P, $P)",
    "declare void @rt_table_set($P, $P, $P)", "declare void @rt_table_set_i($P, i64, $P)",
    "declare void @rt_table_set_s($P, $P, $P)",
    "declare i64 @rt_table_len($P)", "declare $P @rt_table_keys($P)",
    "declare $P @rt_str_concat($P, $P)", "declare i32 @rt_str_cmp($P, $P)", "declare i64 @rt_str_len($P)",
    "declare $P @rt_str_index($P, i64, i32)", "declare $P @rt_str_slice($P, i64, i64)",
    "declare i32 @rt_eq($P, $P)", "declare i64 @rt_idiv(i64, i64, i32)", "declare i64 @rt_imod(i64, i64, i32)",
    "declare i64 @rt_any_len($P, i32)",
    "declare void @rt_print_int(i64)", "declare void @rt_print_float(double)", "declare void @rt_print_bool(i32)",
    "declare void @rt_print_str($P)", "declare void @rt_print_nil()", "declare void @rt_print_table($P)",
    "declare void @rt_print_any($P)", "declare void @rt_print_space()", "declare void @rt_print_nl()",
    "declare $P @rt_input($P)",
    "declare i64 @rt_float_to_int(double)", "declare i64 @rt_str_to_int($P, i32)",
    "declare double @rt_str_to_float($P, i32)", "declare i64 @rt_any_to_int($P, i32)",
    "declare double @rt_any_to_float($P, i32)", "declare $P @rt_any_to_str($P)", "declare $P @rt_any_type($P)",
    "declare $P @rt_format($P, $P, i32)", "declare i64 @rt_ord($P, i32)", "declare $P @rt_chr(i64, i32)",
    /* string methods */
    "declare $P @rt_str_upper($P)", "declare $P @rt_str_lower($P)", "declare $P @rt_str_strip($P)",
    "declare i64 @rt_str_find($P, $P)", "declare i32 @rt_str_contains($P, $P)",
    "declare i32 @rt_str_startswith($P, $P)", "declare i32 @rt_str_endswith($P, $P)",
    "declare $P @rt_str_replace($P, $P, $P)", "declare $P @rt_str_split($P, $P, i32)",
    "declare $P @rt_str_join($P, $P, i32)", "declare $P @rt_str_repeat($P, i64, i32)",
    /* table methods and slices */
    "declare $P @rt_tbl_append($P, $P, i32)", "declare $P @rt_tbl_pop($P, i64, i32)",
    "declare $P @rt_tbl_insert($P, i64, $P, i32)", "declare $P @rt_tbl_remove($P, $P, i32)",
    "declare $P @rt_tbl_extend($P, $P, i32)", "declare i64 @rt_tbl_index($P, $P, i32)",
    "declare i32 @rt_tbl_contains($P, $P, i32)", "declare $P @rt_tbl_reverse($P, i32)",
    "declare $P @rt_tbl_sort($P, i32)", "declare $P @rt_tbl_copy($P, i32)",
    "declare $P @rt_tbl_slice($P, i64, i64, i32)", "declare $P @rt_any_slice($P, i64, i64, i32)",
    "declare $P @rt_str_slice_step($P, i64, i64, i64, i32, i32)", "declare $P @rt_tbl_slice_step($P, i64, i64, i64, i32, i32)",
    "declare $P @rt_any_slice_step($P, i64, i64, i64, i32, i32)",
    "declare $P @rt_tbl_values($P, i32)", "declare $P @rt_tbl_sum($P, i32)",
    "declare $P @rt_tbl_min($P, i32)", "declare $P @rt_tbl_max($P, i32)",
    /* files */
    "declare $P @rt_box_file($P)", "declare $P @rt_unbox_file($P, i32)", "declare $P @rt_open($P, $P, i32)",
    "declare $P @rt_file_read($P, i32)", "declare $P @rt_file_readline($P, i32)",
    "declare $P @rt_file_readlines($P, i32)", "declare i64 @rt_file_write($P, $P, i32)",
    "declare i64 @rt_file_close($P, i32)",
    /* modules: random, time */
    "declare i64 @rt_random_seed(i64, i32)", "declare double @rt_random_random(i32)",
    "declare i64 @rt_random_randint(i64, i64, i32)", "declare $P @rt_random_choice($P, i32)",
    "declare $P @rt_random_choices($P, i64, i32)", "declare $P @rt_random_shuffle($P, i32)",
    "declare double @rt_time_time(i32)", "declare double @rt_time_monotonic(i32)",
    "declare i64 @rt_time_sleep(double, i32)", "declare $P @rt_time_now(double, i32)",
    "declare $P @rt_time_strftime($P, double, i32)",
    NULL
};

static void emit_decls(FILE *out)
{
    for (int i = 0; runtime_decls[i]; i++) {
        for (const char *c = runtime_decls[i]; *c; c++) {
            if (c[0] == '$' && c[1] == 'P') { fputs(P, out);  c++; }
            else if (c[0] == '$' && c[1] == 'Q') { fputs(PP, out); c++; }
            else fputc(*c, out);
        }
        fputc('\n', out);
    }
    fputc('\n', out);
}

void codegen_program(Node *prog, FILE *out, int opaque_ptrs)
{
    opaque = opaque_ptrs;
    P  = opaque ? "ptr" : "i8*";
    PP = opaque ? "ptr" : "i8**";
    nstr = 0;

    fprintf(out, "; Mini compiler output (%s pointers)\n", opaque ? "opaque" : "typed");
    emit_decls(out);

    /* globals */
    for (Node *it = prog->list; it; it = it->next) {
        if (it->kind != N_VARDECL) continue;
        Symbol *s = it->sym;
        const char *zero = (s->type == TY_FLOAT) ? "0.0" :
                           (s->type == TY_BOOL)  ? "false" :
                           (s->type == TY_INT || s->type == TY_NIL) ? "0" : "null";
        fprintf(out, "@mn_g_%s = global %s %s\n", s->name, llty(s->type), zero);
    }
    fputc('\n', out);

    for (Node *it = prog->list; it; it = it->next)
        if (it->kind == N_FUNC) gen_function(it);
    gen_init(prog);

    /* process entry point */
    Symbol *m = NULL;
    for (Symbol *s = semantic_globals(); s; s = s->lnext)
        if (s->kind == SYM_FUNC && strcmp(s->name, "main") == 0) m = s;
    buf_printf(&funcs, "define i32 @main(i32 %%argc, %s %%argv) {\nentry:\n", PP);
    buf_printf(&funcs, "  call void @rt_init(i32 %%argc, %s %%argv)\n", PP);
    buf_printf(&funcs, "  call void @mn_init()\n");
    buf_printf(&funcs, "  %%r = call i64 @mn_main()\n");
    if (m && m->type == TY_INT) {
        buf_printf(&funcs, "  %%c = trunc i64 %%r to i32\n  ret i32 %%c\n}\n");
    } else {
        buf_printf(&funcs, "  ret i32 0\n}\n");
    }

    fputs(consts.p ? consts.p : "", out);
    fputc('\n', out);
    fputs(funcs.p ? funcs.p : "", out);

    buf_free(&consts); buf_free(&funcs); buf_free(&code); buf_free(&allocas);
}
