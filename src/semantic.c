/* semantic.c - name resolution, type checking and AST annotation.
 *
 * Summary of the typing rules
 *   - int, float, string, bool, nil are checked statically.
 *   - Table elements have the internal type `any`.  An `any` value is
 *     converted (with a run-time check) when it reaches a typed context:
 *     declaration, assignment, argument, return, condition, or an operator
 *     whose other operand has a concrete type.
 *   - int converts to float implicitly; nothing else converts implicitly.
 *   - Annotations are mandatory for scalar variables / parameters / return
 *     types.  Leaving the annotation out means `table`.
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "semantic.h"
#include "diag.h"

/* ----------------------------------------------------------- diagnostics */

typedef struct { int line, col; char *msg; } Err;
static Err *errs;
static int nerrs, errcap;

static void serr(int line, int col, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (nerrs == errcap) {
        errcap = errcap ? errcap * 2 : 32;
        errs = realloc(errs, (size_t)errcap * sizeof *errs);
    }
    errs[nerrs].line = line;
    errs[nerrs].col = col;
    errs[nerrs].msg = strdup(buf);
    nerrs++;
}

static int err_cmp(const void *a, const void *b)
{
    const Err *x = a, *y = b;
    if (x->line != y->line) return x->line - y->line;
    return x->col - y->col;
}

/* ------------------------------------------------------------- symbols */

typedef struct Scope { Symbol *syms; struct Scope *parent; } Scope;

static Scope *scope;            /* innermost scope                      */
static Scope *global_scope;
static Symbol *g_head, *g_tail; /* every user global, in source order   */
static Symbol *cur_fn;          /* function being checked, NULL in globals */
static int cur_item;            /* index of the global being initialised  */
#define NBUILTINS 16
static Symbol builtins[NBUILTINS];

/* Names that user code cannot redefine: the types, constants, modules and the
 * builtins the language itself relies on (f-strings call string() and format()).
 * The library helpers keys, values, min, max, sum, ord and chr are deliberately
 * NOT listed: a program may define its own, and its own wins (lookup() searches
 * the program's scopes before the builtins). */
static const char *predeclared[] = {
    "print", "input", "len", "int", "float", "string", "type",
    "format", "open", "random", "time",
    "bool", "nil", "table", "any", "file", "true", "false", NULL
};

static int is_predeclared(const char *n)
{
    for (int i = 0; predeclared[i]; i++)
        if (strcmp(n, predeclared[i]) == 0) return 1;
    return 0;
}

static Symbol *sym_new(const char *name, SymKind kind, Type t, Node *decl)
{
    Symbol *s = calloc(1, sizeof *s);
    s->name = strdup(name);
    s->kind = kind;
    s->type = t;
    s->decl = decl;
    return s;
}

/* every symbol allocated, so semantic_cleanup() can free them */
static Symbol **registry;
static int nreg, regcap;
static Symbol *reg(Symbol *s)
{
    if (nreg == regcap) {
        regcap = regcap ? regcap * 2 : 64;
        registry = realloc(registry, (size_t)regcap * sizeof *registry);
    }
    registry[nreg++] = s;
    return s;
}

static Scope *scope_push(void)
{
    Scope *s = calloc(1, sizeof *s);
    s->parent = scope;
    scope = s;
    return s;
}

static void scope_pop(void)
{
    Scope *s = scope;
    scope = s->parent;
    free(s);
}

static Symbol *find_here(Scope *sc, const char *name)
{
    for (Symbol *s = sc->syms; s; s = s->next)
        if (strcmp(s->name, name) == 0) return s;
    return NULL;
}

static Symbol *lookup(const char *name)
{
    for (Scope *sc = scope; sc; sc = sc->parent) {
        Symbol *s = find_here(sc, name);
        if (s) return s;
    }
    for (int i = 0; i < NBUILTINS; i++)
        if (strcmp(builtins[i].name, name) == 0) return &builtins[i];
    return NULL;
}

static void init_builtins(void)
{
    static const struct { const char *n; Builtin b; Type ret; } t[NBUILTINS] = {
        {"print", BI_PRINT, TY_NIL},   {"input", BI_INPUT, TY_STRING},
        {"len", BI_LEN, TY_INT},       {"keys", BI_KEYS, TY_TABLE},
        {"int", BI_INT, TY_INT},       {"float", BI_FLOAT, TY_FLOAT},
        {"string", BI_STRING, TY_STRING}, {"type", BI_TYPE, TY_STRING},
        {"format", BI_FORMAT, TY_STRING}, {"ord", BI_ORD, TY_INT}, {"chr", BI_CHR, TY_STRING},
        {"open", BI_OPEN, TY_FILE}, {"values", BI_VALUES, TY_TABLE},
        {"min", BI_MIN, TY_ANY}, {"max", BI_MAX, TY_ANY}, {"sum", BI_SUM, TY_ANY}
    };
    for (int i = 0; i < NBUILTINS; i++) {
        memset(&builtins[i], 0, sizeof builtins[i]);
        builtins[i].name = (char *)t[i].n;
        builtins[i].kind = SYM_BUILTIN;
        builtins[i].type = t[i].ret;
        builtins[i].builtin = t[i].b;
    }
}

static Type type_from_name(const char *s)
{
    if (!strcmp(s, "int"))    return TY_INT;
    if (!strcmp(s, "float"))  return TY_FLOAT;
    if (!strcmp(s, "string")) return TY_STRING;
    if (!strcmp(s, "bool"))   return TY_BOOL;
    if (!strcmp(s, "nil"))    return TY_NIL;
    if (!strcmp(s, "table"))  return TY_TABLE;
    if (!strcmp(s, "any"))    return TY_ANY;     /* explicit "any value" (generic helpers) */
    if (!strcmp(s, "file"))   return TY_FILE;    /* handle returned by open() */
    return TY_UNDEF;
}

