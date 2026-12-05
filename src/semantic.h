/* semantic.h - symbol tables and type checking */
#ifndef MINI_SEMANTIC_H
#define MINI_SEMANTIC_H

#include <stdio.h>
#include "ast.h"

typedef enum { SYM_VAR, SYM_PARAM, SYM_FUNC, SYM_BUILTIN } SymKind;

typedef enum {
    BI_NONE, BI_PRINT, BI_INPUT, BI_LEN, BI_KEYS, BI_INT, BI_FLOAT, BI_STRING, BI_TYPE,
    BI_FORMAT, BI_ORD, BI_CHR, BI_OPEN, BI_VALUES, BI_MIN, BI_MAX, BI_SUM
} Builtin;

typedef struct Symbol {
    char *name;
    SymKind kind;
    Type type;                 /* variable type, or return type for functions */
    int nparams;
    Type *ptypes;              /* parameter types (functions)                 */
    int is_global;
    int id;                    /* unique per function: used for slot names    */
    int item_index;            /* position among top-level items (globals)    */
    Builtin builtin;
    Node *decl;
    struct Symbol *next;       /* next symbol in the same scope               */
    struct Symbol *lnext;      /* next in the global list / owner's locals    */
    struct Symbol *locals;     /* functions: params + locals, declaration order */
    struct Symbol *locals_tail;
    int nlocals;
    char *slot;                /* codegen: name of the alloca                 */
} Symbol;

/* Methods:  s.upper(), t.append(x), f.read(), ...
 * Node.flag = 0 string method, 1 table method, 2 file method, 3 module function;
 * Node.ival = index in the corresponding table */
typedef struct { const char *name; int minargs, nargs; Type ptypes[2]; Type ret; } MethodInfo;
extern const MethodInfo string_methods[];
extern const int n_string_methods;
extern const MethodInfo table_methods[];
extern const int n_table_methods;
extern const MethodInfo file_methods[];
extern const int n_file_methods;

/* Module functions:  random.randint(1, 6), time.time(), ...
 * kw: name of the keyword argument that may supply the LAST parameter (random.choices(t, k=3)) */
typedef struct {
    const char *module, *name;
    int minargs, nargs;
    Type ptypes[2];
    Type ret;
    const char *kw;
} ModuleFn;
extern const ModuleFn module_fns[];
extern const int n_module_fns;
int is_module_name(const char *name);

/* Runs the whole semantic phase.  Diagnostics are printed (sorted by
 * position) to stderr.  Returns the number of semantic errors. */
int  semantic_analyze(Node *program);

/* Global symbols (functions and global variables) in declaration order. */
Symbol *semantic_globals(void);

void semantic_print_tables(FILE *out);
void semantic_cleanup(void);

#endif