/* NULL annotation means `table`. */
static Type resolve_type(const Node *tn)
{
    if (!tn) return TY_TABLE;
    Type t = type_from_name(tn->text);
    if (t == TY_UNDEF)
        serr(tn->line, tn->col, "Unknown type '%s'", tn->text);
    return t;
}

/* Declare a local (or parameter) in the current scope.  Returns the symbol. */
static Symbol *declare_local(const char *name, SymKind kind, Type t, Node *decl, int line, int col)
{
    Symbol *s = reg(sym_new(name, kind, t, decl));
    if (is_predeclared(name)) {
        serr(line, col, "Cannot redefine predeclared name '%s'", name);
    } else if (find_here(scope, name)) {
        serr(line, col, "Symbol '%s' already defined", name);
    } else {
        s->next = scope->syms;
        scope->syms = s;
    }
    if (cur_fn) {
        s->id = cur_fn->nlocals++;
        if (cur_fn->locals_tail) cur_fn->locals_tail->lnext = s; else cur_fn->locals = s;
        cur_fn->locals_tail = s;
    }
    return s;
}

/* ------------------------------------------------------------- typing helpers */

static int assignable(Type from, Type to)
{
    if (from == TY_UNDEF || to == TY_UNDEF) return 1;
    if (from == to) return 1;
    if (to == TY_ANY) return 1;             /* anything can be stored in an `any` */
    if (from == TY_INT && to == TY_FLOAT) return 1;
    if (from == TY_NIL && (to == TY_TABLE || to == TY_FILE)) return 1;   /* references are nullable */
    if (from == TY_ANY) return 1;           /* checked at run time */
    return 0;
}

static const char *op_text(NodeKind k)
{
    switch (k) {
    case N_OR: return "or";   case N_AND: return "and"; case N_NOT: return "not";
    case N_EQ: return "==";   case N_NE: return "!=";
    case N_LT: return "<";    case N_LE: return "<=";   case N_GT: return ">"; case N_GE: return ">=";
    case N_ADD: return "+";   case N_SUB: return "-";   case N_MUL: return "*";
    case N_DIV: return "/";   case N_MOD: return "%";   case N_NEG: return "-";
    case N_INDEX: return "[]"; case N_FIELD: return ".";
    default: return "?";
    }
}

static Type check_expr(Node *e);

static Type arith_type(Type l, Type r)
{
    return (l == TY_INT && r == TY_INT) ? TY_INT : TY_FLOAT;
}

static Type check_binary(Node *e)
{
    Type lt = check_expr(e->a);
    Type rt = check_expr(e->b);
    const char *op = op_text(e->kind);
    int is_cmp = (e->kind >= N_EQ && e->kind <= N_GE);
    int is_logic = (e->kind == N_OR || e->kind == N_AND);
    Type fail = (is_cmp || is_logic) ? TY_BOOL : TY_UNDEF;

    e->optype = TY_UNDEF;
    if (lt == TY_UNDEF || rt == TY_UNDEF) return fail;

    /* and / or: operands are bool (any is checked at run time) */
    if (is_logic) {
        Type l = lt == TY_ANY ? TY_BOOL : lt, r = rt == TY_ANY ? TY_BOOL : rt;
        if (l != TY_BOOL || r != TY_BOOL) {
            serr(e->line, e->col, "Operator '%s' cannot be applied to types %s, %s",
                 op, type_name(lt), type_name(rt));
            return TY_BOOL;
        }
        e->optype = TY_BOOL;
        return TY_BOOL;
    }

    /* equality: dynamic when an `any` or a `nil` is involved */
    if (e->kind == N_EQ || e->kind == N_NE) {
        if (lt == TY_ANY || rt == TY_ANY) {
            e->optype = TY_ANY;
            return TY_BOOL;
        }
        if ((lt == TY_NIL && (rt == TY_TABLE || rt == TY_FILE)) || (rt == TY_NIL && (lt == TY_TABLE || lt == TY_FILE))) {
            e->optype = lt == TY_NIL ? rt : lt;  /* compare the reference with nil */
            return TY_BOOL;
        }
        if (is_numeric(lt) && is_numeric(rt)) { e->optype = arith_type(lt, rt); return TY_BOOL; }
        if (lt == rt) { e->optype = lt; return TY_BOOL; }
        if ((lt == TY_NIL) != (rt == TY_NIL)) { e->optype = TY_ANY; return TY_BOOL; }  /* x == nil: false */
        serr(e->line, e->col, "Operator '%s' cannot be applied to types %s, %s",
             op, type_name(lt), type_name(rt));
        return TY_BOOL;
    }

    /* everything else is statically typed: `any` adopts the other side */
    if (lt == TY_ANY && rt == TY_ANY) {
        serr(e->line, e->col,
             "Operator '%s' cannot be applied to types any, any (cast an operand, e.g. int(x))", op);
        return fail;
    }
    Type l = lt == TY_ANY ? rt : lt;
    Type r = rt == TY_ANY ? lt : rt;

    if (e->kind == N_ADD && l == TY_STRING && r == TY_STRING) {
        e->optype = TY_STRING;
        return TY_STRING;
    }
    if (is_numeric(l) && is_numeric(r)) {
        e->optype = arith_type(l, r);
        return is_cmp ? TY_BOOL : e->optype;
    }
    if (is_cmp && l == TY_STRING && r == TY_STRING) {
        e->optype = TY_STRING;
        return TY_BOOL;
    }
    serr(e->line, e->col, "Operator '%s' cannot be applied to types %s, %s",
         op, type_name(lt), type_name(rt));
    return fail;
}

/* ------------------------------------------------------------- arguments */

/* Type-check every argument.  Positional types go to (*at)[0..npos-1]; the
 * value of each keyword argument is checked and its type kept in the KWARG
 * node.  Returns npos. */
static int check_args(Node *list, Type **at, int *nkw)
{
    int total = 0;
    for (Node *a = list; a; a = a->next) total++;
    *at = calloc((size_t)(total ? total : 1), sizeof **at);
    int npos = 0, seen_kw = 0;
    *nkw = 0;
    for (Node *a = list; a; a = a->next) {
        if (a->kind == N_KWARG) {
            a->type = check_expr(a->a);
            (*nkw)++;
            seen_kw = 1;
        } else {
            Type t = check_expr(a);
            if (seen_kw) serr(a->line, a->col, "Positional argument follows keyword argument");
            else (*at)[npos++] = t;
        }
    }
    return npos;
}

static void reject_kwargs(Node *list, const char *message)
{
    for (Node *a = list; a; a = a->next)
        if (a->kind == N_KWARG) {
            serr(a->line, a->col, "%s", message);
            return;
        }
}

/* ------------------------------------------------------------- methods */

const MethodInfo string_methods[] = {
    { "upper",      0, 0, { TY_UNDEF,  TY_UNDEF  }, TY_STRING },
    { "lower",      0, 0, { TY_UNDEF,  TY_UNDEF  }, TY_STRING },
    { "strip",      0, 0, { TY_UNDEF,  TY_UNDEF  }, TY_STRING },
    { "find",       1, 1, { TY_STRING, TY_UNDEF  }, TY_INT    },
    { "contains",   1, 1, { TY_STRING, TY_UNDEF  }, TY_BOOL   },
    { "startswith", 1, 1, { TY_STRING, TY_UNDEF  }, TY_BOOL   },
    { "endswith",   1, 1, { TY_STRING, TY_UNDEF  }, TY_BOOL   },
    { "replace",    2, 2, { TY_STRING, TY_STRING }, TY_STRING },
    { "split",      1, 1, { TY_STRING, TY_UNDEF  }, TY_TABLE  },
    { "join",       1, 1, { TY_TABLE,  TY_UNDEF  }, TY_STRING },
    { "repeat",     1, 1, { TY_INT,    TY_UNDEF  }, TY_STRING },
};
const int n_string_methods = (int)(sizeof string_methods / sizeof string_methods[0]);

/* Table methods work on the "list part" (keys 0, 1, 2, ... up to the first gap).
 * Mutating methods return the table itself so that calls can be chained. */
const MethodInfo table_methods[] = {
    { "append",   1, 1, { TY_ANY,   TY_UNDEF }, TY_TABLE },
    { "pop",      0, 1, { TY_INT,   TY_UNDEF }, TY_ANY   },
    { "insert",   2, 2, { TY_INT,   TY_ANY   }, TY_TABLE },
    { "remove",   1, 1, { TY_ANY,   TY_UNDEF }, TY_TABLE },
    { "extend",   1, 1, { TY_TABLE, TY_UNDEF }, TY_TABLE },
    { "index",    1, 1, { TY_ANY,   TY_UNDEF }, TY_INT   },
    { "contains", 1, 1, { TY_ANY,   TY_UNDEF }, TY_BOOL  },
    { "reverse",  0, 0, { TY_UNDEF, TY_UNDEF }, TY_TABLE },
    { "sort",     0, 0, { TY_UNDEF, TY_UNDEF }, TY_TABLE },
    { "copy",     0, 0, { TY_UNDEF, TY_UNDEF }, TY_TABLE },
};
const int n_table_methods = (int)(sizeof table_methods / sizeof table_methods[0]);

/* Files: handles returned by open(path, "r" | "w" | "a"). */
const MethodInfo file_methods[] = {
    { "read",      0, 0, { TY_UNDEF,  TY_UNDEF }, TY_STRING },
    { "readline",  0, 0, { TY_UNDEF,  TY_UNDEF }, TY_STRING },
    { "readlines", 0, 0, { TY_UNDEF,  TY_UNDEF }, TY_TABLE  },
    { "write",     1, 1, { TY_STRING, TY_UNDEF }, TY_INT    },
    { "close",     0, 0, { TY_UNDEF,  TY_UNDEF }, TY_NIL    },
};
const int n_file_methods = (int)(sizeof file_methods / sizeof file_methods[0]);

static int find_method(const MethodInfo *tab, int n, const char *name)
{
    for (int k = 0; k < n; k++)
        if (!strcmp(tab[k].name, name)) return k;
    return -1;
}

/* ------------------------------------------------------------- modules */

const ModuleFn module_fns[] = {
    { "random", "seed",      1, 1, { TY_INT,    TY_UNDEF }, TY_NIL,   NULL },
    { "random", "random",    0, 0, { TY_UNDEF,  TY_UNDEF }, TY_FLOAT, NULL },
    { "random", "randint",   2, 2, { TY_INT,    TY_INT   }, TY_INT,   NULL },
    { "random", "choice",    1, 1, { TY_TABLE,  TY_UNDEF }, TY_ANY,   NULL },
    { "random", "choices",   1, 2, { TY_TABLE,  TY_INT   }, TY_TABLE, "k"  },
    { "random", "shuffle",   1, 1, { TY_TABLE,  TY_UNDEF }, TY_TABLE, NULL },
    { "time",   "time",      0, 0, { TY_UNDEF,  TY_UNDEF }, TY_FLOAT, NULL },
    { "time",   "monotonic", 0, 0, { TY_UNDEF,  TY_UNDEF }, TY_FLOAT, NULL },
    { "time",   "sleep",     1, 1, { TY_FLOAT,  TY_UNDEF }, TY_NIL,   NULL },
    { "time",   "now",       0, 1, { TY_FLOAT,  TY_UNDEF }, TY_TABLE, NULL },
    { "time",   "strftime",  1, 2, { TY_STRING, TY_FLOAT }, TY_STRING, NULL },
};
const int n_module_fns = (int)(sizeof module_fns / sizeof module_fns[0]);

int is_module_name(const char *name)
{
    return !strcmp(name, "random") || !strcmp(name, "time");
}

static Type check_module_call(Node *e)
{
    const char *mod = e->a->text;
    Type *at;
    int nkw;
    int npos = check_args(e->list, &at, &nkw);

    int idx = -1;
    for (int k = 0; k < n_module_fns; k++)
        if (!strcmp(module_fns[k].module, mod) && !strcmp(module_fns[k].name, e->text)) idx = k;
    if (idx < 0) {
        serr(e->line, e->col, "Module '%s' has no function '%s'", mod, e->text);
        free(at);
        return TY_UNDEF;
    }
    const ModuleFn *f = &module_fns[idx];
    e->flag = 3;
    e->ival = idx;

    /* keyword argument: only the one the function declares, and only for its last parameter */
    int supplied = npos;
    Node *kwn = NULL;
    for (Node *a = e->list; a; a = a->next) {
        if (a->kind != N_KWARG) continue;
        if (!f->kw || strcmp(a->text, f->kw)) {
            serr(a->line, a->col, "%s.%s() has no keyword argument '%s'", mod, e->text, a->text);
        } else if (npos >= f->nargs) {
            serr(a->line, a->col, "%s.%s(): '%s' was already given positionally", mod, e->text, a->text);
        } else {
            a->flag = f->nargs;               /* slot index + 1 */
            kwn = a;
            supplied++;
        }
    }
    if (supplied < f->minargs || supplied > f->nargs) {
        if (f->minargs == f->nargs)
            serr(e->line, e->col, "%s.%s() expects %d argument%s, got %d",
                 mod, e->text, f->nargs, f->nargs == 1 ? "" : "s", supplied);
        else
            serr(e->line, e->col, "%s.%s() expects %d to %d arguments, got %d",
                 mod, e->text, f->minargs, f->nargs, supplied);
    } else {
        int i = 0;
        for (Node *a = e->list; a && a->kind != N_KWARG; a = a->next, i++)
            if (!assignable(at[i], f->ptypes[i]))
                serr(a->line, a->col, "Incompatible type %s in argument %d of %s.%s() (expected %s)",
                     type_name(at[i]), i + 1, mod, e->text, type_name(f->ptypes[i]));
        if (kwn && !assignable(kwn->type, f->ptypes[f->nargs - 1]))
            serr(kwn->a->line, kwn->a->col, "Incompatible type %s for keyword argument '%s' (expected %s)",
                 type_name(kwn->type), kwn->text, type_name(f->ptypes[f->nargs - 1]));
    }
    free(at);
    return f->ret;
}

static Type check_method(Node *e)
{
    if (e->a->kind == N_IDENT && is_module_name(e->a->text))
        return check_module_call(e);

    Type rt = check_expr(e->a);
    Type *at;
    int nkw;
    int n = check_args(e->list, &at, &nkw);
    reject_kwargs(e->list, "Methods do not take keyword arguments");

    int found[3];
    found[0] = find_method(string_methods, n_string_methods, e->text);
    found[1] = find_method(table_methods, n_table_methods, e->text);
    found[2] = find_method(file_methods, n_file_methods, e->text);
    static const char *fam_name[3] = { "string", "table", "file" };
    int matches = (found[0] >= 0) + (found[1] >= 0) + (found[2] >= 0);

    int family = -1, idx = -1;                  /* family: 0 string, 1 table, 2 file */
    if (rt == TY_STRING || rt == TY_TABLE || rt == TY_FILE) {
        family = rt == TY_STRING ? 0 : rt == TY_TABLE ? 1 : 2;
        idx = found[family];
        if (idx < 0) serr(e->line, e->col, "Unknown %s method '%s'", fam_name[family], e->text);
    } else if (rt == TY_ANY) {
        if (matches > 1)
            serr(e->line, e->col,
                 "Method '%s' exists for several types: declare the receiver's type (string or table) first",
                 e->text);
        else if (matches == 0) serr(e->line, e->col, "Unknown method '%s'", e->text);
        else for (int f = 0; f < 3; f++) if (found[f] >= 0) { family = f; idx = found[f]; }
    } else if (rt == TY_UNDEF) {
        for (int f = 0; f < 3 && idx < 0; f++) if (found[f] >= 0) { family = f; idx = found[f]; }
    } else {
        serr(e->line, e->col, "Cannot call method '%s' on type %s (strings, tables and files only)",
             e->text, type_name(rt));
    }

    Type result = TY_UNDEF;
    if (idx >= 0) {
        const MethodInfo *tab = family == 0 ? string_methods : family == 1 ? table_methods : file_methods;
        const MethodInfo *m = &tab[idx];
        e->flag = family;
        e->ival = idx;
        result = m->ret;
        if (n < m->minargs || n > m->nargs) {
            if (m->minargs == m->nargs)
                serr(e->line, e->col, "Method '%s' expects %d argument%s, got %d",
                     e->text, m->nargs, m->nargs == 1 ? "" : "s", n);
            else
                serr(e->line, e->col, "Method '%s' expects %d to %d arguments, got %d",
                     e->text, m->minargs, m->nargs, n);
        } else {
            int i = 0;
            for (Node *a = e->list; a && a->kind != N_KWARG; a = a->next, i++)
                if (!assignable(at[i], m->ptypes[i]))
                    serr(a->line, a->col,
                         "Incompatible type %s in argument %d of method '%s' (expected %s)",
                         type_name(at[i]), i + 1, e->text, type_name(m->ptypes[i]));
        }
    }
    free(at);
    return result;
}

/* ------------------------------------------------------------- calls */

static void check_arg_count(Node *call, int got, int lo, int hi)
{
    if (got >= lo && got <= hi) return;
    if (lo == hi)
        serr(call->line, call->col, "Function '%s' expects %d argument%s, got %d",
             call->text, lo, lo == 1 ? "" : "s", got);
    else
        serr(call->line, call->col, "Function '%s' expects %d to %d arguments, got %d",
             call->text, lo, hi, got);
}

/* print("a", "b", sep=", ", end="") */
static void check_print_kwargs(Node *e)
{
    int seen_sep = 0, seen_end = 0;
    for (Node *a = e->list; a; a = a->next) {
        if (a->kind != N_KWARG) continue;
        int *seen = NULL;
        if (!strcmp(a->text, "sep"))      { a->flag = 1; seen = &seen_sep; }
        else if (!strcmp(a->text, "end")) { a->flag = 2; seen = &seen_end; }
        else {
            serr(a->line, a->col, "print() has no keyword argument '%s' (use sep= or end=)", a->text);
            continue;
        }
        if (*seen) serr(a->line, a->col, "Keyword argument '%s' given twice", a->text);
        *seen = 1;
        if (a->type != TY_STRING && a->type != TY_ANY && a->type != TY_UNDEF)
            serr(a->a->line, a->a->col, "Incompatible type %s for keyword argument '%s' (expected string)",
                 type_name(a->type), a->text);
    }
}

static Type check_builtin_call(Node *e, Symbol *s, Type *at, int n)
{
    Node *arg = e->list;
    switch (s->builtin) {
    case BI_PRINT:
        return TY_NIL;
    case BI_INPUT:
        check_arg_count(e, n, 0, 1);
        if (n == 1 && at[0] != TY_STRING && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'input' (expected string)",
                 type_name(at[0]));
        return TY_STRING;
    case BI_LEN:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_STRING && at[0] != TY_TABLE && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'len' (expected string or table)",
                 type_name(at[0]));
        return TY_INT;
    case BI_KEYS:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_TABLE && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'keys' (expected table)",
                 type_name(at[0]));
        return TY_TABLE;
    case BI_INT:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_INT && at[0] != TY_FLOAT && at[0] != TY_BOOL &&
            at[0] != TY_STRING && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Cannot convert type %s to int", type_name(at[0]));
        return TY_INT;
    case BI_FLOAT:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_INT && at[0] != TY_FLOAT &&
            at[0] != TY_STRING && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Cannot convert type %s to float", type_name(at[0]));
        return TY_FLOAT;
    case BI_STRING:
    case BI_TYPE:
        check_arg_count(e, n, 1, 1);
        return TY_STRING;
    case BI_FORMAT:
        check_arg_count(e, n, 2, 2);
        if (n == 2 && at[1] != TY_STRING && at[1] != TY_ANY && at[1] != TY_UNDEF)
            serr(arg->next->line, arg->next->col,
                 "Incompatible type %s in argument 2 of call to 'format' (expected string)", type_name(at[1]));
        return TY_STRING;
    case BI_ORD:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_STRING && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'ord' (expected string)",
                 type_name(at[0]));
        return TY_INT;
    case BI_CHR:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_INT && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'chr' (expected int)",
                 type_name(at[0]));
        return TY_STRING;
    case BI_VALUES:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_TABLE && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'values' (expected table)",
                 type_name(at[0]));
        return TY_TABLE;
    case BI_SUM:
        check_arg_count(e, n, 1, 1);
        if (n == 1 && at[0] != TY_TABLE && at[0] != TY_ANY && at[0] != TY_UNDEF)
            serr(arg->line, arg->col, "Incompatible type %s in argument 1 of call to 'sum' (expected table)",
                 type_name(at[0]));
        return TY_ANY;
    case BI_MIN:
    case BI_MAX: {
        if (n == 0) {
            serr(e->line, e->col, "%s() needs a table, or two or more values", e->text);
            return TY_UNDEF;
        }
        if (n == 1) {                                   /* min(table) / max(table) */
            if (at[0] != TY_TABLE && at[0] != TY_ANY && at[0] != TY_UNDEF)
                serr(arg->line, arg->col,
                     "Incompatible type %s in argument 1 of call to '%s' (give a table, or two or more values)",
                     type_name(at[0]), e->text);
            e->optype = TY_ANY;
            return TY_ANY;
        }
        /* min(a, b, ...): all numbers (int/float) or all strings; `any` adopts the others' type */
        int has_str = 0, has_float = 0, has_int = 0, bad = 0;
        for (int i = 0; i < n; i++) {
            if (at[i] == TY_STRING) has_str = 1;
            else if (at[i] == TY_FLOAT) has_float = 1;
            else if (at[i] == TY_INT) has_int = 1;
            else if (at[i] != TY_ANY && at[i] != TY_UNDEF) bad = 1;
        }
        for (int i = 0; i < n; i++) if (at[i] == TY_UNDEF) { e->optype = TY_UNDEF; return TY_UNDEF; }
        if (bad || (has_str && (has_int || has_float))) {
            serr(e->line, e->col, "%s() needs numbers or strings of one kind (got %s%s%s)", e->text,
                 type_name(at[0]), n > 1 ? ", " : "", type_name(at[1]));
            return TY_UNDEF;
        }
        if (!has_str && !has_int && !has_float) {
            serr(e->line, e->col, "%s(): cannot tell the type of these `any` values (cast one, e.g. int(x))", e->text);
            return TY_UNDEF;
        }
        e->optype = has_str ? TY_STRING : has_float ? TY_FLOAT : TY_INT;
        return e->optype;
    }
    case BI_OPEN: {
        check_arg_count(e, n, 1, 2);
        Node *a = arg;
        for (int i = 0; i < n && a; i++, a = a->next)
            if (at[i] != TY_STRING && at[i] != TY_ANY && at[i] != TY_UNDEF)
                serr(a->line, a->col, "Incompatible type %s in argument %d of call to 'open' (expected string)",
                     type_name(at[i]), i + 1);
        return TY_FILE;
    }
    default:
        return TY_UNDEF;
    }
}

static Type check_call(Node *e)
{
    Type *at;
    int nkw;
    int n = check_args(e->list, &at, &nkw);

    Symbol *s = lookup(e->text);
    Type result = TY_UNDEF;

    if (!s) {
        serr(e->line, e->col, "Cannot find symbol '%s'", e->text);
    } else if (s->kind == SYM_VAR || s->kind == SYM_PARAM) {
        serr(e->line, e->col, "Symbol '%s' is not a function", e->text);
    } else if (s->kind == SYM_BUILTIN) {
        e->sym = s;
        if (s->builtin == BI_PRINT) check_print_kwargs(e);
        else {
            char msg[96];
            snprintf(msg, sizeof msg, "Function '%s' does not take keyword arguments", e->text);
            reject_kwargs(e->list, msg);
        }
        result = check_builtin_call(e, s, at, n);
    } else {
        e->sym = s;
        result = s->type;
        char msg[128];
        snprintf(msg, sizeof msg, "Function '%s' does not take keyword arguments", e->text);
        reject_kwargs(e->list, msg);
        if (n != s->nparams) {
            serr(e->line, e->col, "Function '%s' expects %d argument%s, got %d",
                 e->text, s->nparams, s->nparams == 1 ? "" : "s", n);
        } else {
            int i = 0;
            for (Node *a = e->list; a && a->kind != N_KWARG; a = a->next, i++)
                if (!assignable(at[i], s->ptypes[i]))
                    serr(a->line, a->col,
                         "Incompatible type %s in argument %d of call to '%s' (expected %s)",
                         type_name(at[i]), i + 1, e->text, type_name(s->ptypes[i]));
        }
    }
    free(at);
    return result;
}

/* ------------------------------------------------------------- expressions */

static Type check_expr(Node *e)
{
    Type t = TY_UNDEF;
    switch (e->kind) {
    case N_INT:    t = TY_INT;    break;
    case N_FLOAT:  t = TY_FLOAT;  break;
    case N_STRING: t = TY_STRING; break;
    case N_TRUE: case N_FALSE: t = TY_BOOL; break;
    case N_NIL:    t = TY_NIL;    break;

    case N_IDENT: {
        if (!strcmp(e->text, "true"))  { e->kind = N_TRUE;  t = TY_BOOL; break; }
        if (!strcmp(e->text, "false")) { e->kind = N_FALSE; t = TY_BOOL; break; }
        if (!strcmp(e->text, "nil"))   { e->kind = N_NIL;   t = TY_NIL;  break; }
        if (is_module_name(e->text)) {
            serr(e->line, e->col, "Module '%s' cannot be used as a value: call one of its functions, e.g. %s.%s()",
                 e->text, e->text, !strcmp(e->text, "random") ? "random" : "time");
            break;
        }
        Symbol *s = lookup(e->text);
        if (!s) {
            serr(e->line, e->col, "Cannot find symbol '%s'", e->text);
        } else if (s->kind == SYM_FUNC || s->kind == SYM_BUILTIN) {
            serr(e->line, e->col, "Function '%s' cannot be used as a value", e->text);
        } else if (s->is_global && !cur_fn && s->item_index >= cur_item) {
            serr(e->line, e->col, "Global '%s' is used before its definition", e->text);
        } else {
            e->sym = s;
            t = s->type;
        }
        break;
    }

    case N_CALL:
        t = check_call(e);
        break;

    case N_INDEX: {
        Type bt = check_expr(e->a);
        Type kt = check_expr(e->b);
        if (bt == TY_TABLE || bt == TY_ANY) {
            if (kt == TY_NIL) serr(e->b->line, e->b->col, "A table key cannot be nil");
            t = TY_ANY;
        } else if (bt == TY_STRING) {
            if (kt != TY_INT && kt != TY_ANY && kt != TY_UNDEF)
                serr(e->b->line, e->b->col, "Incompatible type %s as string index (expected int)",
                     type_name(kt));
            t = TY_STRING;
        } else if (bt != TY_UNDEF) {
            serr(e->line, e->col, "Operator '[]' cannot be applied to type %s", type_name(bt));
        }
        break;
    }

    case N_METHOD:
        t = check_method(e);
        break;

    case N_SLICE: {
        Type bt = check_expr(e->a);
        Type lt = e->b ? check_expr(e->b) : TY_INT;
        Type ht = e->c ? check_expr(e->c) : TY_INT;
        if (bt == TY_STRING || bt == TY_TABLE || bt == TY_ANY) t = bt;   /* any: decided at run time */
        else if (bt != TY_UNDEF)
            serr(e->line, e->col, "Operator '[:]' cannot be applied to type %s", type_name(bt));
        if (lt != TY_INT && lt != TY_ANY && lt != TY_UNDEF)
            serr(e->b->line, e->b->col, "Incompatible type %s as slice bound (expected int)", type_name(lt));
        if (ht != TY_INT && ht != TY_ANY && ht != TY_UNDEF)
            serr(e->c->line, e->c->col, "Incompatible type %s as slice bound (expected int)", type_name(ht));
        if (e->list) {
            Type st = check_expr(e->list);
            if (st != TY_INT && st != TY_ANY && st != TY_UNDEF)
                serr(e->list->line, e->list->col, "Incompatible type %s as slice step (expected int)", type_name(st));
        }
        break;
    }

    case N_FIELD: {
        Type bt = check_expr(e->a);
        if (bt == TY_TABLE || bt == TY_ANY) t = TY_ANY;
        else if (bt != TY_UNDEF)
            serr(e->line, e->col, "Operator '.' cannot be applied to type %s", type_name(bt));
        break;
    }

    case N_TABLE:
        for (Node *en = e->list; en; en = en->next) {
            if (en->a) {
                Type kt = check_expr(en->a);
                if (kt == TY_NIL) serr(en->a->line, en->a->col, "A table key cannot be nil");
            }
            check_expr(en->b);
        }
        t = TY_TABLE;
        break;

    case N_NOT: {
        Type ot = check_expr(e->a);
        if (ot == TY_BOOL || ot == TY_ANY || ot == TY_UNDEF) { e->optype = TY_BOOL; }
        else serr(e->line, e->col, "Operator 'not' cannot be applied to type %s", type_name(ot));
        t = TY_BOOL;
        break;
    }

    case N_NEG: {
        Type ot = check_expr(e->a);
        if (ot == TY_INT || ot == TY_FLOAT) { t = ot; e->optype = ot; }
        else if (ot == TY_ANY)
            serr(e->line, e->col, "Operator '-' cannot be applied to type any (cast it with int() or float())");
        else if (ot != TY_UNDEF)
            serr(e->line, e->col, "Operator '-' cannot be applied to type %s", type_name(ot));
        break;
    }

    case N_OR: case N_AND: case N_EQ: case N_NE: case N_LT: case N_LE:
    case N_GT: case N_GE: case N_ADD: case N_SUB: case N_MUL: case N_DIV: case N_MOD:
        t = check_binary(e);
        break;

    default:
        break;
    }
    e->type = t;
    return t;
}

/* ------------------------------------------------------------- statements */

static void check_block_stmts(Node *block);

static int stmt_returns(const Node *s);
static int block_returns(const Node *block)
{
    for (const Node *s = block->list; s; s = s->next)
        if (stmt_returns(s)) return 1;
    return 0;
}
static int stmt_returns(const Node *s)
{
    if (s->kind == N_RETURN) return 1;
    if (s->kind == N_IF && s->c) {
        int other = (s->c->kind == N_IF) ? stmt_returns(s->c) : block_returns(s->c);
        return block_returns(s->b) && other;
    }
    return 0;
}

static void check_condition(Node *cond, const char *what)
{
    Type t = check_expr(cond);
    if (t != TY_BOOL && t != TY_ANY && t != TY_UNDEF)
        serr(cond->line, cond->col, "Incompatible type %s in '%s' condition (expected bool)",
             type_name(t), what);
}

static void check_stmt(Node *s)
{
    switch (s->kind) {
    case N_VARDECL: {
        Type dt = resolve_type(s->a);
        Type et = check_expr(s->b);
        if (!assignable(et, dt))
            serr(s->b->line, s->b->col, "Incompatible type %s in declaration of '%s' (expected %s)",
                 type_name(et), s->text, type_name(dt));
        s->sym = declare_local(s->text, SYM_VAR, dt, s, s->line, s->col);
        s->sym->decl = s;
        break;
    }

    case N_ASSIGN: {
        Node *tg = s->a;
        Type vt = check_expr(s->b);
        if (tg->kind == N_IDENT) {
            Symbol *sym = lookup(tg->text);
            if (!sym) {
                if (vt == TY_TABLE) {                       /* implicit table declaration */
                    sym = declare_local(tg->text, SYM_VAR, TY_TABLE, tg, tg->line, tg->col);
                    s->flag = 1;
                    tg->sym = sym;
                    tg->type = TY_TABLE;
                } else {
                    if (is_predeclared(tg->text))
                        serr(tg->line, tg->col, "Cannot assign to predeclared name '%s'", tg->text);
                    else if (vt != TY_UNDEF)       /* (an UNDEF value already has its own error) */
                        serr(tg->line, tg->col,
                             "Cannot find symbol '%s' (to declare it write: %s: <type> = ...)",
                             tg->text, tg->text);
                    /* declare it anyway (with the value's type) so later uses don't cascade */
                    if (!is_predeclared(tg->text))
                        tg->sym = declare_local(tg->text, SYM_VAR, vt, tg, tg->line, tg->col);
                    tg->type = vt;
                }
            } else if (sym->kind == SYM_FUNC || sym->kind == SYM_BUILTIN) {
                serr(tg->line, tg->col, "Cannot assign to function '%s'", tg->text);
            } else {
                if (sym->is_global && !cur_fn && sym->item_index >= cur_item)
                    serr(tg->line, tg->col, "Global '%s' is used before its definition", tg->text);
                tg->sym = sym;
                tg->type = sym->type;
                if (!assignable(vt, sym->type))
                    serr(s->b->line, s->b->col,
                         "Incompatible type %s in assignment to '%s' (expected %s)",
                         type_name(vt), tg->text, type_name(sym->type));
            }
        } else {
            Type tt = check_expr(tg);
            (void)tt;
            if (tg->kind == N_INDEX && tg->a->type == TY_STRING)
                serr(tg->line, tg->col, "Cannot assign to a string index (strings are immutable)");
        }
        break;
    }

    case N_EXPRSTMT:
        check_expr(s->a);
        break;

    case N_IF:
        check_condition(s->a, s->flag ? "elif" : "if");
        check_block_stmts(s->b);
        if (s->c) {
            if (s->c->kind == N_IF) check_stmt(s->c);
            else check_block_stmts(s->c);
        }
        break;

    case N_RETURN: {
        Type rt = cur_fn ? cur_fn->type : TY_NIL;
        if (!s->a) {
            if (rt != TY_NIL && rt != TY_UNDEF)
                serr(s->line, s->col, "Incompatible type nil in 'return' statement (expected %s)",
                     type_name(rt));
        } else {
            Type et = check_expr(s->a);
            if (rt == TY_NIL) {
                if (et != TY_NIL && et != TY_UNDEF)
                    serr(s->a->line, s->a->col,
                         "Incompatible type %s in 'return' statement (function returns nil)",
                         type_name(et));
            } else if (!assignable(et, rt)) {
                serr(s->a->line, s->a->col,
                     "Incompatible type %s in 'return' statement (expected %s)",
                     type_name(et), type_name(rt));
            }
        }
        break;
    }

    default:
        break;
    }
}

static void check_block_stmts(Node *block)
{
    scope_push();
    for (Node *s = block->list; s; s = s->next) check_stmt(s);
    scope_pop();
}

/* ------------------------------------------------------------- top level */

static void declare_function(Node *f, int idx)
{
    Type ret = resolve_type(f->a);
    int np = 0;
    for (Node *p = f->list; p; p = p->next) np++;

    Symbol *s = reg(sym_new(f->text, SYM_FUNC, ret, f));
    s->is_global = 1;
    s->item_index = idx;
    s->nparams = np;
    s->ptypes = calloc((size_t)(np ? np : 1), sizeof(Type));
    int i = 0;
    for (Node *p = f->list; p; p = p->next) s->ptypes[i++] = resolve_type(p->a);
    f->sym = s;

    if (is_predeclared(f->text)) {
        serr(f->line, f->col, "Cannot redefine predeclared name '%s'", f->text);
        return;
    }
    if (find_here(global_scope, f->text)) {
        serr(f->line, f->col, "Symbol '%s' already defined", f->text);
        return;
    }
    s->next = global_scope->syms;
    global_scope->syms = s;
    if (g_tail) g_tail->lnext = s; else g_head = s;
    g_tail = s;
}

static void declare_global(Node *v, int idx)
{
    Type t = resolve_type(v->a);
    Symbol *s = reg(sym_new(v->text, SYM_VAR, t, v));
    s->is_global = 1;
    s->item_index = idx;
    v->sym = s;

    if (is_predeclared(v->text)) {
        serr(v->line, v->col, "Cannot redefine predeclared name '%s'", v->text);
        return;
    }
    if (find_here(global_scope, v->text)) {
        serr(v->line, v->col, "Symbol '%s' already defined", v->text);
        return;
    }
    s->next = global_scope->syms;
    global_scope->syms = s;
    if (g_tail) g_tail->lnext = s; else g_head = s;
    g_tail = s;
}

static void check_global_init(Node *v, int idx)
{
    cur_fn = NULL;
    cur_item = idx;
    Type dt = v->sym->type;
    Type et = check_expr(v->b);
    if (!v->a) {
        if (et != TY_TABLE && et != TY_UNDEF)
            serr(v->b->line, v->b->col,
                 "Global '%s' needs a type annotation: only tables may omit it (write: %s: %s = ...)",
                 v->text, v->text, et == TY_ANY ? "<type>" : type_name(et));
    } else if (!assignable(et, dt)) {
        serr(v->b->line, v->b->col, "Incompatible type %s in declaration of '%s' (expected %s)",
             type_name(et), v->text, type_name(dt));
    }
}

static void check_function(Node *f)
{
    Symbol *fs = f->sym;
    cur_fn = fs;
    cur_item = INT_MAX;
    scope_push();

    int i = 0;
    for (Node *p = f->list; p; p = p->next, i++) {
        p->sym = declare_local(p->text, SYM_PARAM, fs->ptypes[i], p, p->line, p->col);
    }
    for (Node *s = f->b->list; s; s = s->next) check_stmt(s);

    if (fs->type != TY_NIL && fs->type != TY_UNDEF && !block_returns(f->b)) {
        if (!f->a)
            serr(f->line, f->col,
                 "Function '%s' has no return type, so it returns a table, but it can reach its end "
                 "without returning (write ': nil' if it returns nothing)", f->text);
        else
            serr(f->line, f->col,
                 "Function '%s' can reach its end without returning a value (expected %s)",
                 f->text, type_name(fs->type));
    }
    scope_pop();
    cur_fn = NULL;
}

int semantic_analyze(Node *prog)
{
    init_builtins();
    scope = NULL;
    global_scope = scope_push();

    int idx = 0;
    for (Node *it = prog->list; it; it = it->next, idx++) {
        if (it->kind == N_FUNC) declare_function(it, idx);
        else declare_global(it, idx);
    }
    idx = 0;
    for (Node *it = prog->list; it; it = it->next, idx++)
        if (it->kind == N_VARDECL) check_global_init(it, idx);
    for (Node *it = prog->list; it; it = it->next)
        if (it->kind == N_FUNC) check_function(it);

    /* entry point */
    Symbol *m = find_here(global_scope, "main");
    if (!m || m->kind != SYM_FUNC) {
        serr(1, 1, "Function 'main' is not defined");
    } else {
        if (m->nparams != 0)
            serr(m->decl->line, m->decl->col, "Function 'main' must not take parameters");
        if (m->type != TY_NIL && m->type != TY_INT && m->type != TY_UNDEF)
            serr(m->decl->line, m->decl->col,
                 "Function 'main' must return nil or int (found %s)", type_name(m->type));
    }

    if (nerrs > 1) qsort(errs, (size_t)nerrs, sizeof *errs, err_cmp);
    for (int i = 0; i < nerrs; i++) {
        diag_error(errs[i].line, errs[i].col, "%s", errs[i].msg);
    }
    return nerrs;
}

Symbol *semantic_globals(void) { return g_head; }

static void print_ptypes(FILE *out, const Symbol *f)
{
    fputc('(', out);
    for (int i = 0; i < f->nparams; i++)
        fprintf(out, "%s%s", i ? ", " : "", type_name(f->ptypes[i]));
    fputc(')', out);
}

void semantic_print_tables(FILE *out)
{
    fprintf(out, "===== Global Symbol Table =====\n");
    for (Symbol *s = g_head; s; s = s->lnext) {
        if (s->kind == SYM_FUNC) {
            fprintf(out, "%s\t", s->name);
            print_ptypes(out, s);
            fprintf(out, "\t%s\n", type_name(s->type));
        } else {
            fprintf(out, "%s\t\t%s\n", s->name, type_name(s->type));
        }
    }
    for (Symbol *f = g_head; f; f = f->lnext) {
        if (f->kind != SYM_FUNC) continue;
        fprintf(out, "\n===== Function %s ", f->name);
        print_ptypes(out, f);
        fprintf(out, " Symbol Table =====\n");
        fprintf(out, "return\t\t%s\n", type_name(f->type));
        for (Symbol *l = f->locals; l; l = l->lnext)
            fprintf(out, "%s\t\t%s%s\n", l->name, type_name(l->type),
                    l->kind == SYM_PARAM ? "\tparam" : "");
    }
    fputc('\n', out);
}

void semantic_cleanup(void)
{
    for (int i = 0; i < nreg; i++) {
        free(registry[i]->name);
        free(registry[i]->ptypes);
        free(registry[i]->slot);
        free(registry[i]);
    }
    free(registry);
    registry = NULL; nreg = regcap = 0;
    for (int i = 0; i < nerrs; i++) free(errs[i].msg);
    free(errs);
    errs = NULL; nerrs = errcap = 0;
    while (scope) scope_pop();
    g_head = g_tail = NULL;
}
